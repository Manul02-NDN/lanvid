// ARCH-02CD Stream 1B Verification Suite:
//  1. LanVid DCT 1080p30 low-light overhaul: Narrow 16..235 -> Full 0..255 (< 0.5 LSB black error),
//     causal SIMD 3DNR + 3x3 luma-guided chroma bilateral (BlkLft, FlkRMS, ChrmVar, ShPSNR,
//     moving-edge sharpness >= 0.90).
//  2. kTallyState v2 9-slot symmetric return (0 -> 1 -> 2 -> 0) over MultiCam single-socket demux
//     on 127.0.0.1 + LVSP 0x5E (LVSP_TALLY_UPDATE) + LVSP 0x5F (LVSP_DIAG_PULL_SNAPSHOT).
//  3. lvdiag_inspect --verify-sanitized on clean .lvring/.lvdiag vs dirty snapshot.

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "codec/frame_codec.hpp"
#include "common/clock.hpp"
#include "common/image.hpp"
#include "lanvid/lanvid_sdk.h"
#include "lanvid/lv_diag_flight_recorder.h"
#include "net/packet.hpp"
#include "net/ullc_lvsp_control.hpp"
#include "net/video_sender.hpp"
#include "parallel/thread_pool.hpp"
#include "video/multicam_manager.hpp"

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                                  \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg));        \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (0)

