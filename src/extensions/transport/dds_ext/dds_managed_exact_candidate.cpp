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

#include "dds_ext/dds_bus.h"
#include "dds_ext/dds_transport_driver.h"
#include "dds_ext/fastdds_compat.h"
#ifndef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
#include "dds_ext/internal/dds_comm_trace.h"
#endif
#include "dds_types/util/dds_type_support.h"
#include "engine/transport/transport_catalog.h"
#include "engine/transport/transport_driver_dispatcher.h"
#include "engine/transport/transport_framework_async_filter.h"
#include "cpp/transport/transport_handle.h"

#include "DdsGenericMsg.hpp"
#if IBMW_FASTDDS_V3_PLUS
#include "DdsGenericMsgPubSubTypes.hpp"
#else
#include "DdsGenericMsgCdrAux.ipp"
#include "dds_types/util/generic_dds_pubsub_type.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#include <fastdds/dds/topic/TypeSupport.hpp>
#include <yaml-cpp/yaml.h>

namespace {

using namespace std::chrono_literals;
namespace fastdds = eprosima::fastdds::dds;
namespace dds_ext = ibmw::extensions::dds_extension;
namespace transport = ibmw::runtime::core::transport;

constexpr uint64_t SAMPLE_COUNT = 1000;
constexpr size_t PAYLOAD_SIZE = 2 * sizeof(uint64_t);
// Program name plus one option (unused in the trace-off build).
[[maybe_unused]] constexpr int ARGC_WITH_OPTION = 2;
constexpr int USAGE_ERROR_EXIT_CODE = 2;
constexpr char CAPTURE_CAPABILITY[] = "dds.ordinary.nonplain.single_driver.sync_callback";
constexpr char CAPTURE_CONTRACT[] = "mw_perf.p0a_contract.v8";
constexpr char CAPTURE_CONTRACT_SHA[] = "c8f76997156ecd6e608f0d5d4a0d756d3e5748e8b21c67895936ee004a614575";
#ifdef IBMW_MANAGED_EXACT_FAULT_CANDIDATE
constexpr const char WRONG_RUN_ID[] = "runtime-fault-wrong-run-id";
#endif

#ifdef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
struct RollbackHandshake {
    int readyFd;
    int releaseFd;
};

int ParseInheritedFd(const char* name, const char* value)
{
    if (*value == '\0') {
        throw std::runtime_error(std::string(name) + " must be a nonnegative FD");
    }
    int fd = -1;
    const char* end = value + std::strlen(value);
    const auto parsed = std::from_chars(value, end, fd);
    if (parsed.ec != std::errc{} || parsed.ptr != end || fd < 0 || fcntl(fd, F_GETFD) == -1) {
        throw std::runtime_error(std::string(name) + " must name an inherited nonnegative FD");
    }
    return fd;
}

std::optional<RollbackHandshake> ParseRollbackHandshake()
{
    const char* ready = std::getenv("MW_PERF_ROLLBACK_READY_FD");
    const char* release = std::getenv("MW_PERF_ROLLBACK_RELEASE_FD");
    if (ready == nullptr && release == nullptr) {
        return std::nullopt;
    }
    if (ready == nullptr || release == nullptr) {
        throw std::runtime_error("rollback handshake requires both ready and release FDs");
    }
    return RollbackHandshake{ParseInheritedFd("MW_PERF_ROLLBACK_READY_FD", ready),
                             ParseInheritedFd("MW_PERF_ROLLBACK_RELEASE_FD", release)};
}

void CompleteRollbackHandshake(const RollbackHandshake& handshake)
{
    const char ready = 'R';
    ssize_t written = -1;
    do {
        written = write(handshake.readyFd, &ready, 1);
    } while (written < 0 && errno == EINTR);
    if (written != 1) {
        throw std::runtime_error("rollback ready handshake write failed");
    }

    pollfd descriptor{handshake.releaseFd, POLLIN, 0};
    int polled = -1;
    do {
        constexpr int rollbackReleaseWaitMs = 30000;
        polled = poll(&descriptor, 1, rollbackReleaseWaitMs);
    } while (polled < 0 && errno == EINTR);
    if (polled != 1 || (descriptor.revents & POLLIN) == 0) {
        throw std::runtime_error("rollback release handshake timed out or failed");
    }
    char release = 0;
    ssize_t received = -1;
    do {
        received = read(handshake.releaseFd, &release, 1);
    } while (received < 0 && errno == EINTR);
    if (received != 1 || release != 'G') {
        throw std::runtime_error("rollback release handshake expected G");
    }
}
#endif

volatile std::sig_atomic_t g_stopRequested = 0;

void RequestStop(int)
{
    g_stopRequested = 1;
}

template <typename Predicate>
bool WaitUntil(Predicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        if (g_stopRequested != 0) {
            return false;
        }
        std::this_thread::sleep_for(10ms);
    }
    return predicate();
}

