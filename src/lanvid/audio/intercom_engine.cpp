#include "audio/intercom_engine.hpp"
#include "audio/voice_dsp.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

#include "common/clock.hpp"

namespace lv {
namespace {

constexpr int kVoiceImaIndexTable[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
constexpr int kVoiceImaStepTable[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

// Sovereign zero-FP integer 4:1 IMA-ADPCM voice encoder (rt_alloc == 0).
// Wire format (codec = 1): 4-byte state header [pred_lo, pred_hi, idx, 0] + ceil((n-1)/2) nibble bytes.
size_t encode_voice_adpcm4(const float* pcm, int n, uint8_t* out_buf, size_t out_cap) {
    if (n <= 0) return 0;
    const size_t need = 4u + (n > 1 ? size_t((n - 1 + 1) / 2) : 0u);
    if (need > out_cap) return 0;
    std::memset(out_buf, 0, need);
    auto to_i16 = [](float f) -> int {
        const float c = std::clamp(f, -1.0f, 1.0f);
        const int v = int(c * 32767.0f + (c >= 0.0f ? 0.5f : -0.5f));
        return std::clamp(v, -32768, 32767);
    };
    int pred = to_i16(pcm[0]);
    int idx = 0;
    out_buf[0] = uint8_t(pred & 0xFF);
    out_buf[1] = uint8_t((pred >> 8) & 0xFF);
    out_buf[2] = uint8_t(idx);
    out_buf[3] = 0;
    for (int i = 1; i < n; ++i) {
        const int target = to_i16(pcm[i]);
        int diff = target - pred;
        uint8_t code = 0;
        if (diff < 0) { code = 8; diff = -diff; }
        int step = kVoiceImaStepTable[idx];
        int vpdiff = step >> 3;
        if (diff >= step) { code |= 4; diff -= step; vpdiff += step; }
        step >>= 1;
        if (diff >= step) { code |= 2; diff -= step; vpdiff += step; }
        step >>= 1;
        if (diff >= step) { code |= 1; vpdiff += step; }
        pred = std::clamp(pred + ((code & 8) ? -vpdiff : vpdiff), -32768, 32767);
        idx = std::clamp(idx + kVoiceImaIndexTable[code], 0, 88);
        const size_t bi = 4u + size_t((i - 1) >> 1);
        if (((i - 1) & 1) == 0) out_buf[bi] = code & 0x0Fu;
        else out_buf[bi] |= uint8_t((code & 0x0Fu) << 4);
    }
    return need;
}

int decode_voice_adpcm4(const uint8_t* data, size_t len, int num_samples, float* out, int max_out,
                        int16_t& last_pred) {
    const int n = std::min(num_samples, max_out);
    if (n <= 0) return 0;
    if (!data || len < 4u) {
        // Sovereign deterministic PLC: exponential decay from last decoded predictor (0 heap alloc).
        int p = last_pred;
        for (int i = 0; i < n; ++i) {
            p = (p * 127) >> 7;
            out[i] = float(p) * (1.0f / 32768.0f);
        }
        last_pred = int16_t(p);
        return n;
    }
    int pred = int16_t(uint16_t(data[0]) | (uint16_t(data[1]) << 8));
    int idx = std::clamp<int>(data[2], 0, 88);
    out[0] = float(pred) * (1.0f / 32768.0f);
    const size_t max_nibbles = (len > 4u) ? (len - 4u) * 2u : 0u;
    const int avail = std::min<int>(n, int(1u + max_nibbles));
    for (int i = 1; i < avail; ++i) {
        const uint8_t packed = data[4u + size_t((i - 1) >> 1)];
        const uint8_t code = (((i - 1) & 1) == 0) ? (packed & 0x0Fu) : (packed >> 4);
        const int step = kVoiceImaStepTable[idx];
        int diff = step >> 3;
        if (code & 4) diff += step;
        if (code & 2) diff += step >> 1;
        if (code & 1) diff += step >> 2;
        pred = std::clamp(pred + ((code & 8) ? -diff : diff), -32768, 32767);
        idx = std::clamp(idx + kVoiceImaIndexTable[code], 0, 88);
        out[i] = float(pred) * (1.0f / 32768.0f);
    }
    for (int i = avail; i < n; ++i) out[i] = 0.0f;
    last_pred = int16_t(pred);
    return n;
}

inline float peak_to_dbfs(float peak) {
    if (peak <= 1e-6f) return -120.0f;
    return std::max(-120.0f, 20.0f * std::log10(peak));
}

}  // namespace

struct TallyIntercomEngine::Impl {
    struct CamSlot {
        bool used = false;
        uint32_t camera_id = 0;
        std::string label;
        Endpoint ep{};
        uint8_t tally_state = kTallyStandby;
        bool rec_trigger = false;
        uint32_t tally_rev = 0;
        bool talk_to_cam = false;
        bool listen_from_cam = true;
        uint8_t battery_pct = 100;
        int8_t temp_c = 30;
        uint64_t last_seen_us = 0;
        uint64_t last_voice_us = 0;
        float voice_peak_dbfs = -120.0f;
        uint64_t tally_tx = 0;
        uint64_t ic_rx = 0;
        uint64_t ic_tx = 0;
        uint8_t assigned_cam_number = 0;
        std::string assigned_cam_tag;
        bool config_synced = false;
        uint64_t last_rx_vcfg_rev = 0;
        uint64_t last_rx_idr_rev = 0;
        VideoConfigSyncPayload last_vcfg{};
        std::array<uint32_t, 256> seen_seq{};
        std::array<uint8_t, 256> seen_valid{};
        uint32_t last_rx_seq = 0;
        bool has_rx_seq = false;
        uint32_t tx_seq = 1;
        uint32_t last_group_req_rev = 0;
        IntercomGroupSyncPayload last_group_sync{};
        bool has_group_sync = false;
        std::vector<float> tx_stage;
        std::deque<float> rx_fifo;
        bool rx_prebuf = true;
        int rx_plc_budget = 0;
        int last_rx_frame_samples = kIntercomFrameSamples;
        int16_t adpcm_last_pred = 0;
    };

    struct PendingDup {
        uint64_t due_us = 0;
        Endpoint dst{};
        std::vector<uint8_t> dgram;
    };

    UdpSocket sock;
    mutable std::mutex mu;
    std::deque<PendingDup> pending_dups;
    std::array<uint32_t, 256> cam_seen_seq{};
    std::array<uint8_t, 256> cam_seen_valid{};
    uint32_t cam_last_rx_seq = 0;
    bool cam_has_rx_seq = false;

    // Studio state
    std::array<CamSlot, kMaxStudioCameras> cams{};

    // Camera client state
    Endpoint studio_ep{};
    uint32_t my_camera_id = 1;
    std::string my_label = "CAM 1";
    uint8_t my_battery = 100;
    int8_t my_temp = 30;
    TallyStatePayload last_tally{};
    uint64_t last_studio_tally_rx_us = 0;
    TallyCallback tally_cb;
    CameraControlCallback ctl_cb;
    CameraControlPayload last_ctl{};
    uint32_t ctl_revision = 0;
    VideoConfigSyncCallback vcfg_cb;
    VideoConfigSyncPayload last_vcfg{};
    uint64_t vcfg_tx_revision = 0;
    uint64_t cam_last_rx_vcfg_rev = 0;
    uint64_t cam_last_rx_idr_rev = 0;
    uint32_t cam_last_studio_origin_id = 0;
    GroupSyncCallback group_sync_cb;
    IntercomGroupSyncPayload client_last_group_sync{};
    uint32_t group_tx_rev = 0;
    uint32_t client_last_group_rev = 0;
    uint64_t last_group_hb_us = 0;
    uint32_t my_origin_id = 1;
    uint8_t my_assigned_cam_number = 0;
    std::string my_assigned_cam_tag;
    uint64_t last_director_voice_us = 0;

    // Low-bandwidth speech codec profile (defaults: 16 kbps Wideband, 20 ms, In-Band FEC, smooth continuous TX)
    int voice_bitrate_bps = 16000;
    int voice_frame_samples = kIntercomFrameSamples;  // 960 = 20 ms @ 48 kHz
    bool voice_inband_fec = true;
    bool voice_dtx = false;

    // Local intercom controls
    bool talk_active = false;
    bool listen_muted = false;
    float rx_gain = 1.0f;
    float sidetone_gain = 0.0f;

    // Heartbeat & seq
    uint64_t last_hb_us = 0;
    uint32_t tx_seq = 1;

    // Audio FIFOs (48 kHz mono float32) & optional built-in real-time Voice DSP
    VoiceDsp voice_dsp;
    std::vector<float> tx_stage;
    std::deque<float> rx_fifo;
    bool rx_prebuf = true;
    int rx_plc_budget = 0;
    int cam_last_rx_frame_samples = kIntercomFrameSamples;
    int16_t cam_adpcm_last_pred = 0;
    std::deque<float> sidetone_fifo;

    void init_codec() {}

    void destroy_cam_codecs_locked(CamSlot& c) { c.adpcm_last_pred = 0; }

    void reset_cam_slot_locked(int i) {
        if (i < 0 || i >= kMaxStudioCameras) return;
        destroy_cam_codecs_locked(cams[i]);
        cams[i] = CamSlot{};
    }

    void destroy_codec() {
        cam_adpcm_last_pred = 0;
        for (auto& c : cams) destroy_cam_codecs_locked(c);
    }

    ~Impl() { destroy_codec(); }

    int find_or_alloc_cam_locked(uint32_t cid, const Endpoint& ep, uint64_t now = 0) {
        // 1. Exact live UDP endpoint match first (prevents two different devices colliding)
        if (ep.valid()) {
            for (int i = 0; i < kMaxStudioCameras; ++i) {
                if (cams[i].used && cams[i].ep == ep) {
                    if (cid != 0) cams[i].camera_id = cid;
                    return i;
                }
            }
        }
        // 2. Match by camera_id if no remote endpoint was given (studio-side API) OR same IP / stale slot
        if (cid != 0) {
            for (int i = 0; i < kMaxStudioCameras; ++i) {
                if (!cams[i].used || cams[i].camera_id != cid) continue;
                const bool same_host =
                    (!ep.valid() || !cams[i].ep.valid() || cams[i].ep.ipv4_be == ep.ipv4_be);
                const bool stale = (now > 0 && cams[i].last_seen_us != 0 && now > cams[i].last_seen_us &&
                                    (now - cams[i].last_seen_us) > 5'000'000ull);
                if (same_host || stale) {
                    return i;
                }
            }
        }
        for (int i = 0; i < kMaxStudioCameras; ++i) {
            if (!cams[i].used) {
                reset_cam_slot_locked(i);
                cams[i].used = true;
                cams[i].camera_id = cid ? cid : uint32_t(i + 1);
                cams[i].label = "CAM " + std::to_string(i + 1);
                cams[i].ep = ep;
                cams[i].listen_from_cam = true;
                return i;
            }
        }
        // Reclaim the stalest disconnected camera slot (> 30 s unseen) when full.
        if (now > 0) {
            int stale = -1;
            uint64_t oldest = UINT64_MAX;
            for (int i = 0; i < kMaxStudioCameras; ++i) {
                if (cams[i].used && cams[i].last_seen_us != 0 && now > cams[i].last_seen_us &&
                    (now - cams[i].last_seen_us) > 30'000'000ull && cams[i].last_seen_us < oldest) {
                    oldest = cams[i].last_seen_us;
                    stale = i;
                }
            }
            if (stale >= 0) {
                reset_cam_slot_locked(stale);
                cams[stale].used = true;
                cams[stale].camera_id = cid ? cid : uint32_t(stale + 1);
                cams[stale].label = "CAM " + std::to_string(stale + 1);
                cams[stale].ep = ep;
                cams[stale].listen_from_cam = true;
                return stale;
            }
        }
        return -1;
    }

    static bool check_and_mark_seq(std::array<uint32_t, 256>& ring_seq, std::array<uint8_t, 256>& ring_valid,
                                   uint32_t seq) {
        const size_t slot = seq & 255u;
        if (ring_valid[slot] && ring_seq[slot] == seq) return true;  // duplicate!
        ring_seq[slot] = seq;
        ring_valid[slot] = 1;
        return false;
    }

    void queue_dup_locked(const uint8_t* dgram, size_t dlen, const Endpoint& dst, uint32_t stagger_us) {
        if (!dgram || dlen == 0 || !dst.valid()) return;
        if (pending_dups.size() >= 256) pending_dups.pop_front();
        PendingDup pd;
        pd.due_us = now_us() + uint64_t(stagger_us);
        pd.dst = dst;
        pd.dgram.assign(dgram, dgram + dlen);
        pending_dups.push_back(std::move(pd));
    }

    static bool is_cam_connected_locked(const CamSlot& c, uint64_t now) {
        if (!c.used || !c.ep.valid()) return false;
        if (c.last_seen_us == 0) return true;  // freshly configured
        return now <= c.last_seen_us || (now - c.last_seen_us) <= 12'000'000ull;
    }

    void on_cam_endpoint_seen_locked(CamSlot& c, const Endpoint& src, uint64_t now) {
        const bool port_changed = c.ep.valid() && !(c.ep == src);
        const bool was_offline = (c.last_seen_us != 0 && now > c.last_seen_us &&
                                  (now - c.last_seen_us) > 5'000'000ull);
        if (port_changed || was_offline) {
            // Camera restarted/reconnected on a new ephemeral UDP socket: clear stale dedup/revision
            // & decoder state so new ConfigSync (rev=1) and voice (seq=1) are accepted immediately!
            c.seen_valid.fill(0);
            c.has_rx_seq = false;
            c.last_rx_seq = 0;
            c.last_rx_vcfg_rev = 0;
            c.last_rx_idr_rev = 0;
            c.last_group_req_rev = 0;
            c.rx_fifo.clear();
            c.rx_prebuf = true;
            c.adpcm_last_pred = 0;
        }
        c.ep = src;
        c.last_seen_us = now;
    }

    void flush_dups_locked(uint64_t now) {
        while (!pending_dups.empty() && now >= pending_dups.front().due_us) {
            const auto& pd = pending_dups.front();
            sock.send_to(pd.dgram.data(), pd.dgram.size(), pd.dst);
            pending_dups.pop_front();
        }
    }

    void send_tally_dgram_locked(const TallyStatePayload& tp, const Endpoint& dst, int repeats,
                                 bool redundant = false, uint32_t stagger_us = 1500) {
        if (!dst.valid() || !sock.is_open()) return;
        uint8_t body[kTallyStateSize];
        write_tally_state(body, tp);
        PacketHeader ph{};
        ph.type = PacketType::kTallyState;
        ph.flags = kFlagHasCrc;
        ph.frame_id = tp.revision;
        ph.timestamp_us = now_us32();
        uint8_t dgram[kPacketHeaderSize + kTallyStateSize];
        const size_t dlen = write_packet(dgram, sizeof(dgram), ph, body, sizeof(body));
        if (dlen == 0) return;
        for (int r = 0; r < repeats; ++r) {
            sock.send_to(dgram, dlen, dst);
        }
        if (redundant) queue_dup_locked(dgram, dlen, dst, stagger_us);
    }

    void send_vcfg_dgram_locked(const VideoConfigSyncPayload& p, const Endpoint& dst, int repeats,
                                bool redundant = false, uint32_t stagger_us = 1500) {
        if (!dst.valid() || !sock.is_open()) return;
        uint8_t body[kVideoConfigSyncSize];
        write_video_config_sync(body, p);
        PacketHeader ph{};
        ph.type = PacketType::kVideoConfigSync;
        ph.flags = kFlagHasCrc;
        ph.frame_id = uint32_t(p.config_revision & 0xFFFFFFFFu);
        ph.timestamp_us = now_us32();
        uint8_t dgram[kPacketHeaderSize + kVideoConfigSyncSize];
        const size_t dlen = write_packet(dgram, sizeof(dgram), ph, body, sizeof(body));
        if (dlen == 0) return;
        for (int r = 0; r < repeats; ++r) {
            sock.send_to(dgram, dlen, dst);
        }
        if (redundant) queue_dup_locked(dgram, dlen, dst, stagger_us);
    }

    void send_group_sync_dgram_locked(const IntercomGroupSyncPayload& gs, const Endpoint& dst, int repeats,
                                      bool redundant = false, uint32_t stagger_us = 1500) {
        if (!dst.valid() || !sock.is_open()) return;
        uint8_t body[kIntercomGroupSyncSize];
        write_intercom_group_sync(body, gs);
        PacketHeader ph{};
        ph.type = PacketType::kIntercomGroupSync;
        ph.flags = kFlagHasCrc;
        ph.frame_id = gs.revision;
        ph.timestamp_us = now_us32();
        uint8_t dgram[kPacketHeaderSize + kIntercomGroupSyncSize];
        const size_t dlen = write_packet(dgram, sizeof(dgram), ph, body, sizeof(body));
        if (dlen == 0) return;
        for (int r = 0; r < repeats; ++r) {
            sock.send_to(dgram, dlen, dst);
        }
        if (redundant) queue_dup_locked(dgram, dlen, dst, stagger_us);
    }

    bool encode_frame_locked(const float* pcm, int n, uint8_t* out_buf, size_t out_cap,
                             uint8_t& out_codec, size_t& out_len, bool& out_dtx_suppressed) {
        out_len = 0;
        out_codec = 0;
        out_dtx_suppressed = false;
        if (voice_dtx) {
            float peak = 0.0f;
            for (int i = 0; i < n; ++i) peak = std::max(peak, std::fabs(pcm[i]));
            if (peak < 1e-4f) {
                out_dtx_suppressed = true;
                return true;
            }
        }
        // Sovereign 4:1 IMA-ADPCM (codec = 1): 960 samples (20 ms) -> 484 bytes, rt_alloc == 0.
        const size_t adpcm_len = encode_voice_adpcm4(pcm, n, out_buf, out_cap);
        if (adpcm_len > 0) {
            out_codec = 1;
            out_len = adpcm_len;
            return true;
        }
        if (size_t(n) * 2 > out_cap) return false;
        out_codec = 0;
        out_len = size_t(n) * 2;
        for (int i = 0; i < n; ++i) {
            const int16_t q = int16_t(std::clamp(
                int(std::lrint(double(std::clamp(pcm[i], -1.0f, 1.0f)) * 32767.0)), -32768, 32767));
            out_buf[2 * i + 0] = uint8_t(q & 0xFF);
            out_buf[2 * i + 1] = uint8_t((q >> 8) & 0xFF);
        }
        return true;
    }

    void encode_and_send_voice_locked(const float* pcm, int n, bool is_studio, bool all_call_flag,
                                      std::atomic<uint64_t>& tx_counter,
                                      std::atomic<uint64_t>& tx_bytes_counter,
                                      bool redundant = false, uint32_t stagger_us = 1500) {
        uint8_t payload[kIntercomHeaderSize + 1024];
        size_t enc_len = 0;
        uint8_t codec = 0;
        bool dtx_suppressed = false;
        if (!encode_frame_locked(pcm, n, payload + kIntercomHeaderSize, 1024, codec, enc_len,
                                 dtx_suppressed) ||
            dtx_suppressed || enc_len == 0) {
            return;
        }

        IntercomAudioHeader ih{};
        ih.num_samples = uint16_t(n);
        ih.codec = codec;
        ih.sample_rate = 48000;
        ih.flags = kIntercomFlagPttActive;
        if (is_studio) {
            ih.flags |= kIntercomFlagStudioToCam | kIntercomFlagDuckProgram;
            if (all_call_flag) ih.flags |= kIntercomFlagAllCall;
        } else {
            ih.camera_id = my_camera_id;
        }

        uint8_t dgram[kPacketHeaderSize + kIntercomHeaderSize + 1024];
        PacketHeader ph{};
        ph.type = PacketType::kIntercomAudio;
        ph.flags = kFlagHasCrc;
        ph.timestamp_us = now_us32();

        if (is_studio) {
            const uint64_t now = now_us();
            for (auto& c : cams) {
                if (!is_cam_connected_locked(c, now)) continue;
                if (!all_call_flag && !c.talk_to_cam) continue;
                ih.camera_id = all_call_flag ? 0u : c.camera_id;
                ih.seq = c.tx_seq++;
                ph.frame_id = ih.seq;
                write_intercom_header(payload, ih);
                const size_t dlen = write_packet(dgram, sizeof(dgram), ph, payload, kIntercomHeaderSize + enc_len);
                if (dlen > 0 && sock.send_to(dgram, dlen, c.ep) == int(dlen)) {
                    ++c.ic_tx;
                    tx_counter.fetch_add(1, std::memory_order_relaxed);
                    tx_bytes_counter.fetch_add(dlen, std::memory_order_relaxed);
                    if (redundant) queue_dup_locked(dgram, dlen, c.ep, stagger_us);
                }
            }
        } else if (studio_ep.valid()) {
            ih.seq = tx_seq++;
            ph.frame_id = ih.seq;
            write_intercom_header(payload, ih);
            const size_t dlen = write_packet(dgram, sizeof(dgram), ph, payload, kIntercomHeaderSize + enc_len);
            if (dlen > 0 && sock.send_to(dgram, dlen, studio_ep) == int(dlen)) {
                tx_counter.fetch_add(1, std::memory_order_relaxed);
                tx_bytes_counter.fetch_add(dlen, std::memory_order_relaxed);
                if (redundant) queue_dup_locked(dgram, dlen, studio_ep, stagger_us);
            }
        }
    }

    bool encode_and_send_camera_pcm_locked(CamSlot& c, const float* pcm, int n, bool director_speaking,
                                           bool all_call_flag, std::atomic<uint64_t>& tx_counter,
                                           std::atomic<uint64_t>& tx_bytes_counter, bool redundant,
                                           uint32_t stagger_us) {
        if (!c.used || !c.ep.valid() || !sock.is_open()) return false;
        uint8_t payload[kIntercomHeaderSize + 1024];
        size_t enc_len = 0;
        uint8_t codec = 0;
        bool dtx_suppressed = false;
        if (!encode_frame_locked(pcm, n, payload + kIntercomHeaderSize, 1024, codec, enc_len,
                                 dtx_suppressed)) {
            return false;
        }
        if (dtx_suppressed || enc_len == 0) return true;

        IntercomAudioHeader ih{};
        ih.camera_id = all_call_flag ? 0u : c.camera_id;
        ih.seq = c.tx_seq++;
        ih.num_samples = uint16_t(n);
        ih.codec = codec;
        ih.sample_rate = 48000;
        ih.flags = kIntercomFlagPttActive | kIntercomFlagStudioToCam;
        if (director_speaking) ih.flags |= kIntercomFlagDuckProgram;
        if (all_call_flag) ih.flags |= kIntercomFlagAllCall;

        write_intercom_header(payload, ih);
        uint8_t dgram[kPacketHeaderSize + kIntercomHeaderSize + 1024];
        PacketHeader ph{};
        ph.type = PacketType::kIntercomAudio;
        ph.flags = kFlagHasCrc;
        ph.frame_id = ih.seq;
        ph.timestamp_us = now_us32();
        const size_t dlen = write_packet(dgram, sizeof(dgram), ph, payload, kIntercomHeaderSize + enc_len);
        if (dlen > 0 && sock.send_to(dgram, dlen, c.ep) == int(dlen)) {
            ++c.ic_tx;
            tx_counter.fetch_add(1, std::memory_order_relaxed);
            tx_bytes_counter.fetch_add(dlen, std::memory_order_relaxed);
            if (redundant) queue_dup_locked(dgram, dlen, c.ep, stagger_us);
            return true;
        }
        return false;
    }

    int decode_voice_locked(const IntercomAudioHeader& ih, const uint8_t* data, size_t len, float* out,
                            int max_out_samples, CamSlot* cam_slot = nullptr, bool decode_fec = false) {
        (void)decode_fec;
        const int cap = std::min<int>(int(ih.num_samples), max_out_samples);
        if (cap <= 0) return 0;
        if (ih.codec == 1) {
            int16_t& last_pred = cam_slot ? cam_slot->adpcm_last_pred : cam_adpcm_last_pred;
            return decode_voice_adpcm4(data, len, int(ih.num_samples), out, cap, last_pred);
        }
        if (!data || len == 0) return 0;
        const int n = std::min<int>(cap, int(len / 2));
        for (int i = 0; i < n; ++i) {
            const int16_t v = int16_t(uint16_t(data[2 * i]) | (uint16_t(data[2 * i + 1]) << 8));
            out[i] = float(v) * (1.0f / 32768.0f);
        }
        return n;
    }
    // Jitter-buffered RX drain shared by pull_rx_pcm() (mixed) and pull_camera_rx_pcm() (per camera):
    // 30-40 ms prebuffer, tail flush after 45 ms of silence, and up to 2 faded Opus PLC frames to bridge
    // brief Wi-Fi gaps instead of hard zero dropouts. Requires `mu` held.
    int drain_rx_fifo_locked(std::deque<float>& fifo, bool& prebuf, int& plc_budget, int frame_n_hint,
                             uint64_t last_pkt_us, CamSlot* slot_ptr, float scale, float* dst, int frames,
                             bool add_mode, uint64_t now, std::atomic<uint64_t>& plc_counter) {
        const int fsz = std::clamp(frame_n_hint, 480, 960);
        const int min_prebuf = std::max(1440, fsz * 2);  // 40 ms @ 20 ms frames, 30 ms @ 10 ms frames
        if (prebuf) {
            const bool tail_flush =
                !fifo.empty() && last_pkt_us != 0 && now > last_pkt_us && (now - last_pkt_us) > 45'000ull;
            if (int(fifo.size()) < min_prebuf && !tail_flush) return 0;
            prebuf = false;
            plc_budget = 2;
        }
        if (int(fifo.size()) < frames && plc_budget > 0) {
            IntercomAudioHeader plc_ih{};
            plc_ih.codec = 1;
            plc_ih.num_samples = uint16_t(fsz);
            plc_ih.sample_rate = 48000;
            float plc_pcm[960];
            const int pn = decode_voice_locked(plc_ih, nullptr, 0, plc_pcm, fsz, slot_ptr, false);
            if (pn > 0) {
                const float fade = (plc_budget == 1) ? 0.45f : 0.85f;
                for (int i = 0; i < pn; ++i) fifo.push_back(plc_pcm[i] * fade);
                plc_counter.fetch_add(1, std::memory_order_relaxed);
            }
            --plc_budget;
        }
        if (fifo.empty()) {
            prebuf = true;
            return 0;
        }
        const int take = std::min<int>(frames, int(fifo.size()));
        for (int i = 0; i < take; ++i) {
            const float v = fifo.front() * scale;
            fifo.pop_front();
            if (add_mode) dst[i] += v;
            else dst[i] = v;
        }
        if (fifo.empty() && plc_budget == 0) prebuf = true;
        return take;
    }
};

TallyIntercomEngine::TallyIntercomEngine() : impl_(std::make_unique<Impl>()) {
    std::random_device rd;
    uint32_t oid = rd() ^ now_us32();
    if (oid == 0) oid = 0x4C563031u;
    origin_id_ = oid;
    impl_->my_origin_id = oid;
}
TallyIntercomEngine::~TallyIntercomEngine() { stop(); }

bool TallyIntercomEngine::start_studio(uint16_t bind_port, const std::string& bind_ip) {
    stop();
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->sock.open()) return false;
    if (!impl_->sock.bind(bind_ip, bind_port)) {
        impl_->sock.close();
        return false;
    }
    impl_->sock.set_buffer_sizes(512 * 1024, 512 * 1024);
    impl_->sock.set_qos_class(QosTrafficClass::kAudio);  // DSCP EF (0xB8) / WMM Voice AC_VO
    impl_->sock.set_nonblocking(true);
    impl_->init_codec();
    bound_port_ = impl_->sock.local_port();
    studio_mode_.store(true, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);
    return true;
}

bool TallyIntercomEngine::start_camera(const std::string& studio_ip, uint16_t studio_port,
                                       uint32_t camera_id, const std::string& label) {
    stop();
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!Endpoint::parse(studio_ip, studio_port, impl_->studio_ep)) return false;
    if (!impl_->sock.open()) return false;
    if (!impl_->sock.bind("0.0.0.0", 0)) {
        impl_->sock.close();
        return false;
    }
    impl_->sock.set_buffer_sizes(512 * 1024, 512 * 1024);
    impl_->sock.set_qos_class(QosTrafficClass::kAudio);  // DSCP EF (0xB8) / WMM Voice AC_VO
    impl_->sock.set_nonblocking(true);
    impl_->init_codec();
    impl_->my_camera_id = camera_id ? camera_id : 1u;
    impl_->my_label = label.empty() ? ("CAM " + std::to_string(impl_->my_camera_id)) : label.substr(0, 23);
    bound_port_ = impl_->sock.local_port();
    studio_mode_.store(false, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);

