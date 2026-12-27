#include "net/ullc_lvsp_control.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#include "net/video_discovery.hpp"
#include "lanvid/lv_diag_flight_recorder.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#if defined(_MSC_VER)
#pragma comment(lib, "iphlpapi.lib")
#endif
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <dns_sd.h>
#endif
#endif

namespace lv {

namespace {

#if defined(_WIN32)
using SockT = SOCKET;
constexpr SockT kBadSock = INVALID_SOCKET;
inline intptr_t to_raw(SockT s) noexcept {
    return (s == INVALID_SOCKET) ? intptr_t(-1) : static_cast<intptr_t>(s);
}
inline SockT from_raw(intptr_t r) noexcept {
    return (r < 0) ? INVALID_SOCKET : static_cast<SockT>(r);
}
inline void ensure_sockets_init() {
    static struct WsaInit {
        WsaInit() {
            WSADATA wd{};
            (void)::WSAStartup(MAKEWORD(2, 2), &wd);
        }
    } s_init;
    (void)s_init;
}
inline void close_sock(SockT s) noexcept {
    if (s != INVALID_SOCKET) {
        (void)::shutdown(s, SD_BOTH);
        (void)::closesocket(s);
    }
}
inline bool set_nonblocking(SockT s, bool nb) noexcept {
    u_long mode = nb ? 1ul : 0ul;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
}
inline bool sock_would_block() noexcept {
    const int e = ::WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
#else
using SockT = int;
constexpr SockT kBadSock = -1;
inline intptr_t to_raw(SockT s) noexcept { return static_cast<intptr_t>(s); }
inline SockT from_raw(intptr_t r) noexcept { return (r < 0) ? -1 : static_cast<SockT>(r); }
inline void ensure_sockets_init() noexcept {}
inline void close_sock(SockT s) noexcept {
    if (s >= 0) {
        (void)::shutdown(s, SHUT_RDWR);
        (void)::close(s);
    }
}
inline bool set_nonblocking(SockT s, bool nb) noexcept {
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(s, F_SETFL, nb ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK)) == 0;
}
inline bool sock_would_block() noexcept {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}
#endif

inline uint64_t steady_ms() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

inline void copy_cstr(char* dst, size_t cap, const char* src) noexcept {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    std::snprintf(dst, cap, "%s", src);
}

inline bool contains_icase(const char* hay, const char* needle) noexcept {
    if (!hay || !needle || !*needle) return false;
    const size_t nlen = std::strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0u;
        while (i < nlen && p[i] &&
               std::tolower(static_cast<unsigned char>(p[i])) ==
                   std::tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

// Wire framing: 8-byte header ("LVSP" + msg_type + version=1 + payload_len_le16)
constexpr uint32_t kLvspWireMagic          = 0x5053564Cu; // "LVSP"
constexpr uint8_t  kLvspWireVersion        = 1u;
constexpr uint8_t  kMsgUllcStart           = 0x51u;
constexpr uint8_t  kMsgUllcStartAck        = 0x52u;
constexpr uint8_t  kMsgUllcReconfig        = 0x53u;
constexpr uint8_t  kMsgUllcEpochInfo       = 0x54u;
constexpr uint8_t  kMsgUllcStop            = 0x55u;
constexpr uint8_t  kMsgCameraQuery         = 0x56u;
constexpr uint8_t  kMsgCameraInfo          = 0x57u;
constexpr uint8_t  kMsgUllcCameraCtrl      = 0x58u;
constexpr uint8_t  kMsgUllcCameraColorCtrl = 0x59u;
constexpr uint8_t  kMsgUllcPhysColorState  = 0x5Au;
constexpr uint8_t  kMsgUllcPhysColorQuery  = 0x5Bu;
// 0x5C..0x5D RESERVED for Wi-Fi/Router orchestration
constexpr uint8_t  kMsgTallyUpdate         = 0x5Eu;
constexpr uint8_t  kMsgDiagPullSnapshot    = 0x5Fu;
constexpr size_t   kLvspFrameHdrBytes      = 8u;
// Platform of the process running `UllcCamServer` (= the camera), advertised as TXT `os=`, in the UDP
// discovery reply (`os:<platform>|` before the name) and in `CameraInfo` bytes 168..183.
constexpr const char* camera_platform_name() noexcept {
#if defined(__APPLE__) && TARGET_OS_IPHONE
    return "ios";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__ANDROID__)
    return "android";
#elif defined(_WIN32)
    return "windows";
#else
    return "linux";
#endif
}
constexpr const char* kCamDiscOsTag         = "os:";
constexpr const char* kCamDiscProbePrefix  = "LVCAM_PRB|";
constexpr const char* kCamDiscRespPrefix   = "LVCAM_RSP|";

inline void w16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}
inline void w32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}
inline void w64(uint8_t* p, uint64_t v) noexcept {
    w32(p, static_cast<uint32_t>(v & 0xFFFFFFFFull));
    w32(p + 4u, static_cast<uint32_t>(v >> 32u));
}
inline uint16_t r16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(uint32_t(p[0]) | (uint32_t(p[1]) << 8u));
}
inline uint32_t r32(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8u) | (uint32_t(p[2]) << 16u) | (uint32_t(p[3]) << 24u);
}
inline uint64_t r64(const uint8_t* p) noexcept {
    return uint64_t(r32(p)) | (uint64_t(r32(p + 4u)) << 32u);
}
inline uint16_t r16_be(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((uint32_t(p[0]) << 8u) | uint32_t(p[1]));
}

void set_sock_nosigpipe_and_nodelay(SockT s) noexcept {
    int one = 1;
    (void)::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
#if defined(SO_NOSIGPIPE) && !defined(_WIN32)
    (void)::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

// FD_SETSIZE-safe single-socket readiness wait (uses poll() on POSIX so Android/iOS FDs >= 1024 never abort or spin).
bool wait_sock_ready(SockT s, bool for_write, int timeout_ms) noexcept {
    if (s == kBadSock) return false;
    const int tms = std::max(0, timeout_ms);
#if defined(_WIN32)
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{};
    tv.tv_sec  = static_cast<long>(tms / 1000);
    tv.tv_usec = static_cast<long>((tms % 1000) * 1000);
    return ::select(0, for_write ? nullptr : &fds, for_write ? &fds : nullptr, nullptr, &tv) > 0;
#else
    pollfd pfd{};
    pfd.fd     = s;
    pfd.events = for_write ? POLLOUT : POLLIN;
    const int rc = ::poll(&pfd, 1, tms);
    return rc > 0 && (pfd.revents & (for_write ? POLLOUT : (POLLIN | POLLHUP | POLLERR))) != 0;
#endif
}

bool send_all_timeout(SockT s, const uint8_t* data, size_t len, int timeout_ms) noexcept {
    size_t sent = 0u;
    const uint64_t dl = steady_ms() + static_cast<uint64_t>(std::max(20, timeout_ms));
    while (sent < len) {
        int flags = 0;
#if defined(MSG_NOSIGNAL) && !defined(_WIN32)
        flags |= MSG_NOSIGNAL;
#endif
        const auto n = ::send(s, reinterpret_cast<const char*>(data + sent),
                              static_cast<int>(len - sent), flags);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && sock_would_block()) {
            const uint64_t now = steady_ms();
            if (now >= dl) return false;
            if (!wait_sock_ready(s, true, static_cast<int>(dl - now))) return false;
            continue;
        }
        return false;
    }
    return true;
}

bool send_lvsp_frame(SockT s, uint8_t msg_type, const uint8_t* payload, uint16_t payload_len, int timeout_ms = 500) noexcept {
    std::vector<uint8_t> buf(kLvspFrameHdrBytes + payload_len);
    w32(buf.data(), kLvspWireMagic);
    buf[4] = msg_type;
    buf[5] = kLvspWireVersion;
    w16(buf.data() + 6u, payload_len);
    if (payload_len > 0u && payload) {
        std::memcpy(buf.data() + kLvspFrameHdrBytes, payload, payload_len);
    }
    return send_all_timeout(s, buf.data(), buf.size(), timeout_ms);
}

bool recv_lvsp_frame_blocking(SockT s, uint8_t& out_type, std::vector<uint8_t>& out_payload, int timeout_ms) {
    const uint64_t dl = steady_ms() + static_cast<uint64_t>(std::max(20, timeout_ms));
    uint8_t hdr[kLvspFrameHdrBytes]{};
    size_t got = 0u;
    while (got < kLvspFrameHdrBytes) {
        const uint64_t now = steady_ms();
        if (now >= dl) return false;
        if (!wait_sock_ready(s, false, static_cast<int>(dl - now))) return false;
        const auto n = ::recv(s, reinterpret_cast<char*>(hdr + got), static_cast<int>(kLvspFrameHdrBytes - got), 0);
        if (n > 0) {
            got += static_cast<size_t>(n);
        } else if (n == 0 || !sock_would_block()) {
            return false;
        }
    }
    if (r32(hdr) != kLvspWireMagic || hdr[5] != kLvspWireVersion) return false;
    out_type = hdr[4];
    const uint16_t plen = r16(hdr + 6u);
    const uint16_t max_plen = (out_type == kMsgDiagPullSnapshot) ? uint16_t(65535u) : uint16_t(4096u);
    if (plen > max_plen) return false;
    out_payload.assign(plen, 0u);
    size_t pgot = 0u;
    while (pgot < plen) {
        const uint64_t now = steady_ms();
        if (now >= dl) return false;
        if (!wait_sock_ready(s, false, static_cast<int>(dl - now))) return false;
        const auto n = ::recv(s, reinterpret_cast<char*>(out_payload.data() + pgot), static_cast<int>(plen - pgot), 0);
        if (n > 0) {
            pgot += static_cast<size_t>(n);
        } else if (n == 0 || !sock_would_block()) {
            return false;
        }
    }
    return true;
}

SockT connect_tcp_timeout(const char* ip, uint16_t port, int timeout_ms, std::string* out_local_ip = nullptr) {
    ensure_sockets_init();
    if (!ip || !*ip || port == 0u) return kBadSock;
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(port);
    if (::inet_pton(AF_INET, ip, &dst.sin_addr) != 1) return kBadSock;

    SockT s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBadSock) return kBadSock;
    set_sock_nosigpipe_and_nodelay(s);
    (void)set_nonblocking(s, true);

    const int rc = ::connect(s, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    if (rc != 0) {
        if (!sock_would_block()) {
            close_sock(s);
            return kBadSock;
        }
        const int tms = std::max(25, timeout_ms);
        if (!wait_sock_ready(s, true, tms)) {
            close_sock(s);
            return kBadSock;
        }
        int so_err = 0;
#if defined(_WIN32)
        int elen = sizeof(so_err);
        if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &elen) != 0 || so_err != 0) {
#else
        socklen_t elen = sizeof(so_err);
        if (::getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &elen) != 0 || so_err != 0) {
#endif
            close_sock(s);
            return kBadSock;
        }
    }

    // Gate M5.2 Section 1.2 Critical Multi-NIC Rule:
    // Query `getsockname()` on the ALREADY CONNECTED TCP socket -> OS kernel routing guarantees
    // the exact physical interface IPv4 (e.g. Realtek 2.5GbE) reaching this camera!
    if (out_local_ip) {
        sockaddr_in local_sa{};
#if defined(_WIN32)
        int slen = sizeof(local_sa);
#else
        socklen_t slen = sizeof(local_sa);
#endif
        if (::getsockname(s, reinterpret_cast<sockaddr*>(&local_sa), &slen) == 0) {
            char ip_buf[INET_ADDRSTRLEN]{};
            if (::inet_ntop(AF_INET, &local_sa.sin_addr, ip_buf, sizeof(ip_buf)) != nullptr) {
                *out_local_ip = ip_buf;
            }
        }
    }
    return s;
}

// Serialization helpers (fixed portable byte layouts)
constexpr size_t kWireStartBytes    = 80u;
constexpr size_t kWireStartAckBytes = 128u;
constexpr size_t kWireReconfigBytes = 24u;
constexpr size_t kWireEpochBytes    = 36u;
constexpr size_t kWireStopBytes     = 4u;
constexpr size_t kWireCamCtrlBytes  = 16u;
constexpr size_t kWireColorCtrlBytes = 24u;
constexpr size_t kWirePhysColorBytes = 24u;
constexpr size_t kWireTallyUpdateBytes = 12u;
constexpr size_t kWireCamInfoBytes  = 184u; // v1 cameras send 168 B (no `os` field)
constexpr size_t kWireCamInfoMinBytes = 168u;