fastdds::TypeSupport MakeTypeSupport()
{
#if IBMW_FASTDDS_V3_PLUS
    return fastdds::TypeSupport(new ibmw::dds::GenericMsgPubSubType());
#else
    return fastdds::TypeSupport(
        new ibmw::dds::GenericDdsPubSubType<ibmw::dds::GenericMsg>("ibmw::dds::dds_::GenericMsg_"));
#endif
}

const ibmw_type_support_base_t* GenericMsgTypeSupport()
{
    return ibmw::dds::GetDdsMessageTypeSupport<ibmw::dds::GenericMsg>(MakeTypeSupport().get_type_name());
}

bool IsPlain(const fastdds::TypeSupport& type)
{
#if IBMW_FASTDDS_V3_PLUS
    return type->is_plain(fastdds::DEFAULT_DATA_REPRESENTATION);
#else
    return type->is_plain();
#endif
}

#ifndef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
#ifdef IBMW_MANAGED_EXACT_FAULT_CANDIDATE
std::optional<std::string> ParseFault(int argc, char** argv)
{
    if (argc != ARGC_WITH_OPTION) {
        return std::nullopt;
    }
    constexpr char prefix[] = "--fault=";
    const std::string argument(argv[1]);
    if (argument.rfind(prefix, 0) != 0) {
        return std::nullopt;
    }
    const std::string fault = argument.substr(sizeof(prefix) - 1);
    if (fault == "stage_loss" || fault == "callback_loss" || fault == "producer_identity_mismatch" ||
        fault == "stage_status" || fault == "callback_status") {
        return fault;
    }
    return std::nullopt;
}

dds_ext::comm_trace::DeliveryKey FaultDeliveryKey()
{
    dds_ext::comm_trace::DeliveryKey key{};
    constexpr size_t GUID_SIZE = 16;
    // Reader GUID bytes continue after the writer GUID bytes 1..16 so the two differ.
    constexpr size_t READER_GUID_FIRST_BYTE = GUID_SIZE + 1;
    for (size_t index = 0; index < GUID_SIZE; ++index) {
        key.sample.writer_guid[index] = static_cast<uint8_t>(index + 1);
        key.reader_guid[index] = static_cast<uint8_t>(index + READER_GUID_FIRST_BYTE);
    }
    key.sample.sequence_high = 0;
    key.sample.sequence_low = static_cast<uint32_t>(SAMPLE_COUNT + 1);
    return key;
}
#endif

struct CaptureV2Handshake {
    int controlFd = -1;
};
constexpr int CAPTURE_RELEASE_WAIT_MS = 30000;

int ParseCaptureFd(const char* name)
{
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        throw std::runtime_error(std::string(name) + " is required");
    }
    int fd = -1;
    const auto parsed = std::from_chars(value, value + std::strlen(value), fd);
    if (parsed.ec != std::errc{} || *parsed.ptr != '\0' || fd < 0 || fcntl(fd, F_GETFD) < 0) {
        throw std::runtime_error(std::string(name) + " is not a valid inherited FD");
    }
    return fd;
}

