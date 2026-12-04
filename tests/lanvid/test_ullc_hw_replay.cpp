#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "lab/ullc_capture.hpp"
#include "lab/ullc_hw_replay.hpp"
#include "lanvid/ullc_lab_c_api.h"

#if defined(__APPLE__)
#include "lab/ullc_hw_replay_apple.hpp"
#endif

#define LAB_CHECK(cond)                                                                      \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            std::exit(1);                                                                    \
        }                                                                                    \
    } while (0)

namespace {

using namespace lanvid::lab;

void test_annexb_inspector() {
    // H.264 AU: SPS(7) + PPS(8) + 2 IDR slices(5) + Filler(12, 10 bytes incl start code)
    const std::vector<uint8_t> h264_au = {
        0, 0, 0, 1, 0x67, 0x64, 0x00, 0x2A,             // SPS
        0, 0, 0, 1, 0x68, 0xEE, 0x3C,                   // PPS
        0, 0, 0, 1, 0x65, 0x88, 0x84, 0x01,             // IDR slice 1
        0, 0, 1,    0x65, 0x88, 0x84, 0x02,             // IDR slice 2 (3-byte SC)
        0, 0, 0, 1, 0x0C, 0xFF, 0xFF, 0xFF, 0xFF, 0x80  // Filler (10 bytes)
    };
    const AnnexBStats st4 = inspect_annexb_au(h264_au, false);
    LAB_CHECK(st4.slices == 2);
    LAB_CHECK(st4.filler_bytes == 10);
    LAB_CHECK(st4.has_idr_or_irap);

    // HEVC AU: VPS(32) + SPS(33) + 2 TRAIL_R(1) + FD_NUT(38, 8 bytes)
    const std::vector<uint8_t> hevc_au = {
        0, 0, 0, 1, (32u << 1), 0x01, 0xAA,
        0, 0, 0, 1, (33u << 1), 0x01, 0xBB,
        0, 0, 0, 1, (1u << 1),  0x01, 0x11, 0x22,
        0, 0, 1,    (1u << 1),  0x01, 0x33, 0x44,
        0, 0, 0, 1, (38u << 1), 0x01, 0xFF, 0x80
    };
    const AnnexBStats st5 = inspect_annexb_au(hevc_au, true);
    LAB_CHECK(st5.slices == 2);
    LAB_CHECK(st5.filler_bytes == 8);
    LAB_CHECK(!st5.has_idr_or_irap);

    std::printf("[PASS] test_annexb_inspector\n");
}

void test_ping_pong() {
    LAB_CHECK(ping_pong_index(0, 0) == 0);
    LAB_CHECK(ping_pong_index(5, 0) == 0);
    // max_idx = 4 -> 0,1,2,3,4,3,2,1,0,1...
    const int expected[] = {0, 1, 2, 3, 4, 3, 2, 1, 0, 1};
    for (int i = 0; i < 10; ++i) {
        LAB_CHECK(ping_pong_index(i, 4) == expected[i]);
    }
    // Check continuity across preroll=30 into clip_k=0 on short clip (len=10, max_idx=9)
    const int last_preroll = ping_pong_index(30 - 29, 9);
    LAB_CHECK(last_preroll == 1); // frames[1] -> frames[0] at k=0!
    std::printf("[PASS] test_ping_pong\n");
}

struct SyntheticClip {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> storage;
    std::vector<RawFrameView> views;
};

SyntheticClip make_moving_fullrange_clip(int w, int h, int count) {
    SyntheticClip clip;
    clip.width = w;
    clip.height = h;
    const size_t y_sz = static_cast<size_t>(w) * static_cast<size_t>(h);
    const size_t uv_sz = y_sz / 4;
    const size_t frame_sz = y_sz + 2 * uv_sz;
    clip.storage.resize(frame_sz * static_cast<size_t>(count));
    clip.views.reserve(static_cast<size_t>(count));

    for (int f = 0; f < count; ++f) {
        uint8_t* base = clip.storage.data() + static_cast<size_t>(f) * frame_sz;
        uint8_t* y_ptr = base;
        uint8_t* u_ptr = base + y_sz;
        uint8_t* v_ptr = base + y_sz + uv_sz;

        const int dx = f * 7;
        const int dy = f * 3;
        for (int y = 0; y < h; ++y) {
            uint8_t* row = y_ptr + static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = 0; x < w; ++x) {
                const int px = (x + dx) & 255;
                const int py = (y + dy) & 255;
                // High-detail moving pattern spanning full 0..255 range
                row[x] = static_cast<uint8_t>((px ^ py) + ((x + y + f * 5) & 31));
            }
        }
        const int cw = w / 2;
        const int ch = h / 2;
        for (int y = 0; y < ch; ++y) {
            uint8_t* urow = u_ptr + static_cast<size_t>(y) * static_cast<size_t>(cw);
            uint8_t* vrow = v_ptr + static_cast<size_t>(y) * static_cast<size_t>(cw);
            for (int x = 0; x < cw; ++x) {
                urow[x] = static_cast<uint8_t>(64 + (((x + f * 3) & 127)));
                vrow[x] = static_cast<uint8_t>(192 - (((y + f * 2) & 127)));
            }
        }

        RawFrameView v{};
        v.y_plane = y_ptr;
        v.u_plane = u_ptr;
        v.v_plane = v_ptr;
        v.width = w;
        v.height = h;
        v.y_stride = w;
        v.uv_stride = cw;
        clip.views.push_back(v);
    }
    return clip;
}

