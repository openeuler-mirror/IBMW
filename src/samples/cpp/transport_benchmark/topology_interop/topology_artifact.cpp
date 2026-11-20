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

#include "topology_artifact.h"
#include <fstream>
#include <sstream>
namespace ibmw::topology {
bool Parse(const std::string& s, uint64_t* out)
{
    auto p = s.rfind(')');
    if (p == std::string::npos) {
        return false;
    }
    std::istringstream in(s.substr(p + 1));
    std::string x;
    for (int i = 3; i <= 22; i++) {
        if (!(in >> x)) {
            return false;
        }
    }
    try {
        *out = std::stoull(x);
        return *out != 0;
    } catch (...) {
        return false;
    }
}
bool ReadSelfStartTicks(uint64_t* ticks)
{
    std::ifstream f("/proc/self/stat");
    std::string s;
    return std::getline(f, s) && Parse(s, ticks);
}
namespace {
// JSON escape of a newline, carriage return or tab; nullptr for any other byte.
const char* ControlEscape(unsigned char c)
{
    switch (c) {
        case '\n':
            return "\\n";
        case '\r':
            return "\\r";
        case '\t':
            return "\\t";
        default:
            return nullptr;
    }
}
} // namespace
std::string Json(const std::string& value)
{
    std::string r = "\"";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') {
            r += '\\';
            r += c;
            continue;
        }
        if (const char* escaped = ControlEscape(c)) {
            r += escaped;
            continue;
        }
        r += char(c);
    }
    return r + '"';
}
bool WriteArtifact(std::ostream& out, const std::vector<Record>& rs, const std::string& runId, const std::string& lane,
                   const std::string& role, const std::string& sinkId, uint64_t pid, uint64_t ticks,
                   const std::string& topic, bool complete)
{
    if (!out || runId.empty() || lane.empty() || role.empty() || pid == 0 || ticks == 0) {
        return false;
    }
    for (auto& r : rs) {
        if (!r.origin_send_ns || r.receive_ns < r.origin_send_ns) {
            return false;
        }
        out << "{\"schema\":\"" << kSchema << "\",\"kind\":\"record\",\"run_id\":" << Json(runId);
        out << ",\"lane\":" << Json(lane) << ",\"role\":" << Json(role) << ",\"sink_id\":" << Json(sinkId);
        out << ",\"pid\":" << pid << ",\"start_ticks\":" << ticks << ",\"seq\":" << r.seq;
        out << ",\"origin_send_ns\":" << r.origin_send_ns << ",\"relay_receive_ns\":" << r.relay_receive_ns;
        out << ",\"receive_ns\":" << r.receive_ns << ",\"latency_ns\":" << r.receive_ns - r.origin_send_ns;
        out << ",\"topic\":" << Json(topic) << ",\"type\":\"" << kType << "\",\"payload_bytes\":4096,\"valid\":true}\n";
    }
    out << "{\"schema\":\"" << kSchema << "\",\"kind\":\"completion\",\"run_id\":" << Json(runId);
    out << ",\"lane\":" << Json(lane) << ",\"role\":" << Json(role) << ",\"sink_id\":" << Json(sinkId);
    out << ",\"pid\":" << pid << ",\"start_ticks\":" << ticks << ",\"record_count\":" << rs.size();
    out << ",\"topic\":" << Json(topic) << ",\"type\":\"" << kType;
    out << "\",\"payload_bytes\":4096,\"complete\":" << (complete ? "true" : "false") << "}\n";
    out.flush();
    return bool(out);
}
} // namespace ibmw::topology