void RequireCaptureDeclarations()
{
    const char* required[] = {
        "MW_PERF_CAPTURE_ROLE",        "MW_PERF_CAPTURE_CAMPAIGN_ID",     "MW_PERF_CAPTURE_FAULT",
        "MW_PERF_CAPTURE_CONTRACT_ID", "MW_PERF_CAPTURE_CONTRACT_SHA256", "MW_PERF_CAPTURE_WORKLOAD_ID",
        "MW_PERF_CAPABILITY_ID"};
    constexpr size_t MAX_DECLARATION_LENGTH = 256;
    for (const char* name : required) {
        const char* value = std::getenv(name);
        if (value == nullptr || *value == '\0' || std::strlen(value) > MAX_DECLARATION_LENGTH) {
            throw std::runtime_error(std::string("missing v2 declaration: ") + name);
        }
    }
}

bool IsCaptureFault(const char* captureFault)
{
    return std::strcmp(captureFault, "callback_loss") == 0 || std::strcmp(captureFault, "callback_status") == 0 ||
           std::strcmp(captureFault, "producer_identity_mismatch") == 0 ||
           std::strcmp(captureFault, "stage_loss") == 0 || std::strcmp(captureFault, "stage_status") == 0;
}

// Checks the declared role, fault and the constant contract binding.
bool CaptureBindingValid()
{
    // Compare only what was checked above: getenv may return null.
    const auto equals = [](const char* name, const char* expected) {
        const char* value = std::getenv(name);
        return value != nullptr && std::strcmp(value, expected) == 0;
    };
    const char* captureRole = std::getenv("MW_PERF_CAPTURE_ROLE");
    const char* captureFault = std::getenv("MW_PERF_CAPTURE_FAULT");
    if (captureRole == nullptr || captureFault == nullptr) {
        throw std::runtime_error("missing v2 role or fault declaration");
    }
    const bool faultRole = std::strcmp(captureRole, "fault_runtime_subject") == 0;
    const bool validFault = IsCaptureFault(captureFault);
    return !((!faultRole && std::strcmp(captureRole, "exact_anchor") != 0) ||
             (faultRole ? !validFault : std::strcmp(captureFault, "none") != 0) ||
             !equals("MW_PERF_CAPABILITY_ID", CAPTURE_CAPABILITY) ||
             !equals("MW_PERF_CAPTURE_WORKLOAD_ID", CAPTURE_CAPABILITY) ||
             !equals("MW_PERF_CAPTURE_CONTRACT_ID", CAPTURE_CONTRACT) ||
             !equals("MW_PERF_CAPTURE_CONTRACT_SHA256", CAPTURE_CONTRACT_SHA));
}

std::optional<CaptureV2Handshake> ParseCaptureV2Handshake()
{
    const char* protocol = std::getenv("MW_PERF_CAPTURE_PROTOCOL");
    const char* control = std::getenv("MW_PERF_CAPTURE_CONTROL_FD");
    if (protocol == nullptr && control == nullptr) {
        return std::nullopt;
    }
    if (protocol == nullptr || std::strcmp(protocol, "v2") != 0 || control == nullptr) {
        throw std::runtime_error("v2 capture handshake requires protocol and control FD");
    }
    CaptureV2Handshake handshake{ParseCaptureFd("MW_PERF_CAPTURE_CONTROL_FD")};
    RequireCaptureDeclarations();
    if (!CaptureBindingValid()) {
        throw std::runtime_error("unsupported v2 role or constant contract binding mismatch");
    }
    return handshake;
}

void CaptureV2ReadyRelease(const CaptureV2Handshake& handshake)
{
    const char ready = 'R';
    if (send(handshake.controlFd, &ready, 1, 0) != 1) {
        throw std::runtime_error("v2 ready write failed");
    }
    pollfd descriptor{handshake.controlFd, POLLIN, 0};
    int result = -1;
    do {
        result = poll(&descriptor, 1, CAPTURE_RELEASE_WAIT_MS);
    } while (result < 0 && errno == EINTR);
    if (result != 1 || (descriptor.revents & POLLIN) == 0) {
        throw std::runtime_error("v2 release timeout");
    }
    char release = 0;
    if (recv(handshake.controlFd, &release, 1, 0) != 1 || release != 'G') {
        throw std::runtime_error("v2 release expected G");
    }
}