    // Send initial registration heartbeat to Studio
    TallyStatePayload hello{};
    hello.camera_id = impl_->my_camera_id;
    hello.flags = kTallyFlagFromCamera;
    hello.battery_pct = impl_->my_battery;
    hello.temp_c = impl_->my_temp;
    std::snprintf(hello.camera_label, sizeof(hello.camera_label), "%s", impl_->my_label.c_str());
    impl_->send_tally_dgram_locked(hello, impl_->studio_ep, 2);
    impl_->last_hb_us = now_us();
    return true;
}

void TallyIntercomEngine::stop() {
    running_.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->sock.close();
    impl_->voice_dsp.reset();
    impl_->tx_stage.clear();
    impl_->rx_fifo.clear();
    impl_->rx_prebuf = true;
    impl_->sidetone_fifo.clear();
    impl_->pending_dups.clear();
    impl_->cam_seen_valid.fill(0);
    impl_->cam_last_rx_seq = 0;
    impl_->cam_has_rx_seq = false;
    impl_->cam_last_rx_vcfg_rev = 0;
    impl_->cam_last_rx_idr_rev = 0;
    impl_->cam_last_studio_origin_id = 0;
    impl_->client_last_group_rev = 0;
    impl_->client_last_group_sync = IntercomGroupSyncPayload{};
    impl_->last_group_hb_us = 0;
    impl_->last_vcfg = VideoConfigSyncPayload{};
    impl_->last_tally = TallyStatePayload{};
    impl_->my_assigned_cam_number = 0;
    impl_->my_assigned_cam_tag.clear();
    for (int i = 0; i < kMaxStudioCameras; ++i) impl_->reset_cam_slot_locked(i);
    bound_port_ = 0;
}

void TallyIntercomEngine::set_wifi_redundancy(bool enabled, uint32_t stagger_us) {
    dup_stagger_us_.store(std::clamp<uint32_t>(stagger_us, 0, 10000), std::memory_order_relaxed);
    wifi_redundancy_.store(enabled, std::memory_order_release);
}

bool TallyIntercomEngine::studio_set_camera_tally(uint32_t camera_id, uint8_t tally_state,
                                                  const std::string& label, bool rec_trigger) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    const int idx = impl_->find_or_alloc_cam_locked(camera_id, Endpoint{});
    if (idx < 0) return false;
    auto& c = impl_->cams[idx];
    c.tally_state = tally_state <= 2 ? tally_state : 0;
    c.rec_trigger = rec_trigger;
    if (!label.empty()) c.label = label.substr(0, 23);
    ++c.tally_rev;

