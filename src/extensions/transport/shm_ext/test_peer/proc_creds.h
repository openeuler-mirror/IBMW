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

// PrintProcCreds(out, bin) prints one line with the ids and capability sets of
// the calling process, read from /proc/self/status:
//   PROC_CREDS bin=<bin> uid=<r,e,s,fs> gid=<r,e,s,fs> groups=<g,...> CapInh=.. CapPrm=.. CapEff=.. CapAmb=..
// The OHOS device scripts run the test binaries under a lowered uid and check
// this line, i.e. what the process itself holds after exec, not what the
// launcher set up before it.
#pragma once

#include <cstdio>
#include <cstring>
#include <string>

#include <unistd.h>

namespace ibmw::extensions::shm_extension::test {

// Appends the fields of a /proc/self/status value to value. Fields are
// separated by tabs or spaces: they are joined with commas.
inline void AppendStatusFields(const char* fields, std::string& value)
{
    for (const char* p = fields; *p != '\0' && *p != '\n';) {
        const size_t gap = std::strspn(p, " \t");
        p += gap;
        const size_t len = std::strcspn(p, " \t\n");
        if (len == 0) {
            break;
        }
        if (!value.empty()) {
            value += ',';
        }
        value.append(p, len);
        p += len;
    }
}

// Appends the fields of a status line to values[i] when the line holds keys[i].
inline void ReadStatusLine(const char* line, const char* const * keys, std::string* values, int count)
{
    for (int i = 0; i < count; ++i) {
        const size_t k = std::strlen(keys[i]);
        if (std::strncmp(line, keys[i], k) != 0 || line[k] != ':') {
            continue;
        }
        AppendStatusFields(line + k + 1, values[i]);
    }
}

inline void PrintProcCreds(std::FILE* out, const char* bin)
{
    constexpr int kFieldCount = 7;
    constexpr size_t kStatusLineSize = 512;
    const char* keys[] = {"Uid", "Gid", "Groups", "CapInh", "CapPrm", "CapEff", "CapAmb"};
    const char* names[] = {"uid", "gid", "groups", "CapInh", "CapPrm", "CapEff", "CapAmb"};
    std::string values[kFieldCount];
    if (std::FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[kStatusLineSize];
        while (std::fgets(line, sizeof(line), f) != nullptr) {
            ReadStatusLine(line, keys, values, kFieldCount);
        }
        std::fclose(f);
    }
    std::string text = std::string("PROC_CREDS bin=") + bin;
    for (int i = 0; i < kFieldCount; ++i) {
        text += std::string(" ") + names[i] + "=" + values[i];
    }
    // One write(): stderr is unbuffered and shared with other output.
    text += '\n';
    std::fflush(out);
    (void)!::write(fileno(out), text.data(), text.size());
}

} // namespace ibmw::extensions::shm_extension::test