bool CaptureV2Complete(const CaptureV2Handshake& handshake)
{
    const char complete = 'C';
    if (send(handshake.controlFd, &complete, 1, 0) != 1) {
        return false;
    }
    pollfd descriptor{handshake.controlFd, POLLIN | POLLHUP, 0};
    int result = -1;
    do {
        result = poll(&descriptor, 1, CAPTURE_RELEASE_WAIT_MS);
    } while (result < 0 && errno == EINTR);
    char evidence = 0;
    ssize_t received = -1;
    if (result == 1 && (descriptor.revents & POLLIN) != 0) {
        do {
            received = recv(handshake.controlFd, &evidence, 1, 0);
        } while (received < 0 && errno == EINTR);
    }
    const bool granted = received == 1 && evidence == 'E';
    return close(handshake.controlFd) == 0 && granted;
}
#endif

// Returned by the startup steps when the candidate may go on running.
constexpr int CONTINUE_STARTUP = -1;
constexpr char STARTUP_FAILURE[] = "managed exact candidate startup failure: ";
constexpr char PKG_PATH[] = "managed_exact_candidate_pkg";
constexpr char MODULE_NAME[] = "managed_exact_candidate_module";

// What the command line and the environment asked this run to do.
struct CandidateOptions {
#ifdef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
    std::optional<RollbackHandshake> rollbackHandshake;
#else
    bool exitAfterComplete = false;
    bool verifyOverlayDso = false;
#ifdef IBMW_MANAGED_EXACT_FAULT_CANDIDATE
    std::string fault;
#endif
    std::optional<CaptureV2Handshake> captureV2Handshake;
#endif
};

#ifdef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
int ParseVariantArguments(int argc, char** argv, CandidateOptions& options)
{
    if (argc != 1) {
        std::cerr << "usage: " << argv[0] << std::endl;
        return USAGE_ERROR_EXIT_CODE;
    }
    try {
        options.rollbackHandshake = ParseRollbackHandshake();
    } catch (const std::exception& error) {
        std::cerr << STARTUP_FAILURE << error.what() << std::endl;
        return 1;
    }
    return CONTINUE_STARTUP;
}
#elif defined(IBMW_MANAGED_EXACT_FAULT_CANDIDATE)
int ParseVariantArguments(int argc, char** argv, CandidateOptions& options)
{
    const auto parsedFault = ParseFault(argc, argv);
    if (!parsedFault) {
        std::cerr << "usage: " << argv[0];
        std::cerr << " --fault=stage_loss|callback_loss|producer_identity_mismatch|stage_status|callback_status";
        std::cerr << std::endl;
        return USAGE_ERROR_EXIT_CODE;
    }
    options.fault = *parsedFault;
    const char* declaredFault = std::getenv("MW_PERF_CAPTURE_FAULT");
    if (declaredFault != nullptr && options.fault != declaredFault) {
        std::cerr << "managed exact fault candidate: argv fault does not match authenticated request" << std::endl;
        return USAGE_ERROR_EXIT_CODE;
    }
    if (options.fault == "producer_identity_mismatch" && setenv("MW_PERF_RUN_ID", WRONG_RUN_ID, 1) != 0) {
        std::cerr << STARTUP_FAILURE << "run identity override failed" << std::endl;
        return 1;
    }
    return CONTINUE_STARTUP;
}
#else
int ParseVariantArguments(int argc, char** argv, CandidateOptions& options)
{
    options.exitAfterComplete = argc == ARGC_WITH_OPTION && std::strcmp(argv[1], "--exit-after-complete") == 0;
    options.verifyOverlayDso = argc == ARGC_WITH_OPTION && std::strcmp(argv[1], "--verify-overlay-dso") == 0;
    if (argc != 1 && !options.exitAfterComplete && !options.verifyOverlayDso) {
        std::cerr << "usage: " << argv[0] << " [--exit-after-complete|--verify-overlay-dso]" << std::endl;
        return USAGE_ERROR_EXIT_CODE;
    }
    if (options.verifyOverlayDso) {
        setenv("IBMW_COMM_TRACE", "full", 1);
        setenv("IBMW_COMM_TRACE_SINK", "none", 1);
        setenv("MW_PERF_CAPABILITY_ID", dds_ext::comm_trace::kExactCapabilityId, 1);
        setenv("MW_PERF_EXACT_REQUIRED", "1", 1);
    }
    return CONTINUE_STARTUP;
}
#endif

