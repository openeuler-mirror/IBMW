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

#include "grpc_ext/http2/client_session.h"

#include <nghttp2/nghttp2.h>

#include "grpc_ext/global.h" // IWYU pragma: keep
#include "grpc_ext/http2/http2.h"
#include "grpc_ext/http2/request.h"
#include "grpc_ext/http2/response.h"
#include "base/deferred.h"

namespace ibmw::extensions::grpc_extension::http2 {
// The following code is from trpc-cpp.
// Copied and modified from
// https://github.com/trpc-group/trpc-cpp/blob/v1.2.0/trpc/codec/grpc/http2/client_session.cc

namespace {
// :method, :path, :scheme and :authority precede the request headers.
constexpr size_t PSEUDO_HEADER_COUNT = 4;

int OnBeginHeadersCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData);

int OnHeaderCallback(nghttp2_session* session, const nghttp2_frame* frame, const uint8_t* name, size_t nameLen,
                     const uint8_t* value, size_t valueLen, uint8_t flags, void* userData);

int OnFrameRecvCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData);

int OnDataChunkRecvCallback(nghttp2_session* session, uint8_t flags, int32_t streamId, const uint8_t* data, size_t len,
                            void* userData);

int OnStreamCloseCallback(nghttp2_session* session, int32_t streamId, uint32_t errorCode, void* userData);

int OnFrameNotSendCallback(nghttp2_session* session, const nghttp2_frame* frame, int32_t errorCode, void* userData);
} // namespace

int ClientSession::InitSession(Http2Settings settings)
{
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

    newOk = nghttp2_session_client_new(&session_, callbacks, this);
    if (newOk != 0) {
        MW_ERROR("nghttp2_session_client_new failed: {}", newOk);
        return -1;
    }

    auto submitOk = SubmitSettings(settings);
    if (submitOk != 0) {
        return -1;
    }

    return 0;
}

int ClientSession::SubmitSettings(Http2Settings settings)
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

int ClientSession::SubmitRequest(const RequestPtr& requestPtr)
{
    std::vector<nghttp2_nv> nva;
    nva.reserve(requestPtr->GetHeaders().size() + PSEUDO_HEADER_COUNT);
    const auto& urlStruct = requestPtr->GetUrl();
    nva.emplace_back(CreatePairWithoutCopy(kHeaderNameMethod, requestPtr->GetMethod()));
    nva.emplace_back(CreatePairWithoutCopy(kHeaderNamePath, urlStruct.path));
    nva.emplace_back(CreatePairWithoutCopy(kHeaderNameScheme, urlStruct.protocol));
    nva.emplace_back(CreatePairWithoutCopy(kHeaderNameAuthority, urlStruct.host));
    for (const auto& [name, value] : requestPtr->GetHeaders()) {
        nva.emplace_back(CreatePairWithoutCopy(name, value));
    }

    StreamPtr streamPtr = std::make_shared<Stream>();

    nghttp2_data_provider dataProvider;
    dataProvider.source.ptr = streamPtr.get();
    dataProvider.read_callback = [](nghttp2_session* session, int32_t streamId, uint8_t* buf, size_t length,
                                    uint32_t* dataFlags, nghttp2_data_source* source, void* userData) -> ssize_t {
        auto* stream = static_cast<Stream*>(source->ptr);
        auto& body = stream->GetRequest()->GetMutableBody();
        auto readableSize = body.GetReadableSize();
        if (readableSize == 0) {
            *dataFlags |= NGHTTP2_DATA_FLAG_EOF;
            return 0;
        }

        size_t bytesToRead = std::min(length, readableSize);
        body.Read(buf, bytesToRead);
        body.Consume(bytesToRead);
        return static_cast<ssize_t>(bytesToRead);
    };

    auto streamId = nghttp2_submit_request(session_, nullptr, nva.data(), nva.size(), &dataProvider, nullptr);

    MW_TRACE("nghttp2_submit_request, stream_id: {}", streamId);

    if (streamId < 0) {
        MW_ERROR("nghttp2_submit_request failed: {}", streamId);
        return -1;
    }

    requestPtr->SetStreamId(streamId);

    auto responsePtr = std::make_shared<Response>();
    responsePtr->SetStreamId(streamId);

    streamPtr->SetStreamId(streamId);
    streamPtr->SetRequest(requestPtr);
    streamPtr->SetResponse(responsePtr);
    streamPtr->SetSession(this);

    AddStream(std::move(streamPtr));
    return 0;
}

void ClientSession::OnFullResponse(const ResponsePtr& responsePtr)
{
    full_response_list_.push_front(responsePtr);
}

