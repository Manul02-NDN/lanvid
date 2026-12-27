// LanVid / ChronoOS Sovereign Diagnostics Flight Recorder Inspector CLI
// Copyright (c) 2026 LanVid Project Contributors
// SPDX-License-Identifier: MIT
//
// Inspects raw .lvring binary mmap files, single-node .lvdiag JSON snapshots,
// and multi-node studio_bundle.lvdiag JSON bundles.
// Flags:
//   --summary           Human-readable summary (default)
//   --json              Normalized JSON output
//   --verify-sanitized  Verify 0 private LAN IPs, 0 local user paths, 0 tokens (exit 0 only if clean)

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "lanvid/lv_diag_flight_recorder.h"

namespace {

const char* domain_name(uint16_t d) noexcept {
    switch (d) {
        case LV_DIAG_DOM_AUDIO_RT:   return "AUDIO_RT";
        case LV_DIAG_DOM_MATRIX:     return "MATRIX";
        case LV_DIAG_DOM_CFAB:       return "CFAB";
        case LV_DIAG_DOM_TALLY:      return "TALLY";
        case LV_DIAG_DOM_VIDEO_RX:   return "VIDEO_RX";
        case LV_DIAG_DOM_VIDEO_TX:   return "VIDEO_TX";
        case LV_DIAG_DOM_CHRONOSYNC: return "CHRONOSYNC";
        case LV_DIAG_DOM_GPU:        return "GPU";
        case LV_DIAG_DOM_UI:         return "UI";
        case LV_DIAG_DOM_CRASH:      return "CRASH";
        default:                     return "NONE";
    }
}

const char* event_name(uint16_t e) noexcept {
    switch (e) {
        case LV_DIAG_EVT_XRUN:           return "XRUN";
        case LV_DIAG_EVT_ASRC_DRIFT:     return "ASRC_DRIFT";
        case LV_DIAG_EVT_LOOP_GUARD:     return "LOOP_GUARD";
        case LV_DIAG_EVT_TALLY_CHANGE:   return "TALLY_CHANGE";
        case LV_DIAG_EVT_TALLY_WATCHDOG: return "TALLY_WATCHDOG";
        case LV_DIAG_EVT_SYNC_HORIZON:   return "SYNC_HORIZON";
        case LV_DIAG_EVT_GPU_STALL:      return "GPU_STALL";
        case LV_DIAG_EVT_UI_FREEZE:      return "UI_FREEZE";
        case LV_DIAG_EVT_UDP_DROP:       return "UDP_DROP";
        case LV_DIAG_EVT_CRASH_SIGNAL:   return "CRASH_SIGNAL";
        case LV_DIAG_EVT_CLOCK_STEP:     return "CLOCK_STEP";
        case LV_DIAG_EVT_SHM_ATTACH:     return "SHM_ATTACH";
        case LV_DIAG_EVT_MATRIX_SWAP:    return "MATRIX_SWAP";
        case LV_DIAG_EVT_LIFECYCLE:      return "LIFECYCLE";
        default:                         return "NONE";
    }
}

const char* counter_name(uint32_t c) noexcept {
    switch (c) {
        case LV_DIAG_CTR_AUDIO_XRUNS:          return "audio_xruns";
        case LV_DIAG_CTR_AUDIO_FRAMES:         return "audio_frames";
        case LV_DIAG_CTR_ASRC_ADJUSTS:         return "asrc_adjusts";
        case LV_DIAG_CTR_LOOP_GUARD_TRIPS:     return "loop_guard_trips";
        case LV_DIAG_CTR_MATRIX_SWAPS:         return "matrix_swaps";
        case LV_DIAG_CTR_CFAB_PKTS_RX:         return "cfab_pkts_rx";
        case LV_DIAG_CTR_CFAB_PKTS_TX:         return "cfab_pkts_tx";
        case LV_DIAG_CTR_CFAB_DROPS:           return "cfab_drops";
        case LV_DIAG_CTR_TALLY_CHANGES:        return "tally_changes";
        case LV_DIAG_CTR_TALLY_WATCHDOGS:      return "tally_watchdogs";
        case LV_DIAG_CTR_VIDEO_FRAMES_RX:      return "video_frames_rx";
        case LV_DIAG_CTR_VIDEO_FRAMES_TX:      return "video_frames_tx";
        case LV_DIAG_CTR_VIDEO_DROPS:          return "video_drops";
        case LV_DIAG_CTR_UDP_DROPS:            return "udp_drops";
        case LV_DIAG_CTR_GPU_STALLS:           return "gpu_stalls";
        case LV_DIAG_CTR_UI_FREEZES:           return "ui_freezes";
        case LV_DIAG_CTR_SYNC_HORIZON_UPDATES: return "sync_horizon_updates";
        case LV_DIAG_CTR_CRASHES:              return "crashes";
        case LV_DIAG_CTR_EVENTS_RECORDED:      return "events_recorded";
        default:                               return "custom";
    }
}

void append_json_escaped(std::string& out, const char* s, size_t max_len) {
    out.push_back('"');
    if (s) {
        for (size_t i = 0; i < max_len && s[i] != '\0'; ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            switch (c) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b";  break;
                case '\f': out += "\\f";  break;
                case '\n': out += "\\n";  break;
                case '\r': out += "\\r";  break;
                case '\t': out += "\\t";  break;
                default:
                    if (c < 0x20u) {
                        char hex[8]{};
                        std::snprintf(hex, sizeof(hex), "\\u%04x", unsigned(c));
                        out += hex;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
    }
    out.push_back('"');
}

bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

bool is_private_ipv4_at(const std::string& s, size_t pos, std::string& matched) {
    if (pos > 0 && (is_digit(s[pos - 1]) || s[pos - 1] == '.')) return false;
    size_t p = pos;
    int octets[4]{};
    for (int k = 0; k < 4; ++k) {
        if (p >= s.size() || !is_digit(s[p])) return false;
        int val = 0;
        int digits = 0;
        while (p < s.size() && is_digit(s[p]) && digits < 3) {
            val = val * 10 + (s[p] - '0');
            ++p;
            ++digits;
        }
        if (digits == 0 || val > 255) return false;
        if (p < s.size() && is_digit(s[p])) return false;
        octets[k] = val;
        if (k < 3) {
            if (p >= s.size() || s[p] != '.') return false;
            ++p;
        }
    }
    if (p < s.size() && (is_digit(s[p]) || s[p] == '.')) return false;
    const bool priv = (octets[0] == 10) ||
                      (octets[0] == 192 && octets[1] == 168) ||
                      (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31);
    if (!priv) return false;
    matched = s.substr(pos, p - pos);
    return true;
}

bool find_icase(const std::string& hay, const char* needle, size_t start_pos, size_t& found_pos) {
    const size_t nlen = std::strlen(needle);
    if (nlen == 0 || hay.size() < nlen) return false;
    for (size_t i = start_pos; i + nlen <= hay.size(); ++i) {
        size_t j = 0;
        while (j < nlen &&
               std::tolower(static_cast<unsigned char>(hay[i + j])) ==
                   std::tolower(static_cast<unsigned char>(needle[j]))) {
            ++j;
        }
        if (j == nlen) {
            found_pos = i;
            return true;
        }
    }
    return false;
}

std::vector<std::string> scan_privacy_violations(const std::string& text) {
    std::vector<std::string> findings;

    // 1. RFC1918 Private LAN IPs (10.x.x.x, 192.168.x.x, 172.16-31.x.x)
    for (size_t i = 0; i < text.size(); ++i) {
        if (is_digit(text[i])) {
            std::string ip;
            if (is_private_ipv4_at(text, i, ip)) {
                findings.push_back("private_lan_ip:" + ip);
                i += ip.size();
            }
        }
    }

    // 2. Local user paths
    static const char* const kPathPatterns[] = {
        "c:\\users\\", "c:/users/", "c:\\\\users\\\\", "/users/", "/home/"
    };
    for (const char* pat : kPathPatterns) {
        size_t pos = 0;
        if (find_icase(text, pat, 0, pos)) {
            findings.push_back(std::string("local_user_path:") + pat);
        }
    }

    // 3. Auth / API tokens & secrets
    static const char* const kTokenPatterns[] = {
        "bearer ", "ghp_", "github_pat_", "aiza", "sk-", "password=", "secret="
    };
    for (const char* pat : kTokenPatterns) {
        size_t pos = 0;
        if (find_icase(text, pat, 0, pos)) {
            findings.push_back(std::string("token_or_secret:") + pat);
        }
    }

    return findings;
}

std::string lvring_to_json(const LvDiagMmapFile& f) {
    std::string out;
    out.reserve(8192);
    char tmp[256]{};
    out += "{\n";
    std::snprintf(tmp, sizeof(tmp), "  \"format_version\": %u,\n", f.header.version);
    out += tmp;
    out += "  \"source_type\": \"lvring\",\n";
    out += "  \"app\": { \"name\": ";
    append_json_escaped(out, f.header.app_name, sizeof(f.header.app_name));
    out += ", \"version\": ";
    append_json_escaped(out, f.header.app_version, sizeof(f.header.app_version));
    std::snprintf(tmp, sizeof(tmp), ", \"pid\": %llu },\n",
                  static_cast<unsigned long long>(f.header.process_id));
    out += tmp;
    out += "  \"hardware\": { \"os_cpu_summary\": ";
    append_json_escaped(out, f.header.os_cpu_summary, sizeof(f.header.os_cpu_summary));
    out += " },\n";
    std::snprintf(tmp, sizeof(tmp),
                  "  \"crash\": { \"code\": %llu, \"pc\": %llu, \"thread_id\": %llu },\n",
                  static_cast<unsigned long long>(f.header.crash_code),
                  static_cast<unsigned long long>(f.header.crash_pc),
                  static_cast<unsigned long long>(f.header.crash_thread_id));
    out += tmp;
    std::snprintf(tmp, sizeof(tmp),
                  "  \"ui\": { \"freeze_count\": %llu, \"last_heartbeat_ns\": %llu },\n",
                  static_cast<unsigned long long>(f.header.ui_freeze_count),
                  static_cast<unsigned long long>(f.header.ui_last_heartbeat_ns));
    out += tmp;
    out += "  \"counters\": {";
    bool first = true;
    for (uint32_t i = 0; i < LV_DIAG_COUNTERS_COUNT; ++i) {
        if (i < LV_DIAG_CTR_NAMED_COUNT || f.counters.values[i] != 0ULL) {
            std::snprintf(tmp, sizeof(tmp), "%s \"c%u\": %llu", first ? "" : ",", i,
                          static_cast<unsigned long long>(f.counters.values[i]));
            out += tmp;
            first = false;
        }
    }
    out += " },\n  \"events\": [\n";
    const uint64_t total_seq = f.header.write_seq;
    const uint64_t start_seq = (total_seq > LV_DIAG_RING_CAPACITY) ? (total_seq - LV_DIAG_RING_CAPACITY) : 0ULL;
    bool efirst = true;
    for (uint64_t s = start_seq; s < total_seq; ++s) {
        const LvDiagRecord& r = f.ring[s & LV_DIAG_RING_MASK];
        if (!efirst) out += ",\n";
        std::snprintf(tmp, sizeof(tmp),
                      "    {\"seq\":%llu,\"ns\":%llu,\"sid\":%u,\"dom\":%u,\"evt\":%u,\"a0\":%lld,\"a1\":%lld}",
                      static_cast<unsigned long long>(s),
                      static_cast<unsigned long long>(r.mono_ns),
                      static_cast<unsigned int>(r.thread_or_stream_id),
                      static_cast<unsigned int>(r.domain_id),
                      static_cast<unsigned int>(r.event_id),
                      static_cast<long long>(r.arg0),
                      static_cast<long long>(r.arg1));
        out += tmp;
        efirst = false;
    }
    if (!efirst) out.push_back('\n');
    out += "  ]\n}\n";
    return out;
}

void print_lvring_summary(const LvDiagMmapFile& f) {
    std::printf("=== LanVid Flight Recorder (.lvring) ===\n");
    std::printf("App:       %.64s v%.32s (PID %llu)\n",
                f.header.app_name, f.header.app_version,
                static_cast<unsigned long long>(f.header.process_id));
    std::printf("Hardware:  %.128s\n", f.header.os_cpu_summary);
    std::printf("WriteSeq:  %llu (ring cap %u)\n",
                static_cast<unsigned long long>(f.header.write_seq), LV_DIAG_RING_CAPACITY);
    std::printf("Crash:     code=%llu pc=0x%llx tid=%llu\n",
                static_cast<unsigned long long>(f.header.crash_code),
                static_cast<unsigned long long>(f.header.crash_pc),
                static_cast<unsigned long long>(f.header.crash_thread_id));
    std::printf("UI Freeze: count=%llu\n",
                static_cast<unsigned long long>(f.header.ui_freeze_count));
    std::printf("Counters (non-zero):\n");
    bool any_ctr = false;
    for (uint32_t i = 0; i < LV_DIAG_COUNTERS_COUNT; ++i) {
        if (f.counters.values[i] != 0ULL) {
            std::printf("  c%u (%s) = %llu\n", i, counter_name(i),
                        static_cast<unsigned long long>(f.counters.values[i]));
            any_ctr = true;
        }
    }
    if (!any_ctr) std::printf("  (all zero)\n");

    const uint64_t total_seq = f.header.write_seq;
    const uint64_t start_seq = (total_seq > 16ULL) ? (total_seq - 16ULL) : 0ULL;
    std::printf("Recent Events (%llu..%llu):\n",
                static_cast<unsigned long long>(start_seq),
                static_cast<unsigned long long>(total_seq));
    for (uint64_t s = start_seq; s < total_seq; ++s) {
        const LvDiagRecord& r = f.ring[s & LV_DIAG_RING_MASK];
        std::printf("  #%llu ns=%llu sid=%u %s/%s a0=%lld a1=%lld\n",
                    static_cast<unsigned long long>(s),
                    static_cast<unsigned long long>(r.mono_ns),
                    static_cast<unsigned int>(r.thread_or_stream_id),
                    domain_name(r.domain_id),
                    event_name(r.event_id),
                    static_cast<long long>(r.arg0),
                    static_cast<long long>(r.arg1));
    }
}

std::string extract_json_string_field(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t p = json.find(needle);
    if (p == std::string::npos) return {};
    p = json.find(':', p + needle.size());
    if (p == std::string::npos) return {};
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != '"') return {};
    ++p;
    std::string out;
    while (p < json.size() && json[p] != '"') {
        if (json[p] == '\\' && p + 1 < json.size()) ++p;
        out.push_back(json[p++]);
    }
    return out;
}

size_t count_occurrences(const std::string& s, const char* sub) {
    const size_t n = std::strlen(sub);
    if (n == 0) return 0;
    size_t count = 0;
    size_t pos = 0;
    while ((pos = s.find(sub, pos)) != std::string::npos) {
        ++count;
        pos += n;
    }
    return count;
}

void print_json_summary(const std::string& json) {
    const bool is_bundle = (json.find("\"nodes\"") != std::string::npos) ||
                           (json.find("\"peers\"") != std::string::npos) ||
                           (json.find("\"studio_bundle\"") != std::string::npos);
    std::printf("=== LanVid Diagnostics %s ===\n", is_bundle ? "Studio Bundle (.lvdiag)" : "Snapshot (.lvdiag)");
    const std::string app_name = extract_json_string_field(json, "name");
    const std::string app_ver  = extract_json_string_field(json, "version");
    const std::string hw_os    = extract_json_string_field(json, "os_cpu_summary");
    if (!app_name.empty()) {
        std::printf("App:       %s v%s\n", app_name.c_str(), app_ver.c_str());
    }
    if (!hw_os.empty()) {
        std::printf("Hardware:  %s\n", hw_os.c_str());
    }
    std::printf("Bytes:     %zu\n", json.size());
    std::printf("Events:    ~%zu records\n", count_occurrences(json, "\"seq\":"));
    if (is_bundle) {
        std::printf("Nodes:     ~%zu embedded snapshots\n", count_occurrences(json, "\"format_version\""));
    }
}

void print_usage() {
    std::fprintf(stderr,
                 "Usage: lvdiag_inspect [--summary | --json | --verify-sanitized] <file.lvring | file.lvdiag>\n");
}

}  // namespace

int main(int argc, char** argv) {
    bool mode_summary = false;
    bool mode_json = false;
    bool mode_verify = false;
    std::string input_path;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--summary") {
            mode_summary = true;
        } else if (arg == "--json") {
            mode_json = true;
        } else if (arg == "--verify-sanitized") {
            mode_verify = true;
        } else if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "Unknown option: %s\n", arg.c_str());
            print_usage();
            return 2;
        } else {
            input_path = arg;
        }
    }

    if (input_path.empty()) {
        print_usage();
        return 2;
    }
    if (!mode_summary && !mode_json && !mode_verify) {
        mode_summary = true;
    }

    std::ifstream in(input_path, std::ios::binary);
    if (!in.is_open()) {
        std::fprintf(stderr, "Error: cannot open input file\n");
        return 1;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        std::fprintf(stderr, "Error: input file is empty\n");
        return 1;
    }

    bool is_lvring = false;
    LvDiagMmapFile ring_copy{};
    if (bytes.size() == sizeof(LvDiagMmapFile)) {
        std::memcpy(&ring_copy, bytes.data(), sizeof(LvDiagMmapFile));
        if (ring_copy.header.magic == LV_DIAG_MAGIC && ring_copy.header.version == LV_DIAG_VERSION) {
            is_lvring = true;
        }
    }

    std::string normalized_json;
    if (is_lvring) {
        normalized_json = lvring_to_json(ring_copy);
    } else {
        normalized_json.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const auto first_non_ws = normalized_json.find_first_not_of(" \t\r\n");
        if (first_non_ws == std::string::npos ||
            (normalized_json[first_non_ws] != '{' && normalized_json[first_non_ws] != '[')) {
            std::fprintf(stderr, "Error: unrecognized format (expected valid .lvring or .lvdiag JSON)\n");
            return 1;
        }
    }

    if (mode_summary) {
        if (is_lvring) print_lvring_summary(ring_copy);
        else print_json_summary(normalized_json);
    }
    if (mode_json) {
        std::fwrite(normalized_json.data(), 1, normalized_json.size(), stdout);
    }
    if (mode_verify) {
        const auto findings = scan_privacy_violations(normalized_json);
        if (findings.empty()) {
            std::printf("SANITIZED_OK (0 violations)\n");
            return 0;
        }
        std::fprintf(stderr, "SANITIZED_FAIL (%zu violations):\n", findings.size());
        for (const auto& f : findings) {
            std::fprintf(stderr, "  - %s\n", f.c_str());
        }
        return 3;
    }

    return 0;
}
