#include "net/video_receiver.hpp"

#include <algorithm>
#include <cmath>

#include "common/clock.hpp"
#include "common/rt_thread.hpp"
#include "net/packet.hpp"

namespace lv {

UdpReceiver::UdpReceiver(const ReceiverConfig& cfg, FrameCallback on_frame)
    : cfg_(cfg),
      user_on_frame_(std::move(on_frame)),
      pool_(cfg.decode_threads),
      assembler_(
          [](AssemblerConfig a) {
              a.async_inter_decode = true;
              return a;
          }(cfg.assembler),
          [this](const CompletedFrame& cf) { on_frame_internal(cf); }, &pool_),
      audio_buf_(AudioJitterBuffer::kDefaultSampleRate, cfg.audio_target_ms),
      pipeline_profile_(cfg.pipeline_profile != 0u ? 1u : 0u) {
    assembler_.set_pli_callback([this](uint32_t) { send_pli_now(now_us()); });
    assembler_.set_nack_callback([this](const NackPayload& nack, uint8_t round) {
        send_nack_now(nack, round, now_us());
    });
    if (cfg.pipeline_profile != 0u) {
        set_pipeline_profile(cfg.pipeline_profile);
    }
}

bool UdpReceiver::init() {
    if (!sock_.open()) return false;
    if (!sock_.bind(cfg_.bind_ip, cfg_.bind_port)) return false;
    sock_.set_buffer_sizes(UdpSocket::kMinSocketBuffer,
                           std::max(cfg_.socket_buf_bytes, UdpSocket::kMinSocketBuffer));
    sock_.set_qos_class(QosTrafficClass::kVideo);
    sock_.set_recv_timeout_ms(cfg_.recv_timeout_ms);
    return true;
}

UdpReceiver::~UdpReceiver() {
    assembler_.stop_decoder_worker();
}

void UdpReceiver::on_frame_internal(const CompletedFrame& cf) {
    const double lat_us =
        std::max(0.0, estimate_latency_ms(cf.complete_time_us, cf.sender_timestamp_us) * 1000.0);
    {
        std::lock_guard<std::mutex> lk(fb_mu_);
        last_completed_fid_ = cf.frame_id;
        fb_dec_us_sum_ += cf.decode_time_us;
        ++fb_dec_cnt_;
        if (has_prev_lat_) {
            const double d = std::abs(lat_us - prev_lat_us_);
            jitter_us_ += (d - jitter_us_) / 16.0;
        } else {
            has_prev_lat_ = true;
        }
        prev_lat_us_ = lat_us;
    }

    if (user_on_frame_) user_on_frame_(cf);
}

void UdpReceiver::maybe_send_ping(uint64_t now) {
    Endpoint ep{};
    if (!cfg_.enable_clock_sync || !sender_endpoint(ep)) return;
    const uint64_t interval = !sync_.synced ? std::min<uint64_t>(cfg_.ping_interval_us, 100000)
                                            : cfg_.ping_interval_us;
    if (last_ping_us_ != 0 && (now - last_ping_us_) < interval) return;
    last_ping_us_ = now;

    PingPongPayload pp;
    pp.t1_client_send_us = uint32_t(now);
    uint8_t pp_bytes[kPingPongSize];
    write_ping_pong(pp_bytes, pp);

    PacketHeader h;
    h.type = PacketType::kPing;
    h.flags = kFlagHasCrc;
    h.frame_id = ++ping_seq_;
    h.timestamp_us = pp.t1_client_send_us;
    uint8_t dgram[64];
    const size_t n = write_packet(dgram, sizeof(dgram), h, pp_bytes, sizeof(pp_bytes));
    // Keep the shared receiver socket on its stable video QoS class rather than mutating IP_TOS /
    // SO_NET_SERVICE_TYPE to CS7 on every ping (which gets demoted on consumer Wi-Fi APs).
    if (n) tx().send_to(dgram, n, ep);
}

void UdpReceiver::maybe_send_feedback(uint64_t now) {
    Endpoint ep{};
    if (!cfg_.enable_feedback || !sender_endpoint(ep)) return;
    if (last_fb_us_ == 0) {
        last_fb_us_ = now;
        return;
    }
    if ((now - last_fb_us_) < cfg_.feedback_interval_us) return;
    last_fb_us_ = now;

    const auto& seq = assembler_.seq_tracker();
    const AssemblerStats as = assembler_.stats();

    const uint64_t cur_rx = seq.received();
    // Use a 24-packet reorder margin so normal Wi-Fi A-MPDU reordering is not mistaken for loss.
    const uint64_t cur_lost = seq.lost(24);
    const uint64_t d_rx = cur_rx >= fb_prev_rx_ ? (cur_rx - fb_prev_rx_) : 0;
    const uint64_t d_lost = cur_lost >= fb_prev_lost_ ? (cur_lost - fb_prev_lost_) : 0;
    const uint64_t d_exp = d_rx + d_lost;

    const uint64_t cur_fec_rec = as.fec_recovered_packets;
    const uint64_t cur_fec_par = as.fec_parity_received;
    const uint64_t d_fec_rec = cur_fec_rec >= fb_prev_fec_rec_ ? (cur_fec_rec - fb_prev_fec_rec_) : 0;
    const uint64_t d_fec_par = cur_fec_par >= fb_prev_fec_par_ ? (cur_fec_par - fb_prev_fec_par_) : 0;
    const uint64_t d_data_est = d_exp > d_fec_par ? (d_exp - d_fec_par) : d_exp;
    // Report TRUE unrecovered packet loss (subtracting FEC-recovered packets) so AIMD does not
    // double-penalize isolated Wi-Fi packet drops that XOR FEC already healed cleanly!
    const uint64_t d_unrec = d_lost > d_fec_rec ? (d_lost - d_fec_rec) : 0;

    fb_prev_rx_ = cur_rx;
    fb_prev_lost_ = cur_lost;
    fb_prev_fec_rec_ = cur_fec_rec;
    fb_prev_fec_par_ = cur_fec_par;

    FeedbackPayload fb;
    fb.packet_loss_permille =
        d_exp ? uint16_t(std::min<uint64_t>(1000, (d_unrec * 1000 + d_exp / 2) / d_exp)) : 0;
    fb.fec_recovered_permille =
        d_data_est ? uint16_t(std::min<uint64_t>(1000, (d_fec_rec * 1000 + d_data_est / 2) / d_data_est)) : 0;
    {
        std::lock_guard<std::mutex> lk(fb_mu_);
        fb.last_completed_frame_id = last_completed_fid_;
        fb.jitter_us = uint32_t(std::min<double>(jitter_us_, 1e7));
        fb.decode_time_us = fb_dec_cnt_ ? uint32_t(fb_dec_us_sum_ / fb_dec_cnt_) : 0;
        fb_dec_us_sum_ = 0;
        fb_dec_cnt_ = 0;
    }

    uint8_t fb_bytes[kFeedbackSize];
    write_feedback(fb_bytes, fb);

    PacketHeader h;
    h.type = PacketType::kFeedback;
    h.flags = kFlagHasCrc;
    h.frame_id = fb.last_completed_frame_id;
    h.timestamp_us = uint32_t(now);
    uint8_t dgram[64];
    const size_t n = write_packet(dgram, sizeof(dgram), h, fb_bytes, sizeof(fb_bytes));
    if (n && tx().send_to(dgram, n, ep) == int(n)) {
        feedbacks_sent_.fetch_add(1, std::memory_order_relaxed);
    }
}

void UdpReceiver::send_pli_now(uint64_t now) {
    Endpoint ep{};
    if (!sender_endpoint(ep)) return;
    FeedbackPayload fb;
    {
        std::lock_guard<std::mutex> lk(fb_mu_);
        fb.last_completed_frame_id = last_completed_fid_;
        fb.jitter_us = uint32_t(std::min<double>(jitter_us_, 1e7));
    }
    fb.packet_loss_permille = 0;
    fb.fec_recovered_permille = 0;
    fb.decode_time_us = 0;
    fb.request_idr = true;

    uint8_t fb_bytes[kFeedbackSize];
    write_feedback(fb_bytes, fb);

    PacketHeader h;
    h.type = PacketType::kFeedback;
    h.flags = kFlagHasCrc;
    h.frame_id = fb.last_completed_frame_id;
    h.timestamp_us = uint32_t(now);
    uint8_t dgram[64];
    const size_t n = write_packet(dgram, sizeof(dgram), h, fb_bytes, sizeof(fb_bytes));
    if (n && tx().send_to(dgram, n, ep) == int(n)) {
        feedbacks_sent_.fetch_add(1, std::memory_order_relaxed);
        plis_sent_.fetch_add(1, std::memory_order_relaxed);
    }
}

void UdpReceiver::send_nack_now(const NackPayload& nack, uint8_t round, uint64_t now) {
    Endpoint ep{};
    if (!sender_endpoint(ep)) return;
    uint8_t nack_bytes[kNackSize];
    write_nack(nack_bytes, nack);

    PacketHeader h;
    h.type = PacketType::kNack;
    h.flags = kFlagHasCrc;
    h.frame_id = nack.frame_id;
    h.timestamp_us = uint32_t(now);
    h.stream_id = last_rx_stream_id_.load(std::memory_order_relaxed);
    h.seq = uint16_t(round);
    uint8_t dgram[64];
    const size_t n = write_packet(dgram, sizeof(dgram), h, nack_bytes, sizeof(nack_bytes));
    if (n && tx().send_to(dgram, n, ep) == int(n)) {
        nacks_sent_.fetch_add(1, std::memory_order_relaxed);
    }
}

void UdpReceiver::set_pipeline_profile(uint8_t profile) {
    const uint8_t p = profile != 0u ? 1u : 0u;
    pipeline_profile_.store(p, std::memory_order_release);
    assembler_.set_pipeline_profile(p);
    // In Broadcast HQ (<= 100 ms budget), ensure frame assembly timeout covers paced IDR delivery
    // plus both Micro-ARQ retransmit rounds over Wi-Fi jitter before declaring a frame lost.
    if (p == 1u && assembler_.frame_timeout_us() < 55000ull) {
        assembler_.set_frame_timeout_us(55000ull);
    }
}

void UdpReceiver::handle_pong(const uint8_t* payload, size_t len, uint32_t t4_us) {
    PingPongPayload pp;
    if (!parse_ping_pong(payload, len, pp)) return;
    const uint32_t t4_cur = uint32_t(now_us());
    (void)t4_us;
    const int64_t rtt = int64_t(diff_us32(t4_cur, pp.t1_client_send_us)) -
                        int64_t(diff_us32(pp.t3_server_send_us, pp.t2_server_recv_us));
    if (rtt < 0 || rtt > 500000) return;

    const int64_t offset = (int64_t(diff_us32(pp.t2_server_recv_us, pp.t1_client_send_us)) +
                            int64_t(diff_us32(pp.t3_server_send_us, t4_cur))) / 2;

    if (!sync_.synced || uint32_t(rtt) <= sync_.min_rtt_us + 50) {
        sync_.synced = true;
        sync_.min_rtt_us = sync_.min_rtt_us == 0 ? uint32_t(rtt) : std::min(sync_.min_rtt_us, uint32_t(rtt));
        sync_.offset_us = offset;
        sync_offset_pub_.store(offset, std::memory_order_relaxed);
        sync_synced_pub_.store(true, std::memory_order_release);
        audio_buf_.set_sync_offset_us(offset);
    } else {
        sync_.min_rtt_us += 5;
    }
}

void UdpReceiver::step_once() {
    RecvDatagram batch[kRecvBatchSize];
    for (int i = 0; i < kRecvBatchSize; ++i) {
        batch[i] = {recv_batch_buf_[i], kRecvSlotCap, 0, {}};
    }

    const int got = sock_.recv_batch(batch, kRecvBatchSize);
    const uint64_t now = now_us();
    for (int i = 0; i < got; ++i) {
        if (batch[i].len) handle_datagram(batch[i].data, batch[i].len, batch[i].src, now);
    }
    service(now);
}

bool UdpReceiver::init_external(UdpSocket* shared_socket) {
    if (!shared_socket || !shared_socket->is_open()) return false;
    ext_sock_ = shared_socket;
    return true;
}

void UdpReceiver::ingest_datagram(const uint8_t* data, size_t len, const Endpoint& src, uint64_t now) {
    if (data && len) handle_datagram(data, len, src, now);
}

void UdpReceiver::handle_datagram(const uint8_t* dgram, size_t n, const Endpoint& src, uint64_t now) {
    PacketHeader h;
    const uint8_t* payload = nullptr;
    const PacketParseStatus st = parse_packet(dgram, n, h, &payload);
    if (st != PacketParseStatus::kOk) {
        assembler_.record_bad_packet(st, n);
        return;
    }

    if (h.type == PacketType::kPong) {
        handle_pong(payload, h.payload_size, uint32_t(now));
    } else if (h.type == PacketType::kVideoSlice) {
        remember_sender(src);
        if (h.stream_id != 0u) last_rx_stream_id_.store(h.stream_id, std::memory_order_relaxed);
        assembler_.ingest_video_packet(h, payload, n, now);
    } else if (h.type == PacketType::kAudio) {
        remember_sender(src);
        if (h.stream_id != 0u) last_rx_stream_id_.store(h.stream_id, std::memory_order_relaxed);
        AudioHeader ah;
        if (parse_audio_header(payload, h.payload_size, ah)) {
            audio_buf_.push_packet(h.frame_id, ah, payload + kAudioHeaderSize, n);
            if (audio_cb_) audio_cb_(h.frame_id, h.timestamp_us, ah, payload + kAudioHeaderSize);
        }
    }
}

void UdpReceiver::send_tally_packet(const Endpoint& ep, uint8_t state, uint32_t epoch, uint8_t flags,
                                    uint16_t stream_id, uint8_t slot_idx, uint64_t now) {
    TallyStatePayload tp{};
    tp.camera_id = stream_id;
    tp.tally_state = state <= 2u ? state : 0u;
    tp.flags = flags;
    tp.revision = epoch;
    tp.stream_id = stream_id;
    tp.slot_idx = slot_idx;
    tp.v2_ver = 2u;

    uint8_t tp_bytes[kTallyStateSize];
    write_tally_state(tp_bytes, tp);

    PacketHeader h;
    h.type = PacketType::kTallyState;
    h.flags = kFlagHasCrc;
    h.frame_id = epoch;
    h.timestamp_us = uint32_t(now);
    h.stream_id = stream_id <= 127u ? stream_id : 0u;
    uint8_t dgram[96];
    const size_t n = write_packet(dgram, sizeof(dgram), h, tp_bytes, sizeof(tp_bytes));
    if (n && tx().send_to(dgram, n, ep) == int(n)) {
        tallies_sent_.fetch_add(1, std::memory_order_relaxed);
    }
}

void UdpReceiver::set_tally_state(uint8_t tally_state, uint32_t lease_epoch, uint8_t flags,
                                  uint16_t stream_id, uint8_t slot_idx) {
    const uint8_t clamped = tally_state <= 2u ? tally_state : 0u;
    const uint64_t now = now_us();
    uint16_t eff_sid = stream_id != 0u ? stream_id : last_rx_stream_id_.load(std::memory_order_relaxed);
    bool send_now = false;
    {
        std::lock_guard<std::mutex> lk(tally_mu_);
        const bool changed = !tally_configured_ || tally_state_ != clamped ||
                             tally_flags_ != flags || tally_lease_epoch_ != lease_epoch ||
                             (eff_sid != 0u && tally_stream_id_ != eff_sid);
        tally_configured_ = true;
        tally_state_ = clamped;
        tally_flags_ = flags;
        tally_lease_epoch_ = lease_epoch;
        if (eff_sid != 0u) tally_stream_id_ = eff_sid;
        else eff_sid = tally_stream_id_;
        tally_slot_idx_ = slot_idx;
        if (changed) {
            tally_burst_pending_ = 3;
            send_now = true;
        }
    }
    if (send_now) {
        Endpoint ep{};
        if (sender_endpoint(ep)) {
            for (int i = 0; i < 3; ++i) {
                send_tally_packet(ep, clamped, lease_epoch, flags, eff_sid, slot_idx, now);
            }
            std::lock_guard<std::mutex> lk(tally_mu_);
            tally_burst_pending_ = 0;
            tally_last_tx_us_ = now;
        }
    }
}

void UdpReceiver::maybe_send_tally(uint64_t now) {
    Endpoint ep{};
    if (!sender_endpoint(ep)) return;
    constexpr uint64_t kTallyHeartbeatUs = 250000ull;  // 250 ms
    uint8_t st = 0;
    uint8_t fl = 0;
    uint32_t epoch = 0;
    uint16_t sid = 0;
    uint8_t slot = 0;
    int count = 0;
    {
        std::lock_guard<std::mutex> lk(tally_mu_);
        if (!tally_configured_) return;
        if (tally_burst_pending_ > 0) {
            count = tally_burst_pending_;
            tally_burst_pending_ = 0;
            tally_last_tx_us_ = now;
        } else if (tally_last_tx_us_ == 0 || (now >= tally_last_tx_us_ && (now - tally_last_tx_us_) >= kTallyHeartbeatUs)) {
            count = 1;
            tally_last_tx_us_ = now;
        } else {
            return;
        }
        st = tally_state_;
        fl = tally_flags_;
        epoch = tally_lease_epoch_;
        sid = tally_stream_id_ != 0u ? tally_stream_id_ : last_rx_stream_id_.load(std::memory_order_relaxed);
        slot = tally_slot_idx_;
    }
    for (int i = 0; i < count; ++i) {
        send_tally_packet(ep, st, epoch, fl, sid, slot, now);
    }
}

void UdpReceiver::service(uint64_t now) {
    assembler_.poll(now);
    maybe_send_ping(now);
    maybe_send_feedback(now);
    maybe_send_tally(now);
}

void UdpReceiver::run(std::atomic<bool>& stop_flag) {
    RealtimeThreadScope rt(2000, 400, 1500);
    while (!stop_flag.load(std::memory_order_relaxed)) {
        step_once();
    }
}

void UdpReceiver::flush() { assembler_.flush(now_us()); }

void UdpReceiver::reset_stream() {
    assembler_.reset_stream_state();
    audio_buf_.reset();
    last_ping_us_ = 0;
    sync_ = {};
    sync_offset_pub_.store(0, std::memory_order_relaxed);
    sync_synced_pub_.store(false, std::memory_order_release);
    last_fb_us_ = 0;
    fb_prev_rx_ = 0;
    fb_prev_lost_ = 0;
    fb_prev_fec_rec_ = 0;
    fb_prev_fec_par_ = 0;
    {
        std::lock_guard<std::mutex> lk(fb_mu_);
        last_completed_fid_ = 0;
        has_prev_lat_ = false;
        prev_lat_us_ = 0.0;
        jitter_us_ = 0.0;
        fb_dec_us_sum_ = 0;
        fb_dec_cnt_ = 0;
    }
}

double UdpReceiver::estimate_latency_ms(uint64_t recv_complete_us, uint32_t sender_ts_us) const {
    const int64_t raw = int64_t(diff_us32(uint32_t(recv_complete_us), sender_ts_us));
    const int64_t adj = sync_synced_pub_.load(std::memory_order_acquire)
                            ? (raw + sync_offset_pub_.load(std::memory_order_relaxed))
                            : raw;
    return double(adj) / 1000.0;
}

}  // namespace lv
