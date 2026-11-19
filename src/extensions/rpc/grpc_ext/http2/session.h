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

#include <nghttp2/nghttp2.h>
#include <memory>
#include <queue>
#include <unordered_map>

#include "grpc_ext/http2/buffer.h"
#include "grpc_ext/http2/header.h"

namespace ibmw::extensions::grpc_extension::http2 {
// The following source code is from trpc-cpp.
// Copied and modified from
// https://github.com/trpc-group/trpc-cpp/blob/v1.2.0/trpc/codec/grpc/http2/session.h

class Request;
using RequestPtr = std::shared_ptr<Request>;

class Response;
using ResponsePtr = std::shared_ptr<Response>;

class Session;
using SessionPtr = std::shared_ptr<Session>;

class Stream {
public:
    [[nodiscard]] int32_t GetStreamId() const { return stream_id_; }
    void SetStreamId(int32_t stream_id) { stream_id_ = stream_id; }

    void SetSession(Session* session) { session_ = session; }
    [[nodiscard]] Session* GetSession() const { return session_; }

    void SetRequest(const RequestPtr& request_ptr) { request_ptr_ = request_ptr; }
    [[nodiscard]] const RequestPtr& GetRequest() const { return request_ptr_; }
    RequestPtr GetMutableRequest() { return std::move(request_ptr_); }

    void SetResponse(const ResponsePtr& response_ptr) { response_ptr_ = response_ptr; }
    [[nodiscard]] const ResponsePtr& GetResponse() const { return response_ptr_; }
    ResponsePtr GetMutableResponse() { return std::move(response_ptr_); }

    // Client side: the response was handed over (end of stream received).
    void SetResponseComplete() { response_complete_ = true; }
    [[nodiscard]] bool IsResponseComplete() const { return response_complete_; }

private:
    int32_t stream_id_ = 0;
    bool response_complete_ = false;
    Session* session_ = nullptr;
    RequestPtr request_ptr_ = nullptr;
    ResponsePtr response_ptr_ = nullptr;
};
using StreamPtr = std::shared_ptr<Stream>;

class Session {
public:
    struct Http2Settings {
        uint32_t max_concurrent_streams = 100;
        uint32_t initial_window_size = (1U << 31) - 1;
        // Server only: a request whose body grows past this is reset
        // (ENHANCE_YOUR_CALM). A connection can buffer up to
        // max_concurrent_streams times this.
        size_t max_request_body_size = 16U << 20;
    };

public:
    virtual ~Session();

    virtual int InitSession(Http2Settings settings) = 0;

    virtual StreamPtr CreateStream();
    virtual StreamPtr FindStream(int32_t stream_id);
    virtual void AddStream(StreamPtr&& stream_ptr);
    virtual void RemoveStream(int32_t stream_id);

    virtual int SubmitRequest(const RequestPtr& request_ptr) { return -1; }
    virtual int SubmitResponse(const ResponsePtr& response_ptr) { return -1; }

    virtual int SubmitHeader(int32_t stream_id, const Headers& headers);
    virtual int SubmitData(int32_t stream_id, SimpleBuffer&& buffer);
    virtual int SubmitTrailer(int32_t stream_id, const Trailers& trailers);
    virtual int SubmitReset(int32_t stream_id, uint32_t error_code);

    virtual int ParseRecvMessage(std::string_view in);
    virtual int GetSendMessage(SimpleBuffer& out);

protected:
    Http2Settings settings_;
    nghttp2_session* session_ = nullptr;
    std::unordered_map<int32_t, StreamPtr> streams_;
    std::queue<SimpleBuffer> stream_data_queue_;
};
// End of source code from trpc-cpp.

} // namespace ibmw::extensions::grpc_extension::http2
