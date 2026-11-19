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

#include "grpc_ext/http2/server_session.h"

#include <nghttp2/nghttp2.h>

#include <string>

#include "grpc_ext/global.h" // IWYU pragma: keep
#include "grpc_ext/http2/http2.h"
#include "grpc_ext/http2/request.h"
#include "grpc_ext/http2/response.h" // IWYU pragma: keep
#include "base/deferred.h"
#include "base/url_parser.h"

namespace ibmw::extensions::grpc_extension::http2 {
// The following source code is from trpc-cpp.
// Copied and modified from
// https://github.com/trpc-group/trpc-cpp/blob/v1.2.0/trpc/codec/grpc/http2/server_session.cc

namespace {

int OnBeginHeadersCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData);

int OnHeaderCallback(nghttp2_session* session, const nghttp2_frame* frame, const uint8_t* name, size_t nameLen,
                     const uint8_t* value, size_t valueLen, uint8_t flags, void* userData);

int OnFrameRecvCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData);

int OnDataChunkRecvCallback(nghttp2_session* session, uint8_t flags, int32_t streamId, const uint8_t* data, size_t len,
                            void* userData);

int OnStreamCloseCallback(nghttp2_session* session, int32_t streamId, uint32_t errorCode, void* userData);

int OnFrameNotSendCallback(nghttp2_session* session, const nghttp2_frame* frame, int32_t errorCode, void* userData);

// Data source of a response: the body, then the trailers if any.
ssize_t ReadResponseBody(nghttp2_session* session, int32_t streamId, uint8_t* buf, size_t length, uint32_t* dataFlags,
                         nghttp2_data_source* source, void* userData)
{
    const auto* stream = static_cast<Stream*>(source->ptr);
    auto& body = stream->GetResponse()->GetMutableBody();
    auto readableSize = body.GetReadableSize();
    if (readableSize == 0) {
        *dataFlags |= NGHTTP2_DATA_FLAG_EOF;

        const auto& trailers = stream->GetResponse()->GetTrailers();
        if (!trailers.empty()) {
            *dataFlags |= NGHTTP2_DATA_FLAG_NO_END_STREAM;
            auto* serverSession = static_cast<ServerSession*>(userData);
            auto submitOk = serverSession->SubmitTrailer(streamId, trailers);
            if (submitOk != 0) {
                MW_ERROR("nghttp2_submit_trailer failed: {}, {}", submitOk, nghttp2_strerror(submitOk));
                return NGHTTP2_ERR_CALLBACK_FAILURE;
            }
        }

        return 0;
    }

    size_t bytesToRead = std::min(length, readableSize);
    body.Read(buf, bytesToRead);
    body.Consume(bytesToRead);
    return static_cast<ssize_t>(bytesToRead);
}

} // namespace

int ServerSession::InitSession(Http2Settings settings)
{
    settings_ = settings;
    nghttp2_session_callbacks* callbacks = nullptr;
    auto newOk = nghttp2_session_callbacks_new(&callbacks);
    if (newOk != 0) {
        MW_ERROR("nghttp2_session_callbacks_new failed: {}", newOk);
        return -1;
    }

    auto callbacksDeferDeleter = common::util::Deferred([callbacks]() { nghttp2_session_callbacks_del(callbacks); });

    nghttp2_session_callbacks_set_on_begin_headers_callback(callbacks, OnBeginHeadersCallback);
    nghttp2_session_callbacks_set_on_header_callback(callbacks, OnHeaderCallback);
    nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, OnFrameRecvCallback);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks, OnDataChunkRecvCallback);
    nghttp2_session_callbacks_set_on_stream_close_callback(callbacks, OnStreamCloseCallback);
    nghttp2_session_callbacks_set_on_frame_not_send_callback(callbacks, OnFrameNotSendCallback);

    newOk = nghttp2_session_server_new(&session_, callbacks, this);
    if (newOk != 0) {
        MW_ERROR("nghttp2_session_server_new failed: {}", newOk);
        return -1;
    }

    auto submitOk = SubmitSettings(settings);
    if (!submitOk) {
        return -1;
    }

    return 0;
}