// Parses the options and installs the stop handlers; returns the exit code on failure.
int PrepareStartup(int argc, char** argv, CandidateOptions& options)
{
    const int argumentsExit = ParseVariantArguments(argc, argv, options);
    if (argumentsExit != CONTINUE_STARTUP) {
        return argumentsExit;
    }
#ifndef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
    try {
        options.captureV2Handshake = ParseCaptureV2Handshake();
    } catch (const std::exception& error) {
        std::cerr << STARTUP_FAILURE << error.what() << std::endl;
        return 1;
    }
#endif
    if (std::signal(SIGTERM, RequestStop) == SIG_ERR || std::signal(SIGINT, RequestStop) == SIG_ERR) {
        std::cerr << STARTUP_FAILURE << "cannot install the stop handlers" << std::endl;
        return 1;
    }
    return CONTINUE_STARTUP;
}

#if !defined(IBMW_TRACE_OFF_BUSINESS_CANDIDATE) && !defined(IBMW_MANAGED_EXACT_FAULT_CANDIDATE)
bool HasPublishOverlay(dds_ext::DdsTransportDriver& driver)
{
    transport::TransportDriver* discoveredDriver = &driver;
    auto* overlay = dynamic_cast<transport::internal::CommTraceSendOverlayV1*>(discoveredDriver);
    return overlay != nullptr && overlay->Descriptor().valid();
}
#endif

// Dispatcher with its catalog and filter buses, declared in that order.
struct CandidateDispatcher {
    void Initialize(dds_ext::DdsTransportDriver& driver)
    {
        dispatcher.SetTransportCatalog(&catalog);
        dispatcher.SetPublishFrameworkAsyncTransportFilterBus(&publishFilters);
        dispatcher.SetSubscribeFrameworkAsyncTransportFilterBus(&subscribeFilters);
        dispatcher.SetPubTopicsDriversRules({{".*", {"dds"}}});
        dispatcher.SetSubTopicsDriversRules({{".*", {"dds"}}});
        dispatcher.RegisterTransportDriver(&driver);
        dispatcher.Initialize();
    }

    transport::TransportCatalog catalog;
    transport::FrameworkAsyncTransportFilterBus publishFilters;
    transport::FrameworkAsyncTransportFilterBus subscribeFilters;
    transport::TransportDriverDispatcher dispatcher;
};

// Token carried by every sample of this run: the process id mixed with the start time.
uint64_t RunToken()
{
    const auto processId = static_cast<uint64_t>(getpid());
    const auto nowTicks = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    return processId ^ nowTicks;
}

// State shared with the subscriber callback.
struct CallbackState {
    std::mutex callbackMutex;
    std::condition_variable callbackCv;
    std::atomic<uint32_t> callbackCount{0};
    bool callbacksValid = true;
    const uint64_t token = RunToken();
};

// Checks that a sample carries this run's token and the next ordinal, then counts it.
void RecordArrival(CallbackState& state, const void* message)
{
    const auto* received = static_cast<const ibmw::dds::GenericMsg*>(message);
    std::lock_guard<std::mutex> lock(state.callbackMutex);
    const uint32_t arrival = state.callbackCount.load(std::memory_order_relaxed);
    bool valid = received != nullptr && received->serialization_type() == "id" &&
                 received->data().size() == PAYLOAD_SIZE && arrival < SAMPLE_COUNT;
    uint64_t receivedToken = 0;
    uint64_t ordinal = 0;
    if (valid) {
        std::copy_n(received->data().data(), sizeof(receivedToken), reinterpret_cast<uint8_t*>(&receivedToken));
        std::copy_n(received->data().data() + sizeof(receivedToken), sizeof(ordinal),
                    reinterpret_cast<uint8_t*>(&ordinal));
        valid = receivedToken == state.token && ordinal == static_cast<uint64_t>(arrival) + 1;
    }
    state.callbacksValid = state.callbacksValid && valid;
    state.callbackCount.fetch_add(1, std::memory_order_relaxed);
}