    TallyStatePayload tp{};
    tp.camera_id = c.camera_id;
    tp.tally_state = c.tally_state;
    tp.flags = uint8_t((c.rec_trigger ? kTallyFlagRecTrigger : 0) | kTallyFlagHighBright);
    tp.revision = c.tally_rev;
    std::snprintf(tp.camera_label, sizeof(tp.camera_label), "%s", c.label.c_str());

    // 3x redundant immediate UDP transmission for instant Wi-Fi tally switching
    if (c.ep.valid()) {
        const bool red = wifi_redundancy_.load(std::memory_order_acquire);
        const uint32_t stag = dup_stagger_us_.load(std::memory_order_relaxed);
        impl_->send_tally_dgram_locked(tp, c.ep, 3, red, stag);
        c.tally_tx += 3;
    }
    return true;
}

bool TallyIntercomEngine::studio_set_camera_control(uint32_t camera_id, const CameraControlPayload& ctl) {
    if (!running_.load(std::memory_order_acquire) || !studio_mode_.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    for (auto& c : impl_->cams) {
        if (!c.used || c.camera_id != camera_id || !c.ep.valid()) continue;
        CameraControlPayload p = ctl;
        p.camera_id = camera_id;
        p.revision = ++impl_->ctl_revision;
        uint8_t body[kCameraControlSize];
        write_camera_control(body, p);
        PacketHeader ph{};
        ph.type = PacketType::kCameraControl;
        ph.flags = kFlagHasCrc;
        ph.frame_id = p.revision;
        ph.timestamp_us = now_us32();
        uint8_t dgram[kPacketHeaderSize + kCameraControlSize];
        const size_t dlen = write_packet(dgram, sizeof(dgram), ph, body, sizeof(body));
        if (dlen == 0) return false;
        for (int r = 0; r < 3; ++r) impl_->sock.send_to(dgram, dlen, c.ep);
        return true;
    }
    return false;
}

void TallyIntercomEngine::camera_set_control_callback(CameraControlCallback cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->ctl_cb = std::move(cb);
}

CameraControlPayload TallyIntercomEngine::camera_last_control() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->last_ctl;
}