void test_y4m_and_apple_ring_roundtrip() {
    const int w = 320;
    const int h = 180;
    const int n = 6;
    const auto clip = make_moving_fullrange_clip(w, h, n);

    const std::string y4m_path = "/tmp/ullc_lab_test_roundtrip.y4m";
    LAB_CHECK(save_y4m_420(y4m_path, clip.views, 60, 1));

    Y4mClip loaded{};
    LAB_CHECK(load_y4m_420(y4m_path, loaded));
    LAB_CHECK(loaded.width == w && loaded.height == h);
    LAB_CHECK(static_cast<int>(loaded.frames.size()) == n);
    LAB_CHECK(loaded.storage == clip.storage);
    std::remove(y4m_path.c_str());

#if defined(__APPLE__)
    // Test 16 KB aligned F_NOCACHE ring writer + NV12 -> Y4M conversion
    const std::string raw_nv12_path = "/tmp/ullc_lab_test_ring.nv12";
    const std::string y4m2_path = "/tmp/ullc_lab_test_ring.y4m";
    AppleAlignedRawRingWriter writer;
    LAB_CHECK(writer.open(raw_nv12_path, 4ull * 1024ull * 1024ull, 256ull * 1024ull));

    const size_t uv_sz = static_cast<size_t>(w) * static_cast<size_t>(h) / 2;
    std::vector<uint8_t> nv12_uv(uv_sz);
    for (int f = 0; f < n; ++f) {
        const auto& fv = clip.views[static_cast<size_t>(f)];
        const size_t half = uv_sz / 2;
        for (size_t i = 0; i < half; ++i) {
            nv12_uv[i * 2 + 0] = fv.u_plane[i];
            nv12_uv[i * 2 + 1] = fv.v_plane[i];
        }
        LAB_CHECK(writer.push_nv12_frame(fv.y_plane, fv.y_stride, nv12_uv.data(), w, w, h));
    }
    LAB_CHECK(writer.close());
    LAB_CHECK(writer.frames_pushed() == static_cast<uint32_t>(n));
    LAB_CHECK(writer.frames_dropped() == 0);
    LAB_CHECK(writer.bytes_written() == static_cast<uint64_t>(n) * (static_cast<uint64_t>(w) * h * 3 / 2));

    LAB_CHECK(convert_raw_nv12_file_to_y4m(raw_nv12_path, y4m2_path, w, h, n, 60, 1));
    Y4mClip loaded2{};
    LAB_CHECK(load_y4m_420(y4m2_path, loaded2));
    LAB_CHECK(loaded2.storage == clip.storage);
    std::remove(raw_nv12_path.c_str());
    std::remove(y4m2_path.c_str());
#endif

    std::printf("[PASS] test_y4m_and_apple_ring_roundtrip\n");
}