void InitializeDriver(dds_ext::DdsTransportDriver& driver, const std::string& topic)
{
    YAML::Node options;
    options["publishers"][0]["topic"] = topic;
    options["subscribers"][0]["topic"] = topic;
    options["subscribers"][0]["loan_mode"] = "sync";
    driver.Initialize(options);
}

std::string NativeDdsTopic(const std::string& topic, const std::string& msgType)
{
    std::string encodedType = msgType;
    std::replace(encodedType.begin(), encodedType.end(), ':', '_');
    std::replace(encodedType.begin(), encodedType.end(), '.', '_');
    return topic + "_native_" + encodedType;
}

void RegisterCandidateHandler(transport::TransportDriverDispatcher& dispatcher, const std::string& topic,
                              const ibmw_type_support_base_t* typeSupport, CallbackState& state,
                              std::optional<ibmw::transport::MessageCallback>& callback)
{
    callback.emplace(
        [&state](const ibmw_transport_context_base_t*, const void* message, ibmw_function_base_t* release) {
            RecordArrival(state, message);
            ibmw::transport::SubscriberReleaseCallback releaseCallback(release);
            releaseCallback();
            state.callbackCv.notify_one();
        });
    if (!dispatcher.OnMessage(transport::MessageHandlerAccessInfoWrapper{.pkg_path = PKG_PATH,
                                                                         .module_name = MODULE_NAME,
                                                                         .topic_name = topic,
                                                                         .msg_type_support = typeSupport,
                                                                         .callback = callback->NativeHandle()})) {
        throw std::runtime_error("callback registration failed");
    }
    if (!dispatcher.RegisterSendType(transport::RegisterSendTypeAccessInfoWrapper{
            .pkg_path = PKG_PATH, .module_name = MODULE_NAME, .topic_name = topic, .msg_type_support = typeSupport})) {
        throw std::runtime_error("send type registration failed");
    }
}

void WaitForSingleMatch(dds_ext::DdsTransportDriver& driver, const std::string& ddsTopic)
{
    const fastdds::TypeSupport nativeType = MakeTypeSupport();
    if (IsPlain(nativeType)) {
        throw std::runtime_error("GenericMsg unexpectedly plain");
    }
    if (driver.GetDataWriter(ddsTopic) == nullptr) {
        throw std::runtime_error("DDS writer unavailable");
    }
    if (!WaitUntil([&driver, &ddsTopic] { return driver.GetPublicationMatchedCount(ddsTopic) == 1; }, 5s)) {
        throw std::runtime_error("DDS writer-reader match timed out");
    }
    if (driver.GetPublicationMatchedCount(ddsTopic) != 1) {
        throw std::runtime_error("DDS writer must have exactly one matched reader before publish");
    }
}

void PublishSamples(transport::TransportDriverDispatcher& dispatcher, const std::string& topic,
                    const std::string& msgType, uint64_t token)
{
    ibmw::dds::GenericMsg sent;
    sent.serialization_type("id");
    sent.msg_context({});
    for (uint64_t ordinal = 1; ordinal <= SAMPLE_COUNT; ++ordinal) {
        std::vector<uint8_t> payload(PAYLOAD_SIZE);
        std::copy_n(reinterpret_cast<const uint8_t*>(&token), sizeof(token), payload.data());
        std::copy_n(reinterpret_cast<const uint8_t*>(&ordinal), sizeof(ordinal), payload.data() + sizeof(token));
        sent.data(std::move(payload));
        dispatcher.Send(transport::SendAccessInfoWrapper{.pkg_path = PKG_PATH,
                                                         .module_name = MODULE_NAME,
                                                         .topic_name = topic,
                                                         .msg_type = ibmw_string_view_t{msgType.data(), msgType.size()},
                                                         .ctx_ptr = nullptr,
                                                         .msg_ptr = &sent});
    }
}

void WaitForCallbacks(CallbackState& state)
{
    std::unique_lock<std::mutex> lock(state.callbackMutex);
    if (!state.callbackCv.wait_for(
            lock, 15s, [&state] { return state.callbackCount.load(std::memory_order_relaxed) >= SAMPLE_COUNT; }) ||
        state.callbackCount.load(std::memory_order_relaxed) != SAMPLE_COUNT || !state.callbacksValid) {
        throw std::runtime_error("DDS callback failed");
    }
}

