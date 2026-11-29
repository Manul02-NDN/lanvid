// POSIX (Linux / macOS / BSD) UDP socket implementation.
// Uses sendmmsg() / recvmmsg() batch syscalls on Linux for minimal 4K60 syscall overhead;
// uses standard BSD sendto() / recvfrom() with graceful SO_SNDBUF/SO_RCVBUF negotiation on macOS/BSD.

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "common/udp_socket.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace NET_COMMON_NS {

namespace {

void set_sockbuf_best_effort(int fd, int opt, int requested) {
    if (requested <= 0) return;
    // On macOS / restricted Linux sysctl, requesting 16–32 MB can fail (macOS kern.ipc.maxsockbuf=8MB
    // typically allows ~7 MB after mbuf overhead). Step gently through MB increments before halving
    // so we secure ~7 MB instead of falling straight from 8 MB to 4 MB.
    static constexpr int kSteps[] = {
        32 * 1024 * 1024, 16 * 1024 * 1024, 12 * 1024 * 1024, 8 * 1024 * 1024,
        7 * 1024 * 1024,  6 * 1024 * 1024,  5 * 1024 * 1024,  4 * 1024 * 1024,
        2 * 1024 * 1024,  1 * 1024 * 1024,  512 * 1024,       256 * 1024,
    };
    if (::setsockopt(fd, SOL_SOCKET, opt, &requested, sizeof(requested)) == 0) return;
    for (int sz : kSteps) {
        if (sz >= requested) continue;
        if (::setsockopt(fd, SOL_SOCKET, opt, &sz, sizeof(sz)) == 0) return;
    }
}

}  // namespace

bool Endpoint::parse(const std::string& ip, uint16_t p, Endpoint& out) {
    in_addr addr{};
    if (ip.empty() || ip == "0.0.0.0") {
        addr.s_addr = INADDR_ANY;
    } else if (::inet_pton(AF_INET, ip.c_str(), &addr) != 1) {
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
    ::inet_ntop(AF_INET, &addr, ipbuf, sizeof(ipbuf));
    char out[64];
    std::snprintf(out, sizeof(out), "%s:%u", ipbuf, unsigned(port));
    return out;
}

UdpSocket::~UdpSocket() { close(); }

bool UdpSocket::is_open() const { return fd_ >= 0; }

bool UdpSocket::open() {
    close();
    const int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return false;
    fd_ = s;
    cached_tos_.store(-1, std::memory_order_relaxed);
    return true;
}

void UdpSocket::close() {
    if (!is_open()) return;
    ::close(fd_);
    fd_ = -1;
    cached_tos_.store(-1, std::memory_order_relaxed);
}

bool UdpSocket::is_multicast_ip(const std::string& ip) {
    in_addr addr{};
    if (ip.empty() || ::inet_pton(AF_INET, ip.c_str(), &addr) != 1) return false;
    const uint32_t host_ip = ntohl(addr.s_addr);
    return (host_ip & 0xF0000000u) == 0xE0000000u;  // 224.0.0.0/4
}

bool UdpSocket::bind_multicast(const std::string& group_ip, uint16_t port, const std::string& iface_ip) {
    if (!is_open() || !is_multicast_ip(group_ip)) return false;
    int reuse = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#if defined(SO_REUSEPORT)
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));
#endif
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port = htons(port);
    if (::bind(fd_, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) return false;

    ip_mreq mreq{};
    if (::inet_pton(AF_INET, group_ip.c_str(), &mreq.imr_multiaddr) != 1) return false;
    if (!iface_ip.empty() && iface_ip != "0.0.0.0" && iface_ip != "auto") {
        if (::inet_pton(AF_INET, iface_ip.c_str(), &mreq.imr_interface) != 1) {
            mreq.imr_interface.s_addr = INADDR_ANY;
        }
    } else {
        mreq.imr_interface.s_addr = INADDR_ANY;
    }
    return ::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) == 0;
}

bool UdpSocket::set_multicast_loop_and_ttl(bool loop, int ttl) {
    if (!is_open()) return false;
    unsigned char loop_val = loop ? 1 : 0;
    unsigned char ttl_val = static_cast<unsigned char>(std::clamp(ttl, 1, 255));
    const bool ok1 = ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop_val, sizeof(loop_val)) == 0;
    const bool ok2 = ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl_val, sizeof(ttl_val)) == 0;
    return ok1 && ok2;
}