int ServerSession::SubmitResponse(const ResponsePtr& responsePtr)
{
    auto streamId = responsePtr->GetStreamId();
    auto stream = FindStream(streamId);
    if (!stream) {
        return -1;
    }

    stream->SetResponse(responsePtr);

    const auto& headers = responsePtr->GetHeaders();

    std::vector<nghttp2_nv> nva;
    nva.reserve(headers.size() + 1);
    auto statusStr = std::to_string(static_cast<uint32_t>(responsePtr->GetHttpStatus()));
    nva.emplace_back(nghttp2_nv{
        .name = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(kHeaderNameStatus.data())),
        .value = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(statusStr.data())),
        .namelen = kHeaderNameStatus.size(),
        .valuelen = statusStr.size(),
        .flags = NGHTTP2_NV_FLAG_NO_COPY_NAME,
    });
    for (const auto& [name, value] : headers) {
        nva.emplace_back(nghttp2_nv{
            .name = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(name.data())),
            .value = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(value.data())),
            .namelen = name.size(),
            .valuelen = value.size(),
            .flags = NGHTTP2_NV_FLAG_NO_COPY_NAME | NGHTTP2_NV_FLAG_NO_COPY_VALUE,
        });
    }

    nghttp2_data_provider contentProvider{};
    contentProvider.source.ptr = stream.get();
    contentProvider.read_callback = ReadResponseBody;

    auto submitOk = nghttp2_submit_response(session_, streamId, nva.data(), nva.size(), &contentProvider);
    if (submitOk != 0) {
        MW_ERROR("nghttp2_submit_response failed: {}", submitOk);
        return -1;
    }

    return 0;
}

int ServerSession::ParseRecvMessage(std::string_view in)
{
    if (!good_client_magic_) [[unlikely]] {
        return HandleClientMagic(in);
    }

    return Session::ParseRecvMessage(in);
}

int ServerSession::SubmitSettings(Http2Settings settings)
{
    std::vector<nghttp2_settings_entry> entries{
        {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, settings.max_concurrent_streams},
        {NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, settings.initial_window_size},
    };

    auto submitOk = nghttp2_submit_settings(session_, NGHTTP2_FLAG_NONE, entries.data(), entries.size());
    if (submitOk != 0) {
        MW_ERROR("nghttp2_submit_settings failed: {}", submitOk);
        return -1;
    }

    auto setOk = nghttp2_session_set_local_window_size(session_, NGHTTP2_FLAG_NONE, 0,
                                                       static_cast<int32_t>(settings.initial_window_size));
    if (setOk != 0) {
        MW_ERROR("nghttp2_session_set_local_window_size failed: {}", setOk);
        return -1;
    }

    return 0;
}

int ServerSession::HandleClientMagic(std::string_view in)
{
    if (in.empty()) {
        return -1;
    }

    if (in.size() < NGHTTP2_CLIENT_MAGIC_LEN) {
        return 0;
    }

    if (!in.starts_with(NGHTTP2_CLIENT_MAGIC)) {
        return -1;
    }

    auto parseOk = Session::ParseRecvMessage(in);
    if (parseOk != 0) {
        return -1;
    }

    good_client_magic_ = true;
    return 0;
}

void ServerSession::OnFullRequest(const RequestPtr& requestPtr)
{
    full_request_list_.push_front(requestPtr);
}

std::forward_list<RequestPtr> ServerSession::GetFullRequestList()
{
    full_request_list_.reverse(); // OnFullRequest pushes to the front
    return std::move(full_request_list_);
}

// Nghttp2 callbacks which will be called by nghttp2_session_mem_recv
namespace {

int OnBeginHeadersCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData)
{
    MW_TRACE("stream begin headers, stream_id: {}", frame->hd.stream_id);
    if (frame->hd.type != NGHTTP2_HEADERS || frame->headers.cat != NGHTTP2_HCAT_REQUEST) {
        return 0;
    }

    auto* serverSession = static_cast<ServerSession*>(userData);
    auto request = std::make_shared<Request>();
    request->SetStreamId(frame->hd.stream_id);
    auto stream = serverSession->CreateStream();
    stream->SetStreamId(frame->hd.stream_id);
    stream->SetSession(serverSession);
    stream->SetRequest(request);
    serverSession->AddStream(std::move(stream));
    return 0;
}

// Sets a pseudo-header on the request's method or url, or adds a header.
void ApplyRequestHeader(Request& request, std::string_view nameView, std::string_view valueView)
{
    auto& url = request.GetMutableUrl();
    const size_t nameLen = nameView.size();
    if (nameLen == kHeaderNameMethod.size() && nameView == kHeaderNameMethod) {
        request.SetMethod(valueView);
        return;
    }
    if (nameLen == kHeaderNamePath.size() && nameView == kHeaderNamePath) {
        url.path = valueView;
        return;
    }
    if (nameLen == kHeaderNameScheme.size() && nameView == kHeaderNameScheme) {
        url.protocol = valueView;
        return;
    }
    if (nameLen == kHeaderNameHost.size() && nameView == kHeaderNameHost) {
        url.host = valueView;
        return;
    }
    if (nameLen == kHeaderNameAuthority.size() && nameView == kHeaderNameAuthority) {
        if (url.host.empty()) {
            url.host = valueView;
        }
        return;
    }
    request.AddHeader(nameView, valueView);
}