void pack_tally_update(const LV_UllcTallyUpdateCmd& c, uint8_t out[kWireTallyUpdateBytes]) noexcept {
    std::memset(out, 0, kWireTallyUpdateBytes);
    w16(out + 0u, c.stream_id);
    out[2] = c.slot_idx;
    out[3] = c.tally_state <= 2u ? c.tally_state : 0u;
    out[4] = c.flags;
    w32(out + 8u, c.lease_epoch);
}

bool unpack_tally_update(const std::vector<uint8_t>& b, LV_UllcTallyUpdateCmd& c) noexcept {
    if (b.size() < kWireTallyUpdateBytes) return false;
    std::memset(&c, 0, sizeof(c));
    c.stream_id   = r16(b.data() + 0u);
    c.slot_idx    = b[2];
    c.tally_state = b[3] <= 2u ? b[3] : 0u;
    c.flags       = b[4];
    c.lease_epoch = r32(b.data() + 8u);
    return true;
}

void append_json_escaped(std::string& out, const char* s) {
    out.push_back('"');
    if (s) {
        while (*s != '\0') {
            const unsigned char c = static_cast<unsigned char>(*s++);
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

std::string build_sanitized_diag_snapshot_json(const std::string& fallback_name) {
    LvDiagGlobalState* st = lv_diag_state();
    LvDiagMmapFile* f = st ? st->mmap_file : nullptr;
    char san_app[128]{};
    char san_ver[64]{};
    char san_os[256]{};
    const char* raw_app = (f && f->header.app_name[0]) ? f->header.app_name
                          : ((st && st->app_name[0]) ? st->app_name : fallback_name.c_str());
    const char* raw_ver = (f && f->header.app_version[0]) ? f->header.app_version
                          : ((st && st->app_version[0]) ? st->app_version : "3.1.0");
    (void)lv_diag_sanitize_text(raw_app, san_app, sizeof(san_app));
    (void)lv_diag_sanitize_text(raw_ver, san_ver, sizeof(san_ver));
    if (f && f->header.os_cpu_summary[0] != '\0') {
        (void)lv_diag_sanitize_text(f->header.os_cpu_summary, san_os, sizeof(san_os));
    } else {
        char raw_os[128]{};
        lv_diag_fill_os_cpu_summary(raw_os, sizeof(raw_os));
        (void)lv_diag_sanitize_text(raw_os, san_os, sizeof(san_os));
    }

    std::string out;
    out.reserve(4096);
    char tmp[256]{};
    out += "{\n";
    std::snprintf(tmp, sizeof(tmp), "  \"format_version\": %u,\n", LV_DIAG_VERSION);
    out += tmp;
    std::snprintf(tmp, sizeof(tmp), "  \"policy\": { \"enabled\": %d, \"consent_shown\": %d },\n",
                  lv_diag_is_enabled_fast() ? 1 : 0, st ? int(st->consent_shown) : 0);
    out += tmp;
    out += "  \"app\": { \"name\": ";
    append_json_escaped(out, san_app);
    out += ", \"version\": ";
    append_json_escaped(out, san_ver);
    std::snprintf(tmp, sizeof(tmp), ", \"pid\": %llu },\n",
                  static_cast<unsigned long long>(f ? f->header.process_id : lv_diag_get_pid()));
    out += tmp;
    out += "  \"hardware\": { \"os_cpu_summary\": ";
    append_json_escaped(out, san_os);
    out += " },\n";
    std::snprintf(tmp, sizeof(tmp),
                  "  \"crash\": { \"code\": %llu, \"pc\": %llu, \"thread_id\": %llu },\n",
                  static_cast<unsigned long long>(f ? lv_diag_atomic_load_u64_relaxed(&f->header.crash_code) : 0ULL),
                  static_cast<unsigned long long>(f ? lv_diag_atomic_load_u64_relaxed(&f->header.crash_pc) : 0ULL),
                  static_cast<unsigned long long>(f ? lv_diag_atomic_load_u64_relaxed(&f->header.crash_thread_id) : 0ULL));
    out += tmp;
    std::snprintf(tmp, sizeof(tmp),
                  "  \"ui\": { \"freeze_count\": %llu, \"last_heartbeat_ns\": %llu },\n",
                  static_cast<unsigned long long>(f ? lv_diag_atomic_load_u64_relaxed(&f->header.ui_freeze_count) : 0ULL),
                  static_cast<unsigned long long>(f ? lv_diag_atomic_load_u64_relaxed(&f->header.ui_last_heartbeat_ns) : 0ULL));
    out += tmp;

    out += "  \"counters\": {";
    if (f) {
        bool first = true;
        for (uint32_t i = 0u; i < LV_DIAG_COUNTERS_COUNT; ++i) {
            const uint64_t val = lv_diag_atomic_load_u64_relaxed(&f->counters.values[i]);
            if (i < LV_DIAG_CTR_NAMED_COUNT || val != 0ULL) {
                std::snprintf(tmp, sizeof(tmp), "%s \"c%u\": %llu", first ? "" : ",", i,
                              static_cast<unsigned long long>(val));
                out += tmp;
                first = false;
            }
        }
    }
    out += " },\n  \"events\": [\n";
    if (f) {
        const uint64_t total_seq = lv_diag_atomic_load_u64_relaxed(&f->header.write_seq);
        const uint64_t max_events = 512ULL;  // Keep snapshot comfortably under 60 KiB single LVSP frame
        const uint64_t cap = std::min<uint64_t>(LV_DIAG_RING_CAPACITY, max_events);
        const uint64_t start_seq = (total_seq > cap) ? (total_seq - cap) : 0ULL;
        bool first = true;
        for (uint64_t s = start_seq; s < total_seq; ++s) {
            const LvDiagRecord* r = &f->ring[s & LV_DIAG_RING_MASK];
            if (out.size() > 60000u) break;
            if (!first) out += ",\n";
            std::snprintf(tmp, sizeof(tmp),
                          "    {\"seq\":%llu,\"ns\":%llu,\"sid\":%u,\"dom\":%u,\"evt\":%u,\"a0\":%lld,\"a1\":%lld}",
                          static_cast<unsigned long long>(s),
                          static_cast<unsigned long long>(r->mono_ns),
                          static_cast<unsigned int>(r->thread_or_stream_id),
                          static_cast<unsigned int>(r->domain_id),
                          static_cast<unsigned int>(r->event_id),
                          static_cast<long long>(r->arg0),
                          static_cast<long long>(r->arg1));
            out += tmp;
            first = false;
        }
        if (!first) out.push_back('\n');
    }
    out += "  ]\n}\n";
    return out;
}

void pack_start_cmd(const LV_UllcStartCmd& c, uint8_t out[kWireStartBytes]) noexcept {
    std::memset(out, 0, kWireStartBytes);
    w16(out + 0u,  c.stream_id);
    w16(out + 2u,  c.rx_udp_port);
    w16(out + 4u,  c.rx_audio_port);
    w16(out + 6u,  c.rx_intercom_port);
    w32(out + 8u,  c.width);
    w32(out + 12u, c.height);
    w32(out + 16u, c.fps);
    w32(out + 20u, c.on_air_kbps);
    w32(out + 24u, c.preview_kbps);
    out[28] = c.initial_tally;
    out[29] = c.auto_tally_bitrate;
    std::memcpy(out + 32u, c.rx_ipv4, std::min<size_t>(47u, sizeof(c.rx_ipv4)));
}

bool unpack_start_cmd(const std::vector<uint8_t>& b, LV_UllcStartCmd& c) noexcept {
    if (b.size() < kWireStartBytes) return false;
    std::memset(&c, 0, sizeof(c));
    c.stream_id          = r16(b.data() + 0u);
    c.rx_udp_port        = r16(b.data() + 2u);
    c.rx_audio_port      = r16(b.data() + 4u);
    c.rx_intercom_port   = r16(b.data() + 6u);
    c.width              = r32(b.data() + 8u);
    c.height             = r32(b.data() + 12u);
    c.fps                = r32(b.data() + 16u);
    c.on_air_kbps        = r32(b.data() + 20u);
    c.preview_kbps       = r32(b.data() + 24u);
    c.initial_tally      = b[28];
    c.auto_tally_bitrate = b[29];
    std::memcpy(c.rx_ipv4, b.data() + 32u, 47u);
    c.rx_ipv4[47] = '\0';
    return true;
}

void pack_start_ack(const LV_UllcStartAck& a, uint8_t out[kWireStartAckBytes]) noexcept {
    std::memset(out, 0, kWireStartAckBytes);
    w32(out + 0u,  static_cast<uint32_t>(a.status));
    w16(out + 4u,  a.stream_id);
    w16(out + 6u,  a.canonical_ctrl_port);
    out[8] = a.epoch_id;
    out[9] = a.thermal_level;
    w16(out + 10u, a.sensor_fps_x10);
    w32(out + 12u, a.t_hal_p50_us);
    std::memcpy(out + 16u, a.camera_uuid, 47u);
    std::memcpy(out + 64u, a.camera_name, 63u);
}

bool unpack_start_ack(const std::vector<uint8_t>& b, LV_UllcStartAck& a) noexcept {
    if (b.size() < kWireStartAckBytes) return false;
    std::memset(&a, 0, sizeof(a));
    a.status              = static_cast<int32_t>(r32(b.data() + 0u));
    a.stream_id           = r16(b.data() + 4u);
    a.canonical_ctrl_port = r16(b.data() + 6u);
    a.epoch_id            = b[8];
    a.thermal_level       = b[9];
    a.sensor_fps_x10      = r16(b.data() + 10u);
    a.t_hal_p50_us        = r32(b.data() + 12u);
    std::memcpy(a.camera_uuid, b.data() + 16u, 47u);
    a.camera_uuid[47] = '\0';
    std::memcpy(a.camera_name, b.data() + 64u, 63u);
    a.camera_name[63] = '\0';
    return true;
}

void pack_reconfig(const LV_UllcReconfigCmd& r, uint8_t out[kWireReconfigBytes]) noexcept {
    std::memset(out, 0, kWireReconfigBytes);
    w16(out + 0u, r.stream_id);
    out[2] = r.auto_tally_bitrate;
    w32(out + 4u,  r.on_air_kbps);
    w32(out + 8u,  r.preview_kbps);
    w32(out + 12u, r.width);
    w32(out + 16u, r.height);
    w32(out + 20u, r.fps);
}

void pack_cam_ctrl(const LV_UllcCameraCtrlCmd& c, uint8_t out[kWireCamCtrlBytes]) noexcept {
    std::memset(out, 0, kWireCamCtrlBytes);
    w16(out + 0u,  c.stream_id);
    out[2] = c.lens;
    out[3] = c.af_mode;
    out[4] = c.ae_lock;
    out[5] = c.flags;
    w16(out + 6u,  c.zoom_x100);
    w16(out + 8u,  c.focus_permil);
    w16(out + 10u, static_cast<uint16_t>(c.ev_x10));
    w32(out + 12u, c.ctrl_seq);
}

bool unpack_cam_ctrl(const std::vector<uint8_t>& b, LV_UllcCameraCtrlCmd& c) noexcept {
    if (b.size() < kWireCamCtrlBytes) return false;
    std::memset(&c, 0, sizeof(c));
    c.stream_id    = r16(b.data() + 0u);
    c.lens         = b[2];
    c.af_mode      = b[3];
    c.ae_lock      = b[4];
    c.flags        = b[5];
    c.zoom_x100    = r16(b.data() + 6u);
    c.focus_permil = r16(b.data() + 8u);
    c.ev_x10       = static_cast<int16_t>(r16(b.data() + 10u));
    c.ctrl_seq     = r32(b.data() + 12u);
    return true;
}

void pack_color_ctrl(const LV_UllcCameraColorCtrlCmd& c, uint8_t out[kWireColorCtrlBytes]) noexcept {
    std::memset(out, 0, kWireColorCtrlBytes);
    w16(out + 0u,  c.stream_id);
    out[2] = c.studio_match_role;
    out[3] = c.ae_lock;
    out[4] = c.wb_mode;
    out[5] = c.flags;
    w16(out + 6u,  static_cast<uint16_t>(c.ev_x100));
    w16(out + 8u,  c.wb_kelvin);
    w16(out + 10u, static_cast<uint16_t>(c.wb_tint));
    w16(out + 12u, static_cast<uint16_t>(c.uvc_brightness_permil));
    w16(out + 14u, static_cast<uint16_t>(c.uvc_contrast_permil));
    w16(out + 16u, static_cast<uint16_t>(c.uvc_saturation_permil));
    w16(out + 18u, static_cast<uint16_t>(c.uvc_gain_permil));
    w32(out + 20u, c.ctrl_seq);
}

bool unpack_color_ctrl(const std::vector<uint8_t>& b, LV_UllcCameraColorCtrlCmd& c) noexcept {
    if (b.size() < kWireColorCtrlBytes) return false;
    std::memset(&c, 0, sizeof(c));
    c.stream_id             = r16(b.data() + 0u);
    c.studio_match_role     = b[2];
    c.ae_lock               = b[3];
    c.wb_mode               = b[4];
    c.flags                 = b[5];
    c.ev_x100               = static_cast<int16_t>(r16(b.data() + 6u));
    c.wb_kelvin             = r16(b.data() + 8u);
    c.wb_tint               = static_cast<int16_t>(r16(b.data() + 10u));
    c.uvc_brightness_permil = static_cast<int16_t>(r16(b.data() + 12u));
    c.uvc_contrast_permil   = static_cast<int16_t>(r16(b.data() + 14u));
    c.uvc_saturation_permil = static_cast<int16_t>(r16(b.data() + 16u));
    c.uvc_gain_permil       = static_cast<int16_t>(r16(b.data() + 18u));
    c.ctrl_seq              = r32(b.data() + 20u);
    return true;
}

void pack_phys_color(const LV_UllcPhysColorTelemetry& t, uint8_t out[kWirePhysColorBytes]) noexcept {
    std::memset(out, 0, kWirePhysColorBytes);
    w16(out + 0u,  t.stream_id);
    out[2] = t.phys_caps_mask;
    out[3] = t.limit_flags;
    w16(out + 4u,  static_cast<uint16_t>(t.applied_ev_x100));
    w16(out + 6u,  t.applied_wb_kelvin);
    w16(out + 8u,  static_cast<uint16_t>(t.applied_wb_tint));
    w16(out + 10u, static_cast<uint16_t>(t.min_ev_x100));
    w16(out + 12u, static_cast<uint16_t>(t.max_ev_x100));
    out[14] = t.studio_match_role;
    out[15] = t.antibanding_50hz;
    w32(out + 16u, t.applied_ctrl_seq);
    w32(out + 20u, t.updated_ms);
}

bool unpack_phys_color(const std::vector<uint8_t>& b, LV_UllcPhysColorTelemetry& t) noexcept {
    if (b.size() < kWirePhysColorBytes) return false;
    std::memset(&t, 0, sizeof(t));
    t.stream_id         = r16(b.data() + 0u);
    t.phys_caps_mask    = b[2];
    t.limit_flags       = b[3];
    t.applied_ev_x100   = static_cast<int16_t>(r16(b.data() + 4u));
    t.applied_wb_kelvin = r16(b.data() + 6u);
    t.applied_wb_tint   = static_cast<int16_t>(r16(b.data() + 8u));
    t.min_ev_x100       = static_cast<int16_t>(r16(b.data() + 10u));
    t.max_ev_x100       = static_cast<int16_t>(r16(b.data() + 12u));
    t.studio_match_role = b[14];
    t.antibanding_50hz  = b[15];
    t.applied_ctrl_seq  = r32(b.data() + 16u);
    t.updated_ms        = r32(b.data() + 20u);
    return true;
}

bool unpack_reconfig(const std::vector<uint8_t>& b, LV_UllcReconfigCmd& r) noexcept {
    if (b.size() < kWireReconfigBytes) return false;
    std::memset(&r, 0, sizeof(r));
    r.stream_id          = r16(b.data() + 0u);
    r.auto_tally_bitrate = b[2];
    r.on_air_kbps        = r32(b.data() + 4u);
    r.preview_kbps       = r32(b.data() + 8u);
    r.width              = r32(b.data() + 12u);
    r.height             = r32(b.data() + 16u);
    r.fps                = r32(b.data() + 20u);
    return true;
}

void pack_epoch_info(const LV_UllcEpochInfo& e, uint8_t out[kWireEpochBytes]) noexcept {
    std::memset(out, 0, kWireEpochBytes);
    w16(out + 0u,  e.stream_id);
    out[2] = e.epoch_id;
    out[3] = e.thermal_level;
    w32(out + 4u,  e.width);
    w32(out + 8u,  e.height);
    w32(out + 12u, e.fx_q4);
    w32(out + 16u, e.fy_q4);
    w16(out + 20u, e.sensor_fps_x10);
    w16(out + 22u, e.reserved);
    w32(out + 24u, e.t_hal_p50_us);
    w64(out + 28u, e.tx_frames_sent);
}

bool unpack_epoch_info(const std::vector<uint8_t>& b, LV_UllcEpochInfo& e) noexcept {
    if (b.size() < kWireEpochBytes) return false;
    std::memset(&e, 0, sizeof(e));
    e.stream_id      = r16(b.data() + 0u);
    e.epoch_id       = b[2];
    e.thermal_level  = b[3];
    e.width          = r32(b.data() + 4u);
    e.height         = r32(b.data() + 8u);
    e.fx_q4          = r32(b.data() + 12u);
    e.fy_q4          = r32(b.data() + 16u);
    e.sensor_fps_x10 = r16(b.data() + 20u);
    e.reserved       = r16(b.data() + 22u);
    e.t_hal_p50_us   = r32(b.data() + 24u);
    e.tx_frames_sent = r64(b.data() + 28u);
    return true;
}

// DNS name decompression helper for RFC 6762 mDNS responses
bool skip_or_read_dns_name(const uint8_t* pkt, size_t len, size_t& off, std::string* out_name = nullptr) noexcept {
    if (out_name) out_name->clear();
    size_t cur = off;
    size_t next_off = 0u;
    bool jumped = false;
    for (int hops = 0; hops < 64; ++hops) {
        if (cur >= len) return false;
        const uint8_t lab = pkt[cur];
        if (lab == 0u) {
            if (!jumped) off = cur + 1u;
            else off = next_off;
            return true;
        }
        if ((lab & 0xC0u) == 0xC0u) {
            if (cur + 1u >= len) return false;
            const size_t ptr = (size_t(lab & 0x3Fu) << 8u) | size_t(pkt[cur + 1u]);
            if (ptr >= len) return false;
            if (!jumped) {
                next_off = cur + 2u;
                jumped = true;
            }
            cur = ptr;
            continue;
        }
        if ((lab & 0xC0u) != 0u || cur + 1u + lab > len) return false;
        if (out_name) {
            if (!out_name->empty()) out_name->push_back('.');
            out_name->append(reinterpret_cast<const char*>(pkt + cur + 1u), lab);
        }
        cur += 1u + lab;
    }
    return false;
}

size_t build_mdns_lanvid_ptr_query(uint8_t out[64]) noexcept {
    // Query: `_lanvid._tcp.local.` QTYPE=PTR(12) QCLASS=IN(1) with QU(0x8000) + QM compatibility
    static constexpr uint8_t kWire[] = {
        0x00, 0x00, 0x00, 0x00, // ID=0, Flags=0
        0x00, 0x01, 0x00, 0x00, // QDCOUNT=1, ANCOUNT=0
        0x00, 0x00, 0x00, 0x00, // NSCOUNT=0, ARCOUNT=0
        0x07, '_', 'l', 'a', 'n', 'v', 'i', 'd',
        0x04, '_', 't', 'c', 'p',
        0x05, 'l', 'o', 'c', 'a', 'l',
        0x00,
        0x00, 0x0C,             // QTYPE = PTR
        0x80, 0x01              // QCLASS = IN | unicast-response preferred
    };
    std::memcpy(out, kWire, sizeof(kWire));
    return sizeof(kWire);
}

bool parse_ipv4_host_order(const char* ip, uint32_t& out_host_u32) noexcept {
    if (!ip || !*ip) return false;
    in_addr ia{};
    if (::inet_pton(AF_INET, ip, &ia) != 1) return false;
    out_host_u32 = ntohl(ia.s_addr);
    return true;
}

// Rejects cellular CGNAT (100.64.0.0/10, e.g. Android rmnet16 100.80.x.x), link-local (169.254.0.0/16),
// loopback (127.0.0.0/8), 0.0.0.0/8, and multicast/broadcast (>= 224.0.0.0) when choosing LAN camera IP.
bool is_usable_lan_ipv4(uint32_t h) noexcept {
    const uint8_t a = static_cast<uint8_t>((h >> 24u) & 0xFFu);
    const uint8_t b = static_cast<uint8_t>((h >> 16u) & 0xFFu);
    if (a == 0u || a == 127u || a >= 224u) return false;
    if (a == 169u && b == 254u) return false;
    if (a == 100u && (b >= 64u && b <= 127u)) return false; // RFC 6598 Carrier-Grade NAT (cellular rmnet)
    return true;
}

struct RecentCamIpCache {
    std::mutex mu;
    std::vector<uint32_t> ips;
};

RecentCamIpCache& recent_cam_ip_cache() {
    static RecentCamIpCache s_cache;
    return s_cache;
}

void remember_discovered_camera_ip(const char* ip) {
    if (!ip || !*ip) return;
    uint32_t h = 0u;
    if (!parse_ipv4_host_order(ip, h) || !is_usable_lan_ipv4(h)) return;
    auto& c = recent_cam_ip_cache();
    std::lock_guard<std::mutex> lk(c.mu);
    if (std::find(c.ips.begin(), c.ips.end(), h) != c.ips.end()) return;
    if (c.ips.size() >= 32u) c.ips.erase(c.ips.begin());
    c.ips.push_back(h);
}

template <typename IfVec>
std::vector<uint32_t> collect_lan_unicast_candidates(const IfVec& ifaces) {
    struct SubMask { uint32_t self; uint32_t net; uint32_t mask; uint32_t bcast; };
    std::vector<SubMask> subs;
    for (const auto& nif : ifaces) {
        if (nif.is_loopback || nif.ipv4.empty()) continue;
        uint32_t ip_h = 0u;
        if (!parse_ipv4_host_order(nif.ipv4.c_str(), ip_h) || !is_usable_lan_ipv4(ip_h)) continue;
        uint32_t bc_h = 0u;
        uint32_t mask = 0xFFFFFF00u;
        if (!nif.broadcast_ipv4.empty() && parse_ipv4_host_order(nif.broadcast_ipv4.c_str(), bc_h) && bc_h > ip_h) {
            const uint32_t host_bits = bc_h ^ ip_h;
            // Construct contiguous prefix mask covering (ip_h .. bc_h)
            uint32_t m = 0xFFFFFFFFu;
            while (m != 0u && ((host_bits & m) != 0u)) m <<= 1u;
            if (m != 0u) mask = m;
        }
        subs.push_back(SubMask{ip_h, ip_h & mask, mask, (ip_h & mask) | (~mask)});
    }

    std::vector<uint32_t> out;
    auto try_add = [&](uint32_t h) {
        if (!is_usable_lan_ipv4(h) || out.size() >= 64u) return;
        bool in_lan = subs.empty();
        for (const auto& sm : subs) {
            if (h == sm.self || h == sm.net || h == sm.bcast) return;
            if ((h & sm.mask) == sm.net) {
                in_lan = true;
                break;
            }
        }
        if (!in_lan) return;
        if (std::find(out.begin(), out.end(), h) == out.end()) out.push_back(h);
    };

    // 1) Previously discovered camera IPs in this process (instant 2 ms reconnect even if ARP aged!)
    {
        auto& c = recent_cam_ip_cache();
        std::lock_guard<std::mutex> lk(c.mu);
        for (uint32_t h : c.ips) try_add(h);
    }
#if defined(_WIN32)
    ULONG tbl_bytes = 0;
    if (::GetIpNetTable(nullptr, &tbl_bytes, FALSE) == ERROR_INSUFFICIENT_BUFFER && tbl_bytes > 0u &&
        tbl_bytes <= 4u * 1024u * 1024u) {
        std::vector<uint8_t> buf(tbl_bytes);
        auto* tbl = reinterpret_cast<MIB_IPNETTABLE*>(buf.data());
        if (::GetIpNetTable(tbl, &tbl_bytes, FALSE) == NO_ERROR) {
            for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                const auto& row = tbl->table[i];
                if (row.dwType == MIB_IPNET_TYPE_DYNAMIC || row.dwType == MIB_IPNET_TYPE_STATIC) {
                    try_add(ntohl(static_cast<uint32_t>(row.dwAddr)));
                }
            }
        }
    }
#elif defined(__linux__)
    std::ifstream arp("/proc/net/arp");
    std::string line;
    if (arp.is_open() && std::getline(arp, line)) {
        while (std::getline(arp, line) && out.size() < 64u) {
            char ip_tok[64]{};
            unsigned hw_type = 0, flags = 0;
            if (std::sscanf(line.c_str(), "%63s 0x%x 0x%x", ip_tok, &hw_type, &flags) == 3 && (flags & 0x2u) != 0u) {
                uint32_t h = 0u;
                if (parse_ipv4_host_order(ip_tok, h)) try_add(h);
            }
        }
    }
#endif
    return out;
}

void merge_camera(std::vector<LV_DiscoveredCamera>& list, int max_cams, const LV_DiscoveredCamera& cand) {
    if (!cand.ip[0] || !cand.uuid[0]) return;
    remember_discovered_camera_ip(cand.ip);
    for (auto& existing : list) {
        if (std::strcmp(existing.uuid, cand.uuid) == 0 ||
            (std::strcmp(existing.ip, cand.ip) == 0 && existing.lvsp_port == cand.lvsp_port)) {
            if (cand.name[0]) copy_cstr(existing.name, sizeof(existing.name), cand.name);
            if (cand.codecs[0]) copy_cstr(existing.codecs, sizeof(existing.codecs), cand.codecs);
            if (cand.os[0]) copy_cstr(existing.os, sizeof(existing.os), cand.os);
            if (cand.lvsp_port != 0u) existing.lvsp_port = cand.lvsp_port;
            existing.supports_ullc = existing.supports_ullc || cand.supports_ullc;
            existing.tally_state   = std::max(existing.tally_state, cand.tally_state);
            if (cand.rtt_ms > 0u && (existing.rtt_ms == 0u || cand.rtt_ms < existing.rtt_ms)) {
                existing.rtt_ms = cand.rtt_ms;
            }
            return;
        }
    }
    if (static_cast<int>(list.size()) < max_cams) {
        list.push_back(cand);
    }
}

} // namespace

uint16_t fnv1a_16_nonzero_uuid(const char* camera_uuid) noexcept {
    uint32_t h = 2166136261u;
    if (camera_uuid) {
        for (const char* p = camera_uuid; *p != '\0'; ++p) {
            h ^= static_cast<uint8_t>(*p);
            h *= 16777619u;
        }
    }
    const uint16_t folded = static_cast<uint16_t>((h >> 16u) ^ (h & 0xFFFFu));
    return (folded == 0u) ? 1u : folded;
}

bool parse_mdns_lanvid_response(const uint8_t* pkt, size_t len, const char* fallback_src_ip,
                                LV_DiscoveredCamera& out_cam) {
    if (!pkt || len < 12u) return false;
    const uint16_t flags = r16_be(pkt + 2u);
    if ((flags & 0x8000u) == 0u) return false; // Must be DNS response

    const uint16_t qdcount = r16_be(pkt + 4u);
    const uint16_t ancount = r16_be(pkt + 6u);
    const uint16_t nscount = r16_be(pkt + 8u);
    const uint16_t arcount = r16_be(pkt + 10u);
    const uint32_t total_rr = uint32_t(ancount) + uint32_t(nscount) + uint32_t(arcount);
    if (total_rr == 0u) return false;

    size_t off = 12u;
    for (uint16_t q = 0u; q < qdcount; ++q) {
        if (!skip_or_read_dns_name(pkt, len, off, nullptr) || off + 4u > len) return false;
        off += 4u;
    }

    bool matched_lanvid_service = false;
    bool has_txt = false;
    std::string srv_instance_label;
    std::vector<std::string> ipv4_a_list;
    uint16_t srv_port = 0u;
    std::string txt_uuid, txt_name, txt_codecs, txt_lvsp, txt_os;
    uint32_t src_host_u32 = 0u;
    const bool has_valid_src = parse_ipv4_host_order(fallback_src_ip, src_host_u32) && is_usable_lan_ipv4(src_host_u32);

    for (uint32_t rr = 0u; rr < total_rr && off < len; ++rr) {
        std::string rr_name;
        if (!skip_or_read_dns_name(pkt, len, off, &rr_name) || off + 10u > len) break;
        const uint16_t rtype  = r16_be(pkt + off);
        const uint16_t rdlen  = r16_be(pkt + off + 8u);
        off += 10u;
        if (off + rdlen > len) break;
        const size_t rdata_off = off;
        off += rdlen;

        const bool is_lanvid_rr = contains_icase(rr_name.c_str(), "_lanvid._tcp");
        if (rtype == 12u && is_lanvid_rr) { // PTR
            size_t p_off = rdata_off;
            std::string ptr_target;
            if (skip_or_read_dns_name(pkt, len, p_off, &ptr_target)) {
                matched_lanvid_service = true;
                const auto dot = ptr_target.find("._lanvid._tcp");
                if (dot != std::string::npos && srv_instance_label.empty()) {
                    srv_instance_label = ptr_target.substr(0u, dot);
                }
            }
        } else if (rtype == 33u && is_lanvid_rr && rdlen >= 6u) { // SRV
            matched_lanvid_service = true;
            srv_port = r16_be(pkt + rdata_off + 4u);
            const auto dot = rr_name.find("._lanvid._tcp");
            if (dot != std::string::npos && srv_instance_label.empty()) {
                srv_instance_label = rr_name.substr(0u, dot);
            }
        } else if (rtype == 16u && is_lanvid_rr) { // TXT
            matched_lanvid_service = true;
            has_txt = true;
            size_t t = rdata_off;
            while (t < rdata_off + rdlen) {
                const uint8_t slen = pkt[t++];
                if (t + slen > rdata_off + rdlen) break;
                std::string kv(reinterpret_cast<const char*>(pkt + t), slen);
                t += slen;
                const auto eq = kv.find('=');
                if (eq != std::string::npos) {
                    const std::string k = kv.substr(0u, eq);
                    const std::string v = kv.substr(eq + 1u);
                    if (k == "uuid")   txt_uuid   = v;
                    if (k == "name")   txt_name   = v;
                    if (k == "codecs") txt_codecs = v;
                    if (k == "lvsp")   txt_lvsp   = v;
                    if (k == "os")     txt_os     = v;
                }
            }
        } else if (rtype == 1u && rdlen == 4u) { // A (IPv4)
            char ip_s[INET_ADDRSTRLEN]{};
            if (::inet_ntop(AF_INET, pkt + rdata_off, ip_s, sizeof(ip_s)) != nullptr) {
                ipv4_a_list.emplace_back(ip_s);
            }
        }
    }

    if (!matched_lanvid_service || (!has_txt && srv_port == 0u)) return false;

    std::memset(&out_cam, 0, sizeof(out_cam));
    std::string best_a;
    // 1) Prefer an A-record in the exact same /24 subnet as the mDNS UDP sender IP (never cellular rmnet CGNAT!)
    if (has_valid_src) {
        for (const auto& cand_ip : ipv4_a_list) {
            uint32_t ch = 0u;
            if (parse_ipv4_host_order(cand_ip.c_str(), ch) && is_usable_lan_ipv4(ch) &&
                (ch & 0xFFFFFF00u) == (src_host_u32 & 0xFFFFFF00u)) {
                best_a = cand_ip;
                break;
            }
        }
    }
    // 2) Otherwise pick the first usable LAN IPv4 A-record (excluding cellular CGNAT 100.64/10, loopback, link-local)
    if (best_a.empty() && !has_valid_src) {
        for (const auto& cand_ip : ipv4_a_list) {
            uint32_t ch = 0u;
            if (parse_ipv4_host_order(cand_ip.c_str(), ch) && is_usable_lan_ipv4(ch)) {
                best_a = cand_ip;
                break;
            }
        }
    }
    // 3) If A-records were absent or listed a different/cellular interface, use the verified UDP sender IPv4!
    const std::string eff_ip = !best_a.empty()
                                   ? best_a
                                   : (has_valid_src ? std::string(fallback_src_ip)
                                                    : (!ipv4_a_list.empty() ? ipv4_a_list.front()
                                                                            : (fallback_src_ip ? fallback_src_ip : "")));
    if (eff_ip.empty()) return false;

    uint16_t eff_port = srv_port;
    if (!txt_lvsp.empty()) {
        const int p = std::atoi(txt_lvsp.c_str());
        if (p > 0 && p < 65536) eff_port = static_cast<uint16_t>(p);
    }
    if (eff_port == 0u) eff_port = LV_DEFAULT_LVSP_CTRL_PORT;

    const std::string eff_name   = !txt_name.empty() ? txt_name : (!srv_instance_label.empty() ? srv_instance_label : "LanVid Camera");
    const std::string eff_uuid   = !txt_uuid.empty() ? txt_uuid : (eff_name + "-" + eff_ip);
    const std::string eff_codecs = !txt_codecs.empty() ? txt_codecs : "ullc12.2,hevc,h264";

    copy_cstr(out_cam.uuid,   sizeof(out_cam.uuid),   eff_uuid.c_str());
    copy_cstr(out_cam.name,   sizeof(out_cam.name),   eff_name.c_str());
    copy_cstr(out_cam.ip,     sizeof(out_cam.ip),     eff_ip.c_str());
    copy_cstr(out_cam.codecs, sizeof(out_cam.codecs), eff_codecs.c_str());
    copy_cstr(out_cam.os,     sizeof(out_cam.os),     txt_os.c_str());
    out_cam.lvsp_port     = eff_port;
    out_cam.stream_id     = fnv1a_16_nonzero_uuid(out_cam.uuid);
    out_cam.supports_ullc = contains_icase(out_cam.codecs, "ullc") ? 1u : 0u;
    return true;
}

// ==============================================================================
// Shared Process-Wide UDP `:5028` Camera Discovery Multiplexer
// Ensures all 1..16 simultaneous UllcCamServer instances in one process (e.g.
// LanVid Sender 9-Camera Host) respond to every `LVCAM_PRB|<token>` scan on
// Windows, Linux, and macOS without Winsock single-socket UDP capture contention.
// ==============================================================================
class SharedCamDiscoveryHub {
public:
    static SharedCamDiscoveryHub& instance() {
        static SharedCamDiscoveryHub s_hub;
        return s_hub;
    }

    void register_server(UllcCamServer* srv) {
        if (!srv) return;
        std::lock_guard<std::mutex> lk(lifecycle_mu_);
        {
            std::lock_guard<std::mutex> slk(servers_mu_);
            if (std::find(servers_.begin(), servers_.end(), srv) == servers_.end()) {
                servers_.push_back(srv);
            }
        }
        if (!hub_running_.load(std::memory_order_acquire)) {
            start_locked();
        }
    }

    void unregister_server(UllcCamServer* srv) {
        if (!srv) return;
        std::lock_guard<std::mutex> lk(lifecycle_mu_);
        bool empty_now = false;
        {
            std::lock_guard<std::mutex> slk(servers_mu_);
            servers_.erase(std::remove(servers_.begin(), servers_.end(), srv), servers_.end());
            empty_now = servers_.empty();
        }
        if (empty_now && hub_running_.load(std::memory_order_acquire)) {
            stop_locked();
        }
    }

private:
    SharedCamDiscoveryHub() = default;
    ~SharedCamDiscoveryHub() {
        std::lock_guard<std::mutex> lk(lifecycle_mu_);
        if (hub_running_.load(std::memory_order_acquire)) {
            stop_locked();
        }
    }

    void start_locked() {
        ensure_sockets_init();
        SockT ds = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (ds == kBadSock) return;
        int one = 1;
        (void)::setsockopt(ds, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
#if defined(SO_REUSEPORT) && !defined(_WIN32)
        (void)::setsockopt(ds, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
        sockaddr_in dsa{};
        dsa.sin_family      = AF_INET;
        dsa.sin_addr.s_addr = htonl(INADDR_ANY);
        dsa.sin_port        = htons(LV_CAMERA_DISCOVERY_PORT);
        if (::bind(ds, reinterpret_cast<const sockaddr*>(&dsa), sizeof(dsa)) != 0) {
            close_sock(ds);
            return;
        }
        (void)set_nonblocking(ds, true);
        disc_sock_ = to_raw(ds);
        hub_running_.store(true, std::memory_order_release);
        disc_thread_ = std::thread(&SharedCamDiscoveryHub::loop, this);
    }

    void stop_locked() {
        hub_running_.store(false, std::memory_order_release);
        if (disc_sock_ >= 0) {
            close_sock(from_raw(disc_sock_));
            disc_sock_ = -1;
        }
        if (disc_thread_.joinable()) {
            disc_thread_.join();
        }
    }

    void loop() {
        const size_t pfx_len = std::strlen(kCamDiscProbePrefix);
        char rx_buf[512]{};
        std::vector<UllcCamServer*> snap;
        snap.reserve(16);

        while (hub_running_.load(std::memory_order_acquire)) {
            const SockT ds = from_raw(disc_sock_);
            if (ds == kBadSock || !wait_sock_ready(ds, false, 60)) continue;

            while (hub_running_.load(std::memory_order_acquire)) {
                sockaddr_in from{};
#if defined(_WIN32)
                int flen = sizeof(from);
#else
                socklen_t flen = sizeof(from);
#endif
                const auto n = ::recvfrom(ds, rx_buf, sizeof(rx_buf) - 1, 0,
                                          reinterpret_cast<sockaddr*>(&from), &flen);
                if (n <= static_cast<int>(pfx_len)) break;
                rx_buf[n] = '\0';
                if (std::strncmp(rx_buf, kCamDiscProbePrefix, pfx_len) != 0) continue;

                const char* token = rx_buf + pfx_len;
                snap.clear();
                {
                    std::lock_guard<std::mutex> slk(servers_mu_);
                    snap = servers_;
                    for (UllcCamServer* srv : snap) {
                        if (!srv || !srv->is_running()) continue;
                        char resp[384]{};
                        const int rlen = srv->format_discovery_response(token, resp, sizeof(resp));
                        if (rlen > 0) {
                            (void)::sendto(ds, resp, std::min<int>(rlen, int(sizeof(resp) - 1)), 0,
                                           reinterpret_cast<const sockaddr*>(&from), flen);
                        }
                    }
                }
            }
        }
    }

    std::mutex                  lifecycle_mu_;
    std::mutex                  servers_mu_;
    std::vector<UllcCamServer*> servers_;
    std::atomic<bool>           hub_running_{false};
    intptr_t                    disc_sock_ = -1;
    std::thread                 disc_thread_;
};

// ==============================================================================
// UllcCamServer (Standby Camera LVSP TCP Server + UDP Discovery Responder)
// ==============================================================================
UllcCamServer::UllcCamServer(const char* uuid, const char* name, const char* codecs_csv, uint16_t preferred_port)
    : uuid_(uuid && *uuid ? uuid : "00000000-0000-0000-0000-lanvidcam001"),
      name_(name && *name ? name : "LanVid Camera"),
      codecs_(codecs_csv && *codecs_csv ? codecs_csv : "ullc12.2,hevc,h264"),
      os_(camera_platform_name()),
      stream_id_(fnv1a_16_nonzero_uuid(uuid_.c_str())) {
    ensure_sockets_init();

    const uint16_t base_p = (preferred_port > 0u) ? preferred_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    SockT ls = kBadSock;
    uint16_t chosen = 0u;
    for (uint16_t step = 0u; step < 32u; ++step) {
        const uint16_t cand = static_cast<uint16_t>(base_p + step);
        SockT s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kBadSock) break;
        int one = 1;
        (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
        sockaddr_in sa{};
        sa.sin_family      = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
        sa.sin_port        = htons(cand);
        if (::bind(s, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) == 0 && ::listen(s, 8) == 0) {
            ls     = s;
            chosen = cand;
            break;
        }
        close_sock(s);
    }
    if (ls == kBadSock) return;
    (void)set_nonblocking(ls, true);
    listen_sock_ = to_raw(ls);
    bound_port_.store(chosen, std::memory_order_release);

    running_.store(true, std::memory_order_release);
    SharedCamDiscoveryHub::instance().register_server(this);
#if defined(__APPLE__)
    {
        // Register native Bonjour `_lanvid._tcp` service on the bound LVSP TCP port (`chosen`)
        // using public `<dns_sd.h>` (libSystem) so Windows `obs-lanvid` & `LanVid Monitor` auto-discover
        // iOS/macOS cameras without opening a duplicate `NWListener` socket on the same TCP port!
        TXTRecordRef txt{};
        uint8_t txt_storage[256]{};
        TXTRecordCreate(&txt, sizeof(txt_storage), txt_storage);
        auto set_kv = [&](const char* k, const std::string& v) {
            const uint8_t vlen = static_cast<uint8_t>(std::min<size_t>(v.size(), 200u));
            (void)TXTRecordSetValue(&txt, k, vlen, v.data());
        };
        set_kv("uuid", uuid_);
        set_kv("name", name_);
        set_kv("codecs", codecs_);
        set_kv("lvsp", std::to_string(chosen));
        set_kv("os", os_);

        DNSServiceRef sd = nullptr;
        const DNSServiceErrorType err = DNSServiceRegister(
            &sd,
            0,
            0, // all network interfaces (excluding P2P AWDL by default unless kDNSServiceFlagsIncludeAWDL is passed!)
            name_.c_str(),
            "_lanvid._tcp",
            nullptr,
            nullptr,
            htons(chosen),
            TXTRecordGetLength(&txt),
            TXTRecordGetBytesPtr(&txt),
            nullptr,
            nullptr);
        TXTRecordDeallocate(&txt);
        if (err == kDNSServiceErr_NoError && sd != nullptr) {
            dnssd_ref_ = static_cast<void*>(sd);
        }
    }
#endif
    accept_thread_ = std::thread(&UllcCamServer::tcp_accept_loop, this);
}

UllcCamServer::~UllcCamServer() {
    running_.store(false, std::memory_order_release);
    SharedCamDiscoveryHub::instance().unregister_server(this);
#if defined(__APPLE__)
    if (dnssd_ref_ != nullptr) {
        DNSServiceRefDeallocate(static_cast<DNSServiceRef>(dnssd_ref_));
        dnssd_ref_ = nullptr;
    }
#endif
    if (listen_sock_ >= 0) {
        close_sock(from_raw(listen_sock_));
        listen_sock_ = -1;
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    {
        std::unique_lock<std::mutex> lk(clients_mu_);
        for (intptr_t cs : active_clients_) {
            const SockT s = from_raw(cs);
            if (s != kBadSock) {
#if defined(_WIN32)
                (void)::shutdown(s, SD_BOTH);
#else
                (void)::shutdown(s, SHUT_RDWR);
#endif
            }
        }
        clients_cv_.wait(lk, [this]() { return active_client_handlers_ == 0; });
    }
}

void UllcCamServer::set_callbacks(LV_UllcOnStartCallback on_start,
                                  LV_UllcOnReconfigCallback on_reconfig,
                                  LV_UllcOnStopCallback on_stop,
                                  void* user_data) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    on_start_    = on_start;
    on_reconfig_ = on_reconfig;
    on_stop_     = on_stop;
    cb_user_     = user_data;
}

void UllcCamServer::set_camera_ctrl_callback(LV_UllcOnCameraCtrlCallback on_cam_ctrl, void* user_data) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    on_cam_ctrl_      = on_cam_ctrl;
    cam_ctrl_cb_user_ = user_data;
}

void UllcCamServer::set_color_ctrl_callback(LV_UllcOnCameraColorCtrlCallback on_color_ctrl, void* user_data) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    on_color_ctrl_      = on_color_ctrl;
    color_ctrl_cb_user_ = user_data;
}

void UllcCamServer::set_tally_update_callback(LV_UllcOnTallyUpdateCallback on_tally, void* user_data) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    on_tally_      = on_tally;
    tally_cb_user_ = user_data;
}

