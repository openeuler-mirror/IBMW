/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "engine/engine.h"
#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif

#include <algorithm>
#include <iostream>
#include <queue>
#include <stdexcept>
#include <unordered_map>

#include "engine/core_types.h"
#include "engine/yaml_tools.h"
#include "base/sys_tools.h"
#include "base/ibmw_config.h"
#if defined(IBMW_EXECUTOR_USE_SELFDEV_CORO)
#include "ibmw_selfdev/coro/task.h"
#endif

namespace ibmw::runtime::core {
#ifdef IBMW_ENABLE_CORE_METRICS
using observability::CoreMetricsController;
#endif

namespace {

// Kahn's algorithm: the nodes with in-degree zero first, then each node once all its dependencies are placed.
// A dependency cycle leaves nodes out, which the caller detects by the size of the result.
std::vector<size_t> TopologicalOrder(const std::vector<std::vector<size_t>>& adj, std::vector<size_t> inDegree)
{
    std::queue<size_t> ready;
    for (size_t i = 0; i < inDegree.size(); ++i) {
        if (inDegree[i] == 0) {
            ready.push(i);
        }
    }

    std::vector<size_t> order;
    order.reserve(inDegree.size());
    while (!ready.empty()) {
        size_t idx = ready.front();
        ready.pop();
        order.push_back(idx);

        for (size_t dependent : adj[idx]) {
            if (--inDegree[dependent] == 0) {
                ready.push(dependent);
            }
        }
    }
    return order;
}

// Moves `item` right before `anchor` when it currently comes after it.
void MoveBefore(std::vector<size_t>& order, size_t item, size_t anchor)
{
    auto itemPos = std::find(order.begin(), order.end(), item);
    auto anchorPos = std::find(order.begin(), order.end(), anchor);
    if (anchorPos < itemPos) {
        std::rotate(anchorPos, itemPos, itemPos + 1);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Construction / Destruction
// ---------------------------------------------------------------------------

Engine::Engine() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>())
{
#if defined(IBMW_EXECUTOR_USE_SELFDEV_CORO)
    // A real reference into libibmw_selfdev_coro, so every executable that
    // embeds the engine (bin/ibmw, ibmw_add_app apps) records it as DT_NEEDED
    // even when linked with --as-needed (the engine itself awaits no Task).
    // The library is then loaded at start-up, before any package: packages
    // that need it resolve to this copy without a RUNPATH of their own, and
    // its initial-exec TLS slot lives in the static TLS block.
    (void)ibmw::selfdev::coro::detail::CurrentStartRecord();
#endif
    BuildSubsystemTable();
    ResolveInitOrder();
}

Engine::~Engine()
{
    try {
        // AsyncStart's worker waits on this promise. Signal it before joining;
        // running teardown first would leave the worker blocked forever.
        Shutdown();
    } catch (const std::exception& e) {
        MW_ERROR("Engine destructor could not signal shutdown: {}", e.what());
    } catch (...) {
        MW_ERROR("Engine destructor could not signal shutdown: unknown exception");
    }
    if (async_shutdown_thread_.joinable()) {
        async_shutdown_thread_.join();
    }
    // Nothing to tear down when Initialize never ran or already rolled back.
    const Phase phase = GetPhase();
    if (!shutdown_impl_flag_.load(std::memory_order_acquire) && phase != Phase::kConfigure &&
        phase != Phase::kStopped) {
        MW_WARN("Engine teardown was not completed by the async worker; retrying once after join.");
        if (!ShutdownImpl()) {
            MW_ERROR("Engine destructor shutdown retry was vetoed during transport preparation.");
        }
    }
}

// ---------------------------------------------------------------------------
// BuildSubsystemTable — declarative catalog of all subsystems.
// Each entry declares:
//   • id / name / config_key  — identity and YAML key
//   • instance                — polymorphic ISubsystem pointer
//   • depends_on              — subsystems that must initialise first
//   • pre_init / post_init / pre_shutdown — lifecycle hooks
// The actual initialization order is derived by topological sort in
// ResolveInitOrder(), NOT by the vector index order.
// ---------------------------------------------------------------------------

void Engine::BuildSubsystemTable()
{
    subsystems_.clear();
    AppendBootstrapSubsystems();
    AppendInfrastructureSubsystems();
    AppendCommunicationSubsystems();
    AppendApplicationSubsystems();
}

void Engine::AppendBootstrapSubsystems()
{
    subsystems_.insert(subsystems_.end(), {// 0 — Configurator (root; no dependencies, accepts a path or root node)
                                           {.id = Subsystem::kConfigurator,
                                            .name = "Configurator",
                                            .config_key = "", // Receives the complete configuration.
                                            .instance = &config_subsystem_,
                                            .depends_on = {},
                                            .pre_init = {}, // Engine::Initialize handles the special path-based call.
                                            .post_init = {},
                                            .pre_shutdown = {}},

                                           // 1 — Extension
                                           {.id = Subsystem::kExtension,
                                            .name = "Extension",
                                            .config_key = "extensions",
                                            .instance = &extension_bus_,
                                            .depends_on = {Subsystem::kConfigurator},
                                            .pre_init = [this] { extension_bus_.RegisterCorePtr(this); },
                                            .post_init = {},
                                            .pre_shutdown = {}},

                                           // 2 — Main Thread Executor
                                           {.id = Subsystem::kMainThread,
                                            .name = "MainThread",
                                            .config_key = "main_loop",
                                            .instance = &main_loop_executor_,
                                            .depends_on = {Subsystem::kConfigurator},
                                            .pre_init = {},
                                            .post_init = {},
                                            .pre_shutdown = {}},

                                           // 3 — Watchdog Executor
                                           {.id = Subsystem::kWatchdog,
                                            .name = "Watchdog",
                                            .config_key = "watchdog",
                                            .instance = &watchdog_executor_,
                                            .depends_on = {Subsystem::kConfigurator},
                                            .pre_init = {},
                                            .post_init = {},
                                            .pre_shutdown = {}}});
}

void Engine::AppendInfrastructureSubsystems()
{
    auto getExecutorFn = std::bind(&Engine::GetExecutor, this, std::placeholders::_1);

    subsystems_.insert(
        subsystems_.end(),
        {// 4 — Executor Bus
         {.id = Subsystem::kExecutor,
          .name = "Executor",
          .config_key = "scheduling",
          .instance = &executor_bus_,
          .depends_on = {Subsystem::kConfigurator, Subsystem::kMainThread, Subsystem::kWatchdog},
          .pre_init =
              [this] {
                  executor_bus_.SetUsedExecutorName(main_loop_executor_.Name());
                  executor_bus_.SetUsedExecutorName(watchdog_executor_.Name());
              },
          .post_init = {},
          .pre_shutdown = {}},

         // 5 — Logger
         {.id = Subsystem::kLogger,
          .name = "Logger",
          .config_key = "logging",
          .instance = &logging_subsystem_,
          .depends_on = {Subsystem::kExecutor},
          .pre_init = [this, getExecutorFn] { logging_subsystem_.RegisterGetExecutorFunc(getExecutorFn); },
          .post_init =
              [this] {
                  SetCoreLogger();
                  PrintStartupInfo();
              },
          .pre_shutdown =
              [this] {
                  ResetCoreLogger();
                  logging_subsystem_.Flush(); // waits for the queued entries (CORE-015)
              }},

         // 6 — Allocator
         {.id = Subsystem::kAllocator,
          .name = "Allocator",
          .config_key = "memory",
          .instance = &memory_bus_,
          .depends_on = {Subsystem::kLogger},
          .pre_init = {},
          .post_init = {},
          .pre_shutdown = {}}});
}

void Engine::AppendCommunicationSubsystems()
{
    auto getExecutorFn = std::bind(&Engine::GetExecutor, this, std::placeholders::_1);

    subsystems_.insert(
        subsystems_.end(),
        {// 7 — Service (RPC)
         {.id = Subsystem::kService,
          .name = "Service",
          .config_key = "service",
          .instance = &service_dispatcher_,
          .depends_on = {Subsystem::kLogger, Subsystem::kExecutor},
          .pre_init = [this, getExecutorFn] { service_dispatcher_.RegisterGetExecutorFunc(getExecutorFn); },
          .post_init = {},
          .pre_shutdown = {}},

         // 8 — Transport
         {.id = Subsystem::kTransport,
          .name = "Transport",
          .config_key = "messaging",
          .instance = &transport_bus_,
          .depends_on = {Subsystem::kLogger, Subsystem::kExecutor},
          .pre_init =
              [this, getExecutorFn] {
                  transport_bus_.RegisterGetExecutorFunc(getExecutorFn);
#ifdef IBMW_ENABLE_CORE_METRICS
                  CoreMetricsController().Initialize(this);
#endif
              },
          .post_init = {},
          .pre_shutdown = {}}});
}

void Engine::AppendApplicationSubsystems()
{
    subsystems_.insert(
        subsystems_.end(),
        {// 9 — Parameter
         {.id = Subsystem::kParameter,
          .name = "Parameter",
          .config_key = "parameter",
          .instance = &parameter_store_,
          .depends_on = {Subsystem::kLogger},
          .pre_init = {},
          .post_init = {},
          .pre_shutdown = {}},

         // 10 — Module (Container — depends on everything)
         {.id = Subsystem::kModule,
          .name = "Container",
          .config_key = "modules",
          .instance = &module_bus_,
          .depends_on = {Subsystem::kConfigurator, Subsystem::kExtension, Subsystem::kExecutor, Subsystem::kLogger,
                         Subsystem::kAllocator, Subsystem::kService, Subsystem::kTransport, Subsystem::kParameter},
          .pre_init =
              [this] {
                  module_bus_.RegisterCoreAccessConfigurator(
                      std::bind(&Engine::InitCoreAccess, this, std::placeholders::_1, std::placeholders::_2));
              },
          .post_init = {},
          .pre_shutdown = {}},
         // 11 — Runtime Graph (advertisements and runtime control endpoint)
         {.id = Subsystem::kRuntimeGraph,
          .name = "RuntimeGraph",
          .config_key = "runtime_graph",
          .instance = &runtime_graph_subsystem_,
          .depends_on = {Subsystem::kModule},
          .pre_init = [this] { runtime_graph_subsystem_.SetEngine(this); },
          .post_init = {},
          .pre_shutdown = {}}});
}

// ---------------------------------------------------------------------------
// ResolveInitOrder — topological sort (Kahn's algorithm).
// Builds an index mapping from Subsystem enum → vector index, then computes
// in-degrees and iterates using a queue to produce a valid init order.
// Throws if a cycle is detected (should never happen with correct table).
// ---------------------------------------------------------------------------

void Engine::ResolveInitOrder()
{
    const size_t n = subsystems_.size();

    // Map Subsystem id → index in subsystems_ vector.
    std::unordered_map<uint8_t, size_t> idToIdx;
    idToIdx.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        idToIdx[static_cast<uint8_t>(subsystems_[i].id)] = i;
    }

    // Compute in-degrees.
    std::vector<size_t> inDegree(n, 0);
    for (size_t i = 0; i < n; ++i) {
        inDegree[i] = subsystems_[i].depends_on.size();
    }

    // Build adjacency list (dependency → dependents).
    // adj[i] = list of indices that depend on subsystems_[i].
    std::vector<std::vector<size_t>> adj(n);
    for (size_t i = 0; i < n; ++i) {
        for (auto dep : subsystems_[i].depends_on) {
            auto it = idToIdx.find(static_cast<uint8_t>(dep));
            MW_REQUIRE(it != idToIdx.end(), "Subsystem '{}' declares dependency on unknown subsystem id {}.",
                       subsystems_[i].name, static_cast<int>(dep));
            adj[it->second].push_back(i);
        }
    }

    init_order_ = TopologicalOrder(adj, std::move(inDegree));

    MW_REQUIRE(init_order_.size() == n, "Dependency cycle detected among subsystems! Only {} of {} resolved.",
               init_order_.size(), n);

    // Shutdown order: reverse topological order, except that extensions must
    // initialize early (they register drivers via hooks) yet stop before the
    // logger/executors they hold handles to. Move Extension right before Logger,
    // which is still after everything that depends on it (e.g. Container).
    shutdown_order_.assign(init_order_.rbegin(), init_order_.rend());
    const auto extIt = idToIdx.find(static_cast<uint8_t>(Subsystem::kExtension));
    const auto logIt = idToIdx.find(static_cast<uint8_t>(Subsystem::kLogger));
    if (extIt != idToIdx.end() && logIt != idToIdx.end()) {
        MoveBefore(shutdown_order_, extIt->second, logIt->second);
    }

    // Every subsystem must stop before the subsystems it depends on.
    std::vector<size_t> stopRank(n);
    for (size_t r = 0; r < n; ++r) {
        stopRank[shutdown_order_[r]] = r;
    }
    for (size_t i = 0; i < n; ++i) {
        for (auto dep : subsystems_[i].depends_on) {
            MW_REQUIRE(stopRank[i] < stopRank[idToIdx[static_cast<uint8_t>(dep)]],
                       "Subsystem '{}' would stop after its dependency.", subsystems_[i].name);
        }
    }
}

// ---------------------------------------------------------------------------
// RunHooks — fire all callbacks registered at the given hook point.
// ---------------------------------------------------------------------------

std::vector<Engine::HookTask> Engine::SnapshotHooks(HookPoint point) const
{
    std::lock_guard<std::mutex> lck(hooks_mutex_);
    auto it = hooks_.find(point);
    if (it == hooks_.end()) {
        return {};
    }
    return it->second;
}

void Engine::RunHooks(HookPoint point)
{
    for (const auto& fn : SnapshotHooks(point)) {
        fn();
    }
}

// ---------------------------------------------------------------------------
// Initialize — iterate the subsystem table in topological order.
// For each subsystem:
//   1. Fire Before(kInitialize, subsystem) hooks
//   2. Run pre_init() hook (dependency injection)
//   3. Inject shared logger via SetLogger()
//   4. Call Initialize() with the appropriate YAML config node
//      (ConfigSubsystem is special: uses path-based init)
//   5. Run post_init() hook
//   6. Fire After(kInitialize, subsystem) hooks
// On failure, rolls back the failed and all previously-initialized subsystems
// in shutdown order.
// ---------------------------------------------------------------------------

void Engine::Initialize(const Options& options)
{
    MW_REQUIRE(options.cfg_file_path.empty() || !options.config_node.IsDefined(),
               "Specify either cfg_file_path or config_node, not both.");
    phase_.store(Phase::kConfigure, std::memory_order_release);
    options_ = options;

    phase_.store(Phase::kInitialize, std::memory_order_release);

    size_t initializedCount = 0;
    try {
        for (size_t pos : init_order_) {
            InitializeSubsystem(subsystems_[pos]);
            ++initializedCount;
        }

        // Validate the config file after all subsystems have registered their keys.
        CheckCfgFile();

        // After all subsystems are initialized (so transport_bus knows its active
        // drivers AND module_bus has loaded all packages and recorded all
        // directly-registered modules), broadcast every used transport driver
        // pointer into every module known to the bus via typed-slot dispatch.
        // Modules opt in via the IBMW_USE_DRIVER / IBMW_USE_DRIVERS macros;
        // modules that don't opt in see no effect (the base-class
        // SetDriverSlot no-op runs).
        // Targets BOTH pkg-loaded modules AND standalone-mode modules
        // registered via ModuleBus::RegisterModule, so standalone main.cpp is
        // identical to pkg mode from the developer's perspective.
        for (auto* td : transport_bus_.GetUsedTransportDriver()) {
            module_bus_.BroadcastDriverSlot(td->Slot(), static_cast<void*>(td));
        }
    } catch (...) {
        RollbackInitialization(initializedCount);
        phase_.store(Phase::kStopped, std::memory_order_release);
        throw;
    }
}

void Engine::InitializeSubsystem(SubsystemEntry& entry)
{
    RunHooks(Before(Phase::kInitialize, entry.id));

    // Pre-init dependency injection.
    if (entry.pre_init) {
        entry.pre_init();
    }

    // Inject shared logger.
    entry.instance->SetLogger(logger_ptr_);

    // Both configuration sources share normalization and subsystem initialization.
    if (entry.id == Subsystem::kConfigurator) {
        if (options_.config_node.IsDefined()) {
            config_subsystem_.Initialize(options_.config_node);
        } else {
            config_subsystem_.Initialize(options_.cfg_file_path);
        }
        runtime_graph_subsystem_.Configure(config_subsystem_.GetIbmwOptionsNode("runtime_graph"));
    } else {
        entry.instance->Initialize(config_subsystem_.GetIbmwOptionsNode(entry.config_key));
    }

    // Post-init actions (e.g. SetCoreLogger, PrintStartupInfo).
    if (entry.post_init) {
        entry.post_init();
    }

    RunHooks(After(Phase::kInitialize, entry.id));
}

void Engine::RollbackInitialization(size_t initializedCount)
{
    // Rollback in shutdown order, including the subsystem that failed: it may
    // already own threads or resources. Subsystem Shutdown() is idempotent and
    // state-guarded, so it is safe on a partially initialized instance.
    const size_t rollbackCount = std::min(initializedCount + 1, init_order_.size());
    if (initializedCount < init_order_.size()) {
        MW_WARN("Initialization failed at subsystem '{}'; rolling back {} subsystem(s).",
                subsystems_[init_order_[initializedCount]].name, rollbackCount);
    } else {
        MW_WARN("Post-initialization step failed; rolling back {} subsystem(s).", rollbackCount);
    }
    std::vector<bool> toRollback(subsystems_.size(), false);
    for (size_t i = 0; i < rollbackCount; ++i) {
        toRollback[init_order_[i]] = true;
    }
    for (size_t pos : shutdown_order_) {
        if (!toRollback[pos]) {
            continue;
        }
        auto& rbEntry = subsystems_[pos];
        try {
            if (rbEntry.pre_shutdown) {
                rbEntry.pre_shutdown();
            }
            rbEntry.instance->Shutdown();
        } catch (const std::exception& e) {
            MW_ERROR("Rollback shutdown of '{}' failed: {}", rbEntry.name, e.what());
        } catch (...) {
            MW_ERROR("Rollback shutdown of '{}' failed: unknown exception", rbEntry.name);
        }
    }
}

// ---------------------------------------------------------------------------
// StartImpl — iterate the subsystem table in topological order.
// ---------------------------------------------------------------------------

void Engine::StartImpl()
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    phase_.store(Phase::kStart, std::memory_order_release);
#ifdef IBMW_ENABLE_CORE_METRICS
    CoreMetricsController().Start(this);
#endif

