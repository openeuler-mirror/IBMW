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

// Entry of the EXT tests built as a shared object for the OHOS test HAP
// (IBMW_BUILD_SHM_EXT_HAP_CHECK): a native child process of the HAP calls it
// in place of gtest's main, because HAP processes cannot exec files.
#include <dlfcn.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <stdexcept>
#include <typeinfo>

extern "C" __attribute__((visibility("default"))) int ShmExtHapRunTests(int argc, char** argv)
{
    // The typeinfo copies this library is bound to: libc++_shared.so's, see
    // shm_ext_hap.cpp.
    auto owner = [](const void* addr) {
        Dl_info info{};
        return dladdr(addr, &info) != 0 && info.dli_fname != nullptr ? info.dli_fname : "unresolved";
    };
    std::printf("HAP_ABI test typeid(std::exception)=%s typeid(std::runtime_error)=%s\n",
                owner(&typeid(std::exception)), owner(&typeid(std::runtime_error)));
    std::fflush(stdout);
    ::testing::InitGoogleMock(&argc, argv);
    return RUN_ALL_TESTS();
}