#if defined(__APPLE__)
void test_apple_videotoolbox_paced_replay() {
    // 1080p60 synthetic moving clip (90 frames -> 60 steady-state frames in H1b [30..89])
    const auto clip = make_moving_fullrange_clip(1920, 1080, 90);

    // Warm up Apple AVE DVFS with a short 20-frame pre-flight pass so run #1 measures warm clocks
    {
        ReplayEncoderConfig wcfg{};
        wcfg.width = 1920; wcfg.height = 1080; wcfg.fps = 60; wcfg.bitrate_kbps = 30000;
        auto wenc = create_apple_vt_replay_encoder(wcfg);
        std::span<const RawFrameView> warm_span(clip.views.data(), 20);
        (void)run_paced_hw_replay(*wenc, warm_span, ReplayMode::H1b_LLCBR_Sys,
                                  "/tmp/ullc_warm.h264", "/tmp/ullc_warm.csv", 60);
        std::remove("/tmp/ullc_warm.h264");
        std::remove("/tmp/ullc_warm.csv");
    }

    // 1) H1a_VBR_Core (StandardRealTime, 30-frame ping-pong preroll + 60 clip frames = 90 seq)
    {
        ReplayEncoderConfig cfg{};
        cfg.width = 1920;
        cfg.height = 1080;
        cfg.fps = 60;
        cfg.bitrate_kbps = 30000;
        cfg.codec = ReplayCodec::H264;
        cfg.mode = ReplayMode::H1a_VBR_Core;
        cfg.apple_low_latency_rc = false;

        auto enc = create_apple_vt_replay_encoder(cfg);
        LAB_CHECK(enc != nullptr);

        std::span<const RawFrameView> span60(clip.views.data(), 60);
        const std::string bs = "/tmp/ullc_lab_h1a_rt.h264";
        const std::string csv = "/tmp/ullc_lab_h1a_rt.frames.csv";
        const ReplaySummary sum = run_paced_hw_replay(*enc, span60, cfg.mode, bs, csv, cfg.fps);

        std::printf("[INFO] H1a H264 RT: comp=%s rt=%d p99_jit_us=%lld max_jit_us=%lld "
                    "f15_gap_us=%lld f15_enc_us=%lld med_enc_us=%lld p95_enc_us=%lld k0_idr=%d drops=%d\n",
                    sum.component_name.c_str(), sum.rt_thread_active ? 1 : 0,
                    static_cast<long long>(sum.p99_pacing_jitter_us),
                    static_cast<long long>(sum.max_pacing_jitter_us),
                    static_cast<long long>(sum.frame15_actual_gap_us),
                    static_cast<long long>(sum.frame15_enc_us),
                    static_cast<long long>(sum.median_enc_us),
                    static_cast<long long>(sum.p95_enc_us),
                    sum.h1a_k0_is_keyframe ? 1 : 0, sum.dropped_frames);

        LAB_CHECK(sum.ok);
        LAB_CHECK(sum.total_seq_frames == 90);
        LAB_CHECK(sum.pacing_jitter_ok);
        LAB_CHECK(sum.dropped_frames == 0);
        LAB_CHECK(sum.h1a_k0_is_keyframe);
        LAB_CHECK(sum.total_bytes > 10000);
        std::remove(bs.c_str());
        std::remove(csv.c_str());
    }

    // 2) H1b_LLCBR_Sys (EnableLowLatencyRateControl = true, 90 frames -> 60 scored steady-state frames)
    {
        ReplayEncoderConfig cfg{};
        cfg.width = 1920;
        cfg.height = 1080;
        cfg.fps = 60;
        cfg.bitrate_kbps = 30000;
        cfg.codec = ReplayCodec::H264;
        cfg.mode = ReplayMode::H1b_LLCBR_Sys;
        cfg.apple_low_latency_rc = true;

        auto enc = create_apple_vt_replay_encoder(cfg);
        LAB_CHECK(enc != nullptr);

        const std::string bs = "/tmp/ullc_lab_h1b_llrc.h264";
        const std::string csv = "/tmp/ullc_lab_h1b_llrc.frames.csv";
        const ReplaySummary sum = run_paced_hw_replay(*enc, clip.views, cfg.mode, bs, csv, cfg.fps);

        std::printf("[INFO] H1b H264 LLRC: comp=%s rt=%d p99_jit_us=%lld max_jit_us=%lld "
                    "f15_gap_us=%lld f15_enc_us=%lld med_enc_us=%lld p95_enc_us=%lld scored=%d drops=%d\n",
                    sum.component_name.c_str(), sum.rt_thread_active ? 1 : 0,
                    static_cast<long long>(sum.p99_pacing_jitter_us),
                    static_cast<long long>(sum.max_pacing_jitter_us),
                    static_cast<long long>(sum.frame15_actual_gap_us),
                    static_cast<long long>(sum.frame15_enc_us),
                    static_cast<long long>(sum.median_enc_us),
                    static_cast<long long>(sum.p95_enc_us),
                    sum.scored_frames, sum.dropped_frames);

        LAB_CHECK(sum.ok);
        LAB_CHECK(sum.total_seq_frames == 90);
        LAB_CHECK(sum.scored_frames == 60);
        LAB_CHECK(sum.pacing_jitter_ok);
        LAB_CHECK(sum.total_bytes > 10000);
        std::remove(bs.c_str());
        std::remove(csv.c_str());
    }

    // 3) H1b_LLCBR_Sys HEVC (StandardRealTime, 90 frames -> 60 scored steady-state frames)
    {
        ReplayEncoderConfig cfg{};
        cfg.width = 1920;
        cfg.height = 1080;
        cfg.fps = 60;
        cfg.bitrate_kbps = 30000;
        cfg.codec = ReplayCodec::HEVC;
        cfg.mode = ReplayMode::H1b_LLCBR_Sys;
        cfg.apple_low_latency_rc = false;

        auto enc = create_apple_vt_replay_encoder(cfg);
        LAB_CHECK(enc != nullptr);

        const std::string bs = "/tmp/ullc_lab_h1b_hevc.hevc";
        const std::string csv = "/tmp/ullc_lab_h1b_hevc.frames.csv";
        const ReplaySummary sum = run_paced_hw_replay(*enc, clip.views, cfg.mode, bs, csv, cfg.fps);

        std::printf("[INFO] H1b HEVC RT: comp=%s rt=%d p99_jit_us=%lld max_jit_us=%lld "
                    "f15_gap_us=%lld f15_enc_us=%lld med_enc_us=%lld p95_enc_us=%lld scored=%d drops=%d\n",
                    sum.component_name.c_str(), sum.rt_thread_active ? 1 : 0,
                    static_cast<long long>(sum.p99_pacing_jitter_us),
                    static_cast<long long>(sum.max_pacing_jitter_us),
                    static_cast<long long>(sum.frame15_actual_gap_us),
                    static_cast<long long>(sum.frame15_enc_us),
                    static_cast<long long>(sum.median_enc_us),
                    static_cast<long long>(sum.p95_enc_us),
                    sum.scored_frames, sum.dropped_frames);

        LAB_CHECK(sum.ok);
        LAB_CHECK(sum.total_seq_frames == 90);
        LAB_CHECK(sum.scored_frames == 60);
        LAB_CHECK(sum.pacing_jitter_ok);
        LAB_CHECK(sum.dropped_frames == 0);
        LAB_CHECK(sum.total_bytes > 10000);
        std::remove(bs.c_str());
        std::remove(csv.c_str());
    }

    std::printf("[PASS] test_apple_videotoolbox_paced_replay\n");
}
#endif

} // namespace

int main() {
    test_annexb_inspector();
    test_ping_pong();
    test_y4m_and_apple_ring_roundtrip();
#if defined(__APPLE__)
    test_apple_videotoolbox_paced_replay();
#endif
    std::printf("ALL ULLC LAB TESTS PASSED\n");
    return 0;
}