void TallyIntercomEngine::camera_set_tally_callback(TallyCallback cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->tally_cb = std::move(cb);
}

TallyStatePayload TallyIntercomEngine::camera_last_tally() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->last_tally;
}

void TallyIntercomEngine::camera_update_telemetry(uint8_t battery_pct, int8_t temp_c) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->my_battery = std::min<uint8_t>(battery_pct, 100);
    impl_->my_temp = temp_c;
}

bool TallyIntercomEngine::send_video_config_sync(uint32_t camera_id, const VideoConfigSyncPayload& cfg) {
    if (!running_.load(std::memory_order_acquire)) return false;
    const bool is_studio = studio_mode_.load(std::memory_order_relaxed);
    const bool red = wifi_redundancy_.load(std::memory_order_acquire);
    const uint32_t stag = dup_stagger_us_.load(std::memory_order_relaxed);

    std::lock_guard<std::mutex> lk(impl_->mu);
    VideoConfigSyncPayload p = cfg;
    if (p.origin_id == 0) p.origin_id = impl_->my_origin_id;
    if (p.config_revision == 0) p.config_revision = ++impl_->vcfg_tx_revision;
    p.assigned_cam_tag[15] = '\0';

    if (is_studio) {
        p.flags &= uint8_t(~kVideoConfigFlagFromCamera);
        bool sent_any = false;
        for (auto& c : impl_->cams) {
            if (!c.used || !c.ep.valid()) continue;
            if (camera_id != 0 && c.camera_id != camera_id) continue;
            p.camera_id = c.camera_id;
            if (p.assigned_cam_number > 0) c.assigned_cam_number = p.assigned_cam_number;
            if (p.assigned_cam_tag[0] != '\0') {
                c.assigned_cam_tag = p.assigned_cam_tag;
                c.label = c.assigned_cam_tag;
            }
            c.last_vcfg = p;
            c.config_synced = true;
            impl_->send_vcfg_dgram_locked(p, c.ep, 3, red, stag);
            sent_any = true;
        }
        return sent_any;
    }

    if (!impl_->studio_ep.valid()) return false;
    p.camera_id = impl_->my_camera_id;
    p.flags |= kVideoConfigFlagFromCamera;
    impl_->last_vcfg = p;
    impl_->send_vcfg_dgram_locked(p, impl_->studio_ep, 3, red, stag);
    return true;
}

