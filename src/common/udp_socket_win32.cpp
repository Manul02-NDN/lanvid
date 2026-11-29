// Windows Winsock2 UDP socket implementation.

#include "common/udp_socket.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <thread>

#include <winsock2.h>
#include <ws2tcpip.h>

#include "common/clock.hpp"

namespace NET_COMMON_NS {

namespace {

void set_sockbuf_best_effort(SOCKET s, int opt, int requested) {
    if (requested <= 0) return;
    static constexpr int kSteps[] = {
        32 * 1024 * 1024, 16 * 1024 * 1024, 12 * 1024 * 1024, 8 * 1024 * 1024,
        4 * 1024 * 1024,  2 * 1024 * 1024,  1 * 1024 * 1024,  512 * 1024,
        256 * 1024,
    };
    if (::setsockopt(s, SOL_SOCKET, opt, reinterpret_cast<const char*>(&requested), sizeof(requested)) == 0) return;
    for (int sz : kSteps) {
        if (sz >= requested) continue;
        if (::setsockopt(s, SOL_SOCKET, opt, reinterpret_cast<const char*>(&sz), sizeof(sz)) == 0) return;
    }
}

void micro_backoff_us(uint64_t wait_us) {
    const uint64_t deadline = now_us() + wait_us;
    while (now_us() < deadline) {
        std::this_thread::yield();
    }
}

struct WsaInit {
    bool ok = false;
    WsaInit() {
        WSADATA d{};
        ok = (WSAStartup(MAKEWORD(2, 2), &d) == 0);
    }
    ~WsaInit() {
        if (ok) WSACleanup();
    }
};

bool ensure_wsa() {
    static WsaInit w;
    return w.ok;
}

}  // namespace

bool Endpoint::parse(const std::string& ip, uint16_t p, Endpoint& out) {
    ensure_wsa();
    in_addr addr{};
    if (ip.empty() || ip == "0.0.0.0") {
        addr.s_addr = INADDR_ANY;
    } else if (inet_pton(AF_INET, ip.c_str(), &addr) != 1) {
        return false;
    }
    out.ipv4_be = addr.s_addr;
    out.port = p;
    return true;
}

std::string Endpoint::to_string() const {
    char ipbuf[INET_ADDRSTRLEN]{};
    in_addr addr{};
    addr.s_addr = ipv4_be;
    inet_ntop(AF_INET, &addr, ipbuf, sizeof(ipbuf));
    char out[64];
    std::snprintf(out, sizeof(out), "%s:%u", ipbuf, unsigned(port));
    return out;
}

UdpSocket::~UdpSocket() { close(); }

bool UdpSocket::is_open() const { return fd_ != INVALID_SOCKET; }

bool UdpSocket::open() {
    close();
    if (!ensure_wsa()) return false;
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    // Prevent ICMP Port Unreachable from causing WSAECONNRESET on subsequent recvfrom() calls.
    BOOL new_behavior = FALSE;
    DWORD bytes_returned = 0;
    constexpr DWORD kSioUdpConnreset = 0x9800000Cu;
    WSAIoctl(s, kSioUdpConnreset, &new_behavior, sizeof(new_behavior), nullptr, 0, &bytes_returned,
             nullptr, nullptr);
    fd_ = uintptr_t(s);
    cached_tos_.store(-1, std::memory_order_relaxed);
    return true;
}

void UdpSocket::close() {
    if (!is_open()) return;
    ::closesocket(SOCKET(fd_));
    fd_ = INVALID_SOCKET;
    cached_tos_.store(-1, std::memory_order_relaxed);
}

bool UdpSocket::is_multicast_ip(const std::string& ip) {
    ensure_wsa();
    in_addr addr{};
    if (ip.empty() || inet_pton(AF_INET, ip.c_str(), &addr) != 1) return false;
    const uint32_t host_ip = ntohl(addr.s_addr);
    return (host_ip & 0xF0000000u) == 0xE0000000u;
}

bool UdpSocket::bind_multicast(const std::string& group_ip, uint16_t port, const std::string& iface_ip) {
    if (!is_open() || !is_multicast_ip(group_ip)) return false;
    BOOL reuse = TRUE;
    ::setsockopt(SOCKET(fd_), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port = htons(port);
    if (::bind(SOCKET(fd_), reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) return false;

    ip_mreq mreq{};
    if (inet_pton(AF_INET, group_ip.c_str(), &mreq.imr_multiaddr) != 1) return false;
    if (!iface_ip.empty() && iface_ip != "0.0.0.0" && iface_ip != "auto") {
        if (inet_pton(AF_INET, iface_ip.c_str(), &mreq.imr_interface) != 1) {
            mreq.imr_interface.s_addr = INADDR_ANY;
        }
    } else {
        mreq.imr_interface.s_addr = INADDR_ANY;
    }
    return ::setsockopt(SOCKET(fd_), IPPROTO_IP, IP_ADD_MEMBERSHIP,
                        reinterpret_cast<const char*>(&mreq), sizeof(mreq)) == 0;
}

bool UdpSocket::set_multicast_loop_and_ttl(bool loop, int ttl) {
    if (!is_open()) return false;
    DWORD loop_val = loop ? 1 : 0;
    DWORD ttl_val = DWORD(ttl < 1 ? 1 : (ttl > 255 ? 255 : ttl));
    const bool ok1 = ::setsockopt(SOCKET(fd_), IPPROTO_IP, IP_MULTICAST_LOOP,
                                  reinterpret_cast<const char*>(&loop_val), sizeof(loop_val)) == 0;
    const bool ok2 = ::setsockopt(SOCKET(fd_), IPPROTO_IP, IP_MULTICAST_TTL,
                                  reinterpret_cast<const char*>(&ttl_val), sizeof(ttl_val)) == 0;
    return ok1 && ok2;
}

bool UdpSocket::bind(const std::string& ip, uint16_t port) {
    if (!is_open()) return false;
    if (is_multicast_ip(ip)) {
        return bind_multicast(ip, port);
    }
    Endpoint ep;
    if (!Endpoint::parse(ip, port, ep)) return false;

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = ep.ipv4_be;
    sa.sin_port = htons(ep.port);
    return ::bind(SOCKET(fd_), reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) == 0;
}

bool UdpSocket::bind_to_interface(const std::string& local_ip, uint16_t port,
                                  uint32_t if_index, const std::string& /*if_name*/) {
    if (!is_open()) return false;
    const std::string ip = (local_ip.empty() || local_ip == "auto") ? "0.0.0.0" : local_ip;
    if (!bind(ip, port)) return false;
    if (ip != "0.0.0.0") {
        Endpoint ep{};
        if (Endpoint::parse(ip, 0, ep)) {
            in_addr addr{};
            addr.s_addr = ep.ipv4_be;
            (void)::setsockopt(SOCKET(fd_), IPPROTO_IP, IP_MULTICAST_IF,
                               reinterpret_cast<const char*>(&addr), sizeof(addr));
        }
#if defined(IP_UNICAST_IF)
        if (if_index != 0) {
            DWORD idx_be = htonl(if_index);
            (void)::setsockopt(SOCKET(fd_), IPPROTO_IP, IP_UNICAST_IF,
                               reinterpret_cast<const char*>(&idx_be), sizeof(idx_be));
        }
#endif
    }
    return true;
}

uint16_t UdpSocket::local_port() const {
    if (!is_open()) return 0;
    sockaddr_in sa{};
    int len = sizeof(sa);
    if (::getsockname(SOCKET(fd_), reinterpret_cast<sockaddr*>(&sa), &len) != 0) return 0;
    return ntohs(sa.sin_port);
}

void UdpSocket::set_buffer_sizes(int send_bytes, int recv_bytes) {
    if (!is_open()) return;
    set_sockbuf_best_effort(SOCKET(fd_), SO_SNDBUF, send_bytes);
    set_sockbuf_best_effort(SOCKET(fd_), SO_RCVBUF, recv_bytes);
}

bool UdpSocket::set_tos(int tos_value) const {
    if (!is_open()) return false;
    if (cached_tos_.load(std::memory_order_relaxed) == tos_value) return true;
    int tos = tos_value;
    const bool ok =
        ::setsockopt(SOCKET(fd_), IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos)) == 0;
    if (ok) cached_tos_.store(tos_value, std::memory_order_relaxed);
    return ok;
}

bool UdpSocket::set_qos_class(QosTrafficClass cls) const {
    switch (cls) {
        case QosTrafficClass::kSyncControl:
            // Priority hierarchy: CS7 (0xE0) -> CS6 (0xC0) -> EF (0xB8, highest unprivileged WMM AC_VO on Windows).
            return set_tos(kDscpCs7Tos) || set_tos(kDscpCs6Tos) || set_tos(kDscpEfTos);
        case QosTrafficClass::kAudio:
            return set_tos(kDscpEfTos);
        case QosTrafficClass::kVideo:
            return set_tos(kDscpAf41Tos);
        case QosTrafficClass::kBestEffort:
        default:
            return set_tos(0);
    }
}

bool UdpSocket::set_low_latency_qos() {
    return set_qos_class(QosTrafficClass::kAudio);
}

int UdpSocket::tos() const {
    if (!is_open()) return -1;
    int v = 0;
    int l = sizeof(v);
    return ::getsockopt(SOCKET(fd_), IPPROTO_IP, IP_TOS, reinterpret_cast<char*>(&v), &l) == 0 ? v : -1;
}

int UdpSocket::send_buffer_bytes() const {
    int v = 0;
    int l = sizeof(v);
    return (is_open() && ::getsockopt(SOCKET(fd_), SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&v), &l) == 0) ? v : -1;
}

int UdpSocket::recv_buffer_bytes() const {
    int v = 0;
    int l = sizeof(v);
    return (is_open() && ::getsockopt(SOCKET(fd_), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&v), &l) == 0) ? v : -1;
}

