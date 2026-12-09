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

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "dma_broker/internal/roudi/runtime_monitor.h"
#include "dma_broker/internal/roudi/runtime_registry.h"
#include "dma_broker/internal/roudi/node_registry.h"
#include "dma_broker/internal/roudi/introspection/process_introspection.h"
#include "dma_broker/internal/roudi/introspection/port_introspection.h"
#include "dma_broker/internal/ipc/registration_serialization.h"
#include "dma_broker/roudi/roudi_config.h"
#include "dma_broker/popo/publisher.h"
#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/memory/payload_pool_provider_registry.h"
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "dma_broker/internal/sync/process_shared_mutex.h"
#include "dma_broker/kernel/client.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>

namespace {

// ---------------------------------------------------------------------------
// Line-based AF_UNIX helpers (unchanged from Sprint 1 except for `peek` /
// fd ownership semantics).
// ---------------------------------------------------------------------------

std::string ReadLine(int fd)
{
    std::string line;
    char c{};
    while (::read(fd, &c, 1U) == 1) {
        if (c == '\n') {
            break;
        }
        line.push_back(c);
    }
    return line;
}

void WriteLine(int fd, const std::string& line)
{
    std::string response = line;
    response.push_back('\n');
    const char* cursor = response.data();
    auto remaining = response.size();
    while (remaining > 0U) {
        const auto written = ::write(fd, cursor, remaining);
        if (written <= 0) {
            return;
        }
        cursor += written;
        remaining -= static_cast<size_t>(written);
    }
}

std::string EncodeGid(const uint8_t* gid)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (uint32_t i = 0U; i < dma_broker::ENDPOINT_GID_LENGTH; ++i) {
        out << std::setw(2) << static_cast<uint32_t>(gid[i]);
    }
    return out.str();
}

std::string EncodeHex(const std::string& bytes)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (const unsigned char value : bytes) {
        out << std::setw(2) << static_cast<uint32_t>(value);
    }
    return out.str();
}

int32_t PeerProcessId(int fd) noexcept
{
#if defined(__linux__)
    struct ucred credentials {};
    socklen_t length = sizeof(credentials);
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) == 0 ? static_cast<int32_t>(credentials.pid)
                                                                                 : -1;
#elif defined(__APPLE__)
    pid_t pid = 0;
    socklen_t length = sizeof(pid);
    return ::getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &length) == 0 ? static_cast<int32_t>(pid) : -1;
#else
    (void)fd;
    return -1;
#endif
}

const dma_broker::PayloadPoolState* PoolForTopic(const dma_broker::MemoryManager& memory, uint32_t topicId) noexcept
{
    const auto* state = memory.State();
    if (!state || topicId == 0U) {
        return nullptr;
    }
    for (const auto& topic : state->popo.topics) {
        if (topic.active && topic.topicId == topicId &&
            topic.allocationKind == dma_broker::PayloadPoolKind::SPECIALIZED) {
            return memory.GetPayloadPoolState(topic.specializedPoolId);
        }
    }
    return nullptr;
}

void AppendPoolRegistrationFields(std::ostringstream& response, const dma_broker::MemoryManager& memory,
                                  uint32_t topicId)
{
    const auto* pool = PoolForTopic(memory, topicId);
    response << " pool_id=" << (pool ? pool->poolId : dma_broker::INVALID_POOL_ID) << " payload_memory_domain="
             << static_cast<uint32_t>(pool ? pool->payloadMemoryDomain : dma_broker::PayloadMemoryDomain::CPU_SHM)
             << " memory_domain="
             << static_cast<uint32_t>(pool ? pool->payloadMemoryDomain : dma_broker::PayloadMemoryDomain::CPU_SHM)
             << " sharing_method="
             << static_cast<uint32_t>(pool ? pool->sharingMethod : dma_broker::PayloadMemorySharingMethod::POSIX_SHM)
             << " storage_kind="
             << static_cast<uint32_t>(pool ? pool->sharingMethod : dma_broker::PayloadMemorySharingMethod::POSIX_SHM)
             << " device_id=" << (pool ? pool->deviceId : dma_broker::INVALID_DEVICE_ID)
             << " pool_descriptor_version=" << (pool ? dma_broker::PAYLOAD_POOL_DESCRIPTOR_VERSION : 0U);
}

// ---------------------------------------------------------------------------
// STATUS rendering
// ---------------------------------------------------------------------------

void AppendPoolStatus(std::ostringstream& out, const dma_broker::MemoryManager& memory)
{
    const auto* state = memory.State();
    for (uint32_t i = 0U; i < state->mepoo.nPools; ++i) {
        const auto& m = state->mepoo.payloadPoolStates[i];
        if (memory.KernelManaged()) {
            try {
                dma_broker::kernel::Control observer;
                DbEndpoint endpoint{DB_ABI, m.kernelPoolId, 0, 0, 0, 0};
                observer.Call(DB_OPEN_OBSERVER, &endpoint);
                const auto s = observer.Status();
                out << " pool[" << m.name << "]{backend=kernel,count=" << s.total << ",free=" << s.free
                    << ",used=" << s.total - s.free << ",min_free=" << s.minFree << ",loaned=" << s.loaned
                    << ",refs=" << s.references << ",publications=" << s.publications << ",dropped_queue=" << s.dropped
                    << ",quarantined=" << s.quarantined << "}";
            } catch (const std::exception&) {
                out << " pool[" << m.name << "]{kernel_query_failed=1}";
            }
            continue;
        }
        out << " pool[" << m.name << "]"
            << "{count=" << m.chunkCount
            << ",kind=" << (m.kind == dma_broker::PayloadPoolKind::GENERAL ? "general" : "specialized")
            << ",payload_memory_domain=" << dma_broker::PayloadMemoryDomainName(m.payloadMemoryDomain)
            << ",sharing_method=" << dma_broker::PayloadMemorySharingMethodName(m.sharingMethod)
            << ",used=" << m.usedChunks.load(std::memory_order_relaxed)
            << ",min_free=" << m.minFree.load(std::memory_order_relaxed)
            << ",loaned=" << m.chunksLoaned.load(std::memory_order_relaxed)
            << ",dropped_loan=" << m.chunksDroppedLoanFail.load(std::memory_order_relaxed)
            << ",dropped_queue=" << m.chunksDroppedQueueFull.load(std::memory_order_relaxed)
            << ",reclaimed=" << m.chunksReclaimed.load(std::memory_order_relaxed) << "}";
    }
}

