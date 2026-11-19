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

#include <memory>
#include <string>
#include <unordered_map>

#include "base/string_util.h"

#include <boost/asio.hpp>

#include "net_ext/global.h"

namespace ibmw::extensions::net_extension {

template <typename EndPointType>
class MsgHandleCatalog : public std::enable_shared_from_this<MsgHandleCatalog<EndPointType>> {
public:
    using MsgHandleFunc = std::function<void(const std::shared_ptr<boost::asio::streambuf>&)>;
    using ServerMsgHandleFunc =
        std::function<void(const EndPointType&, const std::shared_ptr<boost::asio::streambuf>&)>;

    MsgHandleCatalog() = default;
    ~MsgHandleCatalog() = default;

    MsgHandleCatalog(const MsgHandleCatalog&) = delete;
    MsgHandleCatalog& operator=(const MsgHandleCatalog&) = delete;

    // The returned function keeps the catalog alive: the server owning it decides
    // how long messages can arrive. The catalog must be held by a shared_ptr.
    ServerMsgHandleFunc GetMsgHandleFunc() const
    {
        return [self = this->shared_from_this()](const auto& ep, const auto& buf) { self->HandleServerMsg(ep, buf); };
    }

    template <typename... Args>
        requires std::constructible_from<MsgHandleFunc, Args...>
    void RegisterMsgHandle(std::string_view uri, Args&&... args)
    {
        msg_handle_map_.emplace(uri, std::forward<Args>(args)...);
    }

    void Shutdown()
    {
        if (std::atomic_exchange(&shutdown_flag_, true)) {
            return;
        }
    }

private:
    // Every message comes from a peer: at most one log per site and interval.
    static constexpr uint64_t kPeerLogIntervalMs = 1000;

    void HandleServerMsg(const EndPointType& ep, const std::shared_ptr<boost::asio::streambuf>& buf) const
    {
        if (shutdown_flag_.load()) [[unlikely]] {
            return;
        }

        // 1 byte uri len : n byte uri : buf.len-1-n byte data
        try {
            const void* buf_data = buf->data().data();
            size_t buf_size = buf->size();

            if (buf_size <= 1) [[unlikely]] {
                MW_WARN_INTERVAL(kPeerLogIntervalMs, "Invalid msg, buf size: {}", buf_size);
                return;
            }

            uint8_t uri_size = static_cast<const uint8_t*>(buf_data)[0];
            if (buf_size <= static_cast<size_t>(uri_size) + 1) [[unlikely]] {
                MW_WARN_INTERVAL(kPeerLogIntervalMs, "Invalid msg, buf size: {}, uri size: {}", buf_size, uri_size);
                return;
            }

            std::string_view uri = std::string_view(static_cast<const char*>(buf_data) + 1, uri_size);
            auto finditr = msg_handle_map_.find(uri);
            if (finditr == msg_handle_map_.end()) [[unlikely]] {
                MW_WARN_INTERVAL(kPeerLogIntervalMs, "Unregisted uri: {}", uri);
                return;
            }

            finditr->second(buf);

        } catch (const std::exception& e) {
            MW_ERROR_INTERVAL(kPeerLogIntervalMs, "Handle msg failed, {}", e.what());
            return;
        }
    }

private:
    std::atomic_bool shutdown_flag_ = false;

    std::unordered_map<std::string, MsgHandleFunc, ibmw::common::util::StringHash, std::equal_to<>> msg_handle_map_;
};

} // namespace ibmw::extensions::net_extension
