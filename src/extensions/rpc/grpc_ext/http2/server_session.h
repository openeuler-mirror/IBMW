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

#include <forward_list>

#include "grpc_ext/http2/session.h"

namespace ibmw::extensions::grpc_extension::http2 {
// The following source code is from trpc-cpp.
// Copied and modified from
// https://github.com/trpc-group/trpc-cpp/blob/v1.2.0/trpc/codec/grpc/http2/server_session.h

class ServerSession : public Session {
public:
    int InitSession(Http2Settings settings) override;

    int SubmitResponse(const ResponsePtr& response_ptr) override;

    int ParseRecvMessage(std::string_view in) override;

    void OnFullRequest(const RequestPtr& request_ptr);
    [[nodiscard]] size_t MaxRequestBodySize() const { return settings_.max_request_body_size; }
    // In the order the requests completed.
    [[nodiscard]] std::forward_list<RequestPtr> GetFullRequestList();

private:
    int SubmitSettings(Http2Settings settings);

    int HandleClientMagic(std::string_view in);

private:
    bool good_client_magic_ = false;

    std::forward_list<RequestPtr> full_request_list_;
};
// End of source code from trpc-cpp.

} // namespace ibmw::extensions::grpc_extension::http2