bool TallyIntercomEngine::studio_request_keyframe(uint32_t camera_id) {
    if (!running_.load(std::memory_order_acquire) || !studio_mode_.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    const VideoConfigSyncPayload req = make_video_keyframe_req(camera_id, ++impl_->vcfg_tx_revision, impl_->my_origin_id);
    bool sent = false;
    for (auto& c : impl_->cams) {
        if (!c.used || !c.ep.valid()) continue;
        if (camera_id != 0 && c.camera_id != camera_id) continue;
        VideoConfigSyncPayload p = req;
        p.camera_id = c.camera_id;
        impl_->send_vcfg_dgram_locked(p, c.ep, 3, false, 1500);
        sent = true;
    }
    return sent;
}

void TallyIntercomEngine::set_video_config_sync_callback(VideoConfigSyncCallback cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->vcfg_cb = std::move(cb);
}

VideoConfigSyncPayload TallyIntercomEngine::last_video_config_sync() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->last_vcfg;
}

bool TallyIntercomEngine::studio_set_group_sync(uint32_t camera_id, const IntercomGroupSyncPayload& gs) {
    if (!running_.load(std::memory_order_acquire) || !studio_mode_.load(std::memory_order_relaxed)) return false;
    const bool red = wifi_redundancy_.load(std::memory_order_acquire);
    const uint32_t stag = dup_stagger_us_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(impl_->mu);
    IntercomGroupSyncPayload p = gs;
    p.flags &= uint8_t(~kGroupSyncFlagFromClient);
    if (p.revision == 0) p.revision = ++impl_->group_tx_rev;
    if (p.group_count > kMaxIntercomGroups) p.group_count = uint8_t(kMaxIntercomGroups);
    bool sent_any = false;
    for (auto& c : impl_->cams) {
        if (!c.used || !c.ep.valid()) continue;
        if (camera_id != 0 && c.camera_id != camera_id) continue;
        p.target_camera_id = c.camera_id;
        c.last_group_sync = p;
        c.has_group_sync = true;
        impl_->send_group_sync_dgram_locked(p, c.ep, 3, red, stag);
        sent_any = true;
    }
    return sent_any;
}

bool TallyIntercomEngine::client_request_group_join(uint8_t group_id) {
    if (!running_.load(std::memory_order_acquire) || studio_mode_.load(std::memory_order_relaxed)) return false;
    const bool red = wifi_redundancy_.load(std::memory_order_acquire);
    const uint32_t stag = dup_stagger_us_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->studio_ep.valid()) return false;
    IntercomGroupSyncPayload req{};
    req.revision = ++impl_->group_tx_rev;
    req.target_camera_id = impl_->my_camera_id;
    req.assigned_group_id = group_id <= kMaxIntercomGroups ? group_id : 0;
    req.group_count = 0;
    req.flags = kGroupSyncFlagFromClient;
    impl_->send_group_sync_dgram_locked(req, impl_->studio_ep, 3, red, stag);
    return true;
}

void TallyIntercomEngine::set_group_sync_callback(GroupSyncCallback cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->group_sync_cb = std::move(cb);
}

IntercomGroupSyncPayload TallyIntercomEngine::last_group_sync() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->client_last_group_sync;
}

void TallyIntercomEngine::set_voice_profile(int bitrate_bps, int frame_ms, bool inband_fec, bool dtx) {
    const int br = std::clamp(bitrate_bps, 8000, 64000);
    const int fm = (frame_ms <= 10) ? 10 : 20;
    voice_bitrate_bps_.store(br, std::memory_order_relaxed);
    voice_frame_ms_.store(fm, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->voice_bitrate_bps = br;
    impl_->voice_frame_samples = (fm == 10) ? 480 : 960;
    impl_->voice_inband_fec = inband_fec;
    impl_->voice_dtx = dtx;
}

void TallyIntercomEngine::set_voice_dsp(float mic_gain, bool nr_enabled, float nr_intensity,
                                        bool speech_clarity, bool noise_gate_enabled,
                                        float noise_gate_db) {
    impl_->voice_dsp.set_mic_gain(mic_gain);
    impl_->voice_dsp.set_noise_suppressor(nr_enabled, nr_intensity);
    impl_->voice_dsp.set_speech_clarity(speech_clarity);
    impl_->voice_dsp.set_noise_gate(noise_gate_enabled, noise_gate_db);
    voice_dsp_enabled_.store(true, std::memory_order_release);
}

void TallyIntercomEngine::trigger_call_chime() {
    impl_->voice_dsp.trigger_chime();
}

bool TallyIntercomEngine::is_chime_active() const {
    return impl_->voice_dsp.is_chime_active();
}

float TallyIntercomEngine::nr_reduction_db() const {
    return impl_->voice_dsp.nr_reduction_db();
}

void TallyIntercomEngine::set_intercom_state(bool talk_active, bool listen_muted, float rx_gain,
                                             float sidetone_gain) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->talk_active = talk_active;
    impl_->listen_muted = listen_muted;
    impl_->rx_gain = std::clamp(rx_gain, 0.0f, 2.0f);
    impl_->sidetone_gain = std::clamp(sidetone_gain, 0.0f, 1.0f);
}