void UllcCamServer::update_state(uint8_t tally_state, const LV_UllcEpochInfo* latest_epoch) {
    std::lock_guard<std::mutex> lk(state_mu_);
    tally_state_ = tally_state;
    if (latest_epoch) {
        latest_epoch_ = *latest_epoch;
        has_epoch_    = true;
    }
}

int UllcCamServer::broadcast_phys_color_snapshot(const LV_UllcPhysColorTelemetry& st) {
    uint8_t wire[kWirePhysColorBytes]{};
    pack_phys_color(st, wire);

    std::lock_guard<std::mutex> clk(clients_mu_);
    int sent_cnt = 0;
    for (intptr_t cs : active_clients_) {
        SockT s = from_raw(cs);
        if (send_lvsp_frame(s, kMsgUllcPhysColorState, wire, kWirePhysColorBytes, 80)) {
            ++sent_cnt;
        } else if (s != kBadSock) {
#if defined(_WIN32)
            (void)::shutdown(s, SD_BOTH);
#else
            (void)::shutdown(s, SHUT_RDWR);
#endif
        }
    }
    return sent_cnt;
}

int UllcCamServer::update_phys_color_state(const LV_UllcPhysColorTelemetry& state, bool broadcast_now) {
    LV_UllcPhysColorTelemetry snap = state;
    if (snap.stream_id == 0u) snap.stream_id = stream_id_;
    if (snap.updated_ms == 0u) snap.updated_ms = static_cast<uint32_t>(steady_ms());
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        latest_phys_color_ = snap;
        has_phys_color_    = true;
    }
    return broadcast_now ? broadcast_phys_color_snapshot(snap) : 0;
}

