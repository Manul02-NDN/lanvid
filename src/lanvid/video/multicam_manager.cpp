#include "video/multicam_manager.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>

#include "codec/video_encoder.hpp"
#include "common/clock.hpp"
#include "common/rt_thread.hpp"
#include "net/assembler.hpp"
#include "net/packet.hpp"
#include "net/video_receiver.hpp"
#include "common/udp_socket.hpp"
#include "lanvid/lv_chronosync_shm.h"

namespace lv {

namespace fs = std::filesystem;

struct MultiCamManager::Slot {
    uint32_t index = 0;
    mutable std::mutex rx_mu;
    std::shared_ptr<UdpReceiver> rx;
    // Raw pointer for the frame callback: stop_decoder_worker() joins the decode worker before
    // dropping `rx`, so a callback in flight always sees a live object.
    std::atomic<UdpReceiver*> rx_raw{nullptr};
    std::thread th;                      // sequential-port mode receive loop
    std::atomic<bool> th_stop{false};

    // binding (slots_mu_ for writes; lock-free atomics for high-frequency readers)
    bool bound = false;
    uint32_t ip_be = 0;
    uint16_t port = 0;
    uint16_t stream_id = 0;            // LVSP wire stream_id (0 = legacy, 1..127 = multi-stream)
    uint64_t last_pkt_us = 0;          // last datagram from the bound sender (demux thread)
    std::string pinned_ip;
    uint16_t listen_port = 0;
    std::vector<Endpoint> relay_dsts;  // raw UDP fan-out targets (zero-transcode mirror to other apps)
    std::mutex ingest_mu;              // per-slot ingest/service lock (keeps heavy CRC/FEC/assembly off slots_mu_)
    std::atomic<bool> bound_atomic{false};
    std::atomic<uint32_t> ip_be_atomic{0};
    std::atomic<uint16_t> stream_id_atomic{0};
    std::atomic<uint64_t> rx_bytes_atomic{0};
    std::atomic<bool> has_audio_atomic{false};
    std::atomic<double> audio_target_ms{40.0};
    std::atomic<float> audio_volume{1.0f};
    std::atomic<uint8_t> conceal_mode{uint8_t(ConcealMode::kPrev)};

    // identity / telemetry (info_mu)
    mutable std::mutex info_mu;
    std::string label;
    std::string source_name;
    std::string pinned_ip_info;
    uint32_t camera_id = 0;
    int battery = -1;
    int temp = -100;
    uint8_t tally = 0;
    uint8_t assigned_cam_number = 0;
    std::string assigned_cam_tag;
    uint8_t badge_accent_rgba[4] = {0, 0, 0, 0};
    bool config_synced = false;

    // video + playout buffer (pub_mu -> frame_mu -> bus_mu_)
    mutable std::mutex pub_mu;
    mutable VideoPlayoutBuffer playout;
    mutable uint64_t playout_pub_seq = 0;
    mutable std::mutex frame_mu;
    std::shared_ptr<const Image> frame;
    uint64_t frame_seq = 0;
    std::atomic<int> decoded_w{0};
    std::atomic<int> decoded_h{0};
    std::atomic<uint64_t> last_frame_us{0};
    std::atomic<int> codec{-1};
    std::atomic<uint64_t> frames{0};
    double fps = 0.0;
    uint64_t fps_t0 = 0;
    uint32_t fps_n = 0;
    double latency_ms = 0.0;
    std::atomic<float> audio_peak{-120.0f};
    mutable uint64_t br_t0 = 0, br_b0 = 0;
    mutable double br_mbps = 0.0;

    // recording (rec_mu)
    mutable std::mutex rec_mu;
    bool rec_on = false;
    std::atomic<bool> rec_on_atomic{false};
    std::unique_ptr<IsoRecorder> rec;
    std::string rec_path;
    std::unique_ptr<IVideoEncoder> enc;   // DCT -> H.264
    int enc_w = 0, enc_h = 0;
    mutable uint64_t wm_t0 = 0, wm_b0 = 0;
    mutable double wm_mbps = 0.0;
};

namespace {
std::string ip_string(uint32_t ip_be) {
    Endpoint e;
    e.ipv4_be = ip_be;
    e.port = 1;
    std::string s = e.to_string();
    const auto c = s.rfind(':');
    return c == std::string::npos ? s : s.substr(0, c);
}

std::string sanitize(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_') o += char(c);
        else if (c == ' ' || c == '.' || c == '/') o += '_';
        // non-ASCII (e.g. "•") dropped: file names stay portable on every OS / NLE
    }
    while (o.find("__") != std::string::npos) o.erase(o.find("__"), 1);
    while (!o.empty() && o.back() == '_') o.pop_back();
    while (!o.empty() && o.front() == '_') o.erase(o.begin());
    return o.empty() ? "Camera" : o;
}

const char* codec_name(int c) {
    switch (c) {
        case int(VideoCodecId::kH264): return "H.264";
        case int(VideoCodecId::kH265): return "H.265";
        case int(VideoCodecId::kLanVidDct): return "DCT";
        case int(VideoCodecId::kUllc): return "ULLC";
        default: return "";
    }
}

// Age of a timestamp written by another thread: it may be newer than `now` (taken a moment earlier).
inline uint64_t age_us(uint64_t now, uint64_t t) { return t >= now ? 0 : now - t; }

float peak_dbfs_pcm16(const int16_t* p, size_t n) {
    int m = 0;
    for (size_t i = 0; i < n; ++i) m = std::max(m, std::abs(int(p[i])));
    return m > 0 ? 20.0f * std::log10(float(m) / 32768.0f) : -120.0f;
}
uint64_t playout_to_assembler_timeout_us(uint32_t delay_ms, bool fixed_mode) {
    // Allow FrameAssembler to wait up to ~80% of the playout budget for late Wi-Fi packets / FEC recovery
    // instead of prematurely aborting frames at 25 ms and triggering awaiting_idr freezes!
    const uint64_t base_ms = fixed_mode ? uint64_t(delay_ms) : std::max<uint64_t>(delay_ms, 80ull);
    return std::clamp<uint64_t>(base_ms * 800ull, 25000ull, 240000ull);
}
}  // namespace

MultiCamManager::MultiCamManager() = default;
MultiCamManager::~MultiCamManager() { stop(); }

MultiCamManager::Slot* MultiCamManager::slot_ptr(uint32_t i) const {
    return i < slots_.size() ? slots_[i].get() : nullptr;
}

std::shared_ptr<UdpReceiver> MultiCamManager::slot_rx_snapshot(const Slot* s) const {
    if (!s) return nullptr;
    std::lock_guard<std::mutex> lk(s->rx_mu);
    return s->rx;
}

bool MultiCamManager::start(const MultiCamConfig& cfg) {
    stop();
    cfg_ = cfg;
    cfg_.max_slots = std::clamp<uint32_t>(cfg_.max_slots, 1, kMultiCamMaxSlots);
    vcam_count_atomic_.store(std::min(cfg_.vcam_count, kVideoBusCameraSlots), std::memory_order_release);
    slots_.clear();
    for (uint32_t i = 0; i < cfg_.max_slots; ++i) {
        auto s = std::make_unique<Slot>();
        s->index = i;
        s->label = "CAM " + std::to_string(i + 1);
        s->assigned_cam_number = uint8_t(i + 1);
        s->assigned_cam_tag = s->label;
        s->audio_target_ms.store(std::clamp(double(cfg_.audio_latency_ms), 5.0, 60.0), std::memory_order_relaxed);
        s->listen_port = cfg_.port_mode == MultiCamPortMode::kSequentialPorts ? uint16_t(cfg_.base_port + 2 * i)
                                                                               : cfg_.base_port;
        VideoPlayoutConfig pc;
        pc.fixed_delay_mode = cfg_.video_fixed_delay;
        pc.target_delay_ms = std::clamp<uint32_t>(cfg_.video_delay_ms, 5, 500);
        s->playout.set_config(pc);
        s->playout.set_idr_request_callback([this, i]() { request_idr(i); });
        slots_.push_back(std::move(s));
    }
    stop_.store(false);
    iso_stop_.store(false);
    if (cfg_.publish_video_bus) {
        if (bus_.open(cfg_.video_bus_name.empty() ? nullptr : cfg_.video_bus_name.c_str())) {
            bus_.set_active_vcams(cfg_.vcam_count, cfg_.vcam_placeholder);
            bus_.heartbeat();
        }
    }
    (void)lv_chronosync_open(&csync_shm_, 1);
    if (cfg_.port_mode == MultiCamPortMode::kSingleDemux) {
        demux_sock_ = std::make_unique<UdpSocket>();
        if (!demux_sock_->open() || !demux_sock_->bind(cfg_.bind_ip, cfg_.base_port)) {
            demux_sock_.reset();
            bus_.close();
            return false;
        }
        demux_sock_->set_buffer_sizes(UdpSocket::kMinSocketBuffer, 32 * 1024 * 1024);
        demux_sock_->set_low_latency_qos();
        demux_sock_->set_recv_timeout_ms(2);
        bound_base_port_ = demux_sock_->local_port();
    } else {
        // every slot listens on its own port right away
        for (uint32_t i = 0; i < cfg_.max_slots; ++i) {
            if (!ensure_receiver(i)) {
                stop();
                return false;
            }
        }
        bound_base_port_ = cfg_.base_port;
    }
    iso_thread_ = std::thread([this] { iso_worker_loop(); });
    running_.store(true, std::memory_order_release);
    demux_thread_ = std::thread([this] { demux_loop(); });
    return true;
}