std::forward_list<ResponsePtr> ClientSession::GetFullResponseList()
{
    return std::move(full_response_list_);
}

namespace {

int OnBeginHeadersCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData)
{
    MW_TRACE("stream begin headers, stream_id: {}", frame->hd.stream_id);
    return 0;
}

int OnHeaderCallback(nghttp2_session* session, const nghttp2_frame* frame, const uint8_t* name, size_t nameLen,
                     const uint8_t* value, size_t valueLen, uint8_t flags, void* userData)
{
    MW_TRACE("stream on header, stream id: {}, name: {}, value: {}", frame->hd.stream_id,
             std::string_view(reinterpret_cast<const char*>(name), nameLen),
             LoggableHeaderValue(std::string_view(reinterpret_cast<const char*>(name), nameLen),
                                 std::string_view(reinterpret_cast<const char*>(value), valueLen)));
    auto* clientSession = static_cast<ClientSession*>(userData);
    if (frame->hd.type == NGHTTP2_HEADERS) {
        auto stream = clientSession->FindStream(frame->hd.stream_id);
        if (!stream) {
            return 0;
        }
        auto response = stream->GetResponse();
        auto nameView = std::string_view(reinterpret_cast<const char*>(name), nameLen);
        auto valueView = std::string_view(reinterpret_cast<const char*>(value), valueLen);
        if (nameLen == kHeaderNameStatus.size() && nameView == kHeaderNameStatus) {
            response->SetHttpStatus(static_cast<HttpStatus>(std::stoi(std::string(valueView))));
        } else {
            // Attention: This is only suitable for grpc which must send trailers.
            if (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) {
                response->AddTrailer(nameView, valueView);
            } else {
                response->AddHeader(nameView, valueView);
            }
        }
    }

    return 0;
}

int OnFrameRecvCallback(nghttp2_session* session, const nghttp2_frame* frame, void* userData)
{
    MW_TRACE("stream recv frame, stream id: {}", frame->hd.stream_id);
    auto* clientSession = static_cast<ClientSession*>(userData);
    auto stream = clientSession->FindStream(frame->hd.stream_id);
    if (!stream) {
        return 0;
    }

    switch (frame->hd.type) {
        case NGHTTP2_DATA:
            if (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) {
                stream->SetResponseComplete();
                clientSession->OnFullResponse(stream->GetResponse());
                MW_TRACE("stream recv frame, stream id: {}, OnFullResponse", frame->hd.stream_id);
                break;
            }
            break;
        case NGHTTP2_HEADERS:
            if (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) {
                stream->SetResponseComplete();
                clientSession->OnFullResponse(stream->GetResponse());
                MW_TRACE("stream recv frame, stream id: {}, OnFullResponse", frame->hd.stream_id);
                break;
            }
            break;
    }

    return 0;
}

int OnDataChunkRecvCallback(nghttp2_session* session, uint8_t flags, int32_t streamId, const uint8_t* data, size_t len,
                            void* userData)
{
    MW_TRACE("stream recv data chunk, stream id: {}, len: {}", streamId, len);
    auto* clientSession = static_cast<ClientSession*>(userData);
    auto stream = clientSession->FindStream(streamId);
    if (!stream) {
        return 0;
    }
    auto response = stream->GetResponse();
    response->Write(data, len);
    return 0;
}

int OnStreamCloseCallback(nghttp2_session* session, int32_t streamId, uint32_t errorCode, void* userData)
{
    MW_TRACE("stream close, stream id: {}, error code: {}", streamId, errorCode);
    auto* clientSession = static_cast<ClientSession*>(userData);
    auto stream = clientSession->FindStream(streamId);
    if (!stream) {
        return 0;
    }
    // Closed without a complete response (e.g. RST_STREAM from the server):
    // hand over what was received, so that the call fails now (no grpc-status)
    // instead of waiting for its timeout.
    if (!stream->IsResponseComplete()) {
        MW_TRACE("stream closed before the response was complete, stream id: {}, error code: {}", streamId, errorCode);
        stream->SetResponseComplete();
        clientSession->OnFullResponse(stream->GetResponse());
    }
    clientSession->RemoveStream(streamId);
    return 0;
}

int OnFrameNotSendCallback(nghttp2_session* session, const nghttp2_frame* frame, int32_t errorCode, void* userData)
{
    MW_TRACE("stream not send frame, stream id: {}, error code: {}", frame->hd.stream_id, errorCode);
    return 0;
}

} // namespace
// End of source code from trpc-cpp.

} // namespace ibmw::extensions::grpc_extension::http2