int UllcCamServer::broadcast_epoch_info(const LV_UllcEpochInfo& info) {
    LV_UllcPhysColorTelemetry phys_snap{};
    bool send_phys = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        latest_epoch_ = info;
        has_epoch_    = true;
        if (has_phys_color_) {
            phys_snap = latest_phys_color_;
            send_phys = true;
        }
    }
    uint8_t wire[kWireEpochBytes]{};
    pack_epoch_info(info, wire);
    uint8_t wire_phys[kWirePhysColorBytes]{};
    if (send_phys) pack_phys_color(phys_snap, wire_phys);

    std::lock_guard<std::mutex> clk(clients_mu_);
    int sent_cnt = 0;
    for (intptr_t cs : active_clients_) {
        SockT s = from_raw(cs);
        bool ok = send_lvsp_frame(s, kMsgUllcEpochInfo, wire, kWireEpochBytes, 80);
        if (ok && send_phys) {
            (void)send_lvsp_frame(s, kMsgUllcPhysColorState, wire_phys, kWirePhysColorBytes, 80);
        }
        if (ok) {
            ++sent_cnt;
        } else if (s != kBadSock) {
#if defined(_WIN32)
            (void)::shutdown(s, SD_BOTH);
#else
            (void)::shutdown(s, SHUT_RDWR);
#endif
        }
    }
    return sent_cnt;
}