void TallyIntercomEngine::studio_set_camera_intercom(uint32_t camera_id, bool talk_to_cam,
                                                     bool listen_from_cam, bool all_call) {
    all_call_.store(all_call, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (camera_id > 0) {
        const int idx = impl_->find_or_alloc_cam_locked(camera_id, Endpoint{});
        if (idx >= 0) {
            impl_->cams[idx].talk_to_cam = talk_to_cam;
            impl_->cams[idx].listen_from_cam = listen_from_cam;
        }
    }
}

void TallyIntercomEngine::push_mic_pcm(const float* samples, int frames) {
    if (!running_.load(std::memory_order_acquire) || !samples || frames <= 0) return;

    const bool is_studio = studio_mode_.load(std::memory_order_relaxed);
    const bool all_call_flag = all_call_.load(std::memory_order_relaxed);
    const bool use_dsp = voice_dsp_enabled_.load(std::memory_order_acquire) ||
                         impl_->voice_dsp.is_chime_active();

    if (!use_dsp) {
        float pk = 0.0f;
        for (int i = 0; i < frames; ++i) pk = std::max(pk, std::fabs(samples[i]));
        tx_peak_dbfs_.store(peak_to_dbfs(pk), std::memory_order_relaxed);

        std::lock_guard<std::mutex> lk(impl_->mu);
        const bool should_tx = impl_->talk_active || (is_studio && all_call_flag);
        if (!should_tx) {
            impl_->tx_stage.clear();
            return;
        }

        const bool red = wifi_redundancy_.load(std::memory_order_acquire);
        const uint32_t stag = dup_stagger_us_.load(std::memory_order_relaxed);
        if (impl_->sidetone_gain > 0.0f) {
            const float sg = impl_->sidetone_gain;
            for (int i = 0; i < frames; ++i) {
                impl_->sidetone_fifo.push_back(samples[i] * sg);
            }
            while (impl_->sidetone_fifo.size() > 9600) impl_->sidetone_fifo.pop_front();
        }
        impl_->tx_stage.insert(impl_->tx_stage.end(), samples, samples + frames);
        const int frame_n = impl_->voice_frame_samples;
        while (int(impl_->tx_stage.size()) >= frame_n) {
            impl_->encode_and_send_voice_locked(impl_->tx_stage.data(), frame_n, is_studio, all_call_flag,
                                                tx_pkts_, tx_bytes_, red, stag);
            impl_->tx_stage.erase(impl_->tx_stage.begin(), impl_->tx_stage.begin() + frame_n);
        }
        return;
    }

    // Built-in real-time Voice DSP path (STFT Spectral NR + Speech Clarity + Call Chime).
    // Runs continuously even while PTT is released so the STFT noise floor stays calibrated
    // and live TX VU metering + instant chime-only transmission work seamlessly.
    std::lock_guard<std::mutex> lk(impl_->mu);
    const bool mic_live = impl_->talk_active || (is_studio && all_call_flag);
    const bool red = wifi_redundancy_.load(std::memory_order_acquire);
    const uint32_t stag = dup_stagger_us_.load(std::memory_order_relaxed);
    const int frame_n = impl_->voice_frame_samples;

    float max_db = -120.0f;
    bool sent_any = false;
    int offset = 0;
    float scratch[1920];
    while (offset < frames) {
        const int chunk = std::min(frames - offset, 1920);
        std::memcpy(scratch, samples + offset, size_t(chunk) * sizeof(float));
        bool gate_open = true;
        bool chime_now = false;
        const float pk_db = impl_->voice_dsp.process_mic(scratch, chunk, mic_live, gate_open, chime_now);
        if (pk_db > max_db) max_db = pk_db;

        if (mic_live || chime_now) {
            sent_any = true;
            if (mic_live && impl_->sidetone_gain > 0.0f) {
                const float sg = impl_->sidetone_gain;
                for (int i = 0; i < chunk; ++i) {
                    impl_->sidetone_fifo.push_back(scratch[i] * sg);
                }
                while (impl_->sidetone_fifo.size() > 9600) impl_->sidetone_fifo.pop_front();
            }
            impl_->tx_stage.insert(impl_->tx_stage.end(), scratch, scratch + chunk);
            while (int(impl_->tx_stage.size()) >= frame_n) {
                impl_->encode_and_send_voice_locked(impl_->tx_stage.data(), frame_n, is_studio, all_call_flag,
                                                    tx_pkts_, tx_bytes_, red, stag);
                impl_->tx_stage.erase(impl_->tx_stage.begin(), impl_->tx_stage.begin() + frame_n);
            }
        }
        offset += chunk;
    }
    if (!sent_any) {
        impl_->tx_stage.clear();
    }
    tx_peak_dbfs_.store(max_db, std::memory_order_relaxed);
}

bool TallyIntercomEngine::studio_send_camera_pcm(uint32_t camera_id, const float* samples, int frames,
                                                 bool director_speaking, bool all_call) {
    if (!running_.load(std::memory_order_acquire) || !studio_mode_.load(std::memory_order_relaxed) ||
        camera_id == 0 || !samples || frames <= 0) {
        return false;
    }
    const bool red = wifi_redundancy_.load(std::memory_order_acquire);
    const uint32_t stag = dup_stagger_us_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(impl_->mu);
    for (auto& c : impl_->cams) {
        if (!c.used || c.camera_id != camera_id || !c.ep.valid()) continue;
        c.tx_stage.insert(c.tx_stage.end(), samples, samples + frames);
        const int frame_n = impl_->voice_frame_samples;
        bool sent = false;
        while (int(c.tx_stage.size()) >= frame_n) {
            if (impl_->encode_and_send_camera_pcm_locked(c, c.tx_stage.data(), frame_n, director_speaking,
                                                         all_call, tx_pkts_, tx_bytes_, red, stag)) {
                sent = true;
            }
            c.tx_stage.erase(c.tx_stage.begin(), c.tx_stage.begin() + frame_n);
        }
        return sent || !c.tx_stage.empty();
    }
    return false;
}

int TallyIntercomEngine::pull_rx_pcm(float* out_samples, int frames) {
    if (!out_samples || frames <= 0) return 0;
    std::lock_guard<std::mutex> lk(impl_->mu);
    const uint64_t now = now_us();
    const bool is_studio = studio_mode_.load(std::memory_order_relaxed);
    const float g = impl_->listen_muted ? 0.0f : impl_->rx_gain;
    std::fill(out_samples, out_samples + frames, 0.0f);
    int n = 0;

    if (is_studio) {
        for (auto& c : impl_->cams) {
            if (!c.used || !c.listen_from_cam) continue;
            const int take = impl_->drain_rx_fifo_locked(c.rx_fifo, c.rx_prebuf, c.rx_plc_budget,
                                                         c.last_rx_frame_samples, c.last_voice_us, &c, g,
                                                         out_samples, frames, true, now, plc_concealed_);
            if (take > n) n = take;
        }
    } else {
        n = impl_->drain_rx_fifo_locked(impl_->rx_fifo, impl_->rx_prebuf, impl_->rx_plc_budget,
                                        impl_->cam_last_rx_frame_samples, impl_->last_director_voice_us,
                                        nullptr, g, out_samples, frames, false, now, plc_concealed_);
    }
    if (!impl_->sidetone_fifo.empty()) {
        const int st_n = std::min<int>(frames, int(impl_->sidetone_fifo.size()));
        for (int i = 0; i < st_n; ++i) {
            out_samples[i] += impl_->sidetone_fifo.front();
            impl_->sidetone_fifo.pop_front();
        }
        if (st_n > n) n = st_n;
    }
    float pk = 0.0f;
    for (int i = 0; i < n; ++i) {
        out_samples[i] = std::clamp(out_samples[i], -1.0f, 1.0f);
        pk = std::max(pk, std::fabs(out_samples[i]));
    }
    rx_peak_dbfs_.store(peak_to_dbfs(pk), std::memory_order_relaxed);
    return n;
}

int TallyIntercomEngine::pull_camera_rx_pcm(uint32_t camera_id, float* out_samples, int frames) {
    if (!out_samples || frames <= 0 || camera_id == 0) return 0;
    std::lock_guard<std::mutex> lk(impl_->mu);
    std::fill(out_samples, out_samples + frames, 0.0f);
    if (!studio_mode_.load(std::memory_order_relaxed)) return 0;
    const uint64_t now = now_us();
    for (auto& c : impl_->cams) {
        if (!c.used || c.camera_id != camera_id) continue;
        return impl_->drain_rx_fifo_locked(c.rx_fifo, c.rx_prebuf, c.rx_plc_budget, c.last_rx_frame_samples,
                                           c.last_voice_us, &c, 1.0f, out_samples, frames, false, now,
                                           plc_concealed_);
    }
    return 0;
}

int TallyIntercomEngine::pull_sidetone_pcm(float* out_samples, int frames) {
    if (!out_samples || frames <= 0) return 0;
    std::lock_guard<std::mutex> lk(impl_->mu);
    std::fill(out_samples, out_samples + frames, 0.0f);
    if (impl_->sidetone_fifo.empty()) return 0;
    const int take = std::min<int>(frames, int(impl_->sidetone_fifo.size()));
    for (int i = 0; i < take; ++i) {
        out_samples[i] = impl_->sidetone_fifo.front();
        impl_->sidetone_fifo.pop_front();
    }
    return take;
}

bool TallyIntercomEngine::is_director_speaking() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->last_director_voice_us != 0 && (now_us() - impl_->last_director_voice_us) < 350'000ull;
}

