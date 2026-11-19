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

// Message types, fixture and helpers shared by the shm transport extension
// tests (shm_transport_driver_test.cpp, shm_transport_driver_lifecycle_test.cpp).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

#include "shm_ext/shm_bus.h"
#include "shm_ext/shm_transport_driver.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::shm_extension::test {

namespace transport = runtime::core::transport;

// std::jthread stand-in: libc++ before 18 (the OHOS SDK ships 15) has no
// jthread. Joins on destruction and before move-assignment.
class JoiningThread {
public:
    JoiningThread() noexcept = default;
    template <class F>
    explicit JoiningThread(F&& f) : t_(std::forward<F>(f))
    {}
    JoiningThread(JoiningThread&&) noexcept = default;
    JoiningThread& operator=(JoiningThread&& o) noexcept
    {
        if (t_.joinable()) {
            t_.join();
        }
        t_ = std::move(o.t_);
        return *this;
    }
    ~JoiningThread()
    {
        if (t_.joinable()) {
            t_.join();
        }
    }
    void join() { t_.join(); }

private:
    std::thread t_;
};

// ------------------------------------------------------------------ helpers

inline constexpr std::chrono::milliseconds kWaitForTimeout{5000};
inline constexpr std::chrono::milliseconds kWaitForPoll{1};

inline bool WaitFor(const std::function<bool()>& pred, std::chrono::milliseconds timeout = kWaitForTimeout)
{
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(kWaitForPoll);
    }
    return pred();
}

// Unique per test so tests never see each other's endpoints.
inline std::string UniqueTopic(const std::string& suffix = "")
{
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    return std::string("shm_ext/") + info->name() + "/" + std::to_string(::getpid()) + suffix;
}

inline std::string StdUrl(const std::string& topic, const std::string& type)
{
    return "/transport/" + common::util::UrlEncode(topic) + "/" + common::util::UrlEncode(type);
}

inline std::string PodUrl(const std::string& topic, const std::string& type)
{
    return "/transport_zc_pod/" + common::util::UrlEncode(topic) + "/" + common::util::UrlEncode(type);
}

// ------------------------------------------------------- test message types

inline constexpr char kSerType[] = "test";
inline constexpr char kIntType[] = "shm_ext_test/Int";
inline constexpr char kBlobType[] = "shm_ext_test/Blob";

struct IntMsg {
    int32_t value = 0;
};

struct BlobMsg {
    std::string data;
};

inline const ibmw_string_view_t* SerTypes(void*)
{
    static const ibmw_string_view_t kTypes[] = {{kSerType, sizeof(kSerType) - 1}};
    return kTypes;
}
inline size_t SerTypesNum(void*)
{
    return 1;
}
inline const void* NoCustom(void*)
{
    return nullptr;
}

inline ibmw_string_view_t IntName(void*)
{
    return {kIntType, sizeof(kIntType) - 1};
}
inline void* IntCreate(void*)
{
    return new IntMsg();
}
inline void IntDestroy(void*, void* m)
{
    delete static_cast<IntMsg*>(m);
}
inline void IntCopy(void*, const void* from, void* to)
{
    *static_cast<IntMsg*>(to) = *static_cast<const IntMsg*>(from);
}
inline void IntMove(void*, void* from, void* to)
{
    IntCopy(nullptr, from, to);
}
inline bool IntSerialize(void*, ibmw_string_view_t, const void* msg, const ibmw_buffer_array_allocator_t* allocator,
                         ibmw_buffer_array_t* bufferArray)
{
    auto b = allocator->allocate(allocator->ctx, bufferArray, sizeof(IntMsg));
    if (b.data == nullptr || b.len != sizeof(IntMsg)) {
        return false;
    }
    std::copy_n(static_cast<const char*>(msg), sizeof(IntMsg), static_cast<char*>(b.data));
    return true;
}
inline bool IntDeserialize(void*, ibmw_string_view_t, ibmw_buffer_array_view_t view, void* msg)
{
    if (view.len != 1 || view.data[0].len != sizeof(IntMsg)) {
        return false;
    }
    std::copy_n(static_cast<const char*>(view.data[0].data), sizeof(IntMsg), static_cast<char*>(msg));
    return true;
}

inline const ibmw_type_support_base_t* IntTypeSupport()
{
    static const ibmw_type_support_base_t kSupport{
        .type_name = IntName,
        .create = IntCreate,
        .destroy = IntDestroy,
        .copy = IntCopy,
        .move = IntMove,
        .serialize = IntSerialize,
        .deserialize = IntDeserialize,
        .serialization_types_supported_num = SerTypesNum,
        .serialization_types_supported_list = SerTypes,
        .custom_type_support_ptr = NoCustom,
        .ctx = nullptr,
    };
    return &kSupport;
}

