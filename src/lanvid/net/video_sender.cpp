#include "net/video_sender.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

#include "codec/dct.hpp"
#include "codec/video_codec_common.hpp"
#include "common/clock.hpp"
#include "common/network_interfaces.hpp"
#include "common/platform.hpp"
#include "net/packet.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace lv {

namespace {
int resolve_low_spec_sender_threads(int req_threads) noexcept {
#if defined(_WIN32)
    DWORD cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (cpus == 0u) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        cpus = si.dwNumberOfProcessors;
    }
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    uint64_t ram_mb = 0ull;
    if (GlobalMemoryStatusEx(&ms)) {
        ram_mb = static_cast<uint64_t>(ms.ullTotalPhys / (1024ull * 1024ull));
    }
    const bool low_spec = (cpus <= 2u) || (ram_mb > 0ull && ram_mb <= 4608ull);
    if (low_spec) {
        const int cap = (cpus <= 1u) ? 1 : 2;
        return (req_threads <= 0 || req_threads > cap) ? cap : req_threads;
    }
#endif
    return req_threads;
}
}  // namespace

UdpSender::UdpSender(const SenderConfig& cfg)
    : cfg_(cfg),
      pool_(resolve_low_spec_sender_threads(cfg.threads)),
      active_codec_(uint8_t(cfg.codec)),
      pipeline_profile_(cfg.pipeline_profile != 0u ? 1u : 0u),
      target_fps_(cfg.fps > 1.0 ? cfg.fps : 60.0),
      target_bitrate_kbps_(cfg.bitrate_kbps > 0 ? cfg.bitrate_kbps : 8000u),
      user_max_bitrate_kbps_(cfg.bitrate_kbps > 0 ? cfg.bitrate_kbps : 8000u),
      enc_backend_name_(std::string("LanVid DCT (") + dct_kernels_best().name + ")"),
      aq_(cfg.adaptive),
      stream_id_(cfg.stream_id <= 127u ? cfg.stream_id : 0u),
      fec_group_size_(cfg.fec_group_size),
      sim_loss_pct_(cfg.sim_loss_pct) {
    if (cfg_.bitrate_kbps > 0) {
        cfg_.adaptive.initial_bitrate_kbps = cfg_.bitrate_kbps;
        aq_.reset(cfg_.adaptive);
    }
}

bool UdpSender::init() {
    if (!Endpoint::parse(cfg_.dest_ip, cfg_.dest_port, dst_)) return false;
    if (!sock_.open()) return false;
    primary_nic_ip_ = cfg_.bind_ip;
    secondary_nic_ip_ = cfg_.secondary_bind_ip;

    auto bind_sock_for_ip = [](UdpSocket& s, const std::string& ip, uint16_t port) -> bool {
        if (ip.empty() || ip == "0.0.0.0" || ip == "auto") {
            return s.bind("0.0.0.0", port);
        }
        NetworkInterfaceInfo info{};
        const bool found = find_interface_by_ip(ip, info);
        return s.bind_to_interface(ip, port, found ? info.if_index : 0u, found ? info.system_name : "");
    };

    if (!bind_sock_for_ip(sock_, primary_nic_ip_, cfg_.bind_port)) {
        if (!primary_nic_ip_.empty() && primary_nic_ip_ != "0.0.0.0") {
            if (!sock_.bind("0.0.0.0", cfg_.bind_port)) return false;
        } else {
            return false;
        }
    }
    sock_.set_buffer_sizes(std::max(cfg_.socket_buf_bytes, UdpSocket::kMinSocketBuffer),
                           UdpSocket::kMinSocketBuffer);
    sock_.set_qos_class(QosTrafficClass::kVideo);
    sock_.set_nonblocking(true);
    if (UdpSocket::is_multicast_ip(cfg_.dest_ip)) {
        sock_.set_multicast_loop_and_ttl(true, 2);
    }

    if (!secondary_nic_ip_.empty() && secondary_nic_ip_ != "0.0.0.0") {
        set_network_interfaces(primary_nic_ip_, secondary_nic_ip_);
    }

    last_pace_us_ = now_us();
    tokens_bytes_ = 64.0 * 1024.0;
    return true;
}

bool UdpSender::add_destination(const std::string& ip, uint16_t port) {
    if (ip.empty() || port == 0) return false;
    Endpoint ep{};
    if (!Endpoint::parse(ip, port, ep) || !ep.valid()) return false;
    if (ep == dst_) {
        force_idr_.store(true, std::memory_order_release);
        return true;
    }
    std::lock_guard<std::mutex> lk(dsts_mu_);
    for (const auto& cur : extra_dsts_) {
        if (cur == ep) {
            force_idr_.store(true, std::memory_order_release);
            return true;
        }
    }
    if (extra_dsts_.size() + 1 >= kMaxFanoutDestinations) return false;
    if (UdpSocket::is_multicast_ip(ip) && sock_.is_open()) {
        sock_.set_multicast_loop_and_ttl(true, 2);
    }
    extra_dsts_.push_back(ep);
    extra_dst_count_.store(uint32_t(extra_dsts_.size()), std::memory_order_release);
    force_idr_.store(true, std::memory_order_release);
    return true;
}