bool UdpSocket::set_recv_timeout_ms(int ms) {
    if (!is_open()) return false;
    DWORD tv = DWORD(ms < 0 ? 0 : ms);
    return ::setsockopt(SOCKET(fd_), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv),
                        sizeof(tv)) == 0;
}

bool UdpSocket::set_nonblocking(bool nb) {
    if (!is_open()) return false;
    u_long mode = nb ? 1u : 0u;
    return ::ioctlsocket(SOCKET(fd_), FIONBIO, &mode) == 0;
}

int UdpSocket::send_to(const uint8_t* data, size_t len, const Endpoint& dst) const {
    if (!is_open()) return -1;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = dst.ipv4_be;
    sa.sin_port = htons(dst.port);
    for (int attempt = 0; attempt < 4; ++attempt) {
        const int n = ::sendto(SOCKET(fd_), reinterpret_cast<const char*>(data), int(len), 0,
                               reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
        if (n != SOCKET_ERROR) return n;
        const int err = WSAGetLastError();
        if ((err == WSAEWOULDBLOCK || err == WSAENOBUFS) && attempt < 3) {
            micro_backoff_us(120ull * uint64_t(attempt + 1));
            continue;
        }
        return -1;
    }
    return -1;
}

int UdpSocket::send_to_qos(const uint8_t* data, size_t len, const Endpoint& dst, QosTrafficClass cls) const {
    (void)set_qos_class(cls);
    return send_to(data, len, dst);
}

int UdpSocket::send_batch_qos(const DatagramView* msgs, int count, const Endpoint& dst, QosTrafficClass cls) const {
    (void)set_qos_class(cls);
    return send_batch(msgs, count, dst);
}

int UdpSocket::recv_from(uint8_t* buf, size_t cap, Endpoint& src) const {
    if (!is_open()) return -1;
    sockaddr_in sa{};
    int salen = sizeof(sa);
    const int n = ::recvfrom(SOCKET(fd_), reinterpret_cast<char*>(buf), int(cap), 0,
                             reinterpret_cast<sockaddr*>(&sa), &salen);
    if (n == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        if (err == WSAETIMEDOUT || err == WSAEWOULDBLOCK) return 0;
        return -1;
    }
    src.ipv4_be = sa.sin_addr.s_addr;
    src.port = ntohs(sa.sin_port);
    return int(n);
}

int UdpSocket::send_batch(const DatagramView* msgs, int count, const Endpoint& dst) const {
    if (!is_open() || !msgs || count <= 0) return 0;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = dst.ipv4_be;
    sa.sin_port = htons(dst.port);
    // Bound total WSAEWOULDBLOCK/WSAENOBUFS backoff across the batch to <= 1.2 ms so a saturated
    // Windows Wi-Fi NIC TX queue never stalls capture/encode; let FEC/AIMD absorb transient drops.
    constexpr uint64_t kMaxBatchBackoffUs = 1200;
    int sent = 0;
    uint64_t batch_backoff_us = 0;
    for (int i = 0; i < count; ++i) {
        bool pkt_ok = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const int n = ::sendto(SOCKET(fd_), reinterpret_cast<const char*>(msgs[i].data), int(msgs[i].len), 0,
                                   reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
            if (n == int(msgs[i].len)) {
                ++sent;
                pkt_ok = true;
                break;
            }
            const int err = (n == SOCKET_ERROR) ? WSAGetLastError() : 0;
            if ((err == WSAEWOULDBLOCK || err == WSAENOBUFS) && attempt < 2 &&
                batch_backoff_us < kMaxBatchBackoffUs) {
                const uint64_t wait_us = 150ull * uint64_t(attempt + 1);
                micro_backoff_us(wait_us);
                batch_backoff_us += wait_us;
                continue;
            }
            break;
        }
        if (!pkt_ok && batch_backoff_us >= kMaxBatchBackoffUs) {
            break;
        }
    }
    return sent;
}

int UdpSocket::recv_batch(RecvDatagram* msgs, int max_count) const {
    if (!is_open() || !msgs || max_count <= 0) return 0;
    // Receive first packet respecting SO_RCVTIMEO; drain additional queued packets via ioctlsocket FIONREAD.
    const int n0 = recv_from(msgs[0].data, msgs[0].cap, msgs[0].src);
    if (n0 <= 0) return n0;
    msgs[0].len = size_t(n0);
    int got = 1;
    while (got < max_count) {
        u_long avail = 0;
        if (::ioctlsocket(SOCKET(fd_), FIONREAD, &avail) != 0 || avail == 0) break;
        const int ni = recv_from(msgs[got].data, msgs[got].cap, msgs[got].src);
        if (ni <= 0) break;
        msgs[got].len = size_t(ni);
        ++got;
    }
    return got;
}

bool UdpSocket::set_broadcast(bool enable) {
    if (!is_open()) return false;
    BOOL opt = enable ? TRUE : FALSE;
    return ::setsockopt(SOCKET(fd_), SOL_SOCKET, SO_BROADCAST,
                        reinterpret_cast<const char*>(&opt), sizeof(opt)) == 0;
}

}  // namespace NET_COMMON_NS