inline ibmw_string_view_t BlobName(void*)
{
    return {kBlobType, sizeof(kBlobType) - 1};
}
inline void* BlobCreate(void*)
{
    return new BlobMsg();
}
inline void BlobDestroy(void*, void* m)
{
    delete static_cast<BlobMsg*>(m);
}
inline void BlobCopy(void*, const void* from, void* to)
{
    *static_cast<BlobMsg*>(to) = *static_cast<const BlobMsg*>(from);
}
inline void BlobMove(void*, void* from, void* to)
{
    *static_cast<BlobMsg*>(to) = std::move(*static_cast<BlobMsg*>(from));
}
inline bool BlobSerialize(void*, ibmw_string_view_t, const void* msg, const ibmw_buffer_array_allocator_t* allocator,
                          ibmw_buffer_array_t* bufferArray)
{
    const auto& data = static_cast<const BlobMsg*>(msg)->data;
    auto b = allocator->allocate(allocator->ctx, bufferArray, data.size());
    if (b.data == nullptr || b.len != data.size()) {
        return false;
    }
    std::copy_n(data.data(), data.size(), static_cast<char*>(b.data));
    return true;
}
inline bool BlobDeserialize(void*, ibmw_string_view_t, ibmw_buffer_array_view_t view, void* msg)
{
    auto& data = static_cast<BlobMsg*>(msg)->data;
    data.clear();
    for (size_t i = 0; i < view.len; ++i) {
        data.append(static_cast<const char*>(view.data[i].data), view.data[i].len);
    }
    return true;
}

inline const ibmw_type_support_base_t* BlobTypeSupport()
{
    static const ibmw_type_support_base_t kSupport{
        .type_name = BlobName,
        .create = BlobCreate,
        .destroy = BlobDestroy,
        .copy = BlobCopy,
        .move = BlobMove,
        .serialize = BlobSerialize,
        .deserialize = BlobDeserialize,
        .serialization_types_supported_num = SerTypesNum,
        .serialization_types_supported_list = SerTypes,
        .custom_type_support_ptr = NoCustom,
        .ctx = nullptr,
    };
    return &kSupport;
}

// Int type whose serializer throws, like an allocator running out of memory.
inline bool ThrowingSerialize(void*, ibmw_string_view_t, const void*, const ibmw_buffer_array_allocator_t*,
                              ibmw_buffer_array_t*)
{
    throw std::runtime_error("serializer failure");
}

inline const ibmw_type_support_base_t* ThrowingIntTypeSupport()
{
    static const ibmw_type_support_base_t kSupport{
        .type_name = IntName,
        .create = IntCreate,
        .destroy = IntDestroy,
        .copy = IntCopy,
        .move = IntMove,
        .serialize = ThrowingSerialize,
        .deserialize = IntDeserialize,
        .serialization_types_supported_num = SerTypesNum,
        .serialization_types_supported_list = SerTypes,
        .custom_type_support_ptr = NoCustom,
        .ctx = nullptr,
    };
    return &kSupport;
}

inline transport::TransportInfo IntInfo(const std::string& topic)
{
    transport::TransportInfo info;
    info.msg_type = kIntType;
    info.topic_name = topic;
    info.msg_type_support_ref = ibmw::util::TypeSupportRef(IntTypeSupport());
    return info;
}

inline transport::TransportInfo BlobInfo(const std::string& topic)
{
    transport::TransportInfo info;
    info.msg_type = kBlobType;
    info.topic_name = topic;
    info.msg_type_support_ref = ibmw::util::TypeSupportRef(BlobTypeSupport());
    return info;
}

inline std::shared_ptr<ibmw::transport::Context> PubContext()
{
    auto ctx =
        std::make_shared<ibmw::transport::Context>(ibmw_transport_context_type_t::IBMW_TRANSPORT_PUBLISHER_CONTEXT);
    ctx->SetSerializationType(kSerType);
    ctx->SetMetaValue("origin", "test");
    return ctx;
}

inline std::string MakeBlob(size_t size, char seed)
{
    std::string s(size, '\0');
    for (size_t i = 0; i < size; ++i) {
        s[i] = static_cast<char>(seed + i * 7);
    }
    return s;
}

// What a subscription handler observed.
struct Received {
    std::mutex mu;
    std::vector<int32_t> ints;
    std::vector<std::string> blobs;
    std::string driver;
    std::string origin;
    std::atomic<int> calls{0};

    size_t Ints()
    {
        std::lock_guard<std::mutex> lock(mu);
        return ints.size();
    }
    size_t Blobs()
    {
        std::lock_guard<std::mutex> lock(mu);
        return blobs.size();
    }
    // Snapshots: callbacks may still append concurrently.
    int32_t Int(size_t i)
    {
        std::lock_guard<std::mutex> lock(mu);
        return ints.at(i);
    }
    std::string Blob(size_t i)
    {
        std::lock_guard<std::mutex> lock(mu);
        return blobs.at(i);
    }
    std::string Origin()
    {
        std::lock_guard<std::mutex> lock(mu);
        return origin;
    }
};

// ------------------------------------------------------------------ fixture

class ShmDriverTest : public ::testing::Test {
protected:
    // Handlers capture locals of the test body, which die before TearDown().
    // Declared after those locals, this stops every callback first (after
    // running `before`, e.g. to open a gate a stalled handler waits on).
    struct StopGuard {
        ShmDriverTest* test;
        std::function<void()> before;
        ~StopGuard()
        {
            if (before) {
                before();
            }
            if (test->driver_) {
                test->driver_->Shutdown();
            }
        }
    };

