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

// Test-only fault injection. All other names use the real system resolver.
#include <chrono>
#include <cstring>
#include <thread>
#include <dlfcn.h>
#include <netdb.h>

extern "C" __attribute__((visibility("default"))) int getaddrinfo(const char* host, const char* service,
                                                                  const addrinfo* hints, addrinfo** result)
{
    if (host && std::strcmp(host, "slow-pr12.invalid") == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        return EAI_AGAIN;
    }
    if (host && std::strcmp(host, "budget-pr12.invalid") == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        host = "127.0.0.1";
    }
    const auto real = reinterpret_cast<decltype(&getaddrinfo)>(dlsym(RTLD_NEXT, "getaddrinfo"));
    return real ? real(host, service, hints, result) : EAI_SYSTEM;
}
