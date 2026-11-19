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

#include <dlfcn.h>

#include <cstdint>
#include <iostream>

namespace {
// Program name plus the library path.
constexpr int EXPECTED_ARGC = 2;
constexpr int USAGE_ERROR_EXIT_CODE = 2;
constexpr uint32_t EXPECTED_QUERY_ABI_VERSION = 2;
} // namespace

struct QueryV2 final {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t reserved;
    void* snapshot;
    void* request_seal;
};
static_assert(sizeof(QueryV2) == 32);

int main(int argc, char** argv)
{
    if (argc != EXPECTED_ARGC) {
        return USAGE_ERROR_EXIT_CODE;
    }
    void* library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        std::cerr << dlerror() << '\n';
        return 1;
    }
    using Query = const QueryV2* (*)() noexcept;
    const auto query = reinterpret_cast<Query>(dlsym(library, "ibmw_dds_comm_trace_query_v2"));
    const auto* api = query == nullptr ? nullptr : query();
    const bool valid = api != nullptr && api->abi_version == EXPECTED_QUERY_ABI_VERSION &&
                       api->struct_size == sizeof(*api) && api->reserved == 0;
    dlclose(library);
    return valid ? 0 : 1;
}