void UllcCamServer::tcp_accept_loop() {
    const SockT ls = from_raw(listen_sock_);
    while (running_.load(std::memory_order_acquire)) {
        if (!wait_sock_ready(ls, false, 100)) {
            continue;
        }
        sockaddr_in peer{};
#if defined(_WIN32)
        int plen = sizeof(peer);
#else
        socklen_t plen = sizeof(peer);
#endif
        SockT cs = ::accept(ls, reinterpret_cast<sockaddr*>(&peer), &plen);
        if (cs == kBadSock) continue;
        set_sock_nosigpipe_and_nodelay(cs);
        (void)set_nonblocking(cs, true);
        const intptr_t raw_cs = to_raw(cs);
        {
            std::lock_guard<std::mutex> lk(clients_mu_);
            active_clients_.push_back(raw_cs);
            ++active_client_handlers_;
        }
        std::thread(&UllcCamServer::handle_client_socket, this, raw_cs).detach();
    }
}

void UllcCamServer::handle_client_socket(intptr_t raw_sock) {
    SockT s = from_raw(raw_sock);
    while (running_.load(std::memory_order_acquire)) {
        if (!wait_sock_ready(s, false, 80)) {
            continue;
        }
        uint8_t mtype = 0u;
        std::vector<uint8_t> pay;
        if (!recv_lvsp_frame_blocking(s, mtype, pay, 350)) {
            char peek_c = 0;
            const auto pn = ::recv(s, &peek_c, 1, MSG_PEEK);
            if (pn == 0 || (pn < 0 && !sock_would_block())) break;
            continue;
        }

        if (mtype == kMsgUllcStart) {
            LV_UllcStartCmd cmd{};
            if (unpack_start_cmd(pay, cmd)) {
                if (cmd.stream_id == 0u) cmd.stream_id = stream_id_;
                LV_UllcStartAck ack{};
                ack.status    = -1;
                ack.stream_id = cmd.stream_id;
                ack.epoch_id  = 1u;
                copy_cstr(ack.camera_uuid, sizeof(ack.camera_uuid), uuid_.c_str());
                copy_cstr(ack.camera_name, sizeof(ack.camera_name), name_.c_str());

                LV_UllcOnStartCallback cb = nullptr;
                void* ud = nullptr;
                {
                    std::lock_guard<std::mutex> lk(cb_mu_);
                    cb = on_start_;
                    ud = cb_user_;
                }
                if (cb) {
                    ack.status = cb(&cmd, &ack, ud);
                } else {
                    ack.status = 0;
                }
                uint8_t wire_ack[kWireStartAckBytes]{};
                pack_start_ack(ack, wire_ack);
                (void)send_lvsp_frame(s, kMsgUllcStartAck, wire_ack, kWireStartAckBytes, 300);
            }
        } else if (mtype == kMsgUllcReconfig) {
            LV_UllcReconfigCmd rcmd{};
            if (unpack_reconfig(pay, rcmd)) {
                LV_UllcOnReconfigCallback cb = nullptr;
                void* ud = nullptr;
                {
                    std::lock_guard<std::mutex> lk(cb_mu_);
                    cb = on_reconfig_;
                    ud = cb_user_;
                }
                if (cb) cb(&rcmd, ud);
            }
        } else if (mtype == kMsgUllcStop) {
            LV_UllcStopCmd scmd{};
            if (pay.size() >= kWireStopBytes) {
                scmd.stream_id = r16(pay.data() + 0u);
                scmd.reason    = r16(pay.data() + 2u);
                LV_UllcOnStopCallback cb = nullptr;
                void* ud = nullptr;
                {
                    std::lock_guard<std::mutex> lk(cb_mu_);
                    cb = on_stop_;
                    ud = cb_user_;
                }
                if (cb) cb(&scmd, ud);
            }
            break;
        } else if (mtype == kMsgUllcCameraCtrl) {
            LV_UllcCameraCtrlCmd ccmd{};
            if (unpack_cam_ctrl(pay, ccmd)) {
                if (ccmd.stream_id == 0u) ccmd.stream_id = stream_id_;
                LV_UllcOnCameraCtrlCallback cb = nullptr;
                void* ud = nullptr;
                {
                    std::lock_guard<std::mutex> lk(cb_mu_);
                    cb = on_cam_ctrl_;
                    ud = cam_ctrl_cb_user_;
                }
                if (cb) cb(&ccmd, ud);
            }
        } else if (mtype == kMsgUllcCameraColorCtrl) {
            LV_UllcCameraColorCtrlCmd ccmd{};
            if (unpack_color_ctrl(pay, ccmd)) {
                if (ccmd.stream_id == 0u) ccmd.stream_id = stream_id_;
                LV_UllcOnCameraColorCtrlCallback cb = nullptr;
                void* ud = nullptr;
                {
                    std::lock_guard<std::mutex> lk(cb_mu_);
                    cb = on_color_ctrl_;
                    ud = color_ctrl_cb_user_;
                }
                if (cb) cb(&ccmd, ud);
                LV_UllcPhysColorTelemetry snap{};
                lv_ullc_phys_color_telemetry_init(&snap);
                snap.stream_id = stream_id_;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    if (has_phys_color_) snap = latest_phys_color_;
                    if (ccmd.studio_match_role <= LV_STUDIO_MATCH_ROLE_SLAVE) {
                        snap.studio_match_role = ccmd.studio_match_role;
                        latest_phys_color_.studio_match_role = ccmd.studio_match_role;
                    }
                    if ((ccmd.flags & LV_ULLC_COLOR_FLAG_RESET_AUTO) != 0u && ccmd.studio_match_role == LV_STUDIO_MATCH_ROLE_KEEP) {
                        snap.studio_match_role = LV_STUDIO_MATCH_ROLE_OFF;
                        latest_phys_color_.studio_match_role = LV_STUDIO_MATCH_ROLE_OFF;
                    }
                }
                uint8_t wire_st[kWirePhysColorBytes]{};
                pack_phys_color(snap, wire_st);
                (void)send_lvsp_frame(s, kMsgUllcPhysColorState, wire_st, kWirePhysColorBytes, 150);
            }
        } else if (mtype == kMsgUllcPhysColorQuery) {
            LV_UllcPhysColorTelemetry snap{};
            lv_ullc_phys_color_telemetry_init(&snap);
            snap.stream_id = stream_id_;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                if (has_phys_color_) snap = latest_phys_color_;
            }
            uint8_t wire_st[kWirePhysColorBytes]{};
            pack_phys_color(snap, wire_st);
            (void)send_lvsp_frame(s, kMsgUllcPhysColorState, wire_st, kWirePhysColorBytes, 150);
        } else if (mtype == kMsgCameraQuery) {
            uint8_t wire[kWireCamInfoBytes]{};
            w16(wire + 0u, bound_port_.load(std::memory_order_acquire));
            w16(wire + 2u, stream_id_);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                wire[4] = tally_state_;
            }
            wire[5] = contains_icase(codecs_.c_str(), "ullc") ? 1u : 0u;
            std::memcpy(wire + 8u,   uuid_.c_str(),   std::min<size_t>(47u, uuid_.size()));
            std::memcpy(wire + 56u,  name_.c_str(),   std::min<size_t>(63u, name_.size()));
            std::memcpy(wire + 120u, codecs_.c_str(), std::min<size_t>(47u, codecs_.size()));
            std::memcpy(wire + 168u, os_.c_str(),     std::min<size_t>(15u, os_.size()));
            (void)send_lvsp_frame(s, kMsgCameraInfo, wire, kWireCamInfoBytes, 200);
        } else if (mtype == kMsgTallyUpdate) {
            LV_UllcTallyUpdateCmd tcmd{};
            if (unpack_tally_update(pay, tcmd)) {
                if (tcmd.stream_id == 0u) tcmd.stream_id = stream_id_;
                bool accepted = false;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    if (tcmd.lease_epoch == 0u || tcmd.lease_epoch >= tally_lease_epoch_) {
                        tally_state_       = tcmd.tally_state;
                        tally_lease_epoch_ = tcmd.lease_epoch;
                        accepted           = true;
                    }
                }
                if (accepted) {
                    LV_UllcOnTallyUpdateCallback cb = nullptr;
                    void* ud = nullptr;
                    {
                        std::lock_guard<std::mutex> lk(cb_mu_);
                        cb = on_tally_;
                        ud = tally_cb_user_;
                    }
                    if (cb) cb(&tcmd, ud);
                }
            }
        } else if (mtype == kMsgDiagPullSnapshot) {
            const std::string snap = build_sanitized_diag_snapshot_json(name_);
            const uint16_t send_len = static_cast<uint16_t>(std::min<size_t>(snap.size(), 65535u));
            (void)send_lvsp_frame(s, kMsgDiagPullSnapshot,
                                  reinterpret_cast<const uint8_t*>(snap.data()), send_len, 800);
        }
    }

    {
        std::lock_guard<std::mutex> lk(clients_mu_);
        auto it = std::find(active_clients_.begin(), active_clients_.end(), raw_sock);
        if (it != active_clients_.end()) {
            active_clients_.erase(it);
        }
        close_sock(s);
        if (--active_client_handlers_ <= 0) {
            active_client_handlers_ = 0;
            clients_cv_.notify_all();
        }
    }
}