    MW_INFO("Gen initialization report:\n{}", GenInitializationReport());

    // Initialize() dlopen'ed more libraries after ModuleBus refreshed the
    // crash handler's module table (TypeSupport packages loaded by
    // RuntimeGraph, plugins loaded by extensions): record them before any
    // Start() runs their code. Libraries loaded later on demand (for example a
    // discovery plugin created by a topic subscription) show as bare pcs in the
    // raw part of a crash report; the symbolized part still names them.
    logger::CrashSignalHandling::RefreshModules();

    RunHooks(BeforePhase(Phase::kStart));

    for (size_t pos : init_order_) {
        auto& entry = subsystems_[pos];
        RunHooks(Before(Phase::kStart, entry.id));
        if (entry.id == Subsystem::kService) {
            runtime_graph_subsystem_.RefreshServiceList();
        }
        if (entry.id == Subsystem::kModule) {
            runtime_graph_subsystem_.RefreshModuleList();
        }
        entry.instance->Start();
        RunHooks(After(Phase::kStart, entry.id));
    }

    RunHooks(AfterPhase(Phase::kStart));

    phase_.store(Phase::kRunning, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// ShutdownImpl — iterate the subsystem table in shutdown_order_ (reverse topological, Extension before Logger).
// ---------------------------------------------------------------------------

bool Engine::ShutdownImpl()
{
    bool expected = false;
    if (!shutdown_impl_in_progress_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return true;
    }

    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    // kConfigure: Initialize never ran, no subsystem holds anything.
    // kStopped: torn down already, by an earlier call or the Initialize
    // rollback; running every Shutdown() again would include subsystems that
    // were never initialized. The flag stays unset so a later Initialize can
    // still be shut down.
    const Phase phase = phase_.load(std::memory_order_acquire);
    if (shutdown_impl_flag_.load(std::memory_order_acquire) || phase == Phase::kConfigure || phase == Phase::kStopped) {
        shutdown_impl_in_progress_.store(false, std::memory_order_release);
        return true;
    }
    if (!transport_bus_.TryPrepareShutdown()) {
        MW_WARN(
            "Engine shutdown was vetoed during transport preparation; no "
            "subsystem teardown was started and shutdown remains retryable.");
        shutdown_impl_in_progress_.store(false, std::memory_order_release);
        return false;
    }

    MW_INFO("Shutting down...");

    phase_.store(Phase::kStopping, std::memory_order_release);

    std::string firstError;
    const size_t errorCount = TeardownSubsystems(firstError);

    phase_.store(Phase::kStopped, std::memory_order_release);
    shutdown_impl_flag_.store(true, std::memory_order_release);
    shutdown_impl_in_progress_.store(false, std::memory_order_release);
    if (errorCount != 0) {
        MW_ERROR("Engine teardown completed with {} error(s); first error: {}", errorCount, firstError);
    }
    return true;
}

// Runs the stopping hooks and every subsystem shutdown, logging and counting failures instead of stopping at the
// first one. Returns the number of failures and stores the first one in firstError.
size_t Engine::TeardownSubsystems(std::string& firstError)
{
    size_t errorCount = 0;
    const auto recordError = [this, &firstError, &errorCount](std::string_view operation, std::string_view detail) {
        ++errorCount;
        if (firstError.empty()) {
            firstError = std::string(operation) + ": " + std::string(detail);
        }
        MW_ERROR("Engine teardown '{}' failed: {}", operation, detail);
    };
    const auto runStage = [&recordError](std::string_view operation, const auto& fn) {
        try {
            fn();
        } catch (const std::exception& e) {
            recordError(operation, e.what());
        } catch (...) {
            recordError(operation, "unknown exception");
        }
    };
    const auto runShutdownHooks = [this, &runStage](HookPoint point, std::string_view name) {
        const auto hooks = SnapshotHooks(point);
        for (size_t i = 0; i < hooks.size(); ++i) {
            runStage(std::string(name) + " hook #" + std::to_string(i), hooks[i]);
        }
    };

    runShutdownHooks(BeforePhase(Phase::kStopping), "before stopping phase");

    // Dependency-respecting shutdown order (see ResolveInitOrder()).
    for (size_t pos : shutdown_order_) {
        auto& entry = subsystems_[pos];
        runShutdownHooks(Before(Phase::kStopping, entry.id), std::string("before ") + std::string(entry.name));
        if (entry.pre_shutdown) {
            runStage(std::string(entry.name) + " pre_shutdown", entry.pre_shutdown);
        }
        runStage(std::string(entry.name) + " Shutdown", [&entry] { entry.instance->Shutdown(); });
        runShutdownHooks(After(Phase::kStopping, entry.id), std::string("after ") + std::string(entry.name));
    }

#ifdef IBMW_ENABLE_CORE_METRICS
    if (!CoreMetricsController().FinalizeSnapshot(this)) {
        MW_ERROR("Core Metrics V1 failed to write metrics.jsonl");
    }
#endif

    runShutdownHooks(AfterPhase(Phase::kStopping), "after stopping phase");
    return errorCount;
}

// ---------------------------------------------------------------------------
// Start / AsyncStart / Shutdown — public entry points.
// ---------------------------------------------------------------------------

void Engine::Start()
{
    StartImpl();

    MW_INFO("Running. Waiting for shutdown signal.");

    shutdown_promise_.get_future().wait();
    ShutdownImpl();
}

std::future<void> Engine::AsyncStart()
{
    StartImpl();

    MW_INFO("Running (async). Waiting for shutdown signal.");

    std::packaged_task<void()> task([this]() {
        shutdown_promise_.get_future().wait();
        ShutdownImpl();
    });

    auto fu = task.get_future();

    async_shutdown_thread_ = std::thread(std::move(task));

    return fu;
}

void Engine::Shutdown()
{
    if (!std::atomic_exchange(&shutdown_flag_, true)) {
        MW_INFO("Shutdown signal received.");
        shutdown_promise_.set_value();
        return;
    }

    if (shutdown_impl_in_progress_.load(std::memory_order_acquire) ||
        phase_.load(std::memory_order_acquire) == Phase::kStopping) {
        return;
    }

    // The first call remains signal-only. If the worker's prepare was vetoed,
    // a later public call performs a real retry instead of being discarded.
    if (!shutdown_impl_flag_.load(std::memory_order_acquire) ||
        phase_.load(std::memory_order_acquire) != Phase::kStopped) {
        ShutdownImpl();
    }
}

// ---------------------------------------------------------------------------
// PrintStartupInfo — IBMW banner.
// ---------------------------------------------------------------------------

void Engine::PrintStartupInfo() const
{
    constexpr const auto* versionStr = util::GetIbmwVersion();
    MW_INFO("IBMW v{} | IB Middleware Framework", versionStr);
}

// ---------------------------------------------------------------------------
// Logger helpers
// ---------------------------------------------------------------------------

void Engine::SetCoreLogger()
{
    const auto* coreLoggerPtr = logging_subsystem_.GetLoggerAccess("core").NativeHandle();

    logger_ptr_->get_log_level_func = [coreLoggerPtr]() -> uint32_t {
        return coreLoggerPtr->get_log_level(coreLoggerPtr->ctx);
    };

    logger_ptr_->log_func = [coreLoggerPtr](uint32_t lvl, uint32_t line, const char* fileName, const char* functionName,
                                            const char* logData, size_t logDataSize) {
        coreLoggerPtr->log(coreLoggerPtr->ctx, static_cast<ibmw_log_level_t>(lvl), line, fileName, functionName,
                           logData, logDataSize);
    };
}

void Engine::ResetCoreLogger()
{
    logger_ptr_->get_log_level_func = ibmw::common::util::SimpleLogger::GetLogLevel;
    logger_ptr_->log_func = ibmw::common::util::SimpleLogger::Log;
}

// ---------------------------------------------------------------------------
// Executor lookup
// ---------------------------------------------------------------------------

ibmw::executor::ExecutorHandle Engine::GetExecutor(std::string_view executorName)
{
    if (executorName.empty() || executorName == watchdog_executor_.Name()) {
        return ibmw::executor::ExecutorHandle(watchdog_executor_.NativeHandle());
    }
    return GetExecutorBus().GetExecutor(executorName);
}

// ---------------------------------------------------------------------------
// Module access configuration
// ---------------------------------------------------------------------------

void Engine::InitCoreAccess(const util::ModuleDetailInfo& info, module::CoreAccess& access)
{
    access.SetConfigurator(config_subsystem_.GetConfiguratorAccess(info).NativeHandle());
    access.SetExecutorBus(executor_bus_.GetExecutorAccess(info).NativeHandle());
    access.SetLogger(logging_subsystem_.GetLoggerAccess(info).NativeHandle());
    access.SetMemory(memory_bus_.GetAllocatorAccess(info).NativeHandle());
    access.SetServiceHandle(service_dispatcher_.GetRpcAccess(info).NativeHandle());
    access.SetTransportHandle(transport_bus_.GetBusAccess(info).NativeHandle());
    access.SetParameterHandle(parameter_store_.GetParamsAccess(info).NativeHandle());
}

// ---------------------------------------------------------------------------
// Config validation
// ---------------------------------------------------------------------------

void Engine::CheckCfgFile() const
{
    std::string checkMsg = util::CheckYamlNodes(config_subsystem_.GetRootOptionsNode()["ibmw"],
                                                config_subsystem_.GetUserRootOptionsNode()["ibmw"], "ibmw");

    if (!checkMsg.empty()) {
        MW_WARN("Configuration Name Warning in \"{}\":\n{}", config_subsystem_.GetConfigureFilePath(), checkMsg);
    }
}

// ---------------------------------------------------------------------------
// Initialization report (R15 — unified polymorphic iteration)
// Iterates subsystems in init_order_ and calls GenInitializationReport()
// polymorphically via the ISubsystem interface.  Only non-empty reports
// are included.
// ---------------------------------------------------------------------------

std::string Engine::GenInitializationReport() const
{
    // main.cpp dumps the report between Initialize() and Start(), where the
    // phase is still kInitialize.
    const Phase phase = phase_.load(std::memory_order_acquire);
    MW_REQUIRE(phase == Phase::kInitialize || phase == Phase::kStart || phase == Phase::kRunning,
               "Initialization report can only be generated after initialization.");

    std::list<std::pair<std::string, std::string>> report;

    // System info header — always first.
    std::vector<std::vector<std::string>> baseInfoTable = {
        {"Version", util::GetIbmwVersion()},
        {"Config", config_subsystem_.GetConfigureFilePath()},
        {"Executable", ibmw::common::util::GetExecutablePath()},
        {"PID", ibmw::common::util::GetCurrentProcessPid()},
    };
    report.emplace_back("System", ibmw::common::util::FormatTree(baseInfoTable, false));

    // Polymorphic report generation — iterate in init order.
    for (size_t pos : init_order_) {
        const auto& entry = subsystems_[pos];
        auto subReport = entry.instance->GenInitializationReport();
        if (!subReport.empty()) {
            report.splice(report.end(), std::move(subReport));
        }
    }

    std::stringstream result;
    result << "\n";

    for (auto& itr : report) {
        result << "--- " << itr.first << " ---\n" << itr.second << "\n";
    }

    return result.str();
}

} // namespace ibmw::runtime::core
