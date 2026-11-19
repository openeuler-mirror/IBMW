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

#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>

#include "cpp/executor/executor.h"
#include "engine/transport/transport_driver.h"
#include "base/log_util.h"

namespace ibmw::runtime::core::transport {

class InProcessTransport : public TransportDriver {
public:
    struct Options {
        bool subscriber_use_inline_executor = true;
        std::string subscriber_executor;
    };

    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

public:
    InProcessTransport() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}
    ~InProcessTransport() override;

    std::string_view Name() const noexcept override { return "local"; }
    IBMW_DECLARE_DRIVER_SLOT("local")

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    const Options& GetOptions() const { return options_; }
    State GetState() const { return state_.load(); }

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr) { logger_ptr_ = loggerPtr; }
    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    void SetTransportCatalog(const TransportCatalog* transportCatalogPtr) noexcept override
    {
        transport_catalog_ptr_ = transportCatalogPtr;
    }

    bool RegisterSendType(const SendTypeWrapper& sendTypeWrapper) noexcept override;
    bool OnMessage(const MessageHandlerWrapper& messageHandler) noexcept override;
    void Send(MessageFrame& msgWrapper) noexcept override;

    void RegisterGetExecutorFunc(const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

private:
    Options options_;
    std::atomic<State> state_ = State::kPreInit;
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    const TransportCatalog* transport_catalog_ptr_ = nullptr;

    std::function<executor::ExecutorHandle(std::string_view)> get_executor_func_;
    executor::ExecutorHandle subscribe_executor_ref_;

    using SubscribeIndexMap =
        std::unordered_map<std::string,                                                              // msg_type
                           std::unordered_map<std::string,                                           // topic
                                              std::unordered_map<std::string,                        // lib_path
                                                                 std::unordered_set<std::string>>>>; // module_name
    SubscribeIndexMap subscribe_index_map_;

    // Counts Send() calls that have subscribers and queued async deliveries
    // while a subscriber executor is configured. Handlers are owned by the
    // catalog, which is released right after driver shutdown, so Shutdown()
    // drains these first (COMM-006). Unused (zero cost) with the default
    // inline executor.
    // The counter lives in its own allocation: a task the executor discards
    // after an incomplete drain (timeout, or shutdown from the subscriber
    // executor) still decrements it after the driver is gone, so the
    // destructor leaks it instead of freeing it while non-zero.
    struct alignas(64) InflightCounter {
        std::atomic<uint64_t> value{0};
    };
    class InflightToken {
    public:
        InflightToken(InflightCounter& counter, std::memory_order order) noexcept : counter_(&counter.value)
        {
            counter_->fetch_add(1, order);
        }
        InflightToken(InflightToken&& other) noexcept : counter_(std::exchange(other.counter_, nullptr)) {}
        InflightToken& operator=(InflightToken&&) = delete;
        ~InflightToken()
        {
            if (counter_) {
                counter_->fetch_sub(1, std::memory_order_release);
            }
        }

    private:
        std::atomic<uint64_t>* counter_;
    };
    void DrainInflight();
    void ReportIncompatibleCopy(const TransportInfo& pubInfo, std::string_view subPkgPath) noexcept;
    void DeliverToPkg(MessageFrame& msgWrapper, std::string_view curSubPkgPath, std::string_view serializationType,
                      bool typeSupportsSerialization, size_t& serializationPkgRemaining);
    void DeliverByCopy(MessageFrame& msgWrapper,
                       const TransportCatalog::ModuleMessageHandlerWrapperMap& moduleMsgHandlerMap,
                       const TransportInfo& tplSubInfo, const std::shared_ptr<ibmw::transport::Context>& ctxPtr);
    void DeliverSerialized(MessageFrame& msgWrapper,
                           const TransportCatalog::ModuleMessageHandlerWrapperMap& moduleMsgHandlerMap,
                           const std::shared_ptr<ibmw::transport::Context>& ctxPtr, bool isLastSerializationPkg);

    std::mutex incompatible_copy_mutex_;
    std::unordered_set<std::string> incompatible_copy_reported_;
    InflightCounter* inflight_ = new InflightCounter();
};

} // namespace ibmw::runtime::core::transport