int UllcCamServer::format_discovery_response(const char* token, char* out_buf, size_t out_cap) {
    if (!token || !out_buf || out_cap == 0u) return 0;
    uint8_t tally = 0u;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        tally = tally_state_;
    }
    return std::snprintf(out_buf, out_cap, "%s%s|%u|%s|%s|%u|%s%s|%s",
                         kCamDiscRespPrefix,
                         token,
                         unsigned(bound_port_.load(std::memory_order_acquire)),
                         uuid_.c_str(),
                         codecs_.c_str(),
                         unsigned(tally),
                         kCamDiscOsTag,
                         os_.c_str(),
                         name_.c_str());
}

// ==============================================================================
// UllcPcClient (Studio PC Primary LVSP TCP Client)
// ==============================================================================
UllcPcClient::UllcPcClient() = default;
UllcPcClient::~UllcPcClient() { disconnect(); }

void UllcPcClient::disconnect() {
    std::lock_guard<std::mutex> lk(mu_);
    if (sock_ >= 0) {
        close_sock(from_raw(sock_));
        sock_ = -1;
    }
    rx_accum_.clear();
    epoch_queue_.clear();
    phys_color_queue_.clear();
}

bool UllcPcClient::is_connected() const noexcept {
    std::lock_guard<std::mutex> lk(mu_);
    return sock_ >= 0;
}

int UllcPcClient::connect_and_get_routed_ip(const char* camera_ip,
                                            uint16_t lvsp_port,
                                            char* out_routed_local_ip,
                                            size_t cap,
                                            int timeout_ms) {
    disconnect();
    if (!camera_ip || !*camera_ip) return LV_ERR_INVALID_ARG;
    const uint16_t port = (lvsp_port > 0u) ? lvsp_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    std::string local_ip;
    SockT s = connect_tcp_timeout(camera_ip, port, timeout_ms, &local_ip);
    if (s == kBadSock || local_ip.empty()) {
        if (s != kBadSock) close_sock(s);
        return LV_ERR_SOCKET;
    }

    std::lock_guard<std::mutex> lk(mu_);
    sock_            = to_raw(s);
    routed_local_ip_ = local_ip;
    camera_ip_       = camera_ip;
    camera_port_     = port;
    copy_cstr(out_routed_local_ip, cap, local_ip.c_str());
    return LV_OK;
}

int UllcPcClient::send_start(const LV_UllcStartCmd& cmd, LV_UllcStartAck& out_ack, int timeout_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    if (sock_ < 0) return LV_ERR_NOT_RUNNING;
    SockT s = from_raw(sock_);

    LV_UllcStartCmd eff = cmd;
    if (!eff.rx_ipv4[0] && !routed_local_ip_.empty()) {
        copy_cstr(eff.rx_ipv4, sizeof(eff.rx_ipv4), routed_local_ip_.c_str());
    }
    uint8_t wire[kWireStartBytes]{};
    pack_start_cmd(eff, wire);
    if (!send_lvsp_frame(s, kMsgUllcStart, wire, kWireStartBytes, timeout_ms)) {
        close_sock(s);
        sock_ = -1;
        return LV_ERR_SOCKET;
    }

    const uint64_t dl = steady_ms() + static_cast<uint64_t>(std::max(50, timeout_ms));
    while (steady_ms() < dl) {
        uint8_t mtype = 0u;
        std::vector<uint8_t> pay;
        const int rem = static_cast<int>(dl - steady_ms());
        if (!recv_lvsp_frame_blocking(s, mtype, pay, std::max(20, rem))) {
            return LV_ERR_SOCKET;
        }
        if (mtype == kMsgUllcStartAck && unpack_start_ack(pay, out_ack)) {
            return (out_ack.status == 0) ? LV_OK : LV_ERR_INTERNAL;
        }
        if (mtype == kMsgUllcEpochInfo) {
            LV_UllcEpochInfo ep{};
            if (unpack_epoch_info(pay, ep)) epoch_queue_.push_back(ep);
        } else if (mtype == kMsgUllcPhysColorState) {
            LV_UllcPhysColorTelemetry pt{};
            if (unpack_phys_color(pay, pt)) phys_color_queue_.push_back(pt);
        }
    }
    return LV_ERR_SOCKET;
}

int UllcPcClient::send_reconfig(const LV_UllcReconfigCmd& cmd) {
    std::lock_guard<std::mutex> lk(mu_);
    if (sock_ < 0) return LV_ERR_NOT_RUNNING;
    uint8_t wire[kWireReconfigBytes]{};
    pack_reconfig(cmd, wire);
    if (!send_lvsp_frame(from_raw(sock_), kMsgUllcReconfig, wire, kWireReconfigBytes, 250)) {
        close_sock(from_raw(sock_));
        sock_ = -1;
        return LV_ERR_SOCKET;
    }
    return LV_OK;
}

int UllcPcClient::send_camera_ctrl(const LV_UllcCameraCtrlCmd& cmd) {
    std::lock_guard<std::mutex> lk(mu_);
    if (sock_ < 0) return LV_ERR_NOT_RUNNING;
    uint8_t wire[kWireCamCtrlBytes]{};
    pack_cam_ctrl(cmd, wire);
    if (!send_lvsp_frame(from_raw(sock_), kMsgUllcCameraCtrl, wire, kWireCamCtrlBytes, 250)) {
        close_sock(from_raw(sock_));
        sock_ = -1;
        return LV_ERR_SOCKET;
    }
    return LV_OK;
}

int UllcPcClient::send_color_ctrl(const LV_UllcCameraColorCtrlCmd& cmd) {
    std::lock_guard<std::mutex> lk(mu_);
    if (sock_ < 0) return LV_ERR_NOT_RUNNING;
    uint8_t wire[kWireColorCtrlBytes]{};
    pack_color_ctrl(cmd, wire);
    if (!send_lvsp_frame(from_raw(sock_), kMsgUllcCameraColorCtrl, wire, kWireColorCtrlBytes, 250)) {
        close_sock(from_raw(sock_));
        sock_ = -1;
        return LV_ERR_SOCKET;
    }
    return LV_OK;
}