void MultiCamManager::stop() {
    rec_stop_all();
    stop_.store(true);
    if (demux_thread_.joinable()) demux_thread_.join();
    for (auto& s : slots_) {
        if (!s) continue;
        s->th_stop.store(true);
        if (s->th.joinable()) s->th.join();
    }
    // Move receivers out under slots_mu_ + rx_mu and stop/destroy them outside all locks
    // (avoids AB-BA deadlock with vdec_thread -> request_idr and guarantees no callback runs after stop()).
    std::vector<std::shared_ptr<UdpReceiver>> rx_to_destroy;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        for (auto& s : slots_) {
            if (!s) continue;
            s->bound = false;
            s->stream_id = 0;
            s->bound_atomic.store(false, std::memory_order_release);
            s->ip_be_atomic.store(0, std::memory_order_release);
            s->stream_id_atomic.store(0, std::memory_order_release);
            s->has_audio_atomic.store(false, std::memory_order_release);
            std::lock_guard<std::mutex> rlk(s->rx_mu);
            if (s->rx) {
                s->rx_raw.store(nullptr, std::memory_order_release);
                rx_to_destroy.push_back(std::move(s->rx));
            }
        }
    }
    for (auto& dead : rx_to_destroy) {
        if (dead) dead->stop_decoder_worker();
    }
    rx_to_destroy.clear();
    {
        std::lock_guard<std::mutex> lk(iso_q_mu_);
        iso_stop_.store(true);
    }
    iso_q_cv_.notify_all();
    if (iso_thread_.joinable()) iso_thread_.join();
    demux_sock_.reset();
    {
        std::lock_guard<std::mutex> lk(bus_mu_);
        if (bus_.is_open()) {
            for (uint32_t i = 0; i < kVideoBusSlots; ++i) bus_.set_slot_info(i, nullptr, nullptr, false, false);
            bus_.close();
        }
    }
    lv_chronosync_close(&csync_shm_);
    running_.store(false, std::memory_order_release);
}

bool MultiCamManager::ensure_receiver(uint32_t i) {
    Slot* s = slot_ptr(i);
    if (!s) return false;
    if (s->rx) return true;
    ReceiverConfig rc;
    rc.bind_ip = cfg_.bind_ip;
    rc.bind_port = s->listen_port;
    rc.assembler.output_order = PixelOrder::kBGRA;
    const auto pstats = s->playout.stats();
    rc.assembler.frame_timeout_us = playout_to_assembler_timeout_us(pstats.target_delay_ms, pstats.fixed_mode);
    rc.assembler.conceal = ConcealMode(s->conceal_mode.load(std::memory_order_relaxed));
    rc.audio_target_ms = s->audio_target_ms.load(std::memory_order_relaxed);
    rc.decode_threads = 2;
    rc.pipeline_profile = pipeline_profile_.load(std::memory_order_acquire);
    auto rx = std::make_shared<UdpReceiver>(rc, [this, i](const CompletedFrame& cf) { on_frame(i, cf); });
    rx->audio_buffer().set_volume(s->audio_volume.load(std::memory_order_relaxed));
    rx->set_video_bitstream_callback([this, i](VideoCodecId c, const uint8_t* d, size_t n, bool key, uint32_t,
                                               uint64_t arrival_us) { on_bitstream(i, int(c), d, n, key, arrival_us); });
    rx->set_audio_callback([this, i](uint32_t, uint32_t, const AudioHeader& h, const uint8_t* pcm) { on_audio(i, h, pcm); });
    if (cfg_.port_mode == MultiCamPortMode::kSingleDemux) {
        if (!rx->init_external(demux_sock_.get())) return false;
        {
            std::lock_guard<std::mutex> rlk(s->rx_mu);
            s->rx = std::move(rx);
            s->rx_raw.store(s->rx.get(), std::memory_order_release);
        }
    } else {
        if (!rx->init()) return false;
        UdpReceiver* r = rx.get();
        {
            std::lock_guard<std::mutex> rlk(s->rx_mu);
            s->rx = std::move(rx);
            s->rx_raw.store(s->rx.get(), std::memory_order_release);
        }
        s->th_stop.store(false);
        s->th = std::thread([this, s, r] {
            while (!s->th_stop.load(std::memory_order_relaxed)) {
                r->step_once();
                Endpoint ep;
                if (r->sender_endpoint(ep)) {
                    std::lock_guard<std::mutex> lk(slots_mu_);
                    if (!s->bound) {
                        s->ip_be = ep.ipv4_be;
                        s->port = ep.port;
                        s->bound = true;
                        s->ip_be_atomic.store(ep.ipv4_be, std::memory_order_release);
                        s->bound_atomic.store(true, std::memory_order_release);
                    }
                }
            }
        });
    }
    return true;
}

inline uint16_t peek_lvsp_stream_id(const uint8_t* data, size_t len) {
    if (!data || len < kPacketHeaderSize) return 0u;
    if (data[0] != kMagic0 || data[1] != kMagic1) return 0u;
    const uint16_t raw_ts = uint16_t(data[14]) | (uint16_t(data[15]) << 8u);
    if ((raw_ts & 0x8000u) != 0u) {
        return uint16_t((raw_ts >> 8u) & 0x7Fu);
    }
    return 0u;
}

int MultiCamManager::slot_for_sender(uint32_t ip_be, uint16_t port, uint16_t stream_id, bool allow_assign) {
    const std::string ip = ip_string(ip_be);
    const uint64_t now = now_us();

    // 1. Explicit LVSP stream_id (1..127): key strictly on (ip_be, stream_id).
    // NEVER fall back to IP-only or hijack/merge another stream_id from the same IP after silence!
    if (stream_id != 0u) {
        for (auto& s : slots_) {
            if (s->bound && s->ip_be == ip_be && s->stream_id == stream_id) {
                if (s->port != port) {
                    s->port = port;
                    if (auto rx = slot_rx_snapshot(s.get())) rx->reset_stream();
                    {
                        std::lock_guard<std::mutex> plk(s->pub_mu);
                        s->playout.reset();
                        s->playout_pub_seq = 0;
                    }
                }
                s->last_pkt_us = now;
                return int(s->index);
            }
        }
        if (!allow_assign || !cfg_.auto_assign) return -1;
        // Prefer an unbound slot pinned to this IP, otherwise the first free unpinned slot.
        for (auto& s : slots_) {
            if (!s->bound && !s->pinned_ip.empty() && s->pinned_ip == ip) {
                s->bound = true;
                s->ip_be = ip_be;
                s->port = port;
                s->stream_id = stream_id;
                s->last_pkt_us = now;
                s->ip_be_atomic.store(ip_be, std::memory_order_release);
                s->stream_id_atomic.store(stream_id, std::memory_order_release);
                s->bound_atomic.store(true, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> lk(s->info_mu);
                    if (s->source_name.empty()) s->source_name = ip + "#" + std::to_string(stream_id);
                }
                return int(s->index);
            }
        }
        for (auto& s : slots_) {
            if (!s->bound && s->pinned_ip.empty()) {
                s->bound = true;
                s->ip_be = ip_be;
                s->port = port;
                s->stream_id = stream_id;
                s->last_pkt_us = now;
                s->ip_be_atomic.store(ip_be, std::memory_order_release);
                s->stream_id_atomic.store(stream_id, std::memory_order_release);
                s->bound_atomic.store(true, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> lk(s->info_mu);
                    if (s->source_name.empty()) s->source_name = ip + "#" + std::to_string(stream_id);
                }
                return int(s->index);
            }
        }
        return -1;
    }

    // 2. Legacy LVSP v1 (stream_id == 0): exact match on (ip_be, port, stream_id == 0).
    for (auto& s : slots_)
        if (s->bound && s->stream_id == 0u && s->ip_be == ip_be && s->port == port) return int(s->index);
    // Legacy reconnect only onto slots that also have stream_id == 0.
    for (auto& s : slots_) {
        const bool reconnect = s->bound && s->stream_id == 0u && s->ip_be == ip_be &&
                               age_us(now, s->last_pkt_us) > 500'000;
        if (reconnect || (!s->bound && !s->pinned_ip.empty() && s->pinned_ip == ip)) {
            s->bound = true;
            s->ip_be = ip_be;
            s->port = port;
            s->stream_id = 0u;
            s->last_pkt_us = now;
            s->ip_be_atomic.store(ip_be, std::memory_order_release);
            s->stream_id_atomic.store(0u, std::memory_order_release);
            s->bound_atomic.store(true, std::memory_order_release);
            if (auto rx = slot_rx_snapshot(s.get())) rx->reset_stream();
            {
                std::lock_guard<std::mutex> plk(s->pub_mu);
                s->playout.reset();
                s->playout_pub_seq = 0;
            }
            return int(s->index);
        }
    }
    if (!allow_assign || !cfg_.auto_assign) return -1;
    for (auto& s : slots_) {
        if (!s->bound && s->pinned_ip.empty()) {
            s->bound = true;
            s->ip_be = ip_be;
            s->port = port;
            s->stream_id = 0u;
            s->last_pkt_us = now;
            s->ip_be_atomic.store(ip_be, std::memory_order_release);
            s->stream_id_atomic.store(0u, std::memory_order_release);
            s->bound_atomic.store(true, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lk(s->info_mu);
                if (s->source_name.empty()) s->source_name = ip;
            }
            return int(s->index);
        }
    }
    return -1;  // all slots busy
}