bool UdpSocket::bind(const std::string& ip, uint16_t port) {
    if (!is_open()) return false;
    if (is_multicast_ip(ip)) {
        return bind_multicast(ip, port);
    }
    Endpoint ep;
    if (!Endpoint::parse(ip, port, ep)) return false;

    int reuse = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = ep.ipv4_be;
    sa.sin_port = htons(ep.port);
    return ::bind(fd_, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) == 0;
}

bool UdpSocket::bind_to_interface(const std::string& local_ip, uint16_t port,
                                  uint32_t if_index, const std::string& if_name) {
    if (!is_open()) return false;
    const std::string ip = (local_ip.empty() || local_ip == "auto") ? "0.0.0.0" : local_ip;
    if (!bind(ip, port)) return false;
    if (ip != "0.0.0.0") {
        Endpoint ep{};
        if (Endpoint::parse(ip, 0, ep)) {
            in_addr addr{};
            addr.s_addr = ep.ipv4_be;
            (void)::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, &addr, sizeof(addr));
        }
#if defined(__APPLE__) && defined(IP_BOUND_IF)
        (void)if_name;
        if (if_index != 0) {
            unsigned int idx = if_index;
            (void)::setsockopt(fd_, IPPROTO_IP, IP_BOUND_IF, &idx, sizeof(idx));
        }
#elif defined(__linux__) && defined(SO_BINDTODEVICE)
        (void)if_index;
        if (!if_name.empty() && if_name.size() < 16) {
            // Best-effort: succeeds with CAP_NET_RAW/root; non-privileged sockets still use bound source IP.
            (void)::setsockopt(fd_, SOL_SOCKET, SO_BINDTODEVICE, if_name.c_str(),
                               socklen_t(if_name.size() + 1));
        }
#else
        (void)if_index;
        (void)if_name;
#endif
    }
    return true;
}

uint16_t UdpSocket::local_port() const {
    if (!is_open()) return 0;
    sockaddr_in sa{};
    socklen_t len = sizeof(sa);
    if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&sa), &len) != 0) return 0;
    return ntohs(sa.sin_port);
}

void UdpSocket::set_buffer_sizes(int send_bytes, int recv_bytes) {
    if (!is_open()) return;
    set_sockbuf_best_effort(fd_, SO_SNDBUF, send_bytes);
    set_sockbuf_best_effort(fd_, SO_RCVBUF, recv_bytes);
#if defined(__linux__) && !defined(__ANDROID__)
    // Linux accepts any SO_RCVBUF but silently caps it at net.core.rmem_max (often ~208 KB), which
    // drops slices of every 4K / high-bitrate frame. Say so once instead of failing silently.
    static std::atomic<bool> warned{false};
    const int effective = recv_buffer_bytes() / 2;  // getsockopt reports the doubled kernel value
    if (recv_bytes >= 1024 * 1024 && effective > 0 && effective < recv_bytes / 2 &&
        !warned.exchange(true, std::memory_order_relaxed)) {
        std::fprintf(stderr,
                     "[udp] receive buffer capped at %d KB (requested %d KB) by net.core.rmem_max; "
                     "for 4K / high-bitrate streams run: sudo sysctl -w net.core.rmem_max=16777216\n",
                     effective / 1024, recv_bytes / 1024);
    }
#endif
}

bool UdpSocket::set_tos(int tos_value) const {
    if (!is_open()) return false;
    if (cached_tos_.load(std::memory_order_relaxed) == tos_value) return true;
    int tos = tos_value;
    const bool ok = ::setsockopt(fd_, IPPROTO_IP, IP_TOS, &tos, sizeof(tos)) == 0;
    if (ok) cached_tos_.store(tos_value, std::memory_order_relaxed);
    return ok;
}