void UllcPcClient::drain_incoming_locked() {
    if (sock_ < 0) return;
    SockT s = from_raw(sock_);
    uint8_t tmp[512];
    while (true) {
        const auto n = ::recv(s, reinterpret_cast<char*>(tmp), sizeof(tmp), 0);
        if (n > 0) {
            rx_accum_.insert(rx_accum_.end(), tmp, tmp + n);
        } else {
            if (n == 0 || !sock_would_block()) {
                close_sock(s);
                sock_ = -1;
            }
            break;
        }
    }
    while (rx_accum_.size() >= kLvspFrameHdrBytes) {
        if (r32(rx_accum_.data()) != kLvspWireMagic) {
            rx_accum_.clear();
            break;
        }
        const uint8_t  mtype = rx_accum_[4];
        const uint16_t plen  = r16(rx_accum_.data() + 6u);
        if (rx_accum_.size() < kLvspFrameHdrBytes + plen) break;
        std::vector<uint8_t> pay(rx_accum_.begin() + kLvspFrameHdrBytes,
                                 rx_accum_.begin() + kLvspFrameHdrBytes + plen);
        rx_accum_.erase(rx_accum_.begin(), rx_accum_.begin() + kLvspFrameHdrBytes + plen);
        if (mtype == kMsgUllcEpochInfo) {
            LV_UllcEpochInfo ep{};
            if (unpack_epoch_info(pay, ep)) {
                if (epoch_queue_.size() >= 32u) epoch_queue_.pop_front();
                epoch_queue_.push_back(ep);
            }
        } else if (mtype == kMsgUllcPhysColorState) {
            LV_UllcPhysColorTelemetry pt{};
            if (unpack_phys_color(pay, pt)) {
                if (phys_color_queue_.size() >= 32u) phys_color_queue_.pop_front();
                phys_color_queue_.push_back(pt);
            }
        }
    }
}

int UllcPcClient::poll_epoch_info(LV_UllcEpochInfo& out_info) {
    std::lock_guard<std::mutex> lk(mu_);
    drain_incoming_locked();
    if (epoch_queue_.empty()) {
        return (sock_ < 0) ? LV_ERR_NOT_RUNNING : 0;
    }
    out_info = epoch_queue_.front();
    epoch_queue_.pop_front();
    return 1;
}

int UllcPcClient::poll_phys_color_state(LV_UllcPhysColorTelemetry& out_state) {
    std::lock_guard<std::mutex> lk(mu_);
    drain_incoming_locked();
    if (phys_color_queue_.empty()) {
        return (sock_ < 0) ? LV_ERR_NOT_RUNNING : 0;
    }
    out_state = phys_color_queue_.back(); // Always prefer freshest ISP telemetry snapshot
    phys_color_queue_.clear();
    return 1;
}

int UllcPcClient::send_stop_direct(const char* camera_ip,
                                   uint16_t lvsp_port,
                                   const LV_UllcStopCmd& cmd,
                                   int timeout_ms) {
    if (!camera_ip || !*camera_ip) return LV_ERR_INVALID_ARG;
    const uint16_t port = (lvsp_port > 0u) ? lvsp_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    SockT s = connect_tcp_timeout(camera_ip, port, timeout_ms, nullptr);
    if (s == kBadSock) return LV_ERR_SOCKET;
    uint8_t wire[kWireStopBytes]{};
    w16(wire + 0u, cmd.stream_id);
    w16(wire + 2u, cmd.reason);
    const bool ok = send_lvsp_frame(s, kMsgUllcStop, wire, kWireStopBytes, timeout_ms);
    close_sock(s);
    return ok ? LV_OK : LV_ERR_SOCKET;
}

int UllcPcClient::send_camera_ctrl_direct(const char* camera_ip,
                                          uint16_t lvsp_port,
                                          const LV_UllcCameraCtrlCmd& cmd,
                                          int timeout_ms) {
    if (!camera_ip || !*camera_ip) return LV_ERR_INVALID_ARG;
    const uint16_t port = (lvsp_port > 0u) ? lvsp_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    SockT s = connect_tcp_timeout(camera_ip, port, timeout_ms, nullptr);
    if (s == kBadSock) return LV_ERR_SOCKET;
    uint8_t wire[kWireCamCtrlBytes]{};
    pack_cam_ctrl(cmd, wire);
    const bool ok = send_lvsp_frame(s, kMsgUllcCameraCtrl, wire, kWireCamCtrlBytes, timeout_ms);
    close_sock(s);
    return ok ? LV_OK : LV_ERR_SOCKET;
}

int UllcPcClient::send_color_ctrl_direct(const char* camera_ip,
                                         uint16_t lvsp_port,
                                         const LV_UllcCameraColorCtrlCmd& cmd,
                                         LV_UllcPhysColorTelemetry* out_ack_state,
                                         int timeout_ms) {
    if (!camera_ip || !*camera_ip) return LV_ERR_INVALID_ARG;
    const uint16_t port = (lvsp_port > 0u) ? lvsp_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    SockT s = connect_tcp_timeout(camera_ip, port, timeout_ms, nullptr);
    if (s == kBadSock) return LV_ERR_SOCKET;
    uint8_t wire[kWireColorCtrlBytes]{};
    pack_color_ctrl(cmd, wire);
    const bool ok = send_lvsp_frame(s, kMsgUllcCameraColorCtrl, wire, kWireColorCtrlBytes, timeout_ms);
    if (ok && out_ack_state) {
        uint8_t mtype = 0u;
        std::vector<uint8_t> pay;
        if (recv_lvsp_frame_blocking(s, mtype, pay, std::max(40, timeout_ms)) &&
            mtype == kMsgUllcPhysColorState) {
            (void)unpack_phys_color(pay, *out_ack_state);
        }
    }
    close_sock(s);
    return ok ? LV_OK : LV_ERR_SOCKET;
}

int UllcPcClient::query_phys_color_direct(const char* camera_ip,
                                          uint16_t lvsp_port,
                                          LV_UllcPhysColorTelemetry* out_state,
                                          int timeout_ms) {
    if (!camera_ip || !*camera_ip || !out_state) return LV_ERR_INVALID_ARG;
    const uint16_t port = (lvsp_port > 0u) ? lvsp_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    SockT s = connect_tcp_timeout(camera_ip, port, timeout_ms, nullptr);
    if (s == kBadSock) return LV_ERR_SOCKET;
    bool got = false;
    if (send_lvsp_frame(s, kMsgUllcPhysColorQuery, nullptr, 0u, timeout_ms)) {
        uint8_t mtype = 0u;
        std::vector<uint8_t> pay;
        if (recv_lvsp_frame_blocking(s, mtype, pay, std::max(40, timeout_ms)) &&
            mtype == kMsgUllcPhysColorState &&
            unpack_phys_color(pay, *out_state)) {
            got = true;
        }
    }
    close_sock(s);
    return got ? LV_OK : LV_ERR_SOCKET;
}

int UllcPcClient::send_tally_update(const LV_UllcTallyUpdateCmd& cmd) {
    std::lock_guard<std::mutex> lk(mu_);
    SockT s = from_raw(sock_);
    if (s == kBadSock) return LV_ERR_NOT_RUNNING;
    uint8_t wire[kWireTallyUpdateBytes]{};
    pack_tally_update(cmd, wire);
    return send_lvsp_frame(s, kMsgTallyUpdate, wire, kWireTallyUpdateBytes, 200) ? LV_OK : LV_ERR_SOCKET;
}

int UllcPcClient::send_tally_update_direct(const char* camera_ip,
                                           uint16_t lvsp_port,
                                           const LV_UllcTallyUpdateCmd& cmd,
                                           int timeout_ms) {
    if (!camera_ip || !*camera_ip) return LV_ERR_INVALID_ARG;
    const uint16_t port = (lvsp_port > 0u) ? lvsp_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    SockT s = connect_tcp_timeout(camera_ip, port, timeout_ms, nullptr);
    if (s == kBadSock) return LV_ERR_SOCKET;
    uint8_t wire[kWireTallyUpdateBytes]{};
    pack_tally_update(cmd, wire);
    const bool ok = send_lvsp_frame(s, kMsgTallyUpdate, wire, kWireTallyUpdateBytes, timeout_ms);
    close_sock(s);
    return ok ? LV_OK : LV_ERR_SOCKET;
}

int UllcPcClient::diag_pull_peer_snapshot(const char* host,
                                          uint16_t port,
                                          std::string& out_json,
                                          int timeout_ms) {
    out_json.clear();
    if (!host || !*host) return LV_ERR_INVALID_ARG;
    const uint16_t p = (port > 0u) ? port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    SockT s = connect_tcp_timeout(host, p, timeout_ms, nullptr);
    if (s == kBadSock) return LV_ERR_SOCKET;
    bool got = false;
    if (send_lvsp_frame(s, kMsgDiagPullSnapshot, nullptr, 0u, timeout_ms)) {
        uint8_t mtype = 0u;
        std::vector<uint8_t> pay;
        if (recv_lvsp_frame_blocking(s, mtype, pay, std::max(150, timeout_ms)) &&
            mtype == kMsgDiagPullSnapshot) {
            out_json.assign(reinterpret_cast<const char*>(pay.data()), pay.size());
            got = !out_json.empty();
        }
    }
    close_sock(s);
    return got ? LV_OK : LV_ERR_SOCKET;
}