    void TearDown() override
    {
        if (driver_) {
            driver_->Shutdown();
        }
        driver_.reset();
        bus_.reset();
    }

    // Creates the bus and an initialized driver (state Init).
    ShmTransportDriver& Init(YAML::Node options = YAML::Node(), ShmBusOptions busOptions = {}, std::string name = "shm")
    {
        bus_ = std::make_unique<ShmBus>();
        bus_->Initialize(busOptions);
        driver_ = std::make_unique<ShmTransportDriver>(*bus_, std::move(name));
        driver_->Initialize(options);
        return *driver_;
    }

    // Handlers must outlive the driver (it keeps pointers to them).
    const transport::MessageHandlerWrapper& Handler(const transport::TransportInfo& info, Received* rx,
                                                    std::function<void()> extra = {})
    {
        transport::MessageHandlerWrapper h;
        h.info = info;
        h.callback = [rx, extra](transport::MessageFrame& frame, std::function<void()>&& release, const auto*) {
            transport::CheckMsg(frame);
            {
                std::lock_guard<std::mutex> lock(rx->mu);
                if (frame.info.msg_type == kIntType) {
                    rx->ints.push_back(static_cast<const IntMsg*>(frame.msg_ptr)->value);
                } else {
                    rx->blobs.push_back(static_cast<const BlobMsg*>(frame.msg_ptr)->data);
                }
                rx->driver = std::string(frame.ctx_ref.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER));
                rx->origin = std::string(frame.ctx_ref.GetMetaValue("origin"));
            }
            if (extra) {
                extra();
            }
            rx->calls.fetch_add(1);
            release();
        };
        handlers_.push_back(std::move(h));
        return handlers_.back();
    }

    bool HasSubscribers(const std::string& url)
    {
        auto lease = bus_->TryAcquireOperation();
        auto* pub = bus_->GetPublisher(lease, url);
        return pub != nullptr && pub->HasSubscribers();
    }

    ShmPublisher* Publisher(const std::string& url)
    {
        auto lease = bus_->TryAcquireOperation();
        return bus_->GetPublisher(lease, url);
    }

    void SendInt(const transport::TransportInfo& info, int32_t value)
    {
        IntMsg msg{value};
        auto ctx = PubContext(); // ContextRef does not own the context
        transport::MessageFrame frame{.info = info, .msg_ptr = &msg, .ctx_ref = ctx};
        driver_->Send(frame);
    }

    void SendBlob(const transport::TransportInfo& info, const std::string& data)
    {
        BlobMsg msg{data};
        auto ctx = PubContext();
        transport::MessageFrame frame{.info = info, .msg_ptr = &msg, .ctx_ref = ctx};
        driver_->Send(frame);
    }

    std::deque<transport::MessageHandlerWrapper> handlers_;
    std::unique_ptr<ShmBus> bus_;
    std::unique_ptr<ShmTransportDriver> driver_;
};

inline transport::SendTypeWrapper SendType(const transport::TransportInfo& info)
{
    transport::SendTypeWrapper w;
    w.info = info;
    return w;
}

// ============================================================ retained loans

struct RetainedProbe {
    std::mutex mu;
    std::vector<uint64_t> values;
    std::vector<std::function<void()>> releases;

    size_t Count()
    {
        std::lock_guard<std::mutex> lock(mu);
        return values.size();
    }
    void ReleaseOne()
    {
        std::function<void()> r;
        {
            std::lock_guard<std::mutex> lock(mu);
            r = std::move(releases.front());
            releases.erase(releases.begin());
        }
        r();
    }
    void ReleaseAll()
    {
        while (true) {
            {
                std::lock_guard<std::mutex> lock(mu);
                if (releases.empty()) {
                    return;
                }
            }
            ReleaseOne();
        }
    }
};

inline transport::LoanedMessageHandlerWrapper RetainedWrapper(const transport::TransportInfo& info,
                                                              RetainedProbe* probe)
{
    transport::LoanedMessageHandlerWrapper w;
    w.info = info;
    w.callback = [probe](const ibmw_transport_context_base_t*, const void* p, size_t, std::function<void()>&& release) {
        uint64_t v;
        std::copy_n(static_cast<const char*>(p), sizeof(v), reinterpret_cast<char*>(&v));
        std::lock_guard<std::mutex> lock(probe->mu);
        probe->values.push_back(v);
        probe->releases.push_back(std::move(release));
    };
    return w;
}

inline void PublishPod(ShmTransportDriver& d, const transport::TransportInfo& info, uint64_t value)
{
    transport::LoanedSampleHandle h;
    ASSERT_TRUE(d.LoanSample(info, sizeof(value), transport::LoanMode::kPodOnly, nullptr, h));
    std::copy_n(reinterpret_cast<const char*>(&value), sizeof(value), static_cast<char*>(h.user_payload_ptr));
    d.PublishLoaned(h);
}

} // namespace ibmw::extensions::shm_extension::test