void MultiCamManager::inject_datagram(const uint8_t* data, size_t len, uint32_t src_ip_be, uint16_t src_port) {
    if (cfg_.port_mode != MultiCamPortMode::kSingleDemux) return;
    const uint16_t sid = peek_lvsp_stream_id(data, len);
    Slot* slot = nullptr;
    std::shared_ptr<UdpReceiver> rx;
    const uint64_t now = now_us();
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        const int si = slot_for_sender(src_ip_be, src_port, sid, true);
        if (si < 0 || !ensure_receiver(uint32_t(si))) return;
        slot = slots_[si].get();
        slot->last_pkt_us = now;
        slot->rx_bytes_atomic.fetch_add(uint64_t(len), std::memory_order_relaxed);
        rx = slot_rx_snapshot(slot);
    }
    if (slot && rx) {
        Endpoint ep;
        ep.ipv4_be = src_ip_be;
        ep.port = src_port;
        std::lock_guard<std::mutex> ilk(slot->ingest_mu);
        rx->ingest_datagram(data, len, ep, now);
    }
}

void MultiCamManager::demux_loop() {
    RealtimeThreadScope rt(2000, 400, 1500);
    constexpr int kBatch = 128;
    std::vector<uint8_t> storage(size_t(kBatch) * 2048);
    RecvDatagram batch[kBatch];
    struct RoutedPkt {
        int slot_idx = -1;
        std::shared_ptr<UdpReceiver> rx;
        std::vector<Endpoint> relays;
    };
    RoutedPkt routed[kBatch];
    uint64_t next_house = 0;
    while (!stop_.load(std::memory_order_acquire)) {
        uint64_t now = 0;
        if (demux_sock_) {
            // Drain up to 4 full batches (512 datagrams) back-to-back during multi-cam IDR bursts.
            // Resolve slot bindings under slots_mu_ only; perform heavy CRC/FEC/assembly outside slots_mu_!
            for (int burst = 0; burst < 4; ++burst) {
                for (int k = 0; k < kBatch; ++k) batch[k] = {storage.data() + size_t(k) * 2048, 2048, 0, {}};
                const int got = demux_sock_->recv_batch(batch, kBatch);
                now = now_us();
                if (got > 0) {
                    {
                        std::lock_guard<std::mutex> lk(slots_mu_);
                        for (int k = 0; k < got; ++k) {
                            routed[k].slot_idx = -1;
                            routed[k].rx.reset();
                            routed[k].relays.clear();
                            if (!batch[k].len) continue;
                            const uint16_t sid = peek_lvsp_stream_id(batch[k].data, batch[k].len);
                            const int si = slot_for_sender(batch[k].src.ipv4_be, batch[k].src.port, sid, true);
                            if (si < 0 || !ensure_receiver(uint32_t(si))) continue;
                            Slot* s = slots_[si].get();
                            s->last_pkt_us = now;
                            s->rx_bytes_atomic.fetch_add(uint64_t(batch[k].len), std::memory_order_relaxed);
                            routed[k].slot_idx = si;
                            routed[k].rx = slot_rx_snapshot(s);
                            if (!s->relay_dsts.empty()) routed[k].relays = s->relay_dsts;
                        }
                    }
                    // Heavy CRC/FEC/frame assembly & relay fan-out happen strictly outside slots_mu_!
                    for (int k = 0; k < got; ++k) {
                        if (routed[k].slot_idx < 0 || !routed[k].rx) continue;
                        for (const auto& rdst : routed[k].relays) {
                            (void)demux_sock_->send_to(batch[k].data, batch[k].len, rdst);
                        }
                        Slot* s = slots_[size_t(routed[k].slot_idx)].get();
                        std::lock_guard<std::mutex> ilk(s->ingest_mu);
                        routed[k].rx->ingest_datagram(batch[k].data, batch[k].len, batch[k].src, now);
                        routed[k].rx.reset();
                    }
                }
                if (got < kBatch) break;
            }
            // Service per-slot timers / FEC / feedback strictly outside slots_mu_.
            for (size_t i = 0; i < slots_.size(); ++i) {
                Slot* s = slots_[i].get();
                if (!s) continue;
                if (auto rx = slot_rx_snapshot(s)) {
                    std::lock_guard<std::mutex> ilk(s->ingest_mu);
                    rx->service(now);
                }
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            now = now_us();
        }
        // Only advance OS virtual-camera VideoBus publishing on the realtime UDP receive thread when
        // VideoBus is actually open; OBS / UI callers advance playout directly on their own threads!
        if (bus_.is_open()) {
            for (uint32_t i = 0; i < slots_.size(); ++i) publish_slot_playout(i, now);
        }
        if (now >= next_house) {  // 5 Hz: virtual-camera slot state + bus heartbeat
            next_house = now + 200000;
            std::lock_guard<std::mutex> blk(bus_mu_);
            if (bus_.is_open()) {
                bus_.heartbeat();
                for (auto& s : slots_) {
                    if (s->index >= kVideoBusCameraSlots) continue;
                    const bool streaming = age_us(now, s->last_frame_us.load()) < 1000000;
                    std::string label, src;
                    {
                        std::lock_guard<std::mutex> lk(s->info_mu);
                        label = s->label;
                        src = s->source_name;
                    }
                    bus_.set_slot_info(s->index, label.c_str(), src.c_str(), streaming, false);
                }
                const int pgm = program_slot();
                const Slot* ps = pgm >= 0 ? slot_ptr(uint32_t(pgm)) : nullptr;
                const bool pgm_live = ps && age_us(now, ps->last_frame_us.load()) < 1000000;
                std::string pgm_label;
                if (ps) {
                    std::lock_guard<std::mutex> lk(ps->info_mu);
                    pgm_label = ps->label;
                }
                bus_.set_slot_info(kVideoBusProgramSlot, "LanVid Program Out", pgm_label.c_str(), pgm_live,
                                   false);
            }
        }
    }
}

void MultiCamManager::publish_slot_playout(uint32_t i, uint64_t now) const {
    Slot* s = slot_ptr(i);
    if (!s) return;
    std::shared_ptr<const Image> out;
    double cur_fps = 0.0;
    {
        // Hold pub_mu across frame_mu update (lock order: pub_mu -> frame_mu -> bus_mu_) so two
        // concurrent pollers can never publish frames out of order (backward frame jump).
        std::lock_guard<std::mutex> plk(s->pub_mu);
        uint64_t seq = s->playout_pub_seq;
        if (!s->playout.poll_frame_shared(now, out, seq)) return;
        s->playout_pub_seq = seq;
        if (!out || out->width <= 0) return;

        std::lock_guard<std::mutex> lk(s->frame_mu);
        s->frame = out;
        ++s->frame_seq;
        cur_fps = s->fps;
    }

    // ---- OS virtual cameras (isolated from ISO recording) ----
    const uint32_t vcam_n = vcam_count_atomic_.load(std::memory_order_acquire);
    const bool to_vcam = bus_.is_open() && i < kVideoBusCameraSlots && i < vcam_n;
    const bool to_pgm = bus_.is_open() && int(i) == program_slot();
    if (to_vcam || to_pgm) {
        const uint32_t w = uint32_t(out->width), h = uint32_t(out->height);
        const uint32_t fps100 = uint32_t(cur_fps * 100.0);
        if (w * h <= 1920u * 1080u) {
            std::lock_guard<std::mutex> lk(bus_mu_);
            if (to_vcam) bus_.publish(i, VideoBusFormat::kBGRA, w, h, out->data.data(), uint32_t(out->stride), now, fps100);
            if (to_pgm)
                bus_.publish(kVideoBusProgramSlot, VideoBusFormat::kBGRA, w, h, out->data.data(), uint32_t(out->stride), now,
                             fps100);
        } else {
            // Convert BGRA -> NV12 strictly outside bus_mu_ / slots_mu_!
            const uint32_t ew = w & ~1u, eh = h & ~1u;
            static thread_local std::vector<uint8_t> tl_nv12;
            tl_nv12.resize(size_t(ew) * eh * 3 / 2);
            video_bus_bgra_to_nv12(out->data.data(), ew, eh, uint32_t(out->stride), tl_nv12.data(), ew);
            std::lock_guard<std::mutex> lk(bus_mu_);
            if (to_vcam) bus_.publish(i, VideoBusFormat::kNV12, ew, eh, tl_nv12.data(), ew, now, fps100);
            if (to_pgm)
                bus_.publish(kVideoBusProgramSlot, VideoBusFormat::kNV12, ew, eh, tl_nv12.data(), ew, now, fps100);
        }
    }
}

void MultiCamManager::iso_worker_loop() {
    for (;;) {
        IsoJob job;
        {
            std::unique_lock<std::mutex> lk(iso_q_mu_);
            iso_q_cv_.wait(lk, [this] { return iso_stop_.load(std::memory_order_acquire) || !iso_q_.empty(); });
            if (iso_stop_.load(std::memory_order_acquire) && iso_q_.empty()) break;
            job = std::move(iso_q_.front());
            iso_q_.pop_front();
            iso_busy_ = true;
        }

        if (!job.is_program) {
            Slot* s = slot_ptr(job.slot);
            if (s) {
                std::lock_guard<std::mutex> lk(s->rec_mu);
                if (s->rec_on) {
                    if (!s->enc || s->enc_w != job.image.width || s->enc_h != job.image.height) {
                        VideoEncoderConfig ec;
                        ec.width = job.image.width;
                        ec.height = job.image.height;
                        double fps_val = 30.0;
                        {
                            std::lock_guard<std::mutex> fl(s->frame_mu);
                            if (s->fps > 1.0) fps_val = s->fps;
                        }
                        ec.fps = std::max(24.0, fps_val);
                        ec.bitrate_kbps = uint32_t(std::clamp(job.image.width * job.image.height / 100, 4000, 40000));
                        ec.keyframe_interval = 60;
                        s->enc = create_video_encoder(VideoCodecId::kH264, ec);
                        s->enc_w = job.image.width;
                        s->enc_h = job.image.height;
                    }
                    if (s->enc) {
                        EncodedVideoPacket pkt;
                        if (s->enc->encode_image(job.image, pkt)) {
                            if (!s->rec) open_slot_recorder(job.slot, IsoVideoCodec::kH264, job.image.width, job.image.height);
                            if (s->rec)
                                s->rec->write_video(pkt.data.data(), pkt.data.size(), pkt.is_keyframe, job.timestamp_us);
                        }
                    }
                }
            }
        } else {
            std::lock_guard<std::mutex> lk(rec_mu_);
            if (session_active_ && session_.record_program) {
                constexpr int kW = 1920, kH = 1080;
                if (!program_enc_) {
                    VideoEncoderConfig ec;
                    ec.width = kW;
                    ec.height = kH;
                    ec.fps = 30.0;
                    ec.bitrate_kbps = 16000;
                    ec.keyframe_interval = 60;
                    program_enc_ = create_video_encoder(VideoCodecId::kH264, ec);
                }
                if (program_enc_ && !program_rec_) {
                    IsoRecorderConfig rc;
                    rc.path = session_dir_ + "/PGM_Master." + iso_container_extension(session_.container);
                    rc.container = session_.container;
                    rc.codec = IsoVideoCodec::kH264;
                    rc.width = kW;
                    rc.height = kH;
                    rc.timecode_fps = 30;
                    rc.timecode_start_frame = session_tc_frame_;
                    rc.creation_unix_s = session_unix_s_;
                    rc.camera_label = "PGM Master Mix";
                    program_rec_ = std::make_unique<IsoRecorder>();
                    if (!program_rec_->open(rc)) program_rec_.reset();
                }
                if (program_enc_ && program_rec_) {
                    if (program_scaled_img_.width != kW || program_scaled_img_.height != kH ||
                        program_scaled_img_.order != PixelOrder::kBGRA) {
                        program_scaled_img_.allocate(kW, kH, PixelOrder::kBGRA);
                    }
                    VideoBus::FrameInfo fi;
                    fi.width = uint32_t(job.image.width);
                    fi.height = uint32_t(job.image.height);
                    fi.stride = uint32_t(job.image.stride);
                    fi.format = VideoBusFormat::kBGRA;
                    video_bus_convert_to_bgra(job.image.data.data(), fi, program_scaled_img_.data.data(), kW, kH,
                                              uint32_t(program_scaled_img_.stride));
                    EncodedVideoPacket pkt;
                    if (program_enc_->encode_image(program_scaled_img_, pkt))
                        program_rec_->write_video(pkt.data.data(), pkt.data.size(), pkt.is_keyframe, job.timestamp_us);
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(iso_q_mu_);
            iso_busy_ = false;
            if (iso_q_.empty()) iso_idle_cv_.notify_all();
        }
    }
}

void MultiCamManager::drain_iso_queue() {
    std::unique_lock<std::mutex> lk(iso_q_mu_);
    iso_idle_cv_.wait(lk, [this] { return iso_q_.empty() && !iso_busy_; });
}

void MultiCamManager::on_frame(uint32_t i, const CompletedFrame& cf) {
    Slot* s = slot_ptr(i);
    if (!s || !cf.image || cf.image->width <= 0) return;
    const Image& img = *cf.image;
    const uint64_t now = now_us();
    {
        std::lock_guard<std::mutex> lk(s->frame_mu);
        if (!s->fps_t0) s->fps_t0 = now;
        ++s->fps_n;
        if (now - s->fps_t0 >= 1000000) {
            s->fps = double(s->fps_n) * 1e6 / double(now - s->fps_t0);
            s->fps_t0 = now;
            s->fps_n = 0;
        }
        if (UdpReceiver* r = s->rx_raw.load(std::memory_order_acquire)) {
            s->latency_ms = std::max(0.0, r->estimate_latency_ms(cf.complete_time_us, cf.sender_timestamp_us));
            if (r->has_sync_offset()) {
                s->playout.set_external_sync_offset_us(r->sync_offset_us(), true);
            }
            if (csync_shm_.view && i < LV_CHRONOSYNC_MAX_STREAMS) {
                LvChronoSyncStream entry{};
                entry.stream_id = s->stream_id_atomic.load(std::memory_order_relaxed);
                entry.active = 1u;
                entry.heartbeat_ns = now * 1000ull;
                entry.measured_pipeline_latency_ns = uint64_t(std::max(0.0, s->latency_ms) * 1e6);
                entry.last_capture_qpc_ns = uint64_t(cf.sender_timestamp_us) * 1000ull;
                entry.clock_offset_tx_to_rx_ns = r->sync_offset_us() * 1000ll;
                entry.min_rtt_ns = uint64_t(r->clock_sync().min_rtt_us) * 1000ull;
                entry.fps_num = uint32_t(std::max(1.0, s->fps) * 100.0);
                entry.fps_den = 100u;
                lv_chronosync_write_stream(csync_shm_.view, i, &entry);
                LvChronoSyncShm snap{};
                if (lv_chronosync_read_snapshot(csync_shm_.view, &snap)) {
                    const uint64_t horizon_ns = lv_chronosync_effective_horizon_ns(&snap, now * 1000ull);
                    if (horizon_ns > 0ull) {
                        s->playout.set_group_horizon_us(horizon_ns / 1000ull);
                        r->audio_buffer().set_group_horizon_ms(double(horizon_ns) / 1e6);
                    }
                }
            }
        }
    }
    s->decoded_w.store(img.width, std::memory_order_relaxed);
    s->decoded_h.store(img.height, std::memory_order_relaxed);
    s->codec.store(int(cf.codec));
    s->frames.fetch_add(1);
    s->last_frame_us.store(now);

    // 1. Enqueue into per-slot VideoPlayoutBuffer using recycled pooled frame buffer (zero mmap churn!)
    const bool corrupt = (cf.slices_corrupt > 0 || cf.slices_lost > 0) && cf.codec != VideoCodecId::kLanVidDct;
    s->playout.push_frame_copy(img, cf.frame_id, cf.sender_timestamp_us, now, cf.is_keyframe, corrupt);
    publish_slot_playout(i, now);

    // 2. Non-blocking dispatch to background ISO encoder/writer (never stalls preview or vCam!)
    const bool need_dct_iso =
        (cf.codec == VideoCodecId::kLanVidDct) && s->rec_on_atomic.load(std::memory_order_acquire);
    bool need_pgm_iso = false;
    if (int(i) == program_slot() && session_t0_us_.load(std::memory_order_acquire) != 0) {
        std::lock_guard<std::mutex> lk(rec_mu_);
        need_pgm_iso = session_active_ && session_.record_program;
    }
    if (need_dct_iso || need_pgm_iso) {
        const uint64_t ts_rel = now > session_t0_us_ ? now - session_t0_us_ : 0;
        std::lock_guard<std::mutex> qlk(iso_q_mu_);
        if (need_dct_iso) {
            if (iso_q_.size() >= 16) iso_q_.pop_front();
            iso_q_.push_back(IsoJob{i, img, ts_rel, false});
        }
        if (need_pgm_iso) {
            if (iso_q_.size() >= 16) iso_q_.pop_front();
            iso_q_.push_back(IsoJob{i, img, ts_rel, true});
        }
        iso_q_cv_.notify_one();
    }
}

void MultiCamManager::on_bitstream(uint32_t i, int codec, const uint8_t* data, size_t size, bool key, uint64_t arrival_us) {
    Slot* s = slot_ptr(i);
    if (!s) return;
    s->codec.store(codec);
    if (codec != int(VideoCodecId::kH264) && codec != int(VideoCodecId::kH265)) return;
    if (!s->rec_on_atomic.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(s->rec_mu);
    if (!s->rec_on) return;
    if (!s->rec) {
        int w = 1920, h = 1080;
        {
            std::lock_guard<std::mutex> fl(s->frame_mu);
            if (s->frame && s->frame->width > 0) {
                w = s->frame->width;
                h = s->frame->height;
            }
        }
        if (!open_slot_recorder(i, codec == int(VideoCodecId::kH265) ? IsoVideoCodec::kH265 : IsoVideoCodec::kH264, w, h))
            return;
    }
    const uint64_t t = arrival_us > session_t0_us_ ? arrival_us - session_t0_us_ : 0;
    s->rec->write_video(data, size, key, t);
}

void MultiCamManager::on_audio(uint32_t i, const AudioHeader& hdr, const uint8_t* pcm) {
    Slot* s = slot_ptr(i);
    if (!s || !pcm || hdr.num_frames == 0 || hdr.channels == 0) return;
    const size_t n = size_t(hdr.num_frames) * hdr.channels;
    const int16_t* in = nullptr;
    thread_local std::vector<int16_t> f32_as_i16;
    if (hdr.sample_format == AudioSampleFormat::kPcm16) {
        in = reinterpret_cast<const int16_t*>(pcm);
    } else if (hdr.sample_format == AudioSampleFormat::kFloat32) {
        // iOS cameras send their mic as Float32; the jitter buffer already converts it, the meter and ISO track here.
        f32_as_i16.resize(n);
        for (size_t k = 0; k < n; ++k) {
            float v;
            std::memcpy(&v, pcm + k * sizeof(float), sizeof(v));
            f32_as_i16[k] = int16_t(std::lrintf(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
        }
        in = f32_as_i16.data();
    } else {
        return;
    }
    s->has_audio_atomic.store(true, std::memory_order_release);
    const float pk = peak_dbfs_pcm16(in, n);
    const float prev = s->audio_peak.load();
    s->audio_peak.store(std::max(pk, prev - 1.5f));
    if (!s->rec_on_atomic.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(s->rec_mu);
    if (!s->rec_on || !s->rec || hdr.sample_rate != 48000) return;
    std::vector<int16_t> st(size_t(hdr.num_frames) * 2);
    for (uint32_t f = 0; f < hdr.num_frames; ++f) {
        const int16_t l = in[size_t(f) * hdr.channels];
        const int16_t r = hdr.channels > 1 ? in[size_t(f) * hdr.channels + 1] : l;
        st[f * 2] = l;
        st[f * 2 + 1] = r;
    }
    const uint64_t now = now_us();
    s->rec->write_audio(st.data(), hdr.num_frames, now > session_t0_us_ ? now - session_t0_us_ : 0);
}

std::string MultiCamManager::slot_file_path(uint32_t i) const {
    const Slot* s = slot_ptr(i);
    std::string label;
    {
        std::lock_guard<std::mutex> lk(s->info_mu);
        label = s->label;
    }
    // "CAM 1 • Wide" -> "CAM1_Wide"; the prefix is always CAM<n>_
    std::string tail = label;
    const std::string pfx = "CAM " + std::to_string(i + 1);
    if (tail.rfind(pfx, 0) == 0) tail = tail.substr(pfx.size());
    std::string clean = sanitize(tail);
    if (clean == "Camera" && tail.find_first_not_of(" ") == std::string::npos) clean.clear();
    std::string base = session_dir_ + "/CAM" + std::to_string(i + 1) + (clean.empty() ? "" : "_" + clean);
    std::string path = base + "." + iso_container_extension(session_.container);
    for (int k = 2; fs::exists(path) && k < 100; ++k)
        path = base + "_" + std::to_string(k) + "." + iso_container_extension(session_.container);
    return path;
}

bool MultiCamManager::open_slot_recorder(uint32_t i, IsoVideoCodec codec, int w, int h) {
    Slot* s = slot_ptr(i);  // caller holds s->rec_mu
    IsoRecorderConfig rc;
    {
        std::lock_guard<std::mutex> lk(rec_mu_);
        rc.path = slot_file_path(i);
        rc.container = session_.container;
        rc.timecode_start_frame = session_tc_frame_;
        rc.creation_unix_s = session_unix_s_;
    }
    rc.codec = codec;
    rc.width = w;
    rc.height = h;
    rc.timecode_fps = 30;
    rc.audio_channels = 2;
    rc.audio_sample_rate = 48000;
    {
        std::lock_guard<std::mutex> lk(s->info_mu);
        rc.camera_label = s->label;
    }
    auto rec = std::make_unique<IsoRecorder>();
    if (!rec->open(rc)) return false;
    s->rec = std::move(rec);
    s->rec_path = rc.path;
    s->wm_t0 = now_us();
    s->wm_b0 = 0;
    return true;
}

std::string MultiCamManager::default_output_dir() {
    const char* home = std::getenv("HOME");
#if defined(_WIN32)
    const char* up = std::getenv("USERPROFILE");
    return std::string(up ? up : "C:\\") + "\\Videos\\LanVid";
#elif defined(__APPLE__)
    return std::string(home ? home : "/tmp") + "/Movies/LanVid";
#else
    return std::string(home ? home : "/tmp") + "/Videos/LanVid";
#endif
}

uint64_t MultiCamManager::disk_free_bytes(const std::string& dir) {
    std::error_code ec;
    fs::path p = dir.empty() ? fs::path(default_output_dir()) : fs::path(dir);
    while (!p.empty() && !fs::exists(p, ec)) p = p.parent_path();
    if (p.empty()) return 0;
    const auto sp = fs::space(p, ec);
    return ec ? 0 : uint64_t(sp.available);
}

bool MultiCamManager::rec_start_all(const IsoSessionConfig& session) {
    {
        std::lock_guard<std::mutex> lk(rec_mu_);
        if (session_active_) return true;
        session_ = session;
        if (session_.output_dir.empty()) session_.output_dir = default_output_dir();
        const std::time_t t = std::time(nullptr);
        std::tm lt{};
#if defined(_WIN32)
        localtime_s(&lt, &t);
#else
        localtime_r(&t, &lt);
#endif
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &lt);
        std::string dir = session_.output_dir + "/" + sanitize(session_.session_name) + "_" + stamp;
        for (int k = 2; fs::exists(dir) && k < 100; ++k)
            dir = session_.output_dir + "/" + sanitize(session_.session_name) + "_" + stamp + "_" + std::to_string(k);
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec) return false;
        session_dir_ = dir;
        session_t0_us_.store(now_us(), std::memory_order_release);
        session_unix_s_ = uint64_t(t);
        session_tc_frame_ = iso_timecode_now(30);
        session_active_ = true;
    }
    for (auto& s : slots_) {
        if (!(session.slot_mask & (1u << s->index))) continue;
        {
            std::lock_guard<std::mutex> lk(s->rec_mu);
            s->rec_on = true;  // file opens with the first keyframe of this camera
            s->rec_on_atomic.store(true, std::memory_order_release);
        }
        request_idr(s->index);
    }
    return true;
}

void MultiCamManager::request_idr(uint32_t i) {
    Slot* s = slot_ptr(i);
    if (!s) return;
    uint32_t cam_id = 0;
    if (s->bound_atomic.load(std::memory_order_acquire)) {
        if (auto rx = slot_rx_snapshot(s)) rx->request_keyframe();  // start the file now, not at the next GOP
    }
    {
        std::lock_guard<std::mutex> ilk(s->info_mu);
        cam_id = s->camera_id;
    }
    std::function<void(uint32_t, uint32_t)> cb;
    {
        std::lock_guard<std::mutex> clk(idr_cb_mu_);
        cb = idr_cb_;
    }
    if (cb) cb(i, cam_id);
}

void MultiCamManager::rec_stop_all() {
    for (auto& s : slots_) {
        if (!s) continue;
        std::lock_guard<std::mutex> lk(s->rec_mu);
        s->rec_on = false;
        s->rec_on_atomic.store(false, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> lk(rec_mu_);
        session_active_ = false;
        session_t0_us_.store(0, std::memory_order_release);
    }
    drain_iso_queue();
    for (auto& s : slots_) {
        if (!s) continue;
        std::lock_guard<std::mutex> lk(s->rec_mu);
        if (s->rec) s->rec->close();
        s->enc.reset();
    }
    std::lock_guard<std::mutex> lk(rec_mu_);
    if (program_rec_) program_rec_->close();
    program_enc_.reset();
}

bool MultiCamManager::rec_slot(uint32_t i, bool on) {
    Slot* s = slot_ptr(i);
    if (!s) return false;
    if (on) {
        bool active;
        IsoSessionConfig sc;
        {
            std::lock_guard<std::mutex> lk(rec_mu_);
            active = session_active_;
            sc = session_;
        }
        if (!active) {
            sc.slot_mask = 0;  // start a session for just this camera
            if (!rec_start_all(sc)) return false;
        }
        {
            std::lock_guard<std::mutex> lk(s->rec_mu);
            s->rec_on = true;
            s->rec_on_atomic.store(true, std::memory_order_release);
        }
        request_idr(i);
        return true;
    }
    std::lock_guard<std::mutex> lk(s->rec_mu);
    s->rec_on = false;
    s->rec_on_atomic.store(false, std::memory_order_release);
    if (s->rec) s->rec->close();
    s->enc.reset();
    return true;
}

bool MultiCamManager::recording_any() const {
    for (const auto& s : slots_) {
        std::lock_guard<std::mutex> lk(s->rec_mu);
        if (s->rec_on) return true;
    }
    return false;
}

IsoSlotStats MultiCamManager::rec_stats(uint32_t i) const {
    IsoSlotStats st;
    const Slot* s = slot_ptr(i);
    if (!s) return st;
    std::lock_guard<std::mutex> lk(s->rec_mu);
    st.recording = s->rec_on;
    st.path = s->rec_path;
    if (s->rec) {
        const auto rs = s->rec->stats();
        st.bytes = rs.bytes_written;
        st.duration_us = rs.duration_us;
        st.frames = rs.video_frames;
        st.waiting_for_keyframe = s->rec_on && rs.waiting_for_keyframe;
        const uint64_t now = now_us();
        if (now - s->wm_t0 >= 1000000) {
            const double mb = double(st.bytes - std::min(st.bytes, s->wm_b0)) / (1024.0 * 1024.0);
            s->wm_mbps = mb * 1e6 / double(now - s->wm_t0);
            s->wm_t0 = now;
            s->wm_b0 = st.bytes;
        }
        st.write_mbps = s->rec_on ? s->wm_mbps : 0.0;
    } else {
        st.waiting_for_keyframe = s->rec_on;
    }
    return st;
}

IsoSlotStats MultiCamManager::rec_program_stats() const {
    IsoSlotStats st;
    std::lock_guard<std::mutex> lk(rec_mu_);
    st.recording = session_active_ && session_.record_program;
    if (program_rec_) {
        const auto rs = program_rec_->stats();
        st.path = program_rec_->path();
        st.bytes = rs.bytes_written;
        st.duration_us = rs.duration_us;
        st.frames = rs.video_frames;
    }
    return st;
}

std::string MultiCamManager::session_dir() const {
    std::lock_guard<std::mutex> lk(rec_mu_);
    return session_dir_;
}

uint64_t MultiCamManager::session_elapsed_us() const {
    std::lock_guard<std::mutex> lk(rec_mu_);
    if (!session_active_) return 0;
    const uint64_t now = now_us();
    const uint64_t t0 = session_t0_us_.load(std::memory_order_acquire);
    return now > t0 ? (now - t0) : 0;
}

std::string MultiCamManager::session_timecode() const {
    std::lock_guard<std::mutex> lk(rec_mu_);
    if (!session_active_) return "00:00:00:00";
    const uint64_t now = now_us();
    const uint64_t t0 = session_t0_us_.load(std::memory_order_acquire);
    const uint64_t elapsed = now > t0 ? (now - t0) : 0;
    return iso_timecode_string(session_tc_frame_ + elapsed * 30 / 1000000, 30);
}

MultiCamSlotInfo MultiCamManager::slot_info(uint32_t i) const {
    MultiCamSlotInfo info;
    const Slot* s = slot_ptr(i);
    if (!s) return info;
    const uint64_t now = now_us();
    info.index = int(i);
    info.listen_port = s->listen_port;
    const bool is_bound = s->bound_atomic.load(std::memory_order_acquire);
    const uint32_t ip_be = s->ip_be_atomic.load(std::memory_order_relaxed);
    info.bound = is_bound;
    info.stream_id = is_bound ? s->stream_id_atomic.load(std::memory_order_relaxed) : 0u;
    info.sender_ip = is_bound ? ip_string(ip_be) : "";
    {
        std::lock_guard<std::mutex> lk(s->info_mu);
        info.label = s->label;
        info.source_name = s->source_name;
        info.pinned_ip = s->pinned_ip_info;
        info.camera_id = s->camera_id;
        info.battery_pct = s->battery;
        info.temp_c = s->temp;
        info.tally = s->tally;
        info.assigned_cam_number = s->assigned_cam_number;
        info.assigned_cam_tag = s->assigned_cam_tag;
        info.config_synced = s->config_synced;
    }
    const auto ps = s->playout.stats();
    info.playout_delay_ms = ps.target_delay_ms;
    info.playout_effective_ms = ps.effective_delay_ms;
    info.playout_fixed_mode = ps.fixed_mode;
    info.playout_jitter_ms = ps.jitter_ms;
    info.playout_drops = ps.frames_dropped_late + ps.frames_dropped_corrupt;
    info.playout_holds = ps.frames_held;
    {
        std::lock_guard<std::mutex> lk(s->frame_mu);
        info.width = s->frame ? s->frame->width : s->decoded_w.load(std::memory_order_relaxed);
        info.height = s->frame ? s->frame->height : s->decoded_h.load(std::memory_order_relaxed);
        info.fps = s->fps;
        info.latency_ms = s->latency_ms;
    }
    info.streaming = age_us(now, s->last_frame_us.load()) < 1000000;
    if (!info.streaming) info.fps = 0.0;
    info.codec = codec_name(s->codec.load());
    info.frames = s->frames.load();
    info.audio_peak_dbfs = s->audio_peak.load();
    uint64_t rx_bytes = s->rx_bytes_atomic.load(std::memory_order_relaxed);
    bool has_rx = (rx_bytes > 0);
    if (!has_rx && cfg_.port_mode == MultiCamPortMode::kSequentialPorts) {
        if (auto rx = slot_rx_snapshot(s)) {
            rx_bytes = rx->assembler_stats().bytes_total;
            has_rx = true;
        }
    }
    if (has_rx) {
        std::lock_guard<std::mutex> flk(s->frame_mu);
        if (now - s->br_t0 >= 1000000) {
            s->br_mbps = s->br_t0 ? double(rx_bytes - std::min(rx_bytes, s->br_b0)) * 8.0 / double(now - s->br_t0) : 0.0;
            s->br_t0 = now;
            s->br_b0 = rx_bytes;
        }
        info.bitrate_mbps = info.streaming ? s->br_mbps : 0.0;
    }
    {
        std::lock_guard<std::mutex> lk(s->rec_mu);
        info.recording = s->rec_on;
    }
    info.vcam_active =
        bus_.is_open() && i < kVideoBusCameraSlots && i < vcam_count_atomic_.load(std::memory_order_acquire);
    return info;
}

std::vector<MultiCamSlotInfo> MultiCamManager::slots() const {
    std::vector<MultiCamSlotInfo> out;
    for (uint32_t i = 0; i < slots_.size(); ++i) out.push_back(slot_info(i));
    return out;
}

bool MultiCamManager::set_slot_label(uint32_t i, const std::string& label) {
    Slot* s = slot_ptr(i);
    if (!s) return false;
    std::lock_guard<std::mutex> lk(s->info_mu);
    s->label = label.empty() ? "CAM " + std::to_string(i + 1) : label.substr(0, 60);
    return true;
}

bool MultiCamManager::pin_slot(uint32_t i, const std::string& ip) {
    Slot* s = slot_ptr(i);
    if (!s) return false;
    Endpoint ep;
    if (!ip.empty() && !Endpoint::parse(ip, 1, ep)) return false;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        s->pinned_ip = ip;
        if (s->bound && !ip.empty() && ip_string(s->ip_be) != ip) {
            s->bound = false;
            s->bound_atomic.store(false, std::memory_order_release);
        }
    }
    {
        std::lock_guard<std::mutex> ilk(s->info_mu);
        s->pinned_ip_info = ip;
    }
    return true;
}

void MultiCamManager::release_slot(uint32_t i) {
    Slot* s = slot_ptr(i);
    if (!s) return;
    rec_slot(i, false);
    std::shared_ptr<UdpReceiver> rx_to_destroy;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        s->bound = false;
        s->ip_be = 0;
        s->port = 0;
        s->stream_id = 0;
        s->bound_atomic.store(false, std::memory_order_release);
        s->ip_be_atomic.store(0, std::memory_order_release);
        s->stream_id_atomic.store(0, std::memory_order_release);
        s->rx_bytes_atomic.store(0, std::memory_order_release);
        s->has_audio_atomic.store(false, std::memory_order_release);
        if (cfg_.port_mode == MultiCamPortMode::kSingleDemux) {  // fresh receiver for the next phone
            std::lock_guard<std::mutex> rlk(s->rx_mu);
            s->rx_raw.store(nullptr, std::memory_order_release);
            rx_to_destroy = std::move(s->rx);
        }
    }
    // Stop & destroy UdpReceiver outside all locks to prevent AB-BA deadlock with vdec_thread -> request_idr.
    if (rx_to_destroy) rx_to_destroy->stop_decoder_worker();
    rx_to_destroy.reset();
    {
        std::lock_guard<std::mutex> ilk(s->info_mu);
        s->camera_id = 0;
        s->source_name.clear();
        s->battery = -1;
        s->temp = -100;
        s->tally = 0;
        s->config_synced = false;
    }
    {
        std::lock_guard<std::mutex> plk(s->pub_mu);
        s->playout.reset();
        s->playout_pub_seq = 0;
    }
    {
        std::lock_guard<std::mutex> fl(s->frame_mu);
        s->frame.reset();
        s->decoded_w.store(0, std::memory_order_relaxed);
        s->decoded_h.store(0, std::memory_order_relaxed);
        s->last_frame_us.store(0);
        s->frames.store(0, std::memory_order_relaxed);
        s->fps = 0.0;
        s->fps_t0 = 0;
        s->fps_n = 0;
        s->latency_ms = 0.0;
        s->br_t0 = 0;
        s->br_b0 = 0;
        s->br_mbps = 0.0;
    }
}

bool MultiCamManager::latest_frame(uint32_t i, Image& out, uint64_t& seq) const {
    const Slot* s = slot_ptr(i);
    if (!s) return false;
    publish_slot_playout(i, now_us());
    std::shared_ptr<const Image> snap;
    {
        std::lock_guard<std::mutex> lk(s->frame_mu);
        if (s->frame_seq == seq || !s->frame || s->frame->width <= 0) return false;
        snap = s->frame;
        seq = s->frame_seq;
    }
    out = *snap;
    return true;
}

int MultiCamManager::copy_latest_frame_bgra(uint32_t i, uint8_t* dst, size_t cap, int& out_w, int& out_h,
                                            uint64_t& inout_seq) const {
    const Slot* s = slot_ptr(i);
    if (!s) return 0;
    publish_slot_playout(i, now_us());
    std::shared_ptr<const Image> snap;
    uint64_t next_seq = inout_seq;
    {
        std::lock_guard<std::mutex> lk(s->frame_mu);
        if (s->frame_seq == inout_seq || !s->frame || s->frame->width <= 0 || s->frame->height <= 0) return 0;
        snap = s->frame;
        next_seq = s->frame_seq;
    }
    const int w = snap->width;
    const int h = snap->height;
    out_w = w;
    out_h = h;
    const size_t row_bytes = size_t(w) * 4u;
    const size_t need = row_bytes * size_t(h);
    if (!dst || cap < need) return -1;
    if (snap->stride == row_bytes && snap->data.size() >= need) {
        std::memcpy(dst, snap->data.data(), need);
    } else {
        for (int y = 0; y < h; ++y) {
            std::memcpy(dst + size_t(y) * row_bytes, snap->data.data() + size_t(y) * snap->stride, row_bytes);
        }
    }
    inout_seq = next_seq;
    return 1;
}

void MultiCamManager::update_camera_telemetry(const std::vector<StudioCameraInfo>& cams) {
    for (const auto& c : cams) {
        if (!c.connected) continue;  // Never overwrite live slot metadata with disconnected ghosts
        const auto colon = c.address.rfind(':');
        const std::string ip = (colon == std::string::npos) ? c.address : c.address.substr(0, colon);
        Endpoint ep{};
        if (!Endpoint::parse(ip, 1, ep)) continue;
        const uint32_t cam_ip_be = ep.ipv4_be;
        for (auto& s : slots_) {
            if (!s->bound_atomic.load(std::memory_order_acquire) ||
                s->ip_be_atomic.load(std::memory_order_relaxed) != cam_ip_be) {
                continue;
            }
            std::lock_guard<std::mutex> lk(s->info_mu);
            s->camera_id = c.camera_id;
            if (!c.label.empty()) s->source_name = c.label;
            s->battery = c.battery_pct;
            s->temp = c.temp_c;
            s->tally = c.tally_state;
        }
    }
}

void MultiCamManager::set_program_slot(int slot) {
    if (slot < -1 || slot >= int(slots_.size())) return;
    program_slot_.store(slot, std::memory_order_relaxed);
}

bool MultiCamManager::set_slot_tally(uint32_t slot, uint8_t tally_state, uint32_t lease_epoch,
                                     uint8_t flags) {
    Slot* s = slot_ptr(slot);
    if (!s) return false;
    const uint8_t clamped = tally_state <= 2u ? tally_state : 0u;
    {
        std::lock_guard<std::mutex> ilk(s->info_mu);
        s->tally = clamped;
    }
    const uint16_t sid = s->stream_id_atomic.load(std::memory_order_acquire);
    if (auto rx = slot_rx_snapshot(s)) {
        rx->set_tally_state(clamped, lease_epoch, flags, sid, uint8_t(slot));
        return true;
    }
    return false;
}

void MultiCamManager::set_pipeline_profile(uint8_t profile) {
    const uint8_t p = (profile != 0u) ? 1u : 0u;
    pipeline_profile_.store(p, std::memory_order_release);
    std::lock_guard<std::mutex> lk(slots_mu_);
    for (const auto& s : slots_) {
        if (!s) continue;
        if (auto rx = slot_rx_snapshot(s.get())) {
            rx->set_pipeline_profile(p);
        }
    }
}

bool MultiCamManager::set_stream_tally(uint16_t stream_id, uint8_t tally_state, uint32_t lease_epoch,
                                       uint8_t flags) {
    if (stream_id == 0u) return false;
    uint32_t matched_slot = UINT32_MAX;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        for (const auto& s : slots_) {
            if (s && s->bound && s->stream_id == stream_id) {
                matched_slot = s->index;
                break;
            }
        }
    }
    if (matched_slot == UINT32_MAX) return false;
    return set_slot_tally(matched_slot, tally_state, lease_epoch, flags);
}

void MultiCamManager::set_vcam(uint32_t count, bool placeholder) {
    const uint32_t clamped = std::min(count, kVideoBusCameraSlots);
    vcam_count_atomic_.store(clamped, std::memory_order_release);
    cfg_.vcam_count = clamped;
    cfg_.vcam_placeholder = placeholder;
    if (bus_.is_open()) bus_.set_active_vcams(clamped, placeholder);
}

bool MultiCamManager::video_bus_open() const { return bus_.is_open(); }

void MultiCamManager::set_slot_playout_config(uint32_t slot, uint32_t delay_ms, bool fixed_mode) {
    Slot* s = slot_ptr(slot);
    if (!s) return;
    const uint32_t clamped_ms = std::clamp<uint32_t>(delay_ms, 5, 500);
    s->playout.set_delay(clamped_ms, fixed_mode);
    const uint64_t tmo_us = playout_to_assembler_timeout_us(clamped_ms, fixed_mode);
    if (auto rx = slot_rx_snapshot(s)) rx->set_frame_timeout_us(tmo_us);
}

VideoPlayoutStats MultiCamManager::slot_playout_stats(uint32_t slot) const {
    const Slot* s = slot_ptr(slot);
    return s ? s->playout.stats() : VideoPlayoutStats{};
}

void MultiCamManager::force_slot_idr(uint32_t slot) {
    request_idr(slot);
}

void MultiCamManager::set_idr_callback(std::function<void(uint32_t slot, uint32_t camera_id)> cb) {
    std::lock_guard<std::mutex> lk(idr_cb_mu_);
    idr_cb_ = std::move(cb);
}

bool MultiCamManager::set_slot_assigned_camera(uint32_t slot, uint8_t cam_number, const std::string& tag,
                                             const uint8_t rgba[4]) {
    Slot* s = slot_ptr(slot);
    if (!s) return false;
    std::lock_guard<std::mutex> lk(s->info_mu);
    s->assigned_cam_number = std::min<uint8_t>(cam_number, 16);
    s->assigned_cam_tag = tag.empty() ? (cam_number > 0 ? "CAM " + std::to_string(cam_number) : "") : tag.substr(0, 15);
    if (rgba) std::memcpy(s->badge_accent_rgba, rgba, 4);
    if (!s->assigned_cam_tag.empty()) s->label = s->assigned_cam_tag;
    return true;
}

void MultiCamManager::set_slot_config_synced(uint32_t slot, bool synced) {
    Slot* s = slot_ptr(slot);
    if (!s) return;
    std::lock_guard<std::mutex> lk(s->info_mu);
    s->config_synced = synced;
}

int MultiCamManager::pop_slot_audio_pcm16(uint32_t slot, int16_t* out_stereo, int num_frames) {
    Slot* s = slot_ptr(slot);
    if (!s || !out_stereo || num_frames <= 0) return 0;
    // Fast lock-free exit when no video-embedded audio packets have arrived on this slot.
    if (!s->has_audio_atomic.load(std::memory_order_acquire)) return 0;
    auto rx = slot_rx_snapshot(s);
    if (!rx) return 0;
    auto& ab = rx->audio_buffer();
    // Only pop when a full real audio chunk is ready (never emit prebuffer silence on fast poll loops).
    if (!ab.ready_for_pop(size_t(num_frames))) return 0;
    ab.pop_pcm16(out_stereo, size_t(num_frames));
    return num_frames;
}

void MultiCamManager::set_slot_audio_config(uint32_t slot, double target_ms, float volume) {
    Slot* s = slot_ptr(slot);
    if (!s) return;
    const double clamped_ms = std::clamp(target_ms, 5.0, 60.0);
    const float clamped_vol = std::clamp(volume, 0.0f, 2.0f);
    s->audio_target_ms.store(clamped_ms, std::memory_order_relaxed);
    s->audio_volume.store(clamped_vol, std::memory_order_relaxed);
    if (auto rx = slot_rx_snapshot(s)) {
        rx->set_audio_target_ms(clamped_ms);
        rx->audio_buffer().set_volume(clamped_vol);
    }
}

void MultiCamManager::set_slot_concealment(uint32_t slot, int conceal_mode) {
    Slot* s = slot_ptr(slot);
    if (!s) return;
    const ConcealMode cm = conceal_mode == 0 ? ConcealMode::kGray : ConcealMode::kPrev;
    s->conceal_mode.store(uint8_t(cm), std::memory_order_relaxed);
    if (auto rx = slot_rx_snapshot(s)) rx->set_conceal_mode(cm);
}

MultiCamManager::SlotRxTelemetry MultiCamManager::slot_rx_telemetry(uint32_t slot) const {
    SlotRxTelemetry out{};
    const Slot* s = slot_ptr(slot);
    if (!s) return out;
    auto rx = slot_rx_snapshot(s);
    if (!rx) return out;
    const auto as = rx->assembler_stats();
    const auto aus = rx->audio_stats();
    out.packets_total = as.datagrams_total;
    out.fec_recovered = as.fec_recovered_packets;
    out.crc_errors = as.crc_errors;
    out.late_packets = as.late_packets;
    out.frames_concealed = as.frames_concealed;
    out.audio_packets = aus.packets_rx;
    out.audio_buffer_ms = aus.buffered_ms;
    const auto& tr = rx->seq_tracker();
    const uint64_t rx_tot = tr.received() + tr.lost();
    out.packet_loss_pct = rx_tot > 0 ? (100.0 * double(tr.lost()) / double(rx_tot)) : 0.0;
    out.decoder_is_hw = rx->decoder_is_hardware();
    out.decoder_backend = rx->decoder_backend_name();
    return out;
}

bool MultiCamManager::add_slot_relay(uint32_t slot, const std::string& ip, uint16_t port) {
    Slot* s = slot_ptr(slot);
    if (!s || ip.empty() || port == 0) return false;
    Endpoint ep{};
    if (!Endpoint::parse(ip, port, ep) || !ep.valid()) return false;
    // Prevent self-loop back into our own demux listen port on loopback
    if ((ip == "127.0.0.1" || ip == "0.0.0.0") && port == bound_base_port_) return false;
    std::lock_guard<std::mutex> lk(slots_mu_);
    for (const auto& cur : s->relay_dsts) {
        if (cur == ep) return true;
    }
    if (s->relay_dsts.size() >= 8) return false;
    s->relay_dsts.push_back(ep);
    if (s->bound && s->rx) s->rx->request_keyframe();
    return true;
}

bool MultiCamManager::remove_slot_relay(uint32_t slot, const std::string& ip, uint16_t port) {
    Slot* s = slot_ptr(slot);
    if (!s) return false;
    Endpoint ep{};
    if (!Endpoint::parse(ip, port, ep)) return false;
    std::lock_guard<std::mutex> lk(slots_mu_);
    const auto old_sz = s->relay_dsts.size();
    s->relay_dsts.erase(std::remove(s->relay_dsts.begin(), s->relay_dsts.end(), ep), s->relay_dsts.end());
    return s->relay_dsts.size() != old_sz;
}

void MultiCamManager::clear_slot_relays(uint32_t slot) {
    Slot* s = slot_ptr(slot);
    if (!s) return;
    std::lock_guard<std::mutex> lk(slots_mu_);
    s->relay_dsts.clear();
}

std::vector<Endpoint> MultiCamManager::slot_relays(uint32_t slot) const {
    const Slot* s = slot_ptr(slot);
    if (!s) return {};
    std::lock_guard<std::mutex> lk(slots_mu_);
    return s->relay_dsts;
}

}  // namespace lv