// ==============================================================================
// Dual-Engine Camera Discovery (`_lanvid._tcp` mDNS DNS-SD + `LVCAM_PRB` UDP)
// ==============================================================================
int discover_lanvid_cameras(int timeout_ms, LV_DiscoveredCamera* out_cams, int max_cams) {
    if (!out_cams || max_cams <= 0) return 0;
    ensure_sockets_init();

    SockT udp_sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp_sock == kBadSock) return 0;
    int one = 1;
    (void)::setsockopt(udp_sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&one), sizeof(one));
    (void)::setsockopt(udp_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
    sockaddr_in any{};
    any.sin_family      = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    any.sin_port        = 0;
    (void)::bind(udp_sock, reinterpret_cast<const sockaddr*>(&any), sizeof(any));
    (void)set_nonblocking(udp_sock, true);

    SockT mdns_sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (mdns_sock != kBadSock) {
        (void)::setsockopt(mdns_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
        (void)::bind(mdns_sock, reinterpret_cast<const sockaddr*>(&any), sizeof(any));
        (void)set_nonblocking(mdns_sock, true);
    }

    const uint64_t t0 = steady_ms();
    char probe_pkt[64]{};
    const int probe_len = std::snprintf(probe_pkt, sizeof(probe_pkt), "%s%llu",
                                        kCamDiscProbePrefix, static_cast<unsigned long long>(t0));

    uint8_t mdns_q_qu[64]{};
    const size_t mdns_q_len = build_mdns_lanvid_ptr_query(mdns_q_qu);
    uint8_t mdns_q_qm[64]{};
    std::memcpy(mdns_q_qm, mdns_q_qu, mdns_q_len);
    if (mdns_q_len >= 2u) {
        mdns_q_qm[mdns_q_len - 2u] = 0x00u; // Standard QM (Multicast-Response) for Android MdnsAdvertiser
    }
    sockaddr_in mdns_dst{};
    mdns_dst.sin_family = AF_INET;
    mdns_dst.sin_port   = htons(5353);
    (void)::inet_pton(AF_INET, "224.0.0.251", &mdns_dst.sin_addr);

    const auto ifaces = list_network_interfaces();
    const auto arp_neighbors = collect_lan_unicast_candidates(ifaces);

    // Multicast mDNS listener on 0.0.0.0:5353 joined to 224.0.0.251 across all active LAN NICs:
    // Android 14–16 MdnsAdvertiser responds to `_lanvid._tcp.local.` PTR queries exclusively via multicast
    // 224.0.0.251:5353 (not unicast to ephemeral ports), so joining :5353 guarantees 100% discovery even if
    // the Wi-Fi router filters subnet-directed UDP broadcast :5028!
    SockT mdns_mcast_sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (mdns_mcast_sock != kBadSock) {
        (void)::setsockopt(mdns_mcast_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
#if defined(SO_REUSEPORT) && !defined(_WIN32)
        (void)::setsockopt(mdns_mcast_sock, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
        sockaddr_in mbind{};
        mbind.sin_family      = AF_INET;
        mbind.sin_addr.s_addr = htonl(INADDR_ANY);
        mbind.sin_port        = htons(5353);
        if (::bind(mdns_mcast_sock, reinterpret_cast<const sockaddr*>(&mbind), sizeof(mbind)) == 0) {
            (void)set_nonblocking(mdns_mcast_sock, true);
            in_addr grp{};
            (void)::inet_pton(AF_INET, "224.0.0.251", &grp);
            bool joined_any = false;
            for (const auto& nif : ifaces) {
                if (nif.is_loopback || nif.ipv4.empty()) continue;
                ip_mreq mr{};
                mr.imr_multiaddr = grp;
                if (::inet_pton(AF_INET, nif.ipv4.c_str(), &mr.imr_interface) == 1) {
                    if (::setsockopt(mdns_mcast_sock, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                                     reinterpret_cast<const char*>(&mr), sizeof(mr)) == 0) {
                        joined_any = true;
                    }
                }
            }
            if (!joined_any) {
                ip_mreq mr{};
                mr.imr_multiaddr        = grp;
                mr.imr_interface.s_addr = htonl(INADDR_ANY);
                (void)::setsockopt(mdns_mcast_sock, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                                   reinterpret_cast<const char*>(&mr), sizeof(mr));
            }
        } else {
            close_sock(mdns_mcast_sock);
            mdns_mcast_sock = kBadSock;
        }
    }

    auto send_queries = [&]() {
        // 1) Localhost loopback (supports local unit tests + USB reverse tether)
        sockaddr_in lo{};
        lo.sin_family      = AF_INET;
        lo.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        lo.sin_port        = htons(LV_CAMERA_DISCOVERY_PORT);
        (void)::sendto(udp_sock, probe_pkt, probe_len, 0, reinterpret_cast<const sockaddr*>(&lo), sizeof(lo));

        // 1b) Direct 802.11-ACK-protected unicast UDP `:5028` fast-probes to active LAN ARP neighbors:
        // immune to Wi-Fi router broadcast/multicast DTIM drops and Windows `:5353` multi-process contention (~2-4 ms)!
        for (uint32_t nip_h : arp_neighbors) {
            sockaddr_in uc{};
            uc.sin_family      = AF_INET;
            uc.sin_addr.s_addr = htonl(nip_h);
            uc.sin_port        = htons(LV_CAMERA_DISCOVERY_PORT);
            (void)::sendto(udp_sock, probe_pkt, probe_len, 0, reinterpret_cast<const sockaddr*>(&uc), sizeof(uc));
        }

        // 2) Directed subnet broadcast + per-NIC mDNS `_lanvid._tcp.local.` multicast (QU + QM) across all UP interfaces
        for (const auto& nif : ifaces) {
            if (nif.is_loopback) continue;
            if (!nif.broadcast_ipv4.empty()) {
                sockaddr_in bc{};
                bc.sin_family = AF_INET;
                bc.sin_port   = htons(LV_CAMERA_DISCOVERY_PORT);
                if (::inet_pton(AF_INET, nif.broadcast_ipv4.c_str(), &bc.sin_addr) == 1) {
                    (void)::sendto(udp_sock, probe_pkt, probe_len, 0, reinterpret_cast<const sockaddr*>(&bc), sizeof(bc));
                }
            }
            if (mdns_sock != kBadSock && !nif.ipv4.empty()) {
                in_addr mif{};
                if (::inet_pton(AF_INET, nif.ipv4.c_str(), &mif) == 1) {
                    (void)::setsockopt(mdns_sock, IPPROTO_IP, IP_MULTICAST_IF,
                                       reinterpret_cast<const char*>(&mif), sizeof(mif));
                    (void)::sendto(mdns_sock, reinterpret_cast<const char*>(mdns_q_qu),
                                   static_cast<int>(mdns_q_len), 0,
                                   reinterpret_cast<const sockaddr*>(&mdns_dst), sizeof(mdns_dst));
                    (void)::sendto(mdns_sock, reinterpret_cast<const char*>(mdns_q_qm),
                                   static_cast<int>(mdns_q_len), 0,
                                   reinterpret_cast<const sockaddr*>(&mdns_dst), sizeof(mdns_dst));
                }
            }
        }
        if (mdns_sock != kBadSock) {
            (void)::sendto(mdns_sock, reinterpret_cast<const char*>(mdns_q_qm),
                           static_cast<int>(mdns_q_len), 0,
                           reinterpret_cast<const sockaddr*>(&mdns_dst), sizeof(mdns_dst));
        }
    };

    send_queries();
    const uint64_t total_ms = static_cast<uint64_t>(std::clamp(timeout_ms, 40, 2500));
    const uint64_t deadline = t0 + total_ms;
    bool sent_retry = false;

    std::vector<LV_DiscoveredCamera> found;
    found.reserve(static_cast<size_t>(std::min(max_cams, 16)));
    const size_t rsp_pfx_len = std::strlen(kCamDiscRespPrefix);

    while (steady_ms() < deadline) {
        const uint64_t now = steady_ms();
        if (!sent_retry && (now - t0) >= total_ms / 2u) {
            send_queries();
            sent_retry = true;
        }
#if defined(_WIN32)
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(udp_sock, &rfds);
        if (mdns_sock != kBadSock) FD_SET(mdns_sock, &rfds);
        if (mdns_mcast_sock != kBadSock) FD_SET(mdns_mcast_sock, &rfds);
        timeval tv{};
        const uint64_t rem = std::min<uint64_t>(25ull, deadline - now);
        tv.tv_sec  = 0;
        tv.tv_usec = static_cast<int>(rem * 1000ull);
        if (::select(0, &rfds, nullptr, nullptr, &tv) <= 0) continue;
        const bool udp_ready        = FD_ISSET(udp_sock, &rfds) != 0;
        const bool mdns_uni_ready   = (mdns_sock != kBadSock) && (FD_ISSET(mdns_sock, &rfds) != 0);
        const bool mdns_mcast_ready = (mdns_mcast_sock != kBadSock) && (FD_ISSET(mdns_mcast_sock, &rfds) != 0);
#else
        pollfd pfds[3]{};
        nfds_t nfds = 0;
        pfds[nfds++] = pollfd{udp_sock, POLLIN, 0};
        const int idx_uni = (mdns_sock != kBadSock) ? static_cast<int>(nfds) : -1;
        if (mdns_sock != kBadSock) pfds[nfds++] = pollfd{mdns_sock, POLLIN, 0};
        const int idx_mc = (mdns_mcast_sock != kBadSock) ? static_cast<int>(nfds) : -1;
        if (mdns_mcast_sock != kBadSock) pfds[nfds++] = pollfd{mdns_mcast_sock, POLLIN, 0};
        const int rem_ms = static_cast<int>(std::min<uint64_t>(25ull, deadline - now));
        if (::poll(pfds, nfds, rem_ms) <= 0) continue;
        const bool udp_ready        = (pfds[0].revents & POLLIN) != 0;
        const bool mdns_uni_ready   = (idx_uni >= 0) && ((pfds[idx_uni].revents & POLLIN) != 0);
        const bool mdns_mcast_ready = (idx_mc >= 0) && ((pfds[idx_mc].revents & POLLIN) != 0);
#endif

        if (udp_ready) {
            char buf[512]{};
            sockaddr_in from{};
#if defined(_WIN32)
            int flen = sizeof(from);
#else
            socklen_t flen = sizeof(from);
#endif
            while (true) {
                const auto n = ::recvfrom(udp_sock, buf, sizeof(buf) - 1, 0,
                                          reinterpret_cast<sockaddr*>(&from), &flen);
                if (n <= static_cast<int>(rsp_pfx_len)) break;
                buf[n] = '\0';
                if (std::strncmp(buf, kCamDiscRespPrefix, rsp_pfx_len) != 0) continue;

                // Format: LVCAM_RSP|<token>|<lvsp_port>|<uuid>|<codecs>|<tally>|[os:<platform>|]<name>
                std::vector<std::string> parts;
                const char* p = buf + rsp_pfx_len;
                while (parts.size() < 5u) {
                    const char* bar = std::strchr(p, '|');
                    if (!bar) break;
                    parts.emplace_back(p, static_cast<size_t>(bar - p));
                    p = bar + 1;
                }
                parts.emplace_back(p);
                if (parts.size() >= 6u) {
                    LV_DiscoveredCamera cam{};
                    char ip_s[INET_ADDRSTRLEN]{};
                    ::inet_ntop(AF_INET, &from.sin_addr, ip_s, sizeof(ip_s));
                    copy_cstr(cam.ip,     sizeof(cam.ip),     ip_s);
                    copy_cstr(cam.uuid,   sizeof(cam.uuid),   parts[2].c_str());
                    copy_cstr(cam.codecs, sizeof(cam.codecs), parts[3].c_str());
                    std::string nm = parts[5];
                    const size_t tag_len = std::strlen(kCamDiscOsTag);
                    if (nm.compare(0, tag_len, kCamDiscOsTag) == 0) {
                        const size_t bar = nm.find('|', tag_len);
                        if (bar != std::string::npos) {
                            copy_cstr(cam.os, sizeof(cam.os), nm.substr(tag_len, bar - tag_len).c_str());
                            nm.erase(0, bar + 1);
                        }
                    }
                    copy_cstr(cam.name,   sizeof(cam.name),   nm.c_str());
                    const int lp = std::atoi(parts[1].c_str());
                    cam.lvsp_port     = static_cast<uint16_t>((lp > 0 && lp < 65536) ? lp : LV_DEFAULT_LVSP_CTRL_PORT);
                    cam.stream_id     = fnv1a_16_nonzero_uuid(cam.uuid);
                    cam.supports_ullc = contains_icase(cam.codecs, "ullc") ? 1u : 0u;
                    cam.tally_state   = static_cast<uint8_t>(std::clamp(std::atoi(parts[4].c_str()), 0, 2));
                    cam.rtt_ms        = static_cast<uint16_t>(std::max<uint64_t>(1ull, steady_ms() - t0));
                    merge_camera(found, max_cams, cam);
                }
            }
        }

        auto drain_mdns_sock = [&](SockT ms) {
            uint8_t mpkt[1500]{};
            sockaddr_in from{};
#if defined(_WIN32)
            int flen = sizeof(from);
#else
            socklen_t flen = sizeof(from);
#endif
            while (true) {
                flen = sizeof(from);
                const auto n = ::recvfrom(ms, reinterpret_cast<char*>(mpkt), sizeof(mpkt), 0,
                                          reinterpret_cast<sockaddr*>(&from), &flen);
                if (n <= 12) break;
                char ip_s[INET_ADDRSTRLEN]{};
                ::inet_ntop(AF_INET, &from.sin_addr, ip_s, sizeof(ip_s));
                LV_DiscoveredCamera cam{};
                if (parse_mdns_lanvid_response(mpkt, static_cast<size_t>(n), ip_s, cam)) {
                    cam.rtt_ms = static_cast<uint16_t>(std::max<uint64_t>(1ull, steady_ms() - t0));
                    merge_camera(found, max_cams, cam);
                }
            }
        };
        if (mdns_uni_ready) drain_mdns_sock(mdns_sock);
        if (mdns_mcast_ready) drain_mdns_sock(mdns_mcast_sock);
    }

    close_sock(udp_sock);
    if (mdns_sock != kBadSock) close_sock(mdns_sock);
    if (mdns_mcast_sock != kBadSock) close_sock(mdns_mcast_sock);

    const int cnt = std::min<int>(static_cast<int>(found.size()), max_cams);
    for (int i = 0; i < cnt; ++i) {
        out_cams[i] = found[static_cast<size_t>(i)];
    }
    return cnt;
}

int query_lanvid_camera_ip(const char* camera_ip, uint16_t lvsp_port,
                           LV_DiscoveredCamera* out_cam, int timeout_ms) {
    if (!camera_ip || !*camera_ip || !out_cam) return LV_ERR_INVALID_ARG;
    const uint16_t port = (lvsp_port > 0u) ? lvsp_port : uint16_t(LV_DEFAULT_LVSP_CTRL_PORT);
    const uint64_t t0 = steady_ms();
    SockT s = connect_tcp_timeout(camera_ip, port, timeout_ms, nullptr);
    if (s == kBadSock) return LV_ERR_SOCKET;
    if (!send_lvsp_frame(s, kMsgCameraQuery, nullptr, 0u, timeout_ms)) {
        close_sock(s);
        return LV_ERR_SOCKET;
    }
    uint8_t mtype = 0u;
    std::vector<uint8_t> pay;
    const bool ok = recv_lvsp_frame_blocking(s, mtype, pay, timeout_ms);
    close_sock(s);
    if (!ok || mtype != kMsgCameraInfo || pay.size() < kWireCamInfoMinBytes) {
        return LV_ERR_SOCKET;
    }

    std::memset(out_cam, 0, sizeof(*out_cam));
    out_cam->lvsp_port     = r16(pay.data() + 0u);
    out_cam->stream_id     = r16(pay.data() + 2u);
    out_cam->tally_state   = pay[4];
    out_cam->supports_ullc = pay[5];
    copy_cstr(out_cam->ip, sizeof(out_cam->ip), camera_ip);
    std::memcpy(out_cam->uuid,   pay.data() + 8u,   47u); out_cam->uuid[47]   = '\0';
    std::memcpy(out_cam->name,   pay.data() + 56u,  63u); out_cam->name[63]   = '\0';
    std::memcpy(out_cam->codecs, pay.data() + 120u, 47u); out_cam->codecs[47] = '\0';
    if (pay.size() >= kWireCamInfoBytes) {
        std::memcpy(out_cam->os, pay.data() + 168u, 15u); out_cam->os[15] = '\0';
    }
    if (out_cam->stream_id == 0u) {
        out_cam->stream_id = fnv1a_16_nonzero_uuid(out_cam->uuid);
    }
    out_cam->rtt_ms = static_cast<uint16_t>(std::max<uint64_t>(1ull, steady_ms() - t0));
    return LV_OK;
}

} // namespace lv
