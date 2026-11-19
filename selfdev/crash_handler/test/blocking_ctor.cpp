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

// Test-only library for CH-33: its constructor runs with the dynamic
// loader's lock held (dlopen), reports that it started on the fd named by
// IBMW_CRASH_TEST_CTOR_FD, then never returns.

#include <unistd.h>

#include <cstdlib>

__attribute__((constructor)) static void BlockInConstructor()
{
    const char* fd = std::getenv("IBMW_CRASH_TEST_CTOR_FD");
    if (fd != nullptr) {
        const char c = 1;
        ssize_t r = write(std::atoi(fd), &c, 1);
        (void)r;
    }
    for (;;) {
        pause();
    }
}
