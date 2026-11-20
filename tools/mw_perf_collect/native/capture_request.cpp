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

#include "capture_request.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>
#include <unistd.h>

namespace mw_perf_capture {
bool g_protocol_v2 = false;
std::string g_trust_registration_id;
std::string g_trust_registration_sha;

namespace {
constexpr std::string_view kV2Role = "exact_anchor";
constexpr std::string_view kV2Capability = "dds.ordinary.nonplain.single_driver.sync_callback";
constexpr std::string_view kV2Workload = "dds.ordinary.nonplain.single_driver.sync_callback";
constexpr std::string_view kV2Contract = "mw_perf.p0a_contract.v8";
constexpr std::string_view kV2ContractSha = "c8f76997156ecd6e608f0d5d4a0d756d3e5748e8b21c67895936ee004a614575";
constexpr size_t MAX_IDENTIFIER_CHARS = 128;
constexpr size_t MAX_ENV_NAME_CHARS = 128;
constexpr size_t MAX_ENV_ENTRIES = 128;
constexpr size_t MAX_ENV_BYTES = 65536;
constexpr size_t MAX_CONTRACT_STRING_CHARS = 4096;
constexpr size_t MAX_COMMAND_ARGS = 4096;
constexpr size_t MAX_COMMAND_BYTES = 1024 * 1024;
constexpr uint64_t MAX_TIMEOUT_MS = 86400000;
constexpr uint64_t MAX_PHASE_TIMEOUT_MS = 300000;
constexpr size_t RUNTIME_IMAGE_FIELDS = 5;
constexpr size_t IMAGE_FIELD_SOURCE = 2;
constexpr size_t IMAGE_FIELD_PATH = 3;
constexpr size_t IMAGE_FIELD_SHA = 4;
constexpr size_t V2_RUNTIME_IMAGE_COUNT = 5;
constexpr size_t JSON_UNICODE_ESCAPE_DIGITS = 4;
} // namespace

char* WriteDigits(char* out, uint64_t v, size_t digits, unsigned base)
{
    static constexpr std::string_view DIGIT_CHARS = "0123456789abcdef";
    for (size_t i = digits; i > 0; --i) {
        out[i - 1] = DIGIT_CHARS[v % base];
        v /= base;
    }
    return out + digits;
}

bool Expired(Deadline deadline)
{
    return std::chrono::steady_clock::now() >= deadline;
}

std::string Hash(const std::string& s)
{
    Sha256 h;
    h.Add(s.data(), s.size());
    return h.Final();
}
bool WriteAll(int fd, const void* data, size_t n, Deadline deadline)
{
    auto* p = static_cast<const char*>(data);
    while (n) {
        if (Expired(deadline)) {
            errno = ETIMEDOUT;
            return false;
        }
        ssize_t z = write(fd, p, n);
        if (z < 0 && errno == EINTR) {
            continue;
        }
        if (z <= 0) {
            return false;
        }
        p += z;
        n -= size_t(z);
    }
    return true;
}
std::string HashFd(int fd, bool* ok, std::string* bytes, Deadline deadline)
{
    Sha256 h;
    char b[65536];
    if (lseek(fd, 0, SEEK_SET) < 0) {
        *ok = false;
        return {};
    }
    for (;;) {
        if (Expired(deadline)) {
            errno = ETIMEDOUT;
            *ok = false;
            return {};
        }
        ssize_t n = read(fd, b, sizeof b);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            *ok = false;
            return {};
        }
        if (!n) {
            break;
        }
        h.Add(b, size_t(n));
        if (bytes) {
            bytes->append(b, size_t(n));
        }
    }
    *ok = true;
    return h.Final();
}
namespace {
// Appends c to a JSON string body, escaping quotes, backslashes and control characters.
void AppendEscaped(std::string& o, unsigned char c)
{
    if (c == '\"' || c == '\\') {
        o += '\\';
        o += char(c);
        return;
    }
    switch (c) {
        case '\n':
            o += "\\n";
            return;
        case '\r':
            o += "\\r";
            return;
        case '\t':
            o += "\\t";
            return;
        default:
            break;
    }
    if (c < 0x20) {
        char b[JSON_UNICODE_ESCAPE_DIGITS];
        static_cast<void>(WriteDigits(b, c, JSON_UNICODE_ESCAPE_DIGITS, HEX_BASE));
        o += "\\u";
        o.append(b, JSON_UNICODE_ESCAPE_DIGITS);
        return;
    }
    o += char(c);
}
} // namespace