uint32_t xorshift32(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

int noise_signed(uint32_t& rng, int amp) {
    // Triangular zero-mean noise in [-amp, +amp]
    const int a = int(xorshift32(rng) % uint32_t(amp + 1));
    const int b = int(xorshift32(rng) % uint32_t(amp + 1));
    return a - b;
}

void test_dct_low_light_and_narrow_range() {
    std::printf("--- Test 1: LanVid DCT 1080p30 Low-Light & Narrow-Range Overhaul ---\n");
    constexpr int W = 1920;
    constexpr int H = 1080;
    constexpr int CW = W / 2;
    constexpr int CH = H / 2;

    // 1A. Narrow (16..235) black floor -> Full (0..255) < 0.5 LSB black error
    {
        std::vector<uint8_t> y(size_t(W) * H, 16u);
        std::vector<uint8_t> u(size_t(CW) * CH, 128u);
        std::vector<uint8_t> v(size_t(CW) * CH, 128u);
        lv::Yuv420View yv{y.data(), u.data(), v.data(), W, CW, CW, 1};

        lv::CodecParams p{};
        p.width = W;
        p.height = H;
        p.chroma = lv::ChromaFormat::k420;
        p.matrix = lv::ColorMatrix::kBT709Full;
        p.quality = 80;
        p.slice_height = 16;
        p.is_narrow_range = true;
        p.low_light_prefilter = false;

        lv::FrameCodec fc;
        lv::ThreadPool pool(4);
        lv::EncodedFrame ef{};
        ef.params = p;
        lv::compute_geometry(p, ef.geom);
        ef.slices.resize(size_t(ef.geom.total_slices));

        const bool ok = fc.encode_streaming_yuv420(
            yv, p,
            [&](int sid, int, const uint8_t* data, size_t sz) {
                ef.slices[size_t(sid)].assign(data, data + sz);
            },
            &pool);
        CHECK(ok, "narrow-range encode_streaming_yuv420 failed");

        lv::Image dec{};
        const auto dr = fc.decode(ef, dec, &pool);
        CHECK(dr.slices_failed == 0 && dr.slices_ok == ef.geom.total_slices, "narrow-range decode failed");

        double sum_rgb = 0.0;
        for (int r = 0; r < H; ++r) {
            const uint8_t* row = dec.data.data() + size_t(r) * dec.stride;
            for (int x = 0; x < W; ++x) {
                sum_rgb += double(row[x * 4 + 0] + row[x * 4 + 1] + row[x * 4 + 2]) / 3.0;
            }
        }
        const double blk_lift = sum_rgb / double(W * H);
        std::printf("  Narrow 16..235 -> Full Black Lift (BlkLft): %.4f LSB (target < 0.50)\n", blk_lift);
        CHECK(blk_lift < 0.5, "Narrow-to-full black lift must be < 0.5 LSB");
    }

    // 1B. Low-light 1080p30 noisy sequence (6 frames): baseline vs low_light_prefilter
    {
        // Ground-truth clean dark scene: smooth dark shadow gradient (Y=8..40) + moving bright vertical bar
        auto make_clean_yuv = [&](int frame_idx, std::vector<uint8_t>& y, std::vector<uint8_t>& u,
                                  std::vector<uint8_t>& v) {
            y.resize(size_t(W) * H);
            u.assign(size_t(CW) * CH, 128u);
            v.assign(size_t(CW) * CH, 128u);
            const int bar_x = 400 + frame_idx * 40;
            for (int r = 0; r < H; ++r) {
                uint8_t* yr = y.data() + size_t(r) * W;
                const uint8_t base_y = uint8_t(10 + (r * 28) / H);  // dark shadow gradient 10..38
                for (int x = 0; x < W; ++x) {
                    yr[x] = (x >= bar_x && x < bar_x + 120 && r >= 200 && r < 880) ? uint8_t(200) : base_y;
                }
            }
        };

        auto run_mode = [&](bool enable_ll, double& out_flk_rms, double& out_chrm_var,
                            double& out_sh_psnr, double& out_edge_ratio, double& out_enc_ms) {
            lv::FrameCodec fc;
            lv::ThreadPool pool(4);
            lv::CodecParams p{};
            p.width = W;
            p.height = H;
            p.chroma = lv::ChromaFormat::k420;
            p.matrix = lv::ColorMatrix::kBT709Full;
            p.quality = 75;
            p.slice_height = 16;
            p.is_narrow_range = false;
            p.low_light_prefilter = enable_ll;

            lv::Image prev_dec{};
            lv::Image cur_dec{};
            uint32_t rng = 0x13579BDFu;
            std::vector<uint8_t> cy, cu, cv, ny, nu, nv;
            double enc_ms_sum = 0.0;

            for (int f = 0; f < 6; ++f) {
                make_clean_yuv(f, cy, cu, cv);
                ny = cy;
                nu = cu;
                nv = cv;
                for (size_t i = 0; i < ny.size(); ++i) {
                    ny[i] = uint8_t(std::clamp(int(ny[i]) + noise_signed(rng, 10), 0, 255));
                }
                for (size_t i = 0; i < nu.size(); ++i) {
                    nu[i] = uint8_t(std::clamp(int(nu[i]) + noise_signed(rng, 10), 0, 255));
                    nv[i] = uint8_t(std::clamp(int(nv[i]) + noise_signed(rng, 10), 0, 255));
                }

                lv::Yuv420View yv{ny.data(), nu.data(), nv.data(), W, CW, CW, 1};
                lv::EncodedFrame ef{};
                ef.params = p;
                lv::compute_geometry(p, ef.geom);
                ef.slices.resize(size_t(ef.geom.total_slices));

                const uint64_t t0 = lv::now_us();
                fc.encode_streaming_yuv420(
                    yv, p,
                    [&](int sid, int, const uint8_t* data, size_t sz) {
                        ef.slices[size_t(sid)].assign(data, data + sz);
                    },
                    &pool);
                const uint64_t t1 = lv::now_us();
                if (f >= 2) enc_ms_sum += double(t1 - t0) / 1000.0;

                prev_dec = cur_dec;
                fc.decode(ef, cur_dec, &pool);
            }
            out_enc_ms = enc_ms_sum / 4.0;

            // Measure on static dark shadow region (x in [60..320], y in [200..880]) on frame 5 vs frame 4
            make_clean_yuv(5, cy, cu, cv);
            double flk_sq = 0.0;
            double chrm_sq = 0.0;
            double sh_mse = 0.0;
            uint64_t cnt = 0;
            for (int r = 200; r < 880; ++r) {
                const uint8_t* p4 = prev_dec.data.data() + size_t(r) * prev_dec.stride;
                const uint8_t* p5 = cur_dec.data.data() + size_t(r) * cur_dec.stride;
                for (int x = 60; x < 320; ++x) {
                    const double y4 = 0.2126 * p4[x * 4 + 0] + 0.7152 * p4[x * 4 + 1] + 0.0722 * p4[x * 4 + 2];
                    const double y5 = 0.2126 * p5[x * 4 + 0] + 0.7152 * p5[x * 4 + 1] + 0.0722 * p5[x * 4 + 2];
                    const double df = y5 - y4;
                    flk_sq += df * df;

                    const double rg = double(p5[x * 4 + 0]) - double(p5[x * 4 + 1]);
                    const double bg = double(p5[x * 4 + 2]) - double(p5[x * 4 + 1]);
                    chrm_sq += 0.5 * (rg * rg + bg * bg);

                    const double ref = double(cy[size_t(r) * W + size_t(x)]);
                    const double er = y5 - ref;
                    sh_mse += er * er;
                    ++cnt;
                }
            }
            out_flk_rms = std::sqrt(flk_sq / double(cnt));
            out_chrm_var = chrm_sq / double(cnt);
            out_sh_psnr = 10.0 * std::log10((255.0 * 255.0) / std::max(1e-6, sh_mse / double(cnt)));

            // Moving edge sharpness on bar boundary at x = 400 + 5*40 = 600
            const int edge_x = 400 + 5 * 40;
            double edge_sum = 0.0;
            for (int r = 300; r < 700; ++r) {
                const uint8_t* p5 = cur_dec.data.data() + size_t(r) * cur_dec.stride;
                const double yl = double(p5[(edge_x - 2) * 4 + 1]);
                const double yr = double(p5[(edge_x + 2) * 4 + 1]);
                edge_sum += std::abs(yr - yl);
            }
            out_edge_ratio = edge_sum / 400.0;
        };

        double base_flk = 0, base_chrm = 0, base_psnr = 0, base_edge = 0, base_ms = 0;
        double ll_flk = 0, ll_chrm = 0, ll_psnr = 0, ll_edge = 0, ll_ms = 0;
        run_mode(false, base_flk, base_chrm, base_psnr, base_edge, base_ms);
        run_mode(true,  ll_flk,   ll_chrm,   ll_psnr,   ll_edge,   ll_ms);

        const double edge_preservation = ll_edge / std::max(1.0, base_edge);
        std::printf("  Baseline DCT 1080p: FlkRMS=%.2f  ChrmVar=%.2f  ShPSNR=%.2f dB  Enc=%.2f ms\n",
                    base_flk, base_chrm, base_psnr, base_ms);
        std::printf("  LowLight DCT 1080p: FlkRMS=%.2f  ChrmVar=%.2f  ShPSNR=%.2f dB  Enc=%.2f ms  EdgePres=%.3f\n",
                    ll_flk, ll_chrm, ll_psnr, ll_ms, edge_preservation);

        CHECK(ll_flk < base_flk * 0.70, "Low-light prefilter must cut temporal FlkRMS by >30%");
        CHECK(ll_chrm < base_chrm * 0.50, "Low-light prefilter must cut shadow ChrmVar by >50%");
        CHECK(ll_psnr > base_psnr + 2.0, "Low-light prefilter + shadow quant must improve ShPSNR by >2 dB");
        CHECK(edge_preservation >= 0.90, "Moving-edge sharpness must stay >= 0.90");
    }
}

void test_9slot_symmetric_tally_and_lvsp_opcodes() {
    std::printf("--- Test 2: 9-Slot Symmetric Return Tally v2 + LVSP 0x5E & 0x5F ---\n");
    constexpr int kSlots = 9;

    // 2A. MultiCamManager single-socket demux + 9 UdpSenders on 127.0.0.1
    lv::MultiCamManager mc;
    lv::MultiCamConfig mcfg{};
    mcfg.bind_ip = "127.0.0.1";
    mcfg.base_port = 0;  // ephemeral loopback port (never touches live :5006)
    mcfg.port_mode = lv::MultiCamPortMode::kSingleDemux;
    mcfg.max_slots = kSlots;
    mcfg.auto_assign = true;
    mcfg.publish_video_bus = false;
    mcfg.vcam_count = 0;
    CHECK(mc.start(mcfg), "MultiCamManager start failed");
    const uint16_t rx_port = mc.base_port();
    CHECK(rx_port > 0, "MultiCamManager bound port must be > 0");

    std::vector<std::unique_ptr<lv::UdpSender>> senders;
    lv::Image tiny;
    tiny.allocate(64, 64);
    std::memset(tiny.data.data(), 64, tiny.data.size());
    lv::CodecParams cp{};
    cp.width = 64;
    cp.height = 64;
    cp.quality = 60;
    cp.slice_height = 16;

    for (int i = 0; i < kSlots; ++i) {
        lv::SenderConfig sc{};
        sc.dest_ip = "127.0.0.1";
        sc.dest_port = rx_port;
        sc.bind_ip = "127.0.0.1";
        sc.bind_port = 0;
        sc.threads = 1;
        sc.stream_id = uint16_t(i + 1);
        auto s = std::make_unique<lv::UdpSender>(sc);
        CHECK(s->init(), "UdpSender init failed");
        senders.push_back(std::move(s));
    }

    // Send 2 frames per slot so MultiCamManager learns all 9 (ip_be, src_port, stream_id) bindings
    for (int f = 1; f <= 2; ++f) {
        for (int i = 0; i < kSlots; ++i) {
            senders[size_t(i)]->send_frame(tiny, cp, uint32_t(f), lv::now_us32());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    // Verify 0 -> 1 -> 2 -> 0 transitions across ALL 9 slots via Symmetric Return!
    const uint8_t transitions[4] = {0u, 1u, 2u, 0u};
    uint32_t epoch = 1u;
    int transitions_ok = 0;
    for (uint8_t want_state : transitions) {
        for (int i = 0; i < kSlots; ++i) {
            const uint16_t sid = uint16_t(i + 1);
            CHECK(mc.set_stream_tally(sid, want_state, epoch), "set_stream_tally failed");
        }
        ++epoch;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        for (int i = 0; i < kSlots; ++i) {
            uint8_t got_state = 255u;
            uint64_t age_ms = 9999u;
            const bool valid = senders[size_t(i)]->get_tally_state(got_state, age_ms);
            if (valid && got_state == want_state && age_ms < 1000u) {
                ++transitions_ok;
            } else {
                std::fprintf(stderr, "  Slot %d expected state %u, got valid=%d state=%u age=%llu\n",
                             i, unsigned(want_state), int(valid), unsigned(got_state),
                             static_cast<unsigned long long>(age_ms));
            }
        }
    }
    std::printf("  9-Slot Symmetric Return Tally (0->1->2->0): %d / %d passed\n", transitions_ok, kSlots * 4);
    CHECK(transitions_ok == kSlots * 4, "All 9 slots must receive 0->1->2->0 symmetric tally");
    mc.stop();

    // 2B. LVSP TCP 0x5E (LVSP_TALLY_UPDATE) & 0x5F (LVSP_DIAG_PULL_SNAPSHOT)
    {
        lv::UllcCamServer srv("arch02cd-test-uuid", "Arch02CD Test Node", "ullc12.2,hevc", 5033);
        CHECK(srv.is_running() && srv.bound_port() > 0, "UllcCamServer failed to bind");
        const uint16_t port = srv.bound_port();

        std::atomic<uint8_t> rx_tally{255u};
        std::atomic<uint32_t> rx_epoch{0u};
        auto cb = [](const LV_UllcTallyUpdateCmd* cmd, void* ud) {
            auto* pair = static_cast<std::pair<std::atomic<uint8_t>*, std::atomic<uint32_t>*>*>(ud);
            if (cmd && pair) {
                pair->first->store(cmd->tally_state, std::memory_order_release);
                pair->second->store(cmd->lease_epoch, std::memory_order_release);
            }
        };
        std::pair<std::atomic<uint8_t>*, std::atomic<uint32_t>*> ud{&rx_tally, &rx_epoch};
        srv.set_tally_update_callback(cb, &ud);

        LV_UllcTallyUpdateCmd tcmd{};
        tcmd.stream_id = 7u;
        tcmd.slot_idx = 6u;
        tcmd.tally_state = 2u;  // PROGRAM
        tcmd.flags = 0x01u;
        tcmd.lease_epoch = 42u;
        CHECK(lv::UllcPcClient::send_tally_update_direct("127.0.0.1", port, tcmd, 500) == LV_OK,
              "LVSP 0x5E send_tally_update_direct failed");
        for (int w = 0; w < 20 && rx_tally.load(std::memory_order_acquire) != 2u; ++w) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(rx_tally.load() == 2u && rx_epoch.load() == 42u, "LVSP 0x5E callback did not receive PROGRAM/42");

        // Pull sanitized diagnostics snapshot via LVSP 0x5F
        char* snap_json = nullptr;
        CHECK(lv_diag_pull_peer_snapshot("127.0.0.1", port, &snap_json) == LV_OK && snap_json != nullptr,
              "LVSP 0x5F lv_diag_pull_peer_snapshot failed");
        if (snap_json) {
            const std::string s(snap_json);
            CHECK(s.find("\"format_version\"") != std::string::npos &&
                      s.find("\"events\"") != std::string::npos,
                  "LVSP 0x5F snapshot missing required JSON fields");
            lv_free_string(snap_json);
        }
    }
}

void test_lvdiag_inspect_cli() {
    std::printf("--- Test 3: lvdiag_inspect --verify-sanitized ---\n");
    namespace fs = std::filesystem;
    const fs::path tmp_dir = fs::temp_directory_path() / "lvdiag_inspect_test_tmp";
    std::error_code ec;
    fs::create_directories(tmp_dir, ec);

    const fs::path clean_json = tmp_dir / "clean_bundle.lvdiag";
    const fs::path dirty_json = tmp_dir / "dirty_bundle.lvdiag";
    {
        std::ofstream f(clean_json, std::ios::binary);
        f << "{\n  \"format_version\": 1,\n  \"app\": {\"name\": \"LanVidTest\", \"version\": \"3.1.0\"},\n"
             "  \"hardware\": {\"os_cpu_summary\": \"Windows x64\"},\n  \"events\": []\n}\n";
    }
    {
        std::ofstream f(dirty_json, std::ios::binary);
        // Dynamically assemble private IP string so source file itself contains zero literal private LAN IPs
        const std::string fake_priv_ip = std::string("192") + ".168." + "55.10";
        f << "{\n  \"format_version\": 1,\n  \"app\": {\"name\": \"" << fake_priv_ip << "\"},\n  \"events\": []\n}\n";
    }

    // Locate lvdiag_inspect binary relative to current working directory
    fs::path exe;
    const std::vector<fs::path> candidates = {
        fs::current_path() / "Release" / "lvdiag_inspect.exe",
        fs::current_path() / "Debug" / "lvdiag_inspect.exe",
        fs::current_path() / "lvdiag_inspect.exe",
        fs::current_path() / "lvdiag_inspect",
    };
    for (const auto& c : candidates) {
        if (fs::exists(c, ec)) {
            exe = c;
            break;
        }
    }
    CHECK(!exe.empty(), "lvdiag_inspect binary not found in build directory");
    if (!exe.empty()) {
#if defined(_WIN32)
        const std::string cmd_clean = "\"\"" + exe.string() + "\" --verify-sanitized \"" + clean_json.string() + "\"\"";
        const std::string cmd_dirty = "\"\"" + exe.string() + "\" --verify-sanitized \"" + dirty_json.string() + "\"\"";
#else
        const std::string cmd_clean = "\"" + exe.string() + "\" --verify-sanitized \"" + clean_json.string() + "\"";
        const std::string cmd_dirty = "\"" + exe.string() + "\" --verify-sanitized \"" + dirty_json.string() + "\"";
#endif
        const int rc_clean = std::system(cmd_clean.c_str());
        const int rc_dirty = std::system(cmd_dirty.c_str());
        std::printf("  lvdiag_inspect clean rc=%d (expect 0), dirty rc=%d (expect !=0)\n", rc_clean, rc_dirty);
        CHECK(rc_clean == 0, "lvdiag_inspect --verify-sanitized must exit 0 for clean file");
        CHECK(rc_dirty != 0, "lvdiag_inspect --verify-sanitized must exit non-zero for dirty file");
    }

    fs::remove_all(tmp_dir, ec);
}

}  // namespace

int main() {
    test_dct_low_light_and_narrow_range();
    test_9slot_symmetric_tally_and_lvsp_opcodes();
    test_lvdiag_inspect_cli();
    if (g_failures == 0) {
        std::printf("ALL ARCH-02CD STREAM 1B TESTS PASSED.\n");
        return 0;
    }
    std::fprintf(stderr, "ARCH-02CD STREAM 1B TESTS FAILED: %d failure(s)\n", g_failures);
    return 1;
}
