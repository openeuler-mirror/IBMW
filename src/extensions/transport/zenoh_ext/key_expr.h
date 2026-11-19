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

#include <string>
#include <string_view>

namespace ibmw::extensions::zenoh_extension {

// limit_domain is kept without surrounding '/', the form discovery and the
// record/topic tools use. "", "/" and "/robot/" normalize to "" and "robot".
inline std::string NormalizeLimitDomain(std::string_view domain)
{
    while (domain.starts_with('/')) {
        domain.remove_prefix(1);
    }
    while (domain.ends_with('/')) {
        domain.remove_suffix(1);
    }
    return std::string(domain);
}

// Suffix appended to transport/RPC key expressions; empty for the empty domain
// so keys never end with '/'.
inline std::string LimitDomainKeySuffix(std::string_view domain)
{
    return domain.empty() ? std::string() : "/" + std::string(domain);
}

} // namespace ibmw::extensions::zenoh_extension