std::string J(std::string_view s)
{
    std::string o = "\"";
    for (unsigned char c : s) {
        AppendEscaped(o, c);
    }
    return o + '\"';
}
bool ParseU64(const std::string& s, uint64_t* out)
{
    if (s.empty() || s[0] == '-') {
        return false;
    }
    char* e = nullptr;
    errno = 0;
    auto v = strtoull(s.c_str(), &e, 10);
    if (errno || *e) {
        return false;
    }
    *out = v;
    return true;
}
void Reason(std::vector<std::string>* r, const std::string& s)
{
    if (std::find(r->begin(), r->end(), s) == r->end()) {
        r->push_back(s);
    }
}
std::string RuntimeImagesJson(const std::vector<RuntimeImage>& images)
{
    std::ostringstream o;
    o << '[';
    for (size_t i = 0; i < images.size(); ++i) {
        if (i) {
            o << ',';
        }
        o << "{\"name\":" << J(images[i].name) << ",\"path\":" << J(images[i].path);
        o << ",\"role\":" << J(images[i].role);
        o << ",\"sha256\":" << J(images[i].sha) << ",\"source\":" << J(images[i].source) << '}';
    }
    o << ']';
    return o.str();
}
namespace {
bool Ascii(const std::string& s, size_t maximum)
{
    return !s.empty() && s.size() <= maximum &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
}
bool SafeId(const std::string& s)
{
    if (!Ascii(s, MAX_IDENTIFIER_CHARS)) {
        return false;
    }
    for (unsigned char c : s) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == ':' || c == '-')) {
            return false;
        }
    }
    return true;
}
bool Hex64(const std::string& s)
{
    return s.size() == SHA256_DIGEST_HEX_CHARS &&
           std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
bool EnvName(const std::string& s)
{
    if (!Ascii(s, MAX_ENV_NAME_CHARS) || (!isalpha(static_cast<unsigned char>(s[0])) && s[0] != '_')) {
        return false;
    }
    return std::all_of(s.begin() + 1, s.end(), [](unsigned char c) { return isalnum(c) || c == '_'; });
}
struct StringOption {
    std::string_view name;
    std::string Request::*field;
};
constexpr std::array<StringOption, 17> STRING_OPTIONS{{{"--run-root", &Request::root},
                                                       {"--run-id", &Request::run},
                                                       {"--capability-id", &Request::cap},
                                                       {"--path-id", &Request::path},
                                                       {"--request-challenge", &Request::challenge},
                                                       {"--topology-generation", &Request::gen},
                                                       {"--topology-sha256", &Request::topo},
                                                       {"--trace-mode", &Request::mode},
                                                       {"--protocol", &Request::protocol},
                                                       {"--role", &Request::role},
                                                       {"--campaign-id", &Request::campaign},
                                                       {"--fault", &Request::fault},
                                                       {"--contract-id", &Request::contract},
                                                       {"--contract-sha256", &Request::contractSha},
                                                       {"--trust-registration-id", &Request::trustRegistration},
                                                       {"--trust-registration-sha256", &Request::trustRegistrationSha},
                                                       {"--workload-id", &Request::workload}}};

struct TimeoutOption {
    std::string_view name;
    uint64_t Request::*field;
    uint64_t maximum;
    std::string_view error;
};
constexpr std::array<TimeoutOption, 3> TIMEOUT_OPTIONS{
    {{"--timeout-ms", &Request::timeout, MAX_TIMEOUT_MS, "invalid_timeout"},
     {"--ready-timeout-ms", &Request::readyTimeout, MAX_PHASE_TIMEOUT_MS, "invalid_ready_timeout"},
     {"--completion-timeout-ms", &Request::completionTimeout, MAX_PHASE_TIMEOUT_MS, "invalid_completion_timeout"}}};

constexpr std::array<std::string_view, 11> V2_ONLY_OPTIONS{"--role",
                                                           "--campaign-id",
                                                           "--fault",
                                                           "--contract-id",
                                                           "--contract-sha256",
                                                           "--workload-id",
                                                           "--ready-timeout-ms",
                                                           "--completion-timeout-ms",
                                                           "--runtime-image",
                                                           "--trust-registration-id",
                                                           "--trust-registration-sha256"};

// Looks ahead for --protocol so that v2-only options can be rejected in v1 requests.
std::string DeclaredProtocol(int argc, char** argv)
{
    std::string declaredProtocol;
    int optionIndex = 1;
    while (optionIndex < argc) {
        const std::string option = argv[optionIndex++];
        if (option == "--") {
            break;
        }
        if (option == "--protocol" && optionIndex < argc) {
            declaredProtocol = argv[optionIndex];
        }
        if (option == "--env" || option.rfind("--", 0) == 0) {
            ++optionIndex; // skip the option value
        }
    }
    return declaredProtocol;
}

// Parses "role|name|source|path|sha256" and appends the image to the request.
bool ParseRuntimeImage(const std::string& v, Request* r, std::string* why)
{
    std::array<std::string, RUNTIME_IMAGE_FIELDS> parts{};
    size_t begin = 0;
    for (size_t n = 0; n < parts.size(); ++n) {
        size_t end = v.find('|', begin);
        if (n + 1 == parts.size()) {
            end = std::string::npos;
        }
        if (end == std::string::npos && n + 1 != parts.size()) {
            *why = "invalid_runtime_image";
            return false;
        }
        parts[n] = v.substr(begin, end == std::string::npos ? end : end - begin);
        begin = end == std::string::npos ? v.size() : end + 1;
    }
    if (!SafeId(parts[0]) || !SafeId(parts[1]) ||
        (parts[IMAGE_FIELD_SOURCE] != "exe" && parts[IMAGE_FIELD_SOURCE] != "maps") ||
        parts[IMAGE_FIELD_PATH].empty() || !Hex64(parts[IMAGE_FIELD_SHA])) {
        *why = "invalid_runtime_image";
        return false;
    }
    r->images.push_back(
        {parts[0], parts[1], parts[IMAGE_FIELD_SOURCE], parts[IMAGE_FIELD_PATH], parts[IMAGE_FIELD_SHA], -1, {}});
    return true;
}

// Stores the value of one named option; false with *why set if the option is unknown or the value invalid.
bool ApplyOption(const std::string& a, const std::string& v, Request* r, std::string* why)
{
    for (const auto& option : STRING_OPTIONS) {
        if (a == option.name) {
            r->*option.field = v;
            return true;
        }
    }
    for (const auto& option : TIMEOUT_OPTIONS) {
        if (a != option.name) {
            continue;
        }
        uint64_t& value = r->*option.field;
        if (!ParseU64(v, &value) || value < 1 || value > option.maximum) {
            *why = option.error;
            return false;
        }
        return true;
    }
    if (a == "--exact-required") {
        if (v != "true" && v != "false") {
            *why = "invalid_exact_required";
            return false;
        }
        r->exact = v == "true";
        return true;
    }
    if (a == "--runtime-image") {
        return ParseRuntimeImage(v, r, why);
    }
    *why = "unknown_option";
    return false;
}

// Appends one argument of the child command, enforcing the command size limits.
bool AppendCommandArgument(const std::string& a, size_t* bytes, Request* r, std::string* why)
{
    *bytes += a.size() + 1;
    if (r->argv.size() >= MAX_COMMAND_ARGS || *bytes > MAX_COMMAND_BYTES) {
        *why = "invalid_command_size";
        return false;
    }
    r->argv.push_back(a);
    return true;
}

// Rejects v2-only options outside v2 and non-ASCII values, then applies the option.
bool ApplyCheckedOption(const std::string& a, const std::string& v, const std::string& declaredProtocol, Request* r,
                        std::string* why)
{
    const bool v2Only = std::find(V2_ONLY_OPTIONS.begin(), V2_ONLY_OPTIONS.end(), a) != V2_ONLY_OPTIONS.end();
    if (v2Only && declaredProtocol != "v2") {
        *why = "unknown_option";
        return false;
    }
    if (!Ascii(v, MAX_CONTRACT_STRING_CHARS)) {
        *why = "invalid_contract_string";
        return false;
    }
    return ApplyOption(a, v, r, why);
}

// Appends the variable name following --env at argv[*i].
bool AppendEnvName(int argc, char** argv, int* i, Request* r, std::string* why)
{
    if (*i == argc || !Ascii(argv[*i], MAX_CONTRACT_STRING_CHARS)) {
        *why = "missing_env_name";
        return false;
    }
    r->env.push_back(argv[(*i)++]);
    return true;
}

// Checks that a is "--name" followed by a value and, except --runtime-image, not repeated.
bool CheckOptionName(const std::string& a, bool hasValue, std::set<std::string>* seen, std::string* why)
{
    if (a.rfind("--", 0) != 0 || !hasValue) {
        *why = "invalid_arguments";
        return false;
    }
    if (a != "--runtime-image" && !seen->insert(a).second) {
        *why = "duplicate_option";
        return false;
    }
    return true;
}

// Reads the options and the command after "--"; false with *why set at the first invalid argument.
bool ParseArguments(int argc, char** argv, const std::string& declaredProtocol, Request* r, std::string* why)
{
    std::set<std::string> seen;
    bool command = false;
    size_t bytes = 0;
    int i = 1;
    while (i < argc) {
        std::string a = argv[i++];
        if (!Ascii(a, MAX_CONTRACT_STRING_CHARS)) {
            *why = "invalid_contract_string";
            return false;
        }
        if (command) {
            if (!AppendCommandArgument(a, &bytes, r, why)) {
                return false;
            }
            continue;
        }
        if (a == "--") {
            command = true;
            continue;
        }
        if (a == "--env") {
            if (!AppendEnvName(argc, argv, &i, r, why)) {
                return false;
            }
            continue;
        }
        if (!CheckOptionName(a, i != argc, &seen, why)) {
            return false;
        }
        std::string v = argv[i++];
        if (!ApplyCheckedOption(a, v, declaredProtocol, r, why)) {
            return false;
        }
    }
    if (!command || r->argv.empty()) {
        *why = "missing_command";
        return false;
    }
    return true;
}

// Checks the fields every protocol version requires.
bool ValidateRequest(const Request& r, std::string* why)
{
    if (!SafeId(r.run) || !SafeId(r.cap) || !SafeId(r.path) || !SafeId(r.gen)) {
        *why = "invalid_identifier";
        return false;
    }
    if (!Hex64(r.topo)) {
        *why = "invalid_topology_hash";
        return false;
    }
    if (!Hex64(r.challenge)) {
        *why = "invalid_request_challenge";
        return false;
    }
    if (r.mode != "off" && r.mode != "sampled" && r.mode != "full") {
        *why = "invalid_trace_mode";
        return false;
    }
    if (r.timeout == 0) {
        *why = "missing_timeout";
        return false;
    }
    if (r.exact && r.mode != "full") {
        *why = "exact_requires_full_trace";
        return false;
    }
    if (!r.protocol.empty() && r.protocol != "v1" && r.protocol != "v2") {
        *why = "invalid_protocol";
        return false;
    }
    return true;
}

bool V2BindingMismatch(const Request& r)
{
    return r.role != kV2Role || !SafeId(r.campaign) || r.fault != "none" || r.cap != kV2Capability ||
           r.contract != kV2Contract || r.contractSha != kV2ContractSha || r.workload != kV2Workload ||
           !SafeId(r.trustRegistration) || !Hex64(r.trustRegistrationSha) ||
           r.images.size() != V2_RUNTIME_IMAGE_COUNT || !r.exact || r.mode != "full";
}

// Checks the v2 contract binding and runtime image layout, and records the trust registration.
bool ValidateV2(const Request& r, std::string* why)
{
    if (V2BindingMismatch(r)) {
        *why = r.role != kV2Role ? "unsupported_role"
                                 : (r.fault != "none" ? "unsupported_fault_role" : "v2_contract_binding_mismatch");
        return false;
    }
    std::set<std::string> imageKeys;
    for (const auto& image : r.images) {
        if (!imageKeys.insert(image.role + "|" + image.name).second) {
            *why = "runtime_image_collision";
            return false;
        }
    }
    const std::array<std::pair<std::string_view, std::string_view>, 5> layout{
        {{"sut", "exe"}, {"extension", "maps"}, {"fastdds", "maps"}, {"fastcdr", "maps"}, {"cpp_runtime", "maps"}}};
    if (!std::equal(r.images.begin(), r.images.end(), layout.begin(),
                    [](const RuntimeImage& image, const auto& expected) {
                        return image.role == expected.first && image.source == expected.second;
                    })) {
        *why = "runtime_image_order_mismatch";
        return false;
    }
    g_trust_registration_id = r.trustRegistration;
    g_trust_registration_sha = r.trustRegistrationSha;
    if (r.images[0].path != r.argv[0]) {
        *why = "runtime_executable_path_mismatch";
        return false;
    }
    return true;
}

// Replaces the env allowlist by validated NAME=value assignments.
bool ResolveEnv(Request* r, std::string* why)
{
    if (r->env.size() > MAX_ENV_ENTRIES) {
        *why = "invalid_env_allowlist";
        return false;
    }
    std::set<std::string> names;
    size_t envBytes = 0;
    // v1 names the variables to pass; their values are read once here, so the
    // canonical request and the child see exactly the validated values.
    std::vector<std::string> assignments;
    for (const auto& n : r->env) {
        const size_t equal = n.find('=');
        const std::string name = g_protocol_v2 && equal != std::string::npos ? n.substr(0, equal) : n;
        const char* v =
            g_protocol_v2 ? (equal == std::string::npos ? nullptr : n.c_str() + equal + 1) : getenv(n.c_str());
        if (!EnvName(name) || name.rfind("MW_PERF_", 0) == 0 || name.rfind("IBMW_", 0) == 0 ||
            !names.insert(name).second || v == nullptr || !Ascii(v, MAX_CONTRACT_STRING_CHARS) ||
            (envBytes += name.size() + strlen(v) + 1) > MAX_ENV_BYTES) {
            *why = "invalid_env_allowlist";
            return false;
        }
        assignments.push_back(name + "=" + v);
    }
    r->env = std::move(assignments);
    return true;
}

void WriteStringArray(std::ostringstream& o, const std::vector<std::string>& items)
{
    o << '[';
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) {
            o << ',';
        }
        o << J(items[i]);
    }
    o << ']';
}
} // namespace