bool UdpSocket::set_qos_class(QosTrafficClass cls) const {
    const int prev_tos = cached_tos_.load(std::memory_order_relaxed);
    bool ok = false;
    int desired_svc = -1;
    switch (cls) {
        case QosTrafficClass::kSyncControl:
            ok = set_tos(kDscpCs7Tos) || set_tos(kDscpCs6Tos) || set_tos(kDscpEfTos);
#if defined(__APPLE__) && defined(SO_NET_SERVICE_TYPE)
            desired_svc = NET_SERVICE_TYPE_VO;
#endif
            break;
        case QosTrafficClass::kAudio:
            ok = set_tos(kDscpEfTos);
#if defined(__APPLE__) && defined(SO_NET_SERVICE_TYPE)
            desired_svc = NET_SERVICE_TYPE_VO;
#endif
            break;
        case QosTrafficClass::kVideo:
            ok = set_tos(kDscpAf41Tos);
#if defined(__APPLE__) && defined(SO_NET_SERVICE_TYPE)
            desired_svc = NET_SERVICE_TYPE_VI;
#endif
            break;
        case QosTrafficClass::kBestEffort:
        default:
            ok = set_tos(0);
#if defined(__APPLE__) && defined(SO_NET_SERVICE_TYPE)
            desired_svc = NET_SERVICE_TYPE_BE;
#endif
            break;
    }
#if defined(__APPLE__) && defined(SO_NET_SERVICE_TYPE)
    if (desired_svc >= 0 && cached_tos_.load(std::memory_order_relaxed) != prev_tos) {
        int svc = desired_svc;
        (void)::setsockopt(fd_, SOL_SOCKET, SO_NET_SERVICE_TYPE, &svc, sizeof(svc));
    }
#else
    (void)prev_tos;
    (void)desired_svc;
#endif
    return ok;
}

bool UdpSocket::set_low_latency_qos() {
    return set_qos_class(QosTrafficClass::kAudio);
}

int UdpSocket::tos() const {
    if (!is_open()) return -1;
    int v = 0;
    socklen_t l = sizeof(v);
    return ::getsockopt(fd_, IPPROTO_IP, IP_TOS, &v, &l) == 0 ? v : -1;
}

int UdpSocket::send_buffer_bytes() const {
    int v = 0;
    socklen_t l = sizeof(v);
    return (is_open() && ::getsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &v, &l) == 0) ? v : -1;
}

int UdpSocket::recv_buffer_bytes() const {
    int v = 0;
    socklen_t l = sizeof(v);
    return (is_open() && ::getsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &v, &l) == 0) ? v : -1;
}

bool UdpSocket::set_recv_timeout_ms(int ms) {
    if (!is_open()) return false;
    if (ms < 0) ms = 0;
    timeval tv{};
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0;
}

bool UdpSocket::set_nonblocking(bool nb) {
    if (!is_open()) return false;
    const int fl = ::fcntl(fd_, F_GETFL, 0);
    if (fl < 0) return false;
    return ::fcntl(fd_, F_SETFL, nb ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) == 0;
}

