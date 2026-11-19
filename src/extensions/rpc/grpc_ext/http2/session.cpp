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

#include "grpc_ext/http2/session.h"

#include <queue>

#include <nghttp2/nghttp2.h>

#include "grpc_ext/global.h" // IWYU pragma: keep
#include "grpc_ext/http2/buffer.h"

namespace ibmw::extensions::grpc_extension::http2 {
// The following source code is from trpc-cpp.
// Copied and modified from
// https://github.com/trpc-group/trpc-cpp/blob/v1.2.0/trpc/codec/grpc/http2/session.cc

Session::~Session()
{
    if (session_) {
        nghttp2_session_del(session_);
        session_ = nullptr;
    }
}

StreamPtr Session::CreateStream()
{
    return std::make_shared<Stream>();
}

StreamPtr Session::FindStream(int32_t streamId)
{
    auto it = streams_.find(streamId);
    if (it == streams_.end()) {
        return nullptr;
    }
    return it->second;
}

void Session::AddStream(StreamPtr&& streamPtr)
{
    streams_.emplace(streamPtr->GetStreamId(), std::move(streamPtr));
}

void Session::RemoveStream(int32_t streamId)
{
    auto it = streams_.find(streamId);
    if (it != streams_.end()) {
        streams_.erase(it);
    }
}

int Session::SubmitHeader(int32_t streamId, const Headers& headers)
{
    auto stream = FindStream(streamId);
    if (!stream) {
        MW_ERROR("stream not found, stream id: {}", streamId);
        return -1;
    }

    std::vector<nghttp2_nv> nva;
    nva.reserve(headers.size());
    for (const auto& [name, value] : headers) {
        nva.push_back(nghttp2_nv{
            const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(name.data())),
            const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(value.data())),
            name.size(),
            value.size(),
            NGHTTP2_NV_FLAG_NO_COPY_NAME | NGHTTP2_NV_FLAG_NO_COPY_VALUE,
        });
    }

    auto submitOk =
        nghttp2_submit_headers(session_, NGHTTP2_FLAG_NONE, streamId, nullptr, nva.data(), nva.size(), nullptr);
    if (submitOk != 0) {
        MW_ERROR("nghttp2_submit_headers error: {}, {}", submitOk, nghttp2_strerror(submitOk));
        return -1;
    }
    return 0;
}

int Session::SubmitData(int32_t streamId, SimpleBuffer&& buffer)
{
    auto stream = FindStream(streamId);
    if (!stream) {
        MW_ERROR("stream not found, stream id: {}", streamId);
        return -1;
    }

    stream_data_queue_.push(std::move(buffer));

    nghttp2_data_provider dataProvider{};
    dataProvider.source.ptr = &stream_data_queue_;
    dataProvider.read_callback = [](nghttp2_session* session, int32_t streamId, uint8_t* buf, size_t len,
                                    uint32_t* dataFlags, nghttp2_data_source* source, void* userData) -> ssize_t {
        auto* streamDataQueue = static_cast<std::queue<SimpleBuffer>*>(source->ptr);
        if (streamDataQueue->empty()) {
            *dataFlags |= NGHTTP2_DATA_FLAG_EOF | NGHTTP2_DATA_FLAG_NO_END_STREAM;
            return 0;
        }

        auto& contentBuffer = streamDataQueue->front();
        auto contentBufferSize = contentBuffer.GetReadableSize();
        if (contentBufferSize == 0) {
            *dataFlags |= NGHTTP2_DATA_FLAG_EOF | NGHTTP2_DATA_FLAG_NO_END_STREAM;
            streamDataQueue->pop();
            return 0;
        }

        size_t bytesToSend = std::min(len, contentBufferSize);
        contentBuffer.Read(buf, bytesToSend);
        contentBuffer.Consume(bytesToSend);
        return static_cast<ssize_t>(bytesToSend);
    };

    auto submitOk = nghttp2_submit_data(session_, NGHTTP2_FLAG_NONE, streamId, &dataProvider);
    if (submitOk != 0) {
        MW_ERROR("nghttp2_submit_data error: {}, {}", submitOk, nghttp2_strerror(submitOk));
        return -1;
    }
    return 0;
}

int Session::SubmitTrailer(int32_t streamId, const Trailers& trailers)
{
    auto stream = FindStream(streamId);
    if (!stream) {
        MW_ERROR("stream not found, stream id: {}", streamId);
        return -1;
    }

    std::vector<nghttp2_nv> nva;
    nva.reserve(trailers.size());
    for (const auto& [name, value] : trailers) {
        nva.push_back(nghttp2_nv{
            const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(name.data())),
            const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(value.data())),
            name.size(),
            value.size(),
            NGHTTP2_NV_FLAG_NO_COPY_NAME | NGHTTP2_NV_FLAG_NO_COPY_VALUE,
        });
    }

    auto submitOk = nghttp2_submit_trailer(session_, streamId, nva.data(), nva.size());
    if (submitOk != 0) {
        MW_ERROR("nghttp2_submit_trailer error: {}, {}", submitOk, nghttp2_strerror(submitOk));
        return -1;
    }
    return 0;
}

int Session::SubmitReset(int32_t streamId, uint32_t errorCode)
{
    auto submitOk = nghttp2_submit_rst_stream(session_, NGHTTP2_FLAG_NONE, streamId, errorCode);
    if (submitOk != 0) {
        MW_ERROR("nghttp2_submit_rst_stream error: {}, {}", submitOk, nghttp2_strerror(submitOk));
        return -1;
    }
    return 0;
}

int Session::ParseRecvMessage(std::string_view in)
{
    const auto* data = reinterpret_cast<const uint8_t*>(in.data());
    auto len = in.size();

    size_t pos = 0;
    while (pos < len) {
        auto nread = nghttp2_session_mem_recv(session_, data + pos, len - pos);
        if (nread <= 0) {
            MW_DEBUG("nghttp2_session_mem_recv error: {}, {}", nread, nghttp2_strerror(nread));
            return -1;
        }
        pos += nread;
    }

    return 0;
}

int Session::GetSendMessage(SimpleBuffer& out)
{
    while (true) {
        const uint8_t* buffer = nullptr;
        ssize_t nwrite = nghttp2_session_mem_send(session_, &buffer);
        if (nwrite < 0) {
            MW_ERROR("nghttp2_session_mem_send error: {}, {}", nwrite, nghttp2_strerror(nwrite));
            return -1;
        }

        // EOF
        if (nwrite == 0) {
            return 0;
        }

        out.Write(buffer, nwrite);
    }

    return 0;
}
// End of source code from trpc-cpp.

} // namespace ibmw::extensions::grpc_extension::http2