bool UdpSender::remove_destination(const std::string& ip, uint16_t port) {
    Endpoint ep{};
    if (!Endpoint::parse(ip, port, ep)) return false;
    std::lock_guard<std::mutex> lk(dsts_mu_);
    const auto old_sz = extra_dsts_.size();
    extra_dsts_.erase(std::remove(extra_dsts_.begin(), extra_dsts_.end(), ep), extra_dsts_.end());
    extra_dst_count_.store(uint32_t(extra_dsts_.size()), std::memory_order_release);
    return extra_dsts_.size() != old_sz;
}

void UdpSender::clear_extra_destinations() {
    std::lock_guard<std::mutex> lk(dsts_mu_);
    extra_dsts_.clear();
    extra_dst_count_.store(0, std::memory_order_release);
}

std::vector<Endpoint> UdpSender::destinations() const {
    std::vector<Endpoint> out;
    if (dst_.valid()) out.push_back(dst_);
    std::lock_guard<std::mutex> lk(dsts_mu_);
    out.insert(out.end(), extra_dsts_.begin(), extra_dsts_.end());
    return out;
}

bool UdpSender::set_network_interfaces(const std::string& primary_ip, const std::string& secondary_ip) {
    std::lock_guard<std::mutex> lk(nic_mu_);
    primary_nic_ip_ = (primary_ip == "auto" || primary_ip == "0.0.0.0") ? std::string() : primary_ip;
    secondary_nic_ip_ = (secondary_ip == "auto" || secondary_ip == "0.0.0.0") ? std::string() : secondary_ip;
    cfg_.bind_ip = primary_nic_ip_;
    cfg_.secondary_bind_ip = secondary_nic_ip_;

    sock_secondary_.close();
    dual_nic_active_.store(false, std::memory_order_release);

    if (!secondary_nic_ip_.empty()) {
        if (sock_secondary_.open()) {
            NetworkInterfaceInfo info{};
            const bool found = find_interface_by_ip(secondary_nic_ip_, info);
            if (sock_secondary_.bind_to_interface(secondary_nic_ip_, 0, found ? info.if_index : 0u,
                                                  found ? info.system_name : "")) {
                sock_secondary_.set_buffer_sizes(std::max(cfg_.socket_buf_bytes / 2, UdpSocket::kMinSocketBuffer),
                                                 UdpSocket::kMinSocketBuffer);
                sock_secondary_.set_qos_class(QosTrafficClass::kVideo);
                sock_secondary_.set_nonblocking(true);
                dual_nic_active_.store(true, std::memory_order_release);
                return true;
            }
            sock_secondary_.close();
        }
        return false;
    }
    return true;
}

bool UdpSender::should_drop_sim() {
    const double pct = sim_loss_pct_.load(std::memory_order_relaxed);
    if (pct <= 0.0) return false;
    if (pct >= 100.0) return true;
    uint64_t x = rng_state_.fetch_add(0x9E3779B97F4A7C15ull, std::memory_order_relaxed);
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    const uint64_t v = (x * 0x2545F4914F6CDD1Dull) >> 32;
    const double u = double(v) * (100.0 / 4294967296.0);
    return u < pct;
}

void UdpSender::pace_bytes(size_t bytes, double eff_pace_mbps, std::unique_lock<std::mutex>& lk) {
    if (eff_pace_mbps <= 0.0) return;
    const double bytes_per_us = eff_pace_mbps * (1e6 / 8.0) / 1e6;
    const double max_burst = std::max(double(cfg_.mtu) * 2.0, 2800.0);

    for (;;) {
        const uint64_t now = now_us();
        if (now > last_pace_us_) {
            tokens_bytes_ = std::min(max_burst, tokens_bytes_ + double(now - last_pace_us_) * bytes_per_us);
            last_pace_us_ = now;
        }
        if (tokens_bytes_ >= double(bytes)) {
            tokens_bytes_ -= double(bytes);
            return;
        }
        const uint64_t wait_us = uint64_t((double(bytes) - tokens_bytes_) / bytes_per_us);
        lk.unlock();
        if (wait_us > 1500) std::this_thread::sleep_for(std::chrono::microseconds(wait_us / 2));
        else std::this_thread::yield();
        lk.lock();
    }
}