#if !defined(IBMW_TRACE_OFF_BUSINESS_CANDIDATE) && !defined(IBMW_MANAGED_EXACT_FAULT_CANDIDATE)
void VerifyOverlayStageEvents()
{
    const auto* stageQuery = ibmw_dds_comm_trace_query_v1();
    if (stageQuery == nullptr) {
        throw std::runtime_error("extension DSO stage query unavailable");
    }
    // Each sample produces three stage events, one of them publish_write.
    constexpr uint64_t STAGE_EVENTS_PER_SAMPLE = 3;
    std::vector<dds_ext::comm_trace::Event> events(STAGE_EVENTS_PER_SAMPLE * SAMPLE_COUNT);
    const size_t eventCount = stageQuery->drain(events.data(), events.size());
    size_t publishCount = 0;
    for (size_t index = 0; index < eventCount; ++index) {
        if (events[index].kind == static_cast<uint8_t>(dds_ext::comm_trace::EventKind::publish_write)) {
            ++publishCount;
        }
    }
    if (eventCount != events.size() || publishCount != SAMPLE_COUNT) {
        throw std::runtime_error("SendObserved route did not produce the required publish stage events");
    }
}
#endif

#ifdef IBMW_MANAGED_EXACT_FAULT_CANDIDATE
void InjectFault(const std::string& fault, const std::string& topic)
{
    const auto* faultHooks = reinterpret_cast<const dds_ext::comm_trace::RuntimeFaultHooksForTest*>(
        ibmw_dds_comm_trace_query_v2()->reserved);
    if (!fault.empty() &&
        (faultHooks == nullptr || faultHooks->abi_version != 1 || faultHooks->struct_size != sizeof(*faultHooks))) {
        throw std::runtime_error("comm trace runtime fault hooks unavailable");
    }
    if (fault == "stage_loss") {
        faultHooks->inject_stage_dropped();
        return;
    }
    if (fault == "callback_loss") {
        faultHooks->inject_exact_dropped();
        return;
    }
    if (fault == "stage_status") {
        const auto key = FaultDeliveryKey();
        const uint64_t start = faultHooks->now_ns();
        const uint64_t end = faultHooks->now_ns();
        faultHooks->submit(faultHooks->make_stage_event(start, end, key.sample,
                                                        faultHooks->topic_hash(topic.data(), topic.size()),
                                                        dds_ext::comm_trace::EventKind::publish_write, 1));
        return;
    }
    if (fault == "callback_status") {
        const auto key = FaultDeliveryKey();
        const uint64_t start = faultHooks->now_ns();
        const uint64_t end = faultHooks->now_ns();
        constexpr uint64_t faultCallbackRegistrationId = 2;
        faultHooks->exact_submit(start, end, key, faultCallbackRegistrationId, 1);
    }
}
#endif

// Ends the run: completes the rollback handshake, or waits for a stop request
// unless the run was asked to exit as soon as it completes.
void FinishRun(const CandidateOptions& options)
{
#ifdef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
    if (options.rollbackHandshake) {
        CompleteRollbackHandshake(*options.rollbackHandshake);
    }
#else
    if (!options.exitAfterComplete && !options.verifyOverlayDso) {
        std::cout << "managed exact candidate ready" << std::endl;
        while (g_stopRequested == 0) {
            std::this_thread::sleep_for(20ms);
        }
    }
#endif
}