int UdpSocket::send_to(const uint8_t* data, size_t len, const Endpoint& dst) const {
    if (!is_open()) return -1;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = dst.ipv4_be;
    sa.sin_port = htons(dst.port);
    for (int attempt = 0; attempt < 5; ++attempt) {
        const ssize_t n = ::sendto(fd_, data, len, 0, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
        if (n >= 0) return int(n);
        if (errno == EINTR) continue;
        if ((errno == ENOBUFS || errno == EAGAIN || errno == EWOULDBLOCK) && attempt < 4) {
            ::usleep(useconds_t(120 * (attempt + 1)));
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
    socklen_t salen = sizeof(sa);
    const ssize_t n = ::recvfrom(fd_, buf, cap, 0, reinterpret_cast<sockaddr*>(&sa), &salen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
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

#if defined(__linux__)
    constexpr int kMaxStack = 64;
    constexpr int kMaxBackoffUs = 1200;
    int total_sent = 0;
    int off = 0;
    int backoff_us = 0;
    while (off < count) {
        const int batch = std::min(count - off, kMaxStack);
        mmsghdr hdrs[kMaxStack]{};
        iovec iovs[kMaxStack]{};
        for (int i = 0; i < batch; ++i) {
            iovs[i].iov_base = const_cast<uint8_t*>(msgs[off + i].data);
            iovs[i].iov_len = msgs[off + i].len;
            hdrs[i].msg_hdr.msg_name = &sa;
            hdrs[i].msg_hdr.msg_namelen = sizeof(sa);
            hdrs[i].msg_hdr.msg_iov = &iovs[i];
            hdrs[i].msg_hdr.msg_iovlen = 1;
        }
        const int sent = ::sendmmsg(fd_, hdrs, unsigned(batch), 0);
        if (sent > 0) {
            total_sent += sent;
            off += sent;
            continue;
        }
        if (sent < 0 && errno == EINTR) continue;
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) &&
            backoff_us < kMaxBackoffUs) {
            constexpr int kStepUs = 150;
            ::usleep(useconds_t(kStepUs));
            backoff_us += kStepUs;
            continue;
        }
        break;
    }
    return total_sent;
#else
    // Bound total ENOBUFS backoff across the whole batch to <= 1.5 ms so a saturated Wi-Fi TX ring
    // never stalls the camera capture/encode queue for tens of milliseconds; let FEC/AIMD absorb it.
    constexpr int kMaxBatchBackoffUs = 1500;
    int sent = 0;
    int batch_backoff_us = 0;
    for (int i = 0; i < count; ++i) {
        bool pkt_ok = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const ssize_t n = ::sendto(fd_, msgs[i].data, msgs[i].len, 0,
                                       reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
            if (n == ssize_t(msgs[i].len)) {
                ++sent;
                pkt_ok = true;
                break;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == ENOBUFS || errno == EAGAIN || errno == EWOULDBLOCK) &&
                attempt < 2 && batch_backoff_us < kMaxBatchBackoffUs) {
                const int wait_us = 150 * (attempt + 1);
                ::usleep(useconds_t(wait_us));
                batch_backoff_us += wait_us;
                continue;
            }
            break;
        }
        if (!pkt_ok && batch_backoff_us >= kMaxBatchBackoffUs) {
            break;  // Wi-Fi TX queue is still full — abort remaining burst immediately
        }
    }
    return sent;
#endif
}

int UdpSocket::recv_batch(RecvDatagram* msgs, int max_count) const {
    if (!is_open() || !msgs || max_count <= 0) return 0;

#if defined(__linux__)
    constexpr int kMaxStack = 64;
    const int batch = std::min(max_count, kMaxStack);
    mmsghdr hdrs[kMaxStack]{};
    iovec iovs[kMaxStack]{};
    sockaddr_in addrs[kMaxStack]{};
    for (int i = 0; i < batch; ++i) {
        iovs[i].iov_base = msgs[i].data;
        iovs[i].iov_len = msgs[i].cap;
        hdrs[i].msg_hdr.msg_name = &addrs[i];
        hdrs[i].msg_hdr.msg_namelen = sizeof(addrs[i]);
        hdrs[i].msg_hdr.msg_iov = &iovs[i];
        hdrs[i].msg_hdr.msg_iovlen = 1;
    }
    // MSG_WAITFORONE waits for the first packet (respecting SO_RCVTIMEO), then immediately returns
    // all already-queued datagrams in one syscall without stalling for remaining slots!
    const int got = ::recvmmsg(fd_, hdrs, unsigned(batch), MSG_WAITFORONE, nullptr);
    if (got < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
        return -1;
    }
    for (int i = 0; i < got; ++i) {
        msgs[i].len = size_t(hdrs[i].msg_len);
        msgs[i].src.ipv4_be = addrs[i].sin_addr.s_addr;
        msgs[i].src.port = ntohs(addrs[i].sin_port);
    }
    return got;
#else
    const int n0 = recv_from(msgs[0].data, msgs[0].cap, msgs[0].src);
    if (n0 <= 0) return n0;
    msgs[0].len = size_t(n0);
    int got = 1;
    while (got < max_count) {
        sockaddr_in sa{};
        socklen_t salen = sizeof(sa);
        const ssize_t ni = ::recvfrom(fd_, msgs[got].data, msgs[got].cap, MSG_DONTWAIT,
                                      reinterpret_cast<sockaddr*>(&sa), &salen);
        if (ni <= 0) break;
        msgs[got].len = size_t(ni);
        msgs[got].src.ipv4_be = sa.sin_addr.s_addr;
        msgs[got].src.port = ntohs(sa.sin_port);
        ++got;
    }
    return got;
#endif
}

bool UdpSocket::set_broadcast(bool enable) {
    if (!is_open()) return false;
    int opt = enable ? 1 : 0;
    return ::setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt)) == 0;
}

}  // namespace NET_COMMON_NS