void UdpSender::send_encoded_slice(uint32_t frame_id, uint32_t capture_ts_us, int slice_id,
                                   int total_slices, const uint8_t* data, size_t size,
                                   uint8_t extra_flags) {
    PacketizerConfig pcfg;
    pcfg.mtu = cfg_.mtu;
    pcfg.enable_crc = cfg_.enable_crc;
    uint16_t fec_g = fec_group_size_.load(std::memory_order_relaxed);
    // Tighten XOR FEC on keyframes (1 parity per <=4 data packets) so IDR frames survive Wi-Fi loss cleanly.
    if ((extra_flags & kFlagKeyFrame) != 0 && fec_g > 4) {
        fec_g = 4;
    }
    pcfg.fec_group_size = fec_g;
    pcfg.extra_flags = extra_flags;
    pcfg.stream_id = stream_id_.load(std::memory_order_relaxed);

    const uint8_t prof = pipeline_profile_.load(std::memory_order_acquire);
    const bool broadcast_hq = (prof == 1u);
    const double target_mbps = double(target_bitrate_kbps_.load(std::memory_order_relaxed)) / 1000.0;
    // ARCH-03 Broadcast HQ: continuous uniform TX pacing across 45-60% of frame interval for ALL frames.
    // Ensure even large IDR keyframes + XOR FEC finish pacing within <= 18 ms so they never exceed
    // the receiver's Micro-ARQ assembly window and trigger a PLI/IDR livelock.
    double eff_pace_mbps =
        cfg_.pace_mbps > 0.0 ? cfg_.pace_mbps : (broadcast_hq ? std::max(target_mbps * 2.2, 24.0) : 0.0);
    if (broadcast_hq && cfg_.pace_mbps <= 0.0 && size > 0) {
        const double fec_mult = (fec_g > 0) ? (1.0 + 1.0 / double(fec_g)) : 1.0;
        const double min_frame_pace_mbps = (double(size) * fec_mult * 8.0) / 18000.0;
        eff_pace_mbps = std::clamp(std::max(eff_pace_mbps, min_frame_pace_mbps), 24.0, 120.0);
    }

    const bool is_loopback = (reinterpret_cast<const uint8_t*>(&dst_.ipv4_be)[0] == 127u);
    const size_t est_frags = (size + 1300) / 1300;
    // Auto micro-pacing ONLY for genuinely large bursts (e.g. IDR keyframes / scene cuts >= 48 frags / ~62 KB)
    // on real LAN/Wi-Fi links in Stage ULL mode — Broadcast HQ uses continuous eff_pace_mbps below!
    const bool auto_micro_pace = (eff_pace_mbps <= 0.0) && !is_loopback && (est_frags >= 48);
    const int batch_limit = auto_micro_pace ? 10 : 32;
    const uint64_t pace_gap_us = auto_micro_pace
                                     ? std::clamp<uint64_t>(2400ull / std::max<size_t>(1, est_frags / 10), 50ull, 180ull)
                                     : 0ull;

    std::unique_lock<std::mutex> send_lk(pace_mu_);
    if (eff_pace_mbps <= 0.0 && cfg_.mtu <= 1500) {
        constexpr int kMaxBatch = 32;
        uint8_t batch_storage[kMaxBatch][1500];
        DatagramView views[kMaxBatch];
        int count = 0;
        int batches_flushed = 0;

        auto flush_batch = [&]() {
            if (count == 0) return;
            if (auto_micro_pace && batches_flushed > 0 && pace_gap_us > 0) {
                send_lk.unlock();
#if defined(__APPLE__)
                static const mach_timebase_info_data_t tb = [] {
                    mach_timebase_info_data_t t{};
                    mach_timebase_info(&t);
                    return t;
                }();
                mach_wait_until(mach_absolute_time() + pace_gap_us * 1000ull * tb.denom / tb.numer);
#else
                // High-precision yield-wait for short 50..180 us IDR micro-pacing: avoids Windows
                // sleep_for() 1-15.6 ms OS timer quantization stalls and Linux slack jitter.
                const uint64_t pace_deadline = now_us() + pace_gap_us;
                while (now_us() < pace_deadline) {
                    std::this_thread::yield();
                }
#endif
                send_lk.lock();
            }
            int sent = primary_link_down_.load(std::memory_order_acquire)
                           ? 0
                           : sock_.send_batch_qos(views, count, dst_, QosTrafficClass::kVideo);
            if (sent < count && dual_nic_active_.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lk(nic_mu_);
                if (sock_secondary_.is_open()) {
                    const int s2 = sock_secondary_.send_batch_qos(views, count, dst_, QosTrafficClass::kVideo);
                    if (s2 > 0) {
                        sec_pkts_sent_.fetch_add(uint64_t(s2), std::memory_order_relaxed);
                        failover_pkts_.fetch_add(uint64_t(s2), std::memory_order_relaxed);
                        size_t b2 = 0;
                        for (int i = 0; i < s2; ++i) b2 += views[i].len;
                        sec_bytes_sent_.fetch_add(b2, std::memory_order_relaxed);
                        if (sent <= 0) sent = s2;
                    }
                }
            }
            // Zero-re-encode fan-out to additional video destinations
            if (extra_dst_count_.load(std::memory_order_acquire) > 0) {
                std::vector<Endpoint> extras;
                {
                    std::lock_guard<std::mutex> dlk(dsts_mu_);
                    extras = extra_dsts_;
                }
                for (const auto& edst : extras) {
                    if (!primary_link_down_.load(std::memory_order_acquire)) {
                        (void)sock_.send_batch_qos(views, count, edst, QosTrafficClass::kVideo);
                    }
                }
            }
            if (sent > 0) {
                packets_sent_.fetch_add(uint64_t(sent), std::memory_order_relaxed);
                size_t ok_bytes = 0;
                for (int i = 0; i < sent; ++i) ok_bytes += views[i].len;
                bytes_sent_.fetch_add(ok_bytes, std::memory_order_relaxed);
            }
            if (sent < count) {
                send_errors_.fetch_add(uint64_t(count - std::max(0, sent)), std::memory_order_relaxed);
            }
            count = 0;
            ++batches_flushed;
        };

        packetize_slice(frame_id, capture_ts_us, uint16_t(slice_id), uint16_t(total_slices), data,
                        size, pcfg, seq_, [&](const uint8_t* dgram, size_t len) {
                            if (should_drop_sim()) {
                                packets_dropped_sim_.fetch_add(1, std::memory_order_relaxed);
                                return;
                            }
                            if (count >= batch_limit) flush_batch();
                            std::memcpy(batch_storage[count], dgram, len);
                            views[count] = {batch_storage[count], len};
                            ++count;
                        });
        flush_batch();
    } else {
        uint32_t paced_pkts = 0;
        packetize_slice(frame_id, capture_ts_us, uint16_t(slice_id), uint16_t(total_slices), data,
                        size, pcfg, seq_, [&](const uint8_t* dgram, size_t len) {
                            if (broadcast_hq && len >= kPacketHeaderSize &&
                                (dgram[3] & kFlagFecParity) == 0u) {
                                const uint16_t fi = load_le16(dgram + 16);
                                std::lock_guard<std::mutex> alk(arq_mu_);
                                arq_ring_.store_packet(frame_id, uint16_t(slice_id), fi, dgram, len);
                            }
                            if (should_drop_sim()) {
                                packets_dropped_sim_.fetch_add(1, std::memory_order_relaxed);
                                return;
                            }
                            if (eff_pace_mbps > 0.0) pace_bytes(len, eff_pace_mbps, send_lk);
                            const int sent = send_with_failover(dgram, len, QosTrafficClass::kVideo);
                            if (sent == int(len)) {
                                packets_sent_.fetch_add(1, std::memory_order_relaxed);
                                bytes_sent_.fetch_add(uint64_t(len), std::memory_order_relaxed);
                            } else {
                                send_errors_.fetch_add(1, std::memory_order_relaxed);
                            }
                            if (broadcast_hq && ((++paced_pkts & 7u) == 0u)) {
                                send_lk.unlock();
                                service_control_try();
                                send_lk.lock();
                            }
                        });
    }
    slices_sent_.fetch_add(1, std::memory_order_relaxed);
}