// Registers the callback, publishes every sample and checks what arrived.
void RunCandidate(const CandidateOptions& options, const std::string& topic, dds_ext::DdsTransportDriver& driver,
                  transport::TransportDriverDispatcher& dispatcher, CallbackState& state,
                  std::optional<ibmw::transport::MessageCallback>& callback)
{
    const auto* typeSupport = GenericMsgTypeSupport();
    if (typeSupport == nullptr) {
        throw std::runtime_error("GenericMsg type support unavailable");
    }
    const ibmw_string_view_t typeNameView = typeSupport->type_name(typeSupport->ctx);
    const std::string msgType(typeNameView.str, typeNameView.len);
    const std::string ddsTopic = NativeDdsTopic(topic, msgType);

    RegisterCandidateHandler(dispatcher, topic, typeSupport, state, callback);
    dispatcher.Start();
    WaitForSingleMatch(driver, ddsTopic);
#ifndef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
    if (options.captureV2Handshake) {
        CaptureV2ReadyRelease(*options.captureV2Handshake);
    }
#endif
    PublishSamples(dispatcher, topic, msgType, state.token);
    if (driver.GetPublicationMatchedCount(ddsTopic) != 1) {
        throw std::runtime_error("DDS writer must have exactly one matched reader after publish");
    }
    WaitForCallbacks(state);
#if !defined(IBMW_TRACE_OFF_BUSINESS_CANDIDATE) && !defined(IBMW_MANAGED_EXACT_FAULT_CANDIDATE)
    if (options.verifyOverlayDso) {
        VerifyOverlayStageEvents();
    }
#endif
#ifdef IBMW_MANAGED_EXACT_FAULT_CANDIDATE
    InjectFault(options.fault, topic);
#endif
    FinishRun(options);
}

// Which parts were started and so have to be shut down.
struct StartedParts {
    bool trace = false;
    bool bus = false;
    bool dispatcher = false;
};

void ShutdownStarted(const StartedParts& started, transport::TransportDriverDispatcher& dispatcher,
                     dds_ext::DdsBus& bus)
{
    if (started.dispatcher) {
        dispatcher.Shutdown();
    }
    if (started.bus) {
        bus.Shutdown();
    }
#ifndef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
    if (started.trace) {
        dds_ext::comm_trace::Shutdown();
    }
#endif
}

int FinalResult(bool runCompleted, CallbackState& state)
{
    int result = 1;
    if (runCompleted) {
        std::lock_guard<std::mutex> lock(state.callbackMutex);
        if (state.callbackCount.load(std::memory_order_relaxed) == SAMPLE_COUNT && state.callbacksValid) {
            result = 0;
        } else {
            std::cerr << "managed exact candidate final callback validation failed" << std::endl;
        }
    }
    return result;
}

} // namespace

int main(int argc, char** argv)
{
    CandidateOptions options;
    const int startupExit = PrepareStartup(argc, argv, options);
    if (startupExit != CONTINUE_STARTUP) {
        return startupExit;
    }

    StartedParts started;
    const uint32_t domainId = 200U + static_cast<uint32_t>(getpid() % 20);
    const std::string unique =
        std::to_string(getpid()) + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string topic = "managed_exact_candidate_" + unique;
    dds_ext::DdsBus bus(domainId, "ibmw_managed_exact_candidate_" + unique);
    dds_ext::DdsTransportDriver driver(bus);
#if !defined(IBMW_TRACE_OFF_BUSINESS_CANDIDATE) && !defined(IBMW_MANAGED_EXACT_FAULT_CANDIDATE)
    if (options.verifyOverlayDso && !HasPublishOverlay(driver)) {
        std::cerr << STARTUP_FAILURE << "extension DSO publish overlay unavailable" << std::endl;
        return 1;
    }
#endif
    CandidateDispatcher candidateDispatcher;
    CallbackState state;
    bool runCompleted = false;
    std::optional<ibmw::transport::MessageCallback> callback;

    try {
#ifndef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
        started.trace = dds_ext::comm_trace::Initialize();
        if (!started.trace) {
            throw std::runtime_error("comm trace initialization failed");
        }
#endif
        bus.Initialize();
        started.bus = true;
        InitializeDriver(driver, topic);
        candidateDispatcher.Initialize(driver);
        started.dispatcher = true;
        RunCandidate(options, topic, driver, candidateDispatcher.dispatcher, state, callback);
        runCompleted = true;
    } catch (const std::exception& error) {
        std::cerr << STARTUP_FAILURE << error.what() << std::endl;
    }

    ShutdownStarted(started, candidateDispatcher.dispatcher, bus);
#ifndef IBMW_TRACE_OFF_BUSINESS_CANDIDATE
    if (options.captureV2Handshake && runCompleted && !CaptureV2Complete(*options.captureV2Handshake)) {
        std::cerr << "managed exact candidate completion attestation failed" << std::endl;
        runCompleted = false;
    }
#endif
    return FinalResult(runCompleted, state);
}