void AppendSubscriberStatus(std::ostringstream& out, const dma_broker::MemoryManager& memory)
{
    const auto* state = memory.State();
    for (const auto& q : state->popo.subscriberPorts) {
        const uint32_t subscriberId = q.subscriberId.load(std::memory_order_acquire);
        if (!dma_broker::IsSubscriberPortActive(q.lifecycle)) {
            continue;
        }
        if (memory.KernelManaged()) {
            out << " sub[" << subscriberId << "]{topic=" << q.topicName << ",runtime=" << q.ownerRuntimeId
                << ",tracking=kernel}";
            continue;
        }
        out << " sub[" << subscriberId << "]"
            << "{topic=" << q.topicName << ",runtime=" << q.ownerRuntimeId << ",queue=" << q.chunkQueue.Size()
            << ",held=" << q.userHeld.load(std::memory_order_relaxed) << ",max_held=" << q.maxHeld
            << ",overlimit=" << q.overlimitTakeDrops.load(std::memory_order_relaxed) << "}";
    }
}

void AppendPublisherStatus(std::ostringstream& out, const dma_broker::MemoryManager& memory)
{
    const auto* state = memory.State();
    auto* mutableState = const_cast<dma_broker::SharedState*>(state);
    for (auto& p : mutableState->popo.publisherPorts) {
        dma_broker::LockProcessSharedMutex(p.mutex);
        if (!p.active) {
            dma_broker::UnlockProcessSharedMutex(p.mutex);
            continue;
        }
        out << " pub[" << p.publisherId << "]"
            << "{topic=" << p.topicName << ",runtime=" << p.ownerRuntimeId;
        if (memory.KernelManaged()) {
            out << ",tracking=kernel}";
        } else {
            out << ",loaned=" << p.loanedCount << "}";
        }
        dma_broker::UnlockProcessSharedMutex(p.mutex);
    }
}

std::string StatusString(const dma_broker::MemoryManager& memory, const dma_broker::PortRegistry& ports,
                         const dma_broker::RuntimeRegistry& runtimes, const dma_broker::RuntimeMonitor& runtimeMonitor)
{
    const auto* state = memory.State();
    std::ostringstream out;
    out << "OK";
    out << " topics=" << state->popo.nTopics;
    out << " runtimes=" << runtimes.ActiveRuntimeCount();
    out << " publishers=" << ports.ActivePublishers();
    out << " subscribers=" << ports.ActiveSubscribers();
    out << " clients=" << ports.ActiveClients();
    out << " servers=" << ports.ActiveServers();
    out << " reclaimed_runtimes=" << runtimeMonitor.ReclaimedRuntimeCount();
    AppendPoolStatus(out, memory);
    AppendSubscriberStatus(out, memory);
    AppendPublisherStatus(out, memory);
    return out.str();
}

void PrintStartupSummary(const dma_broker::BrokerConfig& cfg, const std::string& socketPath, const std::string& shmName,
                         uint64_t totalShmSize)
{
    std::cout << "dma-broker is ready\n"
              << "  socket:   " << socketPath << "\n"
              << "  shm:      " << shmName << "\n"
              << "  shm_size: " << totalShmSize << " bytes\n"
              << "  larger_pool_fallback: " << (cfg.broker.allowLargerPoolFallback ? "enabled" : "disabled") << "\n"
              << "  default_max_held: " << cfg.broker.defaultMaxHeldPerSubscriber << "\n"
              << "  pools (" << cfg.pools.size() << "):\n";
    for (const auto& p : cfg.pools) {
        std::cout << "    - " << p.name
                  << "  kind=" << (p.kind == dma_broker::PayloadPoolKind::GENERAL ? "general" : "specialized")
                  << "  chunk_size=" << p.chunkSize << "  chunk_count=" << p.chunkCount
                  << "  payload_memory_domain=" << dma_broker::PayloadMemoryDomainName(p.payloadMemoryDomain)
                  << "  sharing_method="
                  << dma_broker::PayloadMemorySharingMethodName(p.payloadMemoryDomain ==
                                                                        dma_broker::PayloadMemoryDomain::CPU_SHM
                                                                    ? dma_broker::PayloadMemorySharingMethod::POSIX_SHM
                                                                    : p.sharingMethod)
                  << "  device="
                  << (p.deviceId == dma_broker::INVALID_DEVICE_ID ? std::string{"n/a"} : std::to_string(p.deviceId))
                  << "\n";
    }
    std::cout << "  topics (" << cfg.topics.size() << "):\n";
    for (const auto& t : cfg.topics) {
        std::cout << "    - " << t.name << "  pool=" << t.pool << "\n";
    }
}

struct BrokerOptions {
    std::string socketPath{dma_broker::DEFAULT_SOCKET_PATH};
    std::string shmName{dma_broker::DEFAULT_SHM_NAME};
    std::string configPath{"src/dma_broker/etc/broker.toml"};
};

std::string* FindBrokerOption(BrokerOptions& options, std::string_view arg)
{
    if (arg == "--socket") {
        return &options.socketPath;
    }
    if (arg == "--shm") {
        return &options.shmName;
    }
    if (arg == "--config") {
        return &options.configPath;
    }
    return nullptr;
}

std::optional<int> ParseBrokerOptions(int argc, char* argv[], BrokerOptions& options)
{
    for (int i = 1; i < argc; ++i) {
        const std::string arg{argv[i]};
        if (arg == "--help") {
            std::cout << "usage: dma-broker [--socket PATH] [--shm NAME] [--config PATH]\n";
            return EXIT_SUCCESS;
        }
        auto* value = FindBrokerOption(options, arg);
        if (!value || i + 1 == argc) {
            std::cerr << "unknown option: " << arg << "\n";
            return EXIT_FAILURE;
        }
        *value = argv[++i];
    }
    return std::nullopt;
}