void TallyIntercomEngine::poll() {
    if (!running_.load(std::memory_order_acquire)) return;
    const uint64_t now = now_us();
    const bool is_studio = studio_mode_.load(std::memory_order_relaxed);

    uint8_t buf[2048];
    Endpoint src{};
    std::vector<std::pair<TallyCallback, TallyStatePayload>> tally_events;

    for (int iter = 0; iter < 64; ++iter) {
        int n = 0;
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            if (!impl_->sock.is_open()) break;
            n = impl_->sock.recv_from(buf, sizeof(buf), src);
        }
        if (n <= 0) break;
        PacketHeader h{};
        const uint8_t* pl = nullptr;
        if (parse_packet(buf, size_t(n), h, &pl) != PacketParseStatus::kOk) continue;

        if (h.type == PacketType::kTallyState) {
            TallyStatePayload tp{};
            if (!parse_tally_state(pl, h.payload_size, tp)) continue;
            std::lock_guard<std::mutex> lk(impl_->mu);
            if (is_studio) {
                const int idx = impl_->find_or_alloc_cam_locked(tp.camera_id, src, now);
                if (idx >= 0) {
                    auto& c = impl_->cams[idx];
                    impl_->on_cam_endpoint_seen_locked(c, src, now);
                    c.battery_pct = tp.battery_pct;
                    c.temp_c = tp.temp_c;
                    if (tp.camera_label[0] != '\0' && c.tally_rev == 0) c.label = tp.camera_label;
                }
            } else {
                if (tp.camera_id == 0 || tp.camera_id == impl_->my_camera_id) {
                    const int32_t rev_d = int32_t(tp.revision - impl_->last_tally.revision);
                    const bool studio_restarted = (impl_->last_tally.revision > 5u && tp.revision > 0u && tp.revision <= 3u);
                    if (!studio_restarted && impl_->last_tally.revision != 0 && tp.revision != 0 && rev_d < 0) {
                        continue;  // stale out-of-order Tally packet
                    }
                    const bool changed = (tp.tally_state != impl_->last_tally.tally_state) ||
                                         (tp.flags != impl_->last_tally.flags) ||
                                         (tp.revision != impl_->last_tally.revision);
                    impl_->last_tally = tp;
                    impl_->last_studio_tally_rx_us = now;
                    if (changed && impl_->tally_cb) {
                        tally_events.emplace_back(impl_->tally_cb, tp);
                    }
                }
            }
        } else if (h.type == PacketType::kCameraControl && !is_studio) {
            CameraControlPayload cc{};
            if (!parse_camera_control(pl, h.payload_size, cc)) continue;
            CameraControlCallback ccb;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                const bool studio_restarted = (impl_->last_ctl.revision > 5u && cc.revision > 0u && cc.revision <= 3u);
                if ((cc.camera_id != 0 && cc.camera_id != impl_->my_camera_id) ||
                    (!studio_restarted && impl_->last_ctl.revision != 0 &&
                     int32_t(cc.revision - impl_->last_ctl.revision) <= 0))
                    continue;  // other camera, duplicate or stale
                impl_->last_ctl = cc;
                ccb = impl_->ctl_cb;
            }
            if (ccb) ccb(cc);
        } else if (h.type == PacketType::kVideoConfigSync) {
            VideoConfigSyncPayload vc{};
            if (!parse_video_config_sync(pl, h.payload_size, vc)) continue;
            VideoConfigSyncCallback vcb;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                if (vc.origin_id != 0 && vc.origin_id == impl_->my_origin_id) continue;  // Echo Guard
                if (is_studio) {
                    const int idx = impl_->find_or_alloc_cam_locked(vc.camera_id, src, now);
                    if (idx < 0) continue;
                    auto& c = impl_->cams[idx];
                    impl_->on_cam_endpoint_seen_locked(c, src, now);
                    const bool is_idr = (vc.flags & kVideoConfigFlagRequestIdr) != 0;
                    if (is_idr) {
                        if (vc.config_revision != 0 && vc.config_revision == c.last_rx_idr_rev) {
                            continue;  // deduplicate 3x redundant IDR packet
                        }
                        if (vc.config_revision != 0) c.last_rx_idr_rev = vc.config_revision;
                        vcb = impl_->vcfg_cb;
                    } else {
                        const bool cam_restarted = (c.last_rx_vcfg_rev > 5u && vc.config_revision > 0u &&
                                                    vc.config_revision <= 3u);
                        if (!cam_restarted && vc.config_revision != 0 && c.last_rx_vcfg_rev != 0 &&
                            vc.config_revision <= c.last_rx_vcfg_rev) {
                            continue;  // duplicate / stale
                        }
                        if (vc.config_revision != 0) c.last_rx_vcfg_rev = vc.config_revision;
                        c.last_vcfg = vc;
                        c.config_synced = true;
                        if (vc.assigned_cam_number > 0) c.assigned_cam_number = vc.assigned_cam_number;
                        if (vc.assigned_cam_tag[0] != '\0') c.assigned_cam_tag = vc.assigned_cam_tag;
                        vcb = impl_->vcfg_cb;
                    }
                } else {
                    if (vc.camera_id != 0 && vc.camera_id != impl_->my_camera_id) continue;
                    if (vc.origin_id != 0 && impl_->cam_last_studio_origin_id != 0 &&
                        vc.origin_id != impl_->cam_last_studio_origin_id) {
                        // OBS Studio restarted with a new origin_id: clear stale revision gates!
                        impl_->cam_last_rx_vcfg_rev = 0;
                        impl_->cam_last_rx_idr_rev = 0;
                        impl_->last_tally.revision = 0;
                        impl_->last_ctl.revision = 0;
                        impl_->client_last_group_rev = 0;
                        impl_->cam_has_rx_seq = false;
                        impl_->cam_seen_valid.fill(0);
                    }
                    if (vc.origin_id != 0) impl_->cam_last_studio_origin_id = vc.origin_id;
                    const bool is_idr = (vc.flags & kVideoConfigFlagRequestIdr) != 0;
                    if (is_idr) {
                        if (vc.config_revision != 0 && vc.config_revision == impl_->cam_last_rx_idr_rev) {
                            continue;  // deduplicate 3x redundant IDR request; never overwrite saved config!
                        }
                        if (vc.config_revision != 0) impl_->cam_last_rx_idr_rev = vc.config_revision;
                        vcb = impl_->vcfg_cb;
                    } else {
                        if (vc.config_revision != 0 && impl_->cam_last_rx_vcfg_rev != 0 &&
                            vc.config_revision <= impl_->cam_last_rx_vcfg_rev) {
                            continue;
                        }
                        if (vc.config_revision != 0) impl_->cam_last_rx_vcfg_rev = vc.config_revision;
                        impl_->last_vcfg = vc;
                        if (vc.assigned_cam_number > 0) impl_->my_assigned_cam_number = vc.assigned_cam_number;
                        if (vc.assigned_cam_tag[0] != '\0') {
                            impl_->my_assigned_cam_tag = vc.assigned_cam_tag;
                            impl_->my_label = impl_->my_assigned_cam_tag.substr(0, 23);
                        }
                        vcb = impl_->vcfg_cb;
                    }
                }
            }
            if (vcb) vcb(vc);
        } else if (h.type == PacketType::kIntercomGroupSync) {
            IntercomGroupSyncPayload gs{};
            if (!parse_intercom_group_sync(pl, h.payload_size, gs)) continue;
            GroupSyncCallback gcb;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                if (is_studio) {
                    if ((gs.flags & kGroupSyncFlagFromClient) == 0) continue;
                    const int idx = impl_->find_or_alloc_cam_locked(gs.target_camera_id, src, now);
                    if (idx < 0) continue;
                    auto& c = impl_->cams[idx];
                    impl_->on_cam_endpoint_seen_locked(c, src, now);
                    if (gs.revision != 0 && gs.revision == c.last_group_req_rev) continue;
                    c.last_group_req_rev = gs.revision;
                    gs.target_camera_id = c.camera_id;
                    gcb = impl_->group_sync_cb;
                } else {
                    if ((gs.flags & kGroupSyncFlagFromClient) != 0) continue;
                    if (gs.target_camera_id != 0 && gs.target_camera_id != impl_->my_camera_id) continue;
                    const bool studio_restarted =
                        (impl_->client_last_group_rev > 5u && gs.revision > 0u && gs.revision <= 3u);
                    if (!studio_restarted && gs.revision != 0 && impl_->client_last_group_rev != 0 &&
                        int32_t(gs.revision - impl_->client_last_group_rev) < 0) {
                        continue;
                    }
                    const bool changed = (gs.revision != impl_->client_last_group_rev) ||
                                         (gs.assigned_group_id != impl_->client_last_group_sync.assigned_group_id) ||
                                         (gs.group_count != impl_->client_last_group_sync.group_count) ||
                                         (gs.flags != impl_->client_last_group_sync.flags) ||
                                         (std::memcmp(gs.groups, impl_->client_last_group_sync.groups,
                                                      sizeof(gs.groups)) != 0);
                    impl_->client_last_group_rev = gs.revision;
                    impl_->client_last_group_sync = gs;
                    if (changed) gcb = impl_->group_sync_cb;
                }
            }
            if (gcb) gcb(gs);
        } else if (h.type == PacketType::kIntercomAudio) {
            IntercomAudioHeader ih{};
            if (!parse_intercom_header(pl, h.payload_size, ih)) continue;
            const uint8_t* voice_data = pl + kIntercomHeaderSize;
            const size_t voice_len = h.payload_size - kIntercomHeaderSize;
            float pcm[1920];
            float recovery_pcm[1920];

            std::lock_guard<std::mutex> lk(impl_->mu);
            Impl::CamSlot* cam_slot = nullptr;
            uint64_t prev_voice_us = 0;
            uint32_t* last_seq_ptr = &impl_->cam_last_rx_seq;
            bool* has_seq_ptr = &impl_->cam_has_rx_seq;
            if (is_studio) {
                const int idx = impl_->find_or_alloc_cam_locked(ih.camera_id, src, now);
                if (idx < 0) continue;  // all camera slots occupied
                auto& c = impl_->cams[idx];
                cam_slot = &c;
                impl_->on_cam_endpoint_seen_locked(c, src, now);
                if (Impl::check_and_mark_seq(c.seen_seq, c.seen_valid, ih.seq)) {
                    dup_drops_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                prev_voice_us = c.last_voice_us;
                c.last_voice_us = now;
                ++c.ic_rx;
                last_seq_ptr = &c.last_rx_seq;
                has_seq_ptr = &c.has_rx_seq;
            } else {
                if (ih.camera_id != 0 && ih.camera_id != impl_->my_camera_id) continue;
                prev_voice_us = impl_->last_director_voice_us;
                const bool peer_restarted =
                    impl_->cam_has_rx_seq &&
                    ((int32_t(ih.seq - impl_->cam_last_rx_seq) < -25 && ih.seq < 50u) ||
                     (prev_voice_us != 0 && now > prev_voice_us && (now - prev_voice_us) > 2'000'000ull &&
                      int32_t(ih.seq - impl_->cam_last_rx_seq) <= 0));
                if (peer_restarted) {
                    impl_->cam_seen_valid.fill(0);
                    impl_->cam_has_rx_seq = false;
                    impl_->cam_adpcm_last_pred = 0;
                }
                if (Impl::check_and_mark_seq(impl_->cam_seen_seq, impl_->cam_seen_valid, ih.seq)) {
                    dup_drops_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                impl_->last_director_voice_us = now;
            }

            auto& target_fifo = cam_slot ? cam_slot->rx_fifo : impl_->rx_fifo;
            if (*has_seq_ptr) {
                const int32_t delta = int32_t(ih.seq - *last_seq_ptr);
                if (delta <= 0) {
                    // Stale out-of-order voice packet after playout already advanced
                    continue;
                }
                const int32_t gap = delta - 1;
                if (ih.codec == 1 && gap >= 1 && gap <= 3 && prev_voice_us != 0 &&
                    (now - prev_voice_us) < 250'000ull) {
                    // Burst loss > 1: conceal earlier missing frames via Opus PLC
                    for (int g = 0; g < gap - 1; ++g) {
                        const int pn =
                            impl_->decode_voice_locked(ih, nullptr, 0, recovery_pcm, 1920, cam_slot, false);
                        if (pn > 0) {
                            for (int i = 0; i < pn; ++i) target_fifo.push_back(recovery_pcm[i]);
                            plc_concealed_.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    // Immediately preceding lost frame: recover via Opus In-Band FEC from current packet
                    const int fn = impl_->decode_voice_locked(ih, voice_data, voice_len, recovery_pcm, 1920,
                                                              cam_slot, true);
                    if (fn > 0) {
                        for (int i = 0; i < fn; ++i) target_fifo.push_back(recovery_pcm[i]);
                        fec_recovered_.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            *last_seq_ptr = ih.seq;
            *has_seq_ptr = true;

            const int dec_n =
                impl_->decode_voice_locked(ih, voice_data, voice_len, pcm, 1920, cam_slot, false);
            if (dec_n > 0) {
                float pk = 0.0f;
                for (int i = 0; i < dec_n; ++i) {
                    pk = std::max(pk, std::fabs(pcm[i]));
                    target_fifo.push_back(pcm[i]);
                }
                // 120 ms burst ceiling trimming back to 80 ms keeps latency tight while absorbing Wi-Fi bursts
                if (target_fifo.size() > 5760) {
                    while (target_fifo.size() > 3840) target_fifo.pop_front();
                }
                rx_pkts_.fetch_add(1, std::memory_order_relaxed);
                rx_bytes_.fetch_add(size_t(n), std::memory_order_relaxed);
                if (cam_slot) {
                    cam_slot->voice_peak_dbfs = peak_to_dbfs(pk);
                    cam_slot->rx_plc_budget = 2;
                    cam_slot->last_rx_frame_samples = dec_n;
                } else {
                    impl_->rx_plc_budget = 2;
                    impl_->cam_last_rx_frame_samples = dec_n;
                }
            }
        }
    }

    for (const auto& ev : tally_events) {
        if (ev.first) ev.first(ev.second);
    }

    // Camera-side 3000 ms Tally watchdog: if studio stops sending Tally/heartbeats for > 3000 ms,
    // safely drop Tally back to kTallyStandby (0) so operators never see a stale ON AIR indicator.
    if (!is_studio) {
        TallyCallback wd_cb;
        TallyStatePayload wd_tp{};
        bool wd_fired = false;
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            if (impl_->last_studio_tally_rx_us != 0 && now > impl_->last_studio_tally_rx_us &&
                (now - impl_->last_studio_tally_rx_us) > 3'000'000ull &&
                impl_->last_tally.tally_state != kTallyStandby) {
                impl_->last_tally.tally_state = kTallyStandby;
                impl_->last_tally.flags &= uint8_t(~kTallyFlagRecTrigger);
                wd_cb = impl_->tally_cb;
                wd_tp = impl_->last_tally;
                wd_fired = true;
            }
        }
        if (wd_fired && wd_cb) {
            wd_cb(wd_tp);
        }
    }

    // Update smooth program ducking gain on Camera side (0.25 while director speaks, 1.0 otherwise)
    if (!is_studio) {
        const bool speaking = is_director_speaking();
        const float target = speaking ? 0.25f : 1.0f;
        const float cur = ducking_gain_.load(std::memory_order_relaxed);
        ducking_gain_.store(cur + (target - cur) * (speaking ? 0.35f : 0.12f), std::memory_order_relaxed);
    }

    // Flush staggered +1.5 ms Wi-Fi redundant duplicates & run 250 ms Tally + 1 s Group heartbeat
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->flush_dups_locked(now);
    if (now - impl_->last_hb_us >= 250'000ull) {
        impl_->last_hb_us = now;
        if (is_studio) {
            for (auto& c : impl_->cams) {
                if (!Impl::is_cam_connected_locked(c, now)) continue;
                TallyStatePayload tp{};
                tp.camera_id = c.camera_id;
                tp.tally_state = c.tally_state;
                tp.flags = uint8_t((c.rec_trigger ? kTallyFlagRecTrigger : 0) | kTallyFlagHighBright);
                tp.revision = c.tally_rev;
                std::snprintf(tp.camera_label, sizeof(tp.camera_label), "%s", c.label.c_str());
                impl_->send_tally_dgram_locked(tp, c.ep, 1);
                ++c.tally_tx;
            }
        } else if (impl_->studio_ep.valid()) {
            TallyStatePayload hb{};
            hb.camera_id = impl_->my_camera_id;
            hb.flags = kTallyFlagFromCamera;
            hb.battery_pct = impl_->my_battery;
            hb.temp_c = impl_->my_temp;
            std::snprintf(hb.camera_label, sizeof(hb.camera_label), "%s", impl_->my_label.c_str());
            impl_->send_tally_dgram_locked(hb, impl_->studio_ep, 1);
        }
    }
    if (is_studio && now - impl_->last_group_hb_us >= 1'000'000ull) {
        impl_->last_group_hb_us = now;
        for (auto& c : impl_->cams) {
            if (!Impl::is_cam_connected_locked(c, now) || !c.has_group_sync) continue;
            impl_->send_group_sync_dgram_locked(c.last_group_sync, c.ep, 1);
        }
    }
}

std::vector<StudioCameraInfo> TallyIntercomEngine::studio_cameras() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    const uint64_t now = now_us();
    std::vector<StudioCameraInfo> out;
    for (const auto& c : impl_->cams) {
        if (!c.used) continue;
        StudioCameraInfo info{};
        info.camera_id = c.camera_id;
        info.label = c.label;
        info.address = c.ep.valid() ? c.ep.to_string() : "offline";
        info.tally_state = c.tally_state;
        info.rec_trigger = c.rec_trigger;
        info.talk_to_cam = c.talk_to_cam;
        info.listen_from_cam = c.listen_from_cam;
        info.battery_pct = c.battery_pct;
        info.temp_c = c.temp_c;
        info.operator_speaking = (c.last_voice_us != 0 && (now - c.last_voice_us) < 350'000ull);
        info.voice_peak_dbfs = info.operator_speaking ? c.voice_peak_dbfs : -120.0f;
        info.connected = (c.last_seen_us != 0 && (now - c.last_seen_us) < 10'000'000ull);
        info.tally_tx_count = c.tally_tx;
        info.intercom_rx_pkts = c.ic_rx;
        info.intercom_tx_pkts = c.ic_tx;
        info.assigned_cam_number = c.assigned_cam_number;
        info.assigned_cam_tag = c.assigned_cam_tag;
        info.config_synced = c.config_synced;
        info.last_video_config = c.last_vcfg;
        out.push_back(std::move(info));
    }
    return out;
}

}  // namespace lv