bool UdpSender::prepare_encoder(int width, int height) {
    if (active_codec() == VideoCodecId::kLanVidDct) return true;
    return ensure_video_encoder(width, height);
}

bool UdpSender::ensure_video_encoder(int width, int height) {
    const VideoCodecId want_codec = active_codec();
    const double want_fps = target_fps_.load(std::memory_order_acquire);
    const uint8_t want_profile = pipeline_profile_.load(std::memory_order_acquire);
    if (video_enc_ && enc_w_ == width && enc_h_ == height && enc_codec_ == want_codec &&
        std::abs(enc_fps_ - want_fps) < 0.5 && enc_profile_ == want_profile) {
        return true;
    }
    video_enc_.reset();
    VideoEncoderConfig ecfg;
    ecfg.width = width;
    ecfg.height = height;
    ecfg.fps = want_fps > 1.0 ? want_fps : 60.0;
    const uint32_t raw_br = target_bitrate_kbps_.load(std::memory_order_relaxed);
    ecfg.bitrate_kbps = (want_codec == VideoCodecId::kH265 && want_profile == 1u)
                            ? compute_proportional_hevc_bitrate_kbps(width, height, ecfg.fps, raw_br, want_profile)
                            : raw_br;
    ecfg.keyframe_interval = cfg_.keyframe_interval_frames > 0
                                 ? cfg_.keyframe_interval_frames
                                 : std::max<uint32_t>(48u, uint32_t(ecfg.fps * 2.0 + 0.5));
    ecfg.prefer_hardware = true;
    ecfg.pipeline_profile = want_profile;

    video_enc_ = create_video_encoder(want_codec, ecfg);
    if (!video_enc_) return false;
    enc_w_ = width;
    enc_h_ = height;
    enc_codec_ = want_codec;
    enc_fps_ = ecfg.fps;
    enc_profile_ = want_profile;
    applied_bitrate_kbps_ = ecfg.bitrate_kbps;
    if (want_codec == VideoCodecId::kH265 && want_profile == 1u) {
        target_bitrate_kbps_.store(ecfg.bitrate_kbps, std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> lk(enc_meta_mu_);
        enc_backend_name_ = video_enc_->backend_name();
        enc_is_hw_ = video_enc_->is_hardware();
    }
    return true;
}

bool UdpSender::send_frame(const Image& img, const CodecParams& params, uint32_t frame_id,
                           uint32_t capture_ts_us) {
    const VideoCodecId codec = active_codec();
    if (codec != VideoCodecId::kLanVidDct) {
        if (!ensure_video_encoder(img.width, img.height)) return false;
        if (force_idr_.exchange(false, std::memory_order_acq_rel)) {
            video_enc_->force_keyframe();
        }
        const uint32_t br = target_bitrate_kbps_.load(std::memory_order_relaxed);
        if (br != applied_bitrate_kbps_) {
            video_enc_->set_bitrate_kbps(br);
            applied_bitrate_kbps_ = br;
        }
        if (!video_enc_->encode_image(img, enc_pkt_) || enc_pkt_.data.empty()) return false;
        const uint8_t extra_flags =
            uint8_t(encode_codec_flags(codec) |
                    (enc_pkt_.is_keyframe ? kFlagKeyFrame : 0) |
                    (enc_pkt_.has_codec_config ? kFlagCodecConfig : 0));
        send_encoded_slice(frame_id, capture_ts_us, 0, 1, enc_pkt_.data.data(), enc_pkt_.data.size(),
                           extra_flags);
        frames_sent_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    auto on_slice = [&](int slice_id, int total_slices, const uint8_t* data, size_t size) {
        send_encoded_slice(frame_id, capture_ts_us, slice_id, total_slices, data, size, 0);
    };
    if (!codec_.encode_streaming(img, params, on_slice, &pool_)) return false;
    frames_sent_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool UdpSender::send_frame_yuv420(const Yuv420View& yuv, const CodecParams& params, uint32_t frame_id,
                                  uint32_t capture_ts_us) {
    const VideoCodecId codec = active_codec();
    if (codec != VideoCodecId::kLanVidDct) {
        if (!ensure_video_encoder(params.width, params.height)) return false;
        if (force_idr_.exchange(false, std::memory_order_acq_rel)) {
            video_enc_->force_keyframe();
        }
        const uint32_t br = target_bitrate_kbps_.load(std::memory_order_relaxed);
        if (br != applied_bitrate_kbps_) {
            video_enc_->set_bitrate_kbps(br);
            applied_bitrate_kbps_ = br;
        }
        if (!video_enc_->encode_yuv420(yuv, params.width, params.height, enc_pkt_) ||
            enc_pkt_.data.empty()) {
            return false;
        }
        const uint8_t extra_flags =
            uint8_t(encode_codec_flags(codec) |
                    (enc_pkt_.is_keyframe ? kFlagKeyFrame : 0) |
                    (enc_pkt_.has_codec_config ? kFlagCodecConfig : 0));
        send_encoded_slice(frame_id, capture_ts_us, 0, 1, enc_pkt_.data.data(), enc_pkt_.data.size(),
                           extra_flags);
        frames_sent_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    auto on_slice = [&](int slice_id, int total_slices, const uint8_t* data, size_t size) {
        send_encoded_slice(frame_id, capture_ts_us, slice_id, total_slices, data, size, 0);
    };
    if (!codec_.encode_streaming_yuv420(yuv, params, on_slice, &pool_)) return false;
    frames_sent_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool UdpSender::send_frame_native(const void* native_buf, int width, int height, uint32_t frame_id,
                                  uint32_t capture_ts_us) {
    const VideoCodecId codec = active_codec();
    if (!native_buf || codec == VideoCodecId::kLanVidDct) return false;
    const int even_w = width & ~1;
    const int even_h = height & ~1;
    if (!ensure_video_encoder(even_w, even_h)) return false;
    if (force_idr_.exchange(false, std::memory_order_acq_rel)) {
        video_enc_->force_keyframe();
    }
    const uint32_t br = target_bitrate_kbps_.load(std::memory_order_relaxed);
    if (br != applied_bitrate_kbps_) {
        video_enc_->set_bitrate_kbps(br);
        applied_bitrate_kbps_ = br;
    }
    if (!video_enc_->encode_native_buffer(native_buf, even_w, even_h, enc_pkt_) ||
        enc_pkt_.data.empty()) {
        return false;
    }
    const uint8_t extra_flags =
        uint8_t(encode_codec_flags(codec) |
                (enc_pkt_.is_keyframe ? kFlagKeyFrame : 0) |
                (enc_pkt_.has_codec_config ? kFlagCodecConfig : 0));
    send_encoded_slice(frame_id, capture_ts_us, 0, 1, enc_pkt_.data.data(), enc_pkt_.data.size(),
                       extra_flags);
    frames_sent_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool UdpSender::send_audio_raw(uint32_t audio_seq_id, uint32_t timestamp_us, const void* samples,
                               uint16_t num_frames, uint32_t sample_rate, uint8_t channels,
                               AudioSampleFormat fmt) {
    if (!samples || num_frames == 0 || channels < 1 || channels > kMaxStereoChannels) return false;
    const size_t sample_bytes = (fmt == AudioSampleFormat::kFloat32) ? sizeof(float) : sizeof(int16_t);
    const size_t pcm_bytes = size_t(num_frames) * channels * sample_bytes;
    const size_t payload_len = kAudioHeaderSize + pcm_bytes;
    if (kPacketHeaderSize + payload_len > 2048) return false;

    uint8_t payload[2048];
    AudioHeader ah;
    ah.sample_rate = sample_rate;
    ah.channels = channels;
    ah.sample_format = fmt;
    ah.num_frames = num_frames;
    write_audio_header(payload, ah);
    std::memcpy(payload + kAudioHeaderSize, samples, pcm_bytes);

    PacketHeader h;
    h.version = kProtocolVersion;
    h.type = PacketType::kAudio;
    h.flags = cfg_.enable_crc ? kFlagHasCrc : 0;
    h.frame_id = audio_seq_id;
    h.timestamp_us = timestamp_us;
    h.stream_id = stream_id_.load(std::memory_order_relaxed);
    h.seq = uint16_t(audio_seq_id);
    h.payload_size = uint16_t(payload_len);

    uint8_t dgram[2048];
    const size_t n = write_packet(dgram, sizeof(dgram), h, payload, payload_len);
    if (!n) return false;

    std::lock_guard<std::mutex> lk(pace_mu_);
    // Keep the shared video/audio socket pinned to kVideo so Darwin SO_NET_SERVICE_TYPE does not
    // flip VI <-> VO 200 times/sec (which flushes/resets XNU Wi-Fi flow queues on iOS/macOS).
    const int sent = send_with_failover(dgram, n, QosTrafficClass::kVideo);
    if (sent == int(n)) {
        audio_packets_sent_.fetch_add(1, std::memory_order_relaxed);
        audio_bytes_sent_.fetch_add(uint64_t(n), std::memory_order_relaxed);
        return true;
    }
    send_errors_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool UdpSender::send_audio(uint32_t audio_seq_id, uint32_t timestamp_us, const int16_t* pcm16,
                           uint16_t num_frames, uint32_t sample_rate, uint8_t channels) {
    return send_audio_raw(audio_seq_id, timestamp_us, pcm16, num_frames, sample_rate, channels,
                          AudioSampleFormat::kPcm16);
}

void UdpSender::set_adaptive_quality(bool enabled, int q_min, int q_max, int current_q) {
    std::lock_guard<std::mutex> lk(aq_mu_);
    AdaptiveQualityConfig c = cfg_.adaptive;
    c.enabled = enabled;
    c.q_min = std::clamp(q_min, 1, 100);
    c.q_max = std::clamp(q_max, c.q_min, 100);
    c.initial_q = std::clamp(current_q, c.q_min, c.q_max);
    const uint32_t cur_br = target_bitrate_kbps_.load(std::memory_order_relaxed);
    c.initial_bitrate_kbps = cur_br;
    c.bitrate_max_kbps = std::max<uint32_t>(std::max(user_max_bitrate_kbps_, cur_br), c.bitrate_min_kbps);
    cfg_.adaptive = c;
    aq_.reset(c);
}

void UdpSender::set_bitrate_kbps(uint32_t bitrate_kbps) {
    uint32_t clamped = std::clamp<uint32_t>(bitrate_kbps, 250u, 150000u);
    if (active_codec() == VideoCodecId::kH265 && pipeline_profile() == 1u &&
        enc_w_ > 0 && enc_h_ > 0) {
        clamped = compute_proportional_hevc_bitrate_kbps(
            enc_w_, enc_h_, target_fps_.load(std::memory_order_acquire), clamped, 1u);
    }
    target_bitrate_kbps_.store(clamped, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(aq_mu_);
    user_max_bitrate_kbps_ = clamped;
    aq_.set_target_bitrate_kbps(clamped);
}

void UdpSender::set_codec(VideoCodecId codec) {
    active_codec_.store(uint8_t(codec), std::memory_order_release);
    force_idr_.store(true, std::memory_order_release);
    if (codec == VideoCodecId::kLanVidDct) {
        std::lock_guard<std::mutex> lk(enc_meta_mu_);
        enc_backend_name_ = std::string("LanVid DCT (") + dct_kernels_best().name + ")";
        enc_is_hw_ = false;
    }
}

void UdpSender::set_fps(double fps) {
    const double clamped = std::clamp(fps, 1.0, 240.0);
    target_fps_.store(clamped, std::memory_order_release);
    force_idr_.store(true, std::memory_order_release);
}

std::string UdpSender::encoder_backend_name() const {
    std::lock_guard<std::mutex> lk(enc_meta_mu_);
    return enc_backend_name_;
}

bool UdpSender::encoder_is_hardware() const {
    std::lock_guard<std::mutex> lk(enc_meta_mu_);
    return enc_is_hw_;
}

int UdpSender::send_with_failover(const uint8_t* dgram, size_t len, QosTrafficClass qos) {
    int sent = -1;
    if (!primary_link_down_.load(std::memory_order_acquire)) {
        sent = sock_.send_to_qos(dgram, len, dst_, qos);
    }
    if (dual_nic_active_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> nlk(nic_mu_);
        if (sock_secondary_.is_open()) {
            const int s2 = sock_secondary_.send_to_qos(dgram, len, dst_, qos);
            if (s2 == int(len)) {
                sec_pkts_sent_.fetch_add(1, std::memory_order_relaxed);
                sec_bytes_sent_.fetch_add(uint64_t(len), std::memory_order_relaxed);
                if (sent != int(len)) {
                    failover_pkts_.fetch_add(1, std::memory_order_relaxed);
                    sent = s2;
                }
            }
        }
    }
    if (extra_dst_count_.load(std::memory_order_acquire) > 0) {
        std::vector<Endpoint> extras;
        {
            std::lock_guard<std::mutex> dlk(dsts_mu_);
            extras = extra_dsts_;
        }
        for (const auto& edst : extras) {
            if (!primary_link_down_.load(std::memory_order_acquire)) {
                (void)sock_.send_to_qos(dgram, len, edst, qos);
            }
        }
    }
    return sent;
}

void UdpSender::service_control() {
    std::lock_guard<std::mutex> lk(ctl_mu_);
    service_control_locked();
}

void UdpSender::service_control_locked() {
    uint8_t buf[256];
    Endpoint peer{};
    for (int i = 0; i < 32; ++i) {
        const int n = sock_.recv_from(buf, sizeof(buf), peer);
        if (n <= 0) break;
        const uint64_t now = now_us();
        const uint32_t t2 = uint32_t(now);
        PacketHeader h;
        const uint8_t* payload = nullptr;
        if (parse_packet(buf, size_t(n), h, &payload) != PacketParseStatus::kOk) continue;

        if (h.type == PacketType::kPing) {
            PingPongPayload pp;
            if (!parse_ping_pong(payload, h.payload_size, pp)) continue;
            pp.t2_server_recv_us = t2;
            pp.t3_server_send_us = now_us32();

            uint8_t pp_bytes[kPingPongSize];
            write_ping_pong(pp_bytes, pp);

            PacketHeader rh;
            rh.type = PacketType::kPong;
            rh.flags = kFlagHasCrc;
            rh.frame_id = h.frame_id;
            rh.timestamp_us = pp.t3_server_send_us;
            uint8_t out[64];
            const size_t out_n = write_packet(out, sizeof(out), rh, pp_bytes, sizeof(pp_bytes));
            // Keep the active video UDP socket pinned to a single stable traffic class (avoid flipping
            // Darwin SO_NET_SERVICE_TYPE VI <-> VO on every Ping/Pong, which resets XNU flow queues!).
            if (out_n && sock_.send_to(out, out_n, peer) == int(out_n)) {
                pongs_sent_.fetch_add(1, std::memory_order_relaxed);
            }
        } else if (h.type == PacketType::kFeedback) {
            FeedbackPayload fb;
            if (!parse_feedback(payload, h.payload_size, fb)) continue;
            if (fb.request_idr) {
                pli_received_.fetch_add(1, std::memory_order_relaxed);
                // Enforce a 200 ms IDR cooldown on PLI requests so multiple in-flight PLIs over
                // Wi-Fi cannot trigger consecutive massive IDR bursts that saturate the channel.
                constexpr uint64_t kPliIdrCooldownUs = 200000ull;
                if (last_pli_idr_us_ == 0 || now < last_pli_idr_us_ ||
                    (now - last_pli_idr_us_) >= kPliIdrCooldownUs) {
                    last_pli_idr_us_ = now;
                    force_idr_.store(true, std::memory_order_release);
                }
            }
            // Pure-PLI feedback packets carry synthetic zero loss/FEC/decode metrics; skip feeding
            // them into AIMD so they cannot corrupt the clean-channel recovery window.
            const bool is_pure_pli = fb.request_idr && fb.packet_loss_permille == 0 &&
                                     fb.fec_recovered_permille == 0 && fb.decode_time_us == 0;
            if (!is_pure_pli) {
                std::lock_guard<std::mutex> alk(aq_mu_);
                if (aq_.on_feedback(fb, now) && active_codec() != VideoCodecId::kLanVidDct) {
                    target_bitrate_kbps_.store(aq_.current_bitrate_kbps(), std::memory_order_relaxed);
                }
            }
            feedbacks_received_.fetch_add(1, std::memory_order_relaxed);
        } else if (h.type == PacketType::kNack) {
            NackPayload nack{};
            if (!parse_nack(payload, h.payload_size, nack)) continue;
            nacks_received_.fetch_add(1, std::memory_order_relaxed);
            uint8_t rtx_buf[LvMicroArqTxRing::kMaxPacketBytes];
            uint64_t mask = nack.missing_mask;
            for (uint16_t bit = 0; bit < 64u && mask != 0ull; ++bit) {
                if ((mask & (1ull << bit)) == 0ull) continue;
                mask &= ~(1ull << bit);
                const uint16_t fi = uint16_t(nack.base_frag_index + bit);
                size_t pkt_len = 0;
                {
                    std::lock_guard<std::mutex> alk(arq_mu_);
                    const uint8_t* ptr = arq_ring_.lookup_packet(nack.frame_id, nack.slice_id, fi, pkt_len);
                    if (ptr && pkt_len > 0 && pkt_len <= sizeof(rtx_buf)) {
                        std::memcpy(rtx_buf, ptr, pkt_len);
                    } else {
                        pkt_len = 0;
                    }
                }
                if (pkt_len > 0) {
                    const int sent = sock_.send_to_qos(rtx_buf, pkt_len, peer, QosTrafficClass::kVideo);
                    if (sent == int(pkt_len)) {
                        arq_retransmits_.fetch_add(1, std::memory_order_relaxed);
                        packets_sent_.fetch_add(1, std::memory_order_relaxed);
                        bytes_sent_.fetch_add(uint64_t(pkt_len), std::memory_order_relaxed);
                    }
                }
            }
        } else if (h.type == PacketType::kTallyState) {
            TallyStatePayload tp{};
            if (!parse_tally_state(payload, h.payload_size, tp)) continue;
            const uint16_t my_sid = stream_id_.load(std::memory_order_relaxed);
            if (tp.v2_ver >= 2u && tp.stream_id != 0u && my_sid != 0u && tp.stream_id != my_sid) {
                continue;
            }
            {
                std::lock_guard<std::mutex> tlk(rx_tally_mu_);
                if (!rx_tally_valid_ || tp.revision == 0u || tp.revision >= rx_tally_epoch_) {
                    rx_tally_valid_ = true;
                    rx_tally_state_ = tp.tally_state <= 2u ? tp.tally_state : 0u;
                    rx_tally_flags_ = tp.flags;
                    rx_tally_epoch_ = tp.revision;
                    rx_tally_rx_us_ = now;
                }
            }
            tallies_received_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

bool UdpSender::get_tally_state(uint8_t& out_tally_state, uint64_t& out_age_ms,
                                uint32_t* out_epoch, uint8_t* out_flags) {
    service_control_try();
    const uint64_t now = now_us();
    std::lock_guard<std::mutex> tlk(rx_tally_mu_);
    if (!rx_tally_valid_) {
        out_tally_state = 0u;
        out_age_ms = 0u;
        if (out_epoch) *out_epoch = 0u;
        if (out_flags) *out_flags = 0u;
        return false;
    }
    out_tally_state = rx_tally_state_;
    out_age_ms = (now >= rx_tally_rx_us_) ? ((now - rx_tally_rx_us_) / 1000ull) : 0ull;
    if (out_epoch) *out_epoch = rx_tally_epoch_;
    if (out_flags) *out_flags = rx_tally_flags_;
    return true;
}

SenderStats UdpSender::stats() const {
    FeedbackPayload fb{};
    int cur_q = 75;
    {
        std::lock_guard<std::mutex> alk(aq_mu_);
        fb = aq_.last_feedback();
        cur_q = aq_.current_quality();
    }
    return {frames_sent_.load(std::memory_order_relaxed),
            slices_sent_.load(std::memory_order_relaxed),
            packets_sent_.load(std::memory_order_relaxed),
            packets_dropped_sim_.load(std::memory_order_relaxed),
            send_errors_.load(std::memory_order_relaxed),
            bytes_sent_.load(std::memory_order_relaxed),
            audio_packets_sent_.load(std::memory_order_relaxed),
            audio_bytes_sent_.load(std::memory_order_relaxed),
            pongs_sent_.load(std::memory_order_relaxed),
            feedbacks_received_.load(std::memory_order_relaxed),
            cur_q,
            fb.packet_loss_permille,
            fb.fec_recovered_permille,
            active_codec(),
            target_bitrate_kbps_.load(std::memory_order_relaxed),
            pli_received_.load(std::memory_order_relaxed),
            nacks_received_.load(std::memory_order_relaxed),
            arq_retransmits_.load(std::memory_order_relaxed)};
}

}  // namespace lv