bool Parse(int argc, char** argv, Request* r, std::string* why)
{
    const std::string declaredProtocol = DeclaredProtocol(argc, argv);
    if (!ParseArguments(argc, argv, declaredProtocol, r, why) || !ValidateRequest(*r, why)) {
        return false;
    }
    g_protocol_v2 = r->protocol == "v2";
    if (g_protocol_v2 && !ValidateV2(*r, why)) {
        return false;
    }
    return ResolveEnv(r, why);
}
std::string CanonicalRequest(const Request& r)
{
    std::ostringstream o;
    o << "{\"argv\":";
    WriteStringArray(o, r.argv);
    if (g_protocol_v2) {
        o << ",\"campaign_id\":" << J(r.campaign);
    }
    o << ",\"capability_id\":" << J(r.cap);
    if (g_protocol_v2) {
        o << ",\"capture_role\":" << J(r.role) << ",\"completion_timeout_ms\":" << r.completionTimeout;
    }
    o << ",\"env\":";
    WriteStringArray(o, r.env);
    o << ",\"exact_required\":" << (r.exact ? "true" : "false");
    if (g_protocol_v2) {
        o << ",\"fault\":" << J(r.fault);
    }
    o << ",\"path_id\":" << J(r.path);
    if (g_protocol_v2) {
        o << ",\"protocol\":\"mw_perf.ohos_remote_capture.request.v2\"";
        o << ",\"ready_timeout_ms\":" << r.readyTimeout << ",\"registration_contract\":{\"id\":" << J(r.contract);
        o << ",\"sha256\":" << J(r.contractSha) << '}';
    }
    o << ",\"request_challenge\":" << J(r.challenge) << ",\"run_id\":" << J(r.run) << ",\"run_root\":" << J(r.root);
    if (g_protocol_v2) {
        o << ",\"runtime_images\":" << RuntimeImagesJson(r.images);
    }
    o << ",\"timeout_ms\":" << r.timeout << ",\"topology_generation\":" << J(r.gen);
    o << ",\"topology_sha256\":" << J(r.topo) << ",\"trace_mode\":" << J(r.mode);
    if (g_protocol_v2) {
        o << ",\"trust_registration\":{\"id\":" << J(r.trustRegistration);
        o << ",\"sha256\":" << J(r.trustRegistrationSha) << "},\"workload_id\":" << J(r.workload);
    }
    o << '}';
    return o.str();
}

} // namespace mw_perf_capture