int OpenBrokerSocket(const std::string& socketPath)
{
    // AF_UNIX socket 是 broker 的控制面入口。业务数据不走这个 socket，
    // 这里只处理 runtime/publisher/subscriber 注册、状态查询和关闭命令。
    const int serverFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (serverFd < 0) {
        std::cerr << "failed to create socket: " << std::strerror(errno) << "\n";
        return -1;
    }

    // broker 启动时移除旧 socket 文件，避免上一次异常退出留下的路径影响本次 bind。
    ::unlink(socketPath.c_str());
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (socketPath.size() >= sizeof(address.sun_path)) {
        std::cerr << "socket path is too long\n";
        ::close(serverFd);
        return -1;
    }
    std::strncpy(address.sun_path, socketPath.c_str(), sizeof(address.sun_path) - 1U);

    if (::bind(serverFd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        std::cerr << "failed to bind socket: " << std::strerror(errno) << "\n";
        ::close(serverFd);
        return -1;
    }
    if (::listen(serverFd, 16) != 0) {
        std::cerr << "failed to listen on socket: " << std::strerror(errno) << "\n";
        ::close(serverFd);
        return -1;
    }

    return serverFd;
}

std::unique_ptr<dma_broker::Publisher> CreateInternalPublisher(uint32_t brokerRuntimeId,
                                                               dma_broker::PortRegistry& ports,
                                                               const std::string& shmName, const char* event,
                                                               const char* topic)
{
    dma_broker::PublisherRegistrationRequest request{};
    request.runtimeId = brokerRuntimeId;
    request.nodeId = dma_broker::INVALID_NODE_ID;
    request.service = dma_broker::IntrospectionServiceDescription(event);
    request.options.historyCapacity = 1U;
    request.options.offerOnCreate = 1U;

    uint32_t publisherId = dma_broker::INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = dma_broker::INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    dma_broker::PayloadPoolKind allocationKind = dma_broker::PayloadPoolKind::GENERAL;
    uint32_t maxPayloadSize = 0U;
    if (!ports.RegisterPublisher(brokerRuntimeId, topic, "dma-broker", publisherId, publisherSlot, topicId,
                                 allocationKind, maxPayloadSize)) {
        return nullptr;
    }

    dma_broker::RegistrationResult registration{};
    registration.runtimeId = brokerRuntimeId;
    registration.publisherId = publisherId;
    registration.publisherSlot = publisherSlot;
    registration.topicId = topicId;
    registration.id = topicId;
    registration.allocationKind = allocationKind;
    registration.maxPayloadSize = maxPayloadSize;
    registration.shmName = shmName;
    auto publisher = std::make_unique<dma_broker::Publisher>(registration, topic);
    if (!publisher->IsValid()) {
        uint32_t freedChunks = 0U;
        (void)ports.UnregisterPublisher(brokerRuntimeId, publisherId, freedChunks);
        return nullptr;
    }
    return publisher;
}

bool StartIntrospection(dma_broker::RuntimeRegistry& runtimes, dma_broker::PortRegistry& ports,
                        const std::string& shmName, dma_broker::ProcessIntrospection& processIntrospection,
                        dma_broker::PortIntrospection& portIntrospection)
{
    // RouDi owns one internal runtime and publishes the two introspection
    // topics through the same broker data path as ordinary endpoints.
    uint32_t brokerRuntimeId = dma_broker::INVALID_RUNTIME_ID;
    if (!runtimes.RegisterRuntime("dma-broker", static_cast<uint32_t>(::getpid()), brokerRuntimeId)) {
        std::cerr << "failed to register dma-broker internal runtime\n";
        return false;
    }
    processIntrospection.AddProcess(brokerRuntimeId, static_cast<int32_t>(::getpid()), "dma-broker");

    auto processPublisher =
        CreateInternalPublisher(brokerRuntimeId, ports, shmName, dma_broker::PROCESS_INTROSPECTION_EVENT,
                                dma_broker::PROCESS_INTROSPECTION_TOPIC);
    auto portPublisher = CreateInternalPublisher(brokerRuntimeId, ports, shmName, dma_broker::PORT_INTROSPECTION_EVENT,
                                                 dma_broker::PORT_INTROSPECTION_TOPIC);
    if (!processPublisher || !portPublisher) {
        std::cerr << "failed to create internal introspection publishers; configure a general pool large enough\n";
        return false;
    }
    processIntrospection.RegisterPublisherPort(std::move(processPublisher));
    portIntrospection.RegisterPublisherPort(std::move(portPublisher));
    (void)processIntrospection.Send();
    (void)portIntrospection.Send();
    processIntrospection.Run();
    portIntrospection.Run();
    return true;
}

struct BrokerCommands {
    const dma_broker::BrokerConfig& config;
    const std::string& shmName;
    dma_broker::MemoryManager& memory;
    dma_broker::PayloadPoolProviderRegistry& providers;
    dma_broker::PortRegistry& ports;
    dma_broker::RuntimeRegistry& runtimes;
    dma_broker::NodeRegistry& nodes;
    dma_broker::ProcessIntrospection& processIntrospection;
    dma_broker::PortIntrospection& portIntrospection;
    dma_broker::RuntimeMonitor& runtimeMonitor;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>>& devicePublishers;

    bool ServeClient(int clientFd);

private:
    const dma_broker::TopicSpec* FindConfiguredTopic(const std::string& name) const;
    bool ConfiguredTypeMatches(const dma_broker::ServiceDescription& service) const;
    bool AcceptKeepalive(int clientFd, std::istream& in);
    void DispatchRequest(const std::string& command, int clientFd, std::istream& in);
    void FindDevicePublisherPool(uint32_t runtimeId, uint32_t publisherId, uint32_t& poolId, uint32_t& topicId);
    void RegisterRuntime(const std::string&, int clientFd, std::istream& in);
    void SendPoolAccess(const std::string&, int clientFd, std::istream& in);
    void UpdateDevicePublisher(const std::string&, int clientFd, std::istream& in);
    void CreateNode(const std::string&, int clientFd, std::istream& in);
    void DestroyNode(const std::string&, int clientFd, std::istream& in);
    void SendTopicConfig(const std::string&, int clientFd, std::istream& in);
    void CreatePublisher(const std::string&, int clientFd, std::istream& in);
    void CreateTypedPublisher(const std::string&, int clientFd, std::istream& in);
    void DestroyPublisher(const std::string&, int clientFd, std::istream& in);
    void CreateSubscriber(const std::string&, int clientFd, std::istream& in);
    void CreateTypedSubscriber(const std::string&, int clientFd, std::istream& in);
    void DestroySubscriber(const std::string&, int clientFd, std::istream& in);
    void CreateClient(const std::string&, int clientFd, std::istream& in);
    void DestroyClient(const std::string&, int clientFd, std::istream& in);
    void CreateServer(const std::string&, int clientFd, std::istream& in);
    void DestroyServer(const std::string&, int clientFd, std::istream& in);
};

const dma_broker::TopicSpec* BrokerCommands::FindConfiguredTopic(const std::string& name) const
{
    for (const auto& spec : config.topics) {
        if (dma_broker::BrokerTopicFromService(dma_broker::MakeServiceDescription(
                "type", spec.name, dma_broker::InterfaceSource::DMA_DATA_MANAGER)) == name) {
            return &spec;
        }
    }
    return nullptr;
}
bool BrokerCommands::ConfiguredTypeMatches(const dma_broker::ServiceDescription& service) const
{
    const auto* spec = FindConfiguredTopic(dma_broker::BrokerTopicFromService(service));
    return !spec || spec->rosType.empty() || spec->rosType == dma_broker::FixedString(service.service);
}

bool BrokerCommands::AcceptKeepalive(int clientFd, std::istream& in)
{
    // Long-lived process-level liveness probe. The client never sends
    // or expects more data; we transfer fd ownership to the runtime
    // monitor and stop reading from this socket.
    // KEEPALIVE 不修改 shm，它只是把 runtime 的存活 socket 交给监控线程。
    // 一旦 socket 断开，RuntimeMonitor 会回收该 runtime 拥有的端口和 chunk。
    std::string kind;
    in >> kind;
    if (kind != "runtime") {
        std::cerr << "KEEPALIVE: unknown kind '" << kind << "'\n";
        return false;
    }
    uint32_t runtimeId = 0U;
    std::string appName;
    in >> runtimeId >> appName;
    if (!runtimes.IsActive(runtimeId)) {
        std::cerr << "KEEPALIVE runtime: inactive runtime_id=" << runtimeId << "\n";
        return false;
    }
    dma_broker::MonitoredRuntime runtime{clientFd, runtimeId, std::move(appName)};
    runtimeMonitor.AddRuntime(std::move(runtime));
    // do NOT close clientFd - runtimeMonitor owns it now
    return true;
}

void BrokerCommands::RegisterRuntime(const std::string&, int clientFd, std::istream& in)
{
    // 第一步注册应用进程。broker 分配 runtime_id，并把 shm 名字返回给客户端；
    // 客户端随后用这个 shm 名字 mmap 同一段共享内存。
    std::string appName;
    uint32_t pid = 0U;
    in >> appName >> pid;
    const int32_t peerPid = PeerProcessId(clientFd);
    uint32_t runtimeId = 0U;
    if (appName.empty()) {
        WriteLine(clientFd, "ERR empty app name");
    } else if (peerPid <= 0 || static_cast<uint32_t>(peerPid) != pid) {
        WriteLine(clientFd, "ERR runtime pid does not match unix peer credentials");
    } else if (!runtimes.RegisterRuntime(appName, pid, runtimeId)) {
        WriteLine(clientFd, "ERR register runtime failed");
    } else {
        processIntrospection.AddProcess(runtimeId, static_cast<int32_t>(pid), appName);
        WriteLine(clientFd, "OK runtime_id=" + std::to_string(runtimeId) + " shm=" + shmName);
    }
}

void BrokerCommands::SendPoolAccess(const std::string&, int clientFd, std::istream& in)
{
    uint32_t runtimeId = dma_broker::INVALID_RUNTIME_ID;
    uint32_t poolId = dma_broker::INVALID_POOL_ID;
    int32_t importerPid = 0;
    in >> runtimeId >> poolId >> importerPid;

    uint32_t registeredPid = 0U;
    const int32_t peerPid = PeerProcessId(clientFd);
    const auto* meta = memory.GetPayloadPoolState(poolId);
    if (!runtimes.PidFor(runtimeId, registeredPid)) {
        WriteLine(clientFd, "ERR runtime not registered");
        return;
    }
    if (peerPid <= 0 || static_cast<uint32_t>(peerPid) != registeredPid) {
        WriteLine(clientFd, "ERR unix peer does not own runtime");
        return;
    }
    if (!meta || meta->sharingMethod == dma_broker::PayloadMemorySharingMethod::NONE) {
        WriteLine(clientFd, "ERR payload pool is unavailable");
        return;
    }
    // CANN IPC requires the device-visible bare TGID. On a bare
    // host this normally equals the Unix PID; in containers it
    // may differ, so the authenticated runtime supplies it.
    const int32_t authorizedPid =
        meta->payloadMemoryDomain == dma_broker::PayloadMemoryDomain::NPU_HBM && importerPid > 0
            ? importerPid
            : static_cast<int32_t>(registeredPid);
    std::string accessError;
    std::string accessToken;
    if (!providers.GrantProcessAccess(meta->sharingMethod, poolId, authorizedPid, accessError) ||
        !providers.GetPoolAccessToken(meta->sharingMethod, poolId, accessToken, accessError)) {
        WriteLine(clientFd, "ERR " + accessError);
        return;
    }
    const auto descriptor = memory.GetPayloadPoolDescriptor(poolId);
    const auto encodedToken = EncodeHex(accessToken);
    std::ostringstream response;
    response << "OK descriptor_version=" << descriptor.descriptorVersion << " descriptor_id=" << descriptor.descriptorId
             << " pool_id=" << descriptor.poolId
             << " payload_memory_domain=" << static_cast<uint32_t>(descriptor.payloadMemoryDomain)
             << " memory_domain=" << static_cast<uint32_t>(descriptor.payloadMemoryDomain)
             << " sharing_method=" << static_cast<uint32_t>(descriptor.sharingMethod)
             << " storage_kind=" << static_cast<uint32_t>(descriptor.sharingMethod)
             << " device_id=" << descriptor.deviceId << " chunk_count=" << descriptor.chunkCount
             << " alignment=" << descriptor.alignment << " payload_stride_bytes=" << descriptor.payloadStrideBytes
             << " payload_capacity=" << descriptor.payloadCapacity << " pool_size_bytes=" << descriptor.poolSizeBytes
             << " access_token_hex=" << encodedToken << " import_key_hex=" << encodedToken;
    WriteLine(clientFd, response.str());
}

void BrokerCommands::FindDevicePublisherPool(uint32_t runtimeId, uint32_t publisherId, uint32_t& poolId,
                                             uint32_t& topicId)
{
    for (auto& publisher : memory.State()->popo.publisherPorts) {
        dma_broker::LockProcessSharedMutex(publisher.mutex);
        if (publisher.active && publisher.publisherId == publisherId && publisher.ownerRuntimeId == runtimeId &&
            publisher.allocationKind == dma_broker::PayloadPoolKind::SPECIALIZED) {
            poolId = publisher.specializedPoolId;
            topicId = publisher.topicId;
        }
        dma_broker::UnlockProcessSharedMutex(publisher.mutex);
    }
}

void BrokerCommands::UpdateDevicePublisher(const std::string& command, int clientFd, std::istream& in)
{
    uint32_t runtimeId = dma_broker::INVALID_RUNTIME_ID, publisherId = 0, pid = 0;
    uint32_t poolId = dma_broker::INVALID_POOL_ID, topicId = 0;
    uint64_t localAddress = 0, bytes = 0;
    in >> runtimeId >> publisherId;
    if (command == "AUTHORIZE_DEVICE_PUBLISHER") {
        in >> localAddress >> bytes;
    }
    struct ucred peer {};
    socklen_t peerSize = sizeof(peer);
    const bool authenticated = ::getsockopt(clientFd, SOL_SOCKET, SO_PEERCRED, &peer, &peerSize) == 0 &&
                               peer.uid == ::geteuid() && runtimes.PidFor(runtimeId, pid) &&
                               static_cast<uint32_t>(peer.pid) == pid;
    if (authenticated && in) {
        FindDevicePublisherPool(runtimeId, publisherId, poolId, topicId);
    }
    std::string error;
    const auto* meta = memory.GetPayloadPoolState(poolId);
    if (!authenticated || !in || !meta || !memory.KernelManaged()) {
        WriteLine(clientFd, "ERR device publisher requires authenticated runtime and a kernel specialized pool");
        return;
    }
    if (command == "REVOKE_DEVICE_PUBLISHER" &&
        (devicePublishers.find(poolId) == devicePublishers.end() ||
         devicePublishers.at(poolId) != std::make_pair(runtimeId, publisherId))) {
        WriteLine(clientFd, "ERR runtime does not own device authorization");
        return;
    }
    if (command == "AUTHORIZE_DEVICE_PUBLISHER"
            ? memory.AuthorizeDeviceAccess(poolId, topicId, pid, localAddress, bytes, error)
            : memory.RevokeDeviceAccess(poolId, error)) {
        if (command == "AUTHORIZE_DEVICE_PUBLISHER") {
            devicePublishers[poolId] = {runtimeId, publisherId};
        } else {
            devicePublishers.erase(poolId);
        }
        WriteLine(clientFd, "OK kernel_pool_id=" + std::to_string(meta->kernelPoolId));
    } else {
        WriteLine(clientFd, "ERR " + error);
    }
}

void BrokerCommands::CreateNode(const std::string&, int clientFd, std::istream& in)
{
    dma_broker::NodeRegistrationRequest request{};
    if (!dma_broker::DeserializeNodeRegistrationRequest(in, request)) {
        WriteLine(clientFd, "ERR malformed node registration");
    } else if (!runtimes.IsActive(request.runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
    } else {
        uint32_t nodeId = dma_broker::INVALID_NODE_ID;
        if (!nodes.RegisterNode(request, nodeId) || !processIntrospection.AddNode(nodeId, request)) {
            (void)nodes.UnregisterNode(request.runtimeId, nodeId);
            WriteLine(clientFd, "ERR register node failed");
        } else {
            WriteLine(clientFd, "OK node_id=" + std::to_string(nodeId) + " shm=" + shmName);
        }
    }
}

void BrokerCommands::DestroyNode(const std::string&, int clientFd, std::istream& in)
{
    uint32_t runtimeId = 0U;
    uint32_t nodeId = dma_broker::INVALID_NODE_ID;
    in >> runtimeId >> nodeId;
    if (!runtimes.IsActive(runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
    } else if (portIntrospection.HasEndpointsForNode(nodeId)) {
        WriteLine(clientFd, "ERR node still owns endpoints");
    } else if (!nodes.UnregisterNode(runtimeId, nodeId)) {
        WriteLine(clientFd, "ERR unregister node failed");
    } else {
        (void)processIntrospection.RemoveNode(runtimeId, nodeId);
        WriteLine(clientFd, "OK");
    }
}

void BrokerCommands::SendTopicConfig(const std::string&, int clientFd, std::istream& in)
{
    uint32_t runtimeId = 0;
    std::string topic, extra;
    in >> runtimeId >> topic;
    const auto* spec = FindConfiguredTopic(dma_broker::BrokerTopicFromService(
        dma_broker::MakeServiceDescription("type", topic, dma_broker::InterfaceSource::DMA_DATA_MANAGER)));
    if (!runtimes.IsActive(runtimeId) || (in >> extra)) {
        WriteLine(clientFd, "ERR invalid runtime or request");
        return;
    }
    if (!spec || spec->rosType.empty()) {
        WriteLine(clientFd, "ERR topic has no configured ros_type");
        return;
    }
    uint32_t topicId = 0U;
    for (const auto& entry : memory.State()->popo.topics) {
        if (entry.active && FindConfiguredTopic(dma_broker::FixedString(entry.name)) == spec) {
            topicId = entry.topicId;
            break;
        }
    }
    if (topicId == 0U) {
        WriteLine(clientFd, "ERR configured topic unavailable");
        return;
    }
    std::ostringstream response;
    response << "OK topic_id=" << topicId << " ros_type=" << spec->rosType;
    AppendPoolRegistrationFields(response, memory, topicId);
    WriteLine(clientFd, response.str());
}

void BrokerCommands::CreatePublisher(const std::string&, int clientFd, std::istream& in)
{
    // Publisher registration allocates one shared port slot and caches
    // the topic allocation policy. Loan/publish then use shared memory.
    uint32_t runtimeId = 0U;
    std::string topic;
    std::string publisherName;
    in >> runtimeId >> topic >> publisherName;
    uint32_t publisherId = 0U;
    uint32_t publisherSlot = dma_broker::INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    dma_broker::PayloadPoolKind allocationKind = dma_broker::PayloadPoolKind::GENERAL;
    uint32_t maxPayloadSize = 0U;
    if (!runtimes.IsActive(runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
    } else if (topic.empty()) {
        WriteLine(clientFd, "ERR empty topic");
    } else if (!ports.RegisterPublisher(runtimeId, topic, publisherName, publisherId, publisherSlot, topicId,
                                        allocationKind, maxPayloadSize)) {
        WriteLine(clientFd, "ERR register publisher failed");
    } else {
        std::ostringstream resp;
        resp << "OK publisher_id=" << publisherId << " publisher_slot=" << publisherSlot << " topic_id=" << topicId
             << " allocation_kind=" << static_cast<uint32_t>(allocationKind) << " max_payload_size=" << maxPayloadSize
             << " shm=" << shmName;
        AppendPoolRegistrationFields(resp, memory, topicId);
        WriteLine(clientFd, resp.str());
    }
}

void BrokerCommands::CreateTypedPublisher(const std::string&, int clientFd, std::istream& in)
{
    dma_broker::PublisherRegistrationRequest request{};
    dma_broker::NodeRecord nodeRecord{};
    if (!dma_broker::DeserializePublisherRegistrationRequest(in, request)) {
        WriteLine(clientFd, "ERR malformed publisher registration");
        return;
    }
    if (!runtimes.IsActive(request.runtimeId) || !nodes.GetNode(request.nodeId, nodeRecord) ||
        nodeRecord.registration.runtimeId != request.runtimeId) {
        WriteLine(clientFd, "ERR runtime or node not registered");
        return;
    }
    if (!ConfiguredTypeMatches(request.service) ||
        !portIntrospection.CanRegister(nodeRecord.registration.domainId, request.service)) {
        WriteLine(clientFd, "ERR incompatible publisher service");
        return;
    }
    const auto topic = dma_broker::BrokerTopicFromService(request.service);
    uint32_t publisherId = dma_broker::INVALID_PUBLISHER_ID;
    uint32_t publisherSlot = dma_broker::INVALID_PUBLISHER_SLOT;
    uint32_t topicId = 0U;
    dma_broker::PayloadPoolKind allocationKind = dma_broker::PayloadPoolKind::GENERAL;
    uint32_t maxPayloadSize = 0U;
    if (topic.empty() ||
        !ports.RegisterPublisher(request.runtimeId, topic, dma_broker::FixedString(nodeRecord.registration.nodeName),
                                 publisherId, publisherSlot, topicId, allocationKind, maxPayloadSize)) {
        WriteLine(clientFd, "ERR register publisher failed");
        return;
    }
    uint8_t gid[dma_broker::ENDPOINT_GID_LENGTH]{};
    dma_broker::MakeEndpointGid(gid, dma_broker::EndpointKind::PUBLISHER, request.runtimeId, request.nodeId,
                                publisherId, nodeRecord.registration.domainId);
    if (!portIntrospection.AddPublisher(nodeRecord.registration.domainId, publisherId, request, gid)) {
        uint32_t freedChunks = 0U;
        (void)ports.UnregisterPublisher(request.runtimeId, publisherId, freedChunks);
        WriteLine(clientFd, "ERR record publisher introspection failed");
        return;
    }
    std::ostringstream response;
    response << "OK publisher_id=" << publisherId << " publisher_slot=" << publisherSlot << " topic_id=" << topicId
             << " allocation_kind=" << static_cast<uint32_t>(allocationKind) << " max_payload_size=" << maxPayloadSize
             << " gid=" << EncodeGid(gid) << " shm=" << shmName;
    AppendPoolRegistrationFields(response, memory, topicId);
    WriteLine(clientFd, response.str());
}

void BrokerCommands::DestroyPublisher(const std::string&, int clientFd, std::istream& in)
{
    uint32_t runtimeId = 0U;
    uint32_t publisherId = 0U;
    in >> runtimeId >> publisherId;
    uint32_t freedChunks = 0U;
    if (!runtimes.IsActive(runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
    } else if (!ports.UnregisterPublisher(runtimeId, publisherId, freedChunks)) {
        WriteLine(clientFd, "ERR unregister publisher failed");
    } else {
        (void)portIntrospection.RemovePublisher(runtimeId, publisherId);
        WriteLine(clientFd, "OK freed_chunks=" + std::to_string(freedChunks));
    }
}

void BrokerCommands::CreateSubscriber(const std::string&, int clientFd, std::istream& in)
{
    // subscriber 注册会在 SharedState.popo.subscriber_ports[] 中占一个 slot，
    // 同时更新 topic 和 publisher 的匹配缓存，后续 fanout 可以直接推 ChunkRef。
    uint32_t runtimeId = 0U;
    std::string topic;
    in >> runtimeId >> topic;
    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = dma_broker::INVALID_SUBSCRIBER_SLOT;
    uint32_t topicId = 0U;
    if (!runtimes.IsActive(runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
        return;
    }
    if (topic.empty()) {
        WriteLine(clientFd, "ERR empty topic");
        return;
    }
    if (!ports.RegisterSubscriber(runtimeId, topic, subscriberId, subscriberSlot, &topicId)) {
        WriteLine(clientFd, "ERR register subscriber failed");
        return;
    }
    std::ostringstream response;
    response << "OK subscriber_id=" << subscriberId << " subscriber_slot=" << subscriberSlot << " topic_id=" << topicId
             << " shm=" << shmName;
    AppendPoolRegistrationFields(response, memory, topicId);
    WriteLine(clientFd, response.str());
    if (topic == dma_broker::PROCESS_INTROSPECTION_TOPIC) {
        (void)processIntrospection.Send();
    } else if (topic == dma_broker::PORT_INTROSPECTION_TOPIC) {
        (void)portIntrospection.Send();
    }
}

void BrokerCommands::CreateTypedSubscriber(const std::string&, int clientFd, std::istream& in)
{
    dma_broker::SubscriberRegistrationRequest request{};
    dma_broker::NodeRecord nodeRecord{};
    if (!dma_broker::DeserializeSubscriberRegistrationRequest(in, request)) {
        WriteLine(clientFd, "ERR malformed subscriber registration");
        return;
    }
    if (memory.KernelManaged() &&
        (!request.options.queueCapacity || request.options.queueCapacity > dma_broker::SUBSCRIBER_QUEUE_CAPACITY)) {
        WriteLine(clientFd, "ERR kernel subscriber queue capacity must be 1..64");
        return;
    }
    if (!runtimes.IsActive(request.runtimeId) || !nodes.GetNode(request.nodeId, nodeRecord) ||
        nodeRecord.registration.runtimeId != request.runtimeId) {
        WriteLine(clientFd, "ERR runtime or node not registered");
        return;
    }
    if (!ConfiguredTypeMatches(request.service) ||
        !portIntrospection.CanRegister(nodeRecord.registration.domainId, request.service)) {
        WriteLine(clientFd, "ERR incompatible subscriber service");
        return;
    }
    const auto topic = dma_broker::BrokerTopicFromService(request.service);
    uint32_t subscriberId = 0U;
    uint32_t subscriberSlot = dma_broker::INVALID_SUBSCRIBER_SLOT;
    uint32_t topicId = 0U;
    if (topic.empty() || !ports.RegisterSubscriber(request.runtimeId, topic, subscriberId, subscriberSlot, &topicId)) {
        WriteLine(clientFd, "ERR register subscriber failed");
        return;
    }
    uint8_t gid[dma_broker::ENDPOINT_GID_LENGTH]{};
    dma_broker::MakeEndpointGid(gid, dma_broker::EndpointKind::SUBSCRIBER, request.runtimeId, request.nodeId,
                                subscriberId, nodeRecord.registration.domainId);
    if (!portIntrospection.AddSubscriber(nodeRecord.registration.domainId, subscriberId, request, gid)) {
        uint32_t freedChunks = 0U;
        (void)ports.UnregisterSubscriber(request.runtimeId, subscriberId, freedChunks);
        WriteLine(clientFd, "ERR record subscriber introspection failed");
        return;
    }
    std::ostringstream response;
    response << "OK subscriber_id=" << subscriberId << " subscriber_slot=" << subscriberSlot << " topic_id=" << topicId
             << " gid=" << EncodeGid(gid) << " shm=" << shmName;
    memory.State()->popo.subscriberPorts[subscriberSlot].queueCapacity =
        static_cast<uint32_t>(request.options.queueCapacity);
    AppendPoolRegistrationFields(response, memory, topicId);
    WriteLine(clientFd, response.str());
}

void BrokerCommands::DestroySubscriber(const std::string&, int clientFd, std::istream& in)
{
    // 主动销毁 subscriber 时，需要清空它的 queue/held chunks，
    // 并 release 对应 ChunkRef，避免 chunk 因订阅者退出而长期占用。
    uint32_t runtimeId = 0U;
    uint32_t subscriberId = 0U;
    in >> runtimeId >> subscriberId;
    uint32_t freedChunks = 0U;
    if (!runtimes.IsActive(runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
    } else if (!ports.UnregisterSubscriber(runtimeId, subscriberId, freedChunks)) {
        WriteLine(clientFd, "ERR unregister subscriber failed");
    } else {
        (void)portIntrospection.RemoveSubscriber(runtimeId, subscriberId);
        WriteLine(clientFd, "OK freed_chunks=" + std::to_string(freedChunks));
    }
}

void BrokerCommands::CreateClient(const std::string&, int clientFd, std::istream& in)
{
    dma_broker::ClientRegistrationRequest request{};
    dma_broker::NodeRecord nodeRecord{};
    if (!dma_broker::DeserializeClientRegistrationRequest(in, request)) {
        WriteLine(clientFd, "ERR malformed client registration");
        return;
    }
    if (!runtimes.IsActive(request.runtimeId) || !nodes.GetNode(request.nodeId, nodeRecord) ||
        nodeRecord.registration.runtimeId != request.runtimeId) {
        WriteLine(clientFd, "ERR runtime or node not registered");
        return;
    }
    if (!portIntrospection.CanRegister(nodeRecord.registration.domainId, request.service)) {
        WriteLine(clientFd, "ERR incompatible client service");
        return;
    }
    uint32_t clientId = dma_broker::INVALID_CLIENT_ID;
    uint32_t clientSlot = dma_broker::INVALID_CLIENT_SLOT;
    uint32_t serviceId = dma_broker::INVALID_SERVICE_ID;
    uint8_t gid[dma_broker::ENDPOINT_GID_LENGTH]{};
    if (!ports.RegisterClient(request, nodeRecord.registration.domainId, clientId, clientSlot, serviceId, gid)) {
        WriteLine(clientFd, "ERR register client failed");
        return;
    }
    if (!portIntrospection.AddClient(nodeRecord.registration.domainId, clientId, request, gid)) {
        uint32_t freedChunks = 0U;
        (void)ports.UnregisterClient(request.runtimeId, clientId, freedChunks);
        WriteLine(clientFd, "ERR record client introspection failed");
        return;
    }
    std::ostringstream response;
    response << "OK client_id=" << clientId << " client_slot=" << clientSlot << " service_id=" << serviceId
             << " gid=" << EncodeGid(gid) << " shm=" << shmName;
    WriteLine(clientFd, response.str());
}

void BrokerCommands::DestroyClient(const std::string&, int clientFd, std::istream& in)
{
    uint32_t runtimeId = dma_broker::INVALID_RUNTIME_ID;
    uint32_t clientId = dma_broker::INVALID_CLIENT_ID;
    in >> runtimeId >> clientId;
    uint32_t freedChunks = 0U;
    if (!runtimes.IsActive(runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
    } else if (!ports.UnregisterClient(runtimeId, clientId, freedChunks)) {
        WriteLine(clientFd, "ERR unregister client failed");
    } else {
        (void)portIntrospection.RemoveClient(runtimeId, clientId);
        WriteLine(clientFd, "OK freed_chunks=" + std::to_string(freedChunks));
    }
}

void BrokerCommands::CreateServer(const std::string&, int clientFd, std::istream& in)
{
    dma_broker::ServerRegistrationRequest request{};
    dma_broker::NodeRecord nodeRecord{};
    if (!dma_broker::DeserializeServerRegistrationRequest(in, request)) {
        WriteLine(clientFd, "ERR malformed server registration");
        return;
    }
    if (!runtimes.IsActive(request.runtimeId) || !nodes.GetNode(request.nodeId, nodeRecord) ||
        nodeRecord.registration.runtimeId != request.runtimeId) {
        WriteLine(clientFd, "ERR runtime or node not registered");
        return;
    }
    if (!portIntrospection.CanRegister(nodeRecord.registration.domainId, request.service)) {
        WriteLine(clientFd, "ERR incompatible server service");
        return;
    }
    uint32_t serverId = dma_broker::INVALID_SERVER_ID;
    uint32_t serverSlot = dma_broker::INVALID_SERVER_SLOT;
    uint32_t serviceId = dma_broker::INVALID_SERVICE_ID;
    uint8_t gid[dma_broker::ENDPOINT_GID_LENGTH]{};
    if (!ports.RegisterServer(request, nodeRecord.registration.domainId, serverId, serverSlot, serviceId, gid)) {
        WriteLine(clientFd, "ERR register server failed");
        return;
    }
    if (!portIntrospection.AddServer(nodeRecord.registration.domainId, serverId, request, gid)) {
        uint32_t freedChunks = 0U;
        (void)ports.UnregisterServer(request.runtimeId, serverId, freedChunks);
        WriteLine(clientFd, "ERR record server introspection failed");
        return;
    }
    std::ostringstream response;
    response << "OK server_id=" << serverId << " server_slot=" << serverSlot << " service_id=" << serviceId
             << " gid=" << EncodeGid(gid) << " shm=" << shmName;
    WriteLine(clientFd, response.str());
}

void BrokerCommands::DestroyServer(const std::string&, int clientFd, std::istream& in)
{
    uint32_t runtimeId = dma_broker::INVALID_RUNTIME_ID;
    uint32_t serverId = dma_broker::INVALID_SERVER_ID;
    in >> runtimeId >> serverId;
    uint32_t freedChunks = 0U;
    if (!runtimes.IsActive(runtimeId)) {
        WriteLine(clientFd, "ERR runtime not registered");
    } else if (!ports.UnregisterServer(runtimeId, serverId, freedChunks)) {
        WriteLine(clientFd, "ERR unregister server failed");
    } else {
        (void)portIntrospection.RemoveServer(runtimeId, serverId);
        WriteLine(clientFd, "OK freed_chunks=" + std::to_string(freedChunks));
    }
}

bool BrokerCommands::ServeClient(int clientFd)
{
    const auto line = ReadLine(clientFd);
    std::istringstream in{line};
    std::string command;
    in >> command;
    if (command == "KEEPALIVE") {
        if (!AcceptKeepalive(clientFd, in)) {
            ::close(clientFd);
        }
        return true;
    }
    if (command == "SHUTDOWN") {
        bool safe = !memory.KernelManaged() || runtimes.ActiveRuntimeCount() == 1U;
        // Device authorization and live endpoints prevent owner teardown.
        safe = safe && memory.KernelPoolsIdle();
        WriteLine(clientFd, safe ? "OK shutting_down" : "ERR busy: stop DMA and close endpoints before shutdown");
        ::close(clientFd);
        return !safe;
    }
    if (command == "STATUS") {
        WriteLine(clientFd, StatusString(memory, ports, runtimes, runtimeMonitor));
        ::close(clientFd);
        return true;
    }
    DispatchRequest(command, clientFd, in);
    ::close(clientFd);
    return true;
}

void BrokerCommands::DispatchRequest(const std::string& command, int clientFd, std::istream& in)
{
    using Handler = void (BrokerCommands::*)(const std::string&, int, std::istream&);
    static constexpr std::pair<std::string_view, Handler> handlers[]{
        {"REGISTER_RUNTIME", &BrokerCommands::RegisterRuntime},
        {"GET_PAYLOAD_POOL_ACCESS", &BrokerCommands::SendPoolAccess},
        {"GET_EXTERNAL_POOL", &BrokerCommands::SendPoolAccess},
        {"AUTHORIZE_DEVICE_PUBLISHER", &BrokerCommands::UpdateDevicePublisher},
        {"REVOKE_DEVICE_PUBLISHER", &BrokerCommands::UpdateDevicePublisher},
        {"CREATE_NODE", &BrokerCommands::CreateNode},
        {"DESTROY_NODE", &BrokerCommands::DestroyNode},
        {"GET_TOPIC_CONFIG", &BrokerCommands::SendTopicConfig},
        {"CREATE_PUBLISHER", &BrokerCommands::CreatePublisher},
        {"CREATE_PUBLISHER_V2", &BrokerCommands::CreateTypedPublisher},
        {"DESTROY_PUBLISHER", &BrokerCommands::DestroyPublisher},
        {"CREATE_SUBSCRIBER", &BrokerCommands::CreateSubscriber},
        {"CREATE_SUBSCRIBER_V2", &BrokerCommands::CreateTypedSubscriber},
        {"DESTROY_SUBSCRIBER", &BrokerCommands::DestroySubscriber},
        {"CREATE_CLIENT", &BrokerCommands::CreateClient},
        {"DESTROY_CLIENT", &BrokerCommands::DestroyClient},
        {"CREATE_SERVER", &BrokerCommands::CreateServer},
        {"DESTROY_SERVER", &BrokerCommands::DestroyServer},
    };
    for (const auto& [name, handler] : handlers) {
        if (command == name) {
            (this->*handler)(command, clientFd, in);
            return;
        }
    }
    WriteLine(clientFd, "ERR unknown command");
}

void ServeBroker(int serverFd, BrokerCommands& commands)
{
    std::cout << "OWNER_READY" << std::endl;
    while (true) {
        const int clientFd = ::accept(serverFd, nullptr, nullptr);
        if (clientFd < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::cerr << "accept failed: " << std::strerror(errno) << "\n";
            break;
        }
        if (!commands.ServeClient(clientFd)) {
            break;
        }
    }
}

} // namespace

int main(int argc, char* argv[])
{
    // Make stdout line-buffered so logs are visible even if the process is
    // killed by SIGTERM (which doesn't run atexit / flush stdio). Critical
    // when broker.log is redirected to a file and we need to diagnose
    // failures post-mortem.
    // broker 经常在测试脚本中被 SIGTERM 结束，行缓冲可以保证重定向日志及时落盘。
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    BrokerOptions options;
    if (const auto result = ParseBrokerOptions(argc, argv, options)) {
        return *result;
    }
    const auto& [socketPath, shmName, configPath] = options;

    // Pools define the shared-memory layout. Only specialized topics are
    // configured; general topics are created on endpoint registration.
    auto cfgResult = dma_broker::LoadBrokerConfig(configPath);
    if (cfgResult.hasError) {
        std::cerr << "failed to load config " << configPath << ": " << cfgResult.error << "\n";
        return EXIT_FAILURE;
    }

    // MemoryManager uses one provider registry for both CPU SHM and NPU HBM.
    // It registers the built-in CPU provider and loads configured external
    // providers before creating any payload pools.
    dma_broker::PayloadPoolProviderRegistry providers;

    // 这是共享内存初始化的入口。MemoryManager 会创建 POSIX shm，
    // 在 shm 起始位置 placement-new SharedState，并初始化 mepoo/popo/chunks。
    dma_broker::MemoryManager memory{shmName, cfgResult.config, &providers};
    if (!memory.IsValid()) {
        std::cerr << "failed to create shared memory pool: " << memory.Error() << "\n";
        return EXIT_FAILURE;
    }
    PrintStartupSummary(cfgResult.config, socketPath, shmName, memory.State()->totalShmSize);

    // PortRegistry/RuntimeRegistry/RuntimeMonitor 是控制面对象：
    // PortRegistry 修改 SharedState 中的 publisher/subscriber/topic 表；
    // RuntimeRegistry 分配 runtime_id；
    // RuntimeMonitor 通过 KEEPALIVE socket 检测进程死亡并触发 reclaim。
    dma_broker::PortRegistry ports{memory};
    dma_broker::RuntimeRegistry runtimes;
    dma_broker::NodeRegistry nodes;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> devicePublishers;
    dma_broker::ProcessIntrospection processIntrospection;
    dma_broker::PortIntrospection portIntrospection;

    if (!StartIntrospection(runtimes, ports, shmName, processIntrospection, portIntrospection)) {
        return EXIT_FAILURE;
    }

    dma_broker::RuntimeMonitor runtimeMonitor{runtimes, ports, nodes, processIntrospection, portIntrospection};
    runtimeMonitor.Start();

    const int serverFd = OpenBrokerSocket(socketPath);
    if (serverFd < 0) {
        return EXIT_FAILURE;
    }
    BrokerCommands commands{
        cfgResult.config,     shmName,           memory,         providers,       ports, runtimes, nodes,
        processIntrospection, portIntrospection, runtimeMonitor, devicePublishers};
    ServeBroker(serverFd, commands);

    // broker 退出清理：先停 runtime 监控线程，再关闭监听 fd，最后删除 socket 路径。
    // POSIX shm 的 mmap/fd 由 MemoryManager/ShmSegment 析构处理。
    runtimeMonitor.Stop();
    processIntrospection.Stop();
    portIntrospection.Stop();
    ::close(serverFd);
    ::unlink(socketPath.c_str());
    return EXIT_SUCCESS;
}