int OnHeaderCallback(nghttp2_session* session, const nghttp2_frame* frame, const uint8_t* name, size_t nameLen,
                     const uint8_t* value, size_t valueLen, uint8_t flags, void* userData)
{
    MW_TRACE("stream on header, stream id: {}, name: {}, value: {}", frame->hd.stream_id,
             std::string_view(reinterpret_cast<const char*>(name), nameLen),
             LoggableHeaderValue(std::string_view(reinterpret_cast<const char*>(name), nameLen),
                                 std::string_view(reinterpret_cast<const char*>(value), valueLen)));
    if (frame->hd.type != NGHTTP2_HEADERS || frame->headers.cat != NGHTTP2_HCAT_REQUEST) {
        return 0;
    }

    auto* serverSession = static_cast<ServerSession*>(userData);
    auto stream = serverSession->FindStream(frame->hd.stream_id);
    if (!stream) {
        return 0;
    }

    std::string_view nameView(reinterpret_cast<const char*>(name), nameLen);
    std::string_view valueView(reinterpret_cast<const char*>(value), valueLen);
    ApplyRequestHeader(*stream->GetRequest(), nameView, valueView);

    return 0;
}

int OnFrameRecvCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData)
{
    MW_TRACE("stream recv frame, stream id: {}", frame->hd.stream_id);
    auto* serverSession = static_cast<ServerSession*>(userData);
    auto stream = serverSession->FindStream(frame->hd.stream_id);
    if (!stream) {
        return 0;
    }

    switch (frame->hd.type) {
        case NGHTTP2_DATA:
        case NGHTTP2_HEADERS:
            // END_STREAM on the last DATA frame, on request HEADERS without a body
            // or on trailers completes the request.
            if (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) {
                serverSession->OnFullRequest(stream->GetRequest());
                MW_TRACE("stream recv frame, stream id: {}, OnFullRequest", frame->hd.stream_id);
            }
            break;
        case NGHTTP2_RST_STREAM:
            // The stream is released in OnStreamCloseCallback, which nghttp2 calls
            // after RST_STREAM.
            MW_TRACE("stream recv frame, stream id: {}, RST_STREAM", frame->hd.stream_id);
            break;
        default:
            MW_TRACE("stream recv frame, stream id: {}, type: {}", frame->hd.stream_id, frame->hd.type);
            break;
    }

    return 0;
}

int OnDataChunkRecvCallback(nghttp2_session* session, uint8_t flags, int32_t streamId, const uint8_t* data, size_t len,
                            void* userData)
{
    MW_TRACE("stream recv data chunk, stream id: {}, chunk size: {}", streamId, len);
    auto* serverSession = static_cast<ServerSession*>(userData);
    auto stream = serverSession->FindStream(streamId);
    if (!stream) {
        return 0;
    }

    const auto& request = stream->GetRequest();
    if (len > serverSession->MaxRequestBodySize() - request->GetBody().GetReadableSize()) [[unlikely]] {
        // EXT-002: refuse the stream and drop what it buffered; later frames of
        // the stream find no stream and are ignored.
        MW_WARN("Request body of stream {} exceeds {} bytes, stream reset.", streamId,
                serverSession->MaxRequestBodySize());
        serverSession->SubmitReset(streamId, NGHTTP2_ENHANCE_YOUR_CALM);
        serverSession->RemoveStream(streamId);
        return 0;
    }
    request->Write(data, len);

    return 0;
}

int OnStreamCloseCallback(nghttp2_session* session, int32_t streamId, uint32_t errorCode, void* userData)
{
    MW_TRACE("stream close, stream id: {}", streamId);
    auto* serverSession = static_cast<ServerSession*>(userData);
    serverSession->RemoveStream(streamId);
    return 0;
}

int OnFrameNotSendCallback(nghttp2_session* session, const nghttp2_frame* frame, int32_t errorCode, void* userData)
{
    MW_ERROR("stream not send frame, stream id: {}, frame type: {}, error: {}, {}", frame->hd.stream_id, frame->hd.type,
             errorCode, nghttp2_strerror(errorCode));
    return 0;
}

} // namespace
// End of source code from trpc-cpp.

} // namespace ibmw::extensions::grpc_extension::http2
