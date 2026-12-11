// LanVid Video Multi-Cam: simultaneous reception of 3+ phones on one port, per-camera ISO recording into
// separate files, per-camera OS virtual camera channels on LanVidVideoBus_v1, and persistence of the
// slot / ISO / virtual-camera configuration in lanvid_video_config.json.
#include "mini_test.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "codec/video_encoder.hpp"
#include "common/clock.hpp"
#include "common/image.hpp"
#include "lanvid.hpp"
#include "net/packet.hpp"
#include "net/video_sender.hpp"
#include "video/iso_recorder.hpp"
#include "video/multicam_manager.hpp"
#include "video/video_bus.hpp"
#include "video/video_playout_buffer.hpp"

namespace fs = std::filesystem;

namespace {

std::string tmp_dir(const char* tag) {
    const auto d = fs::temp_directory_path() / (std::string("lanvid_") + tag + "_" + std::to_string(lv::now_us()));
    fs::create_directories(d);
    return d.string();
}

std::vector<uint8_t> read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

// Walks the top-level MP4/MOV boxes: ftyp, mdat (64-bit size patched on close) and moov must be present
// and cover the file exactly; returns the video sample count from the first stsz.
bool mp4_valid(const std::vector<uint8_t>& f, uint32_t& samples) {
    size_t pos = 0;
    bool ftyp = false, mdat = false, moov = false;
    samples = 0;
    while (pos + 8 <= f.size()) {
        uint64_t sz = be32(&f[pos]);
        const std::string type(reinterpret_cast<const char*>(&f[pos + 4]), 4);
        size_t hdr = 8;
        if (sz == 1) {
            if (pos + 16 > f.size()) return false;
            sz = (uint64_t(be32(&f[pos + 8])) << 32) | be32(&f[pos + 12]);
            hdr = 16;
        }
        if (sz < hdr || pos + sz > f.size()) return false;
        if (type == "ftyp") ftyp = true;
        if (type == "mdat") mdat = sz > 16;
        if (type == "moov") {
            moov = true;
            for (size_t k = pos + hdr; k + 20 <= pos + sz; ++k) {
                if (std::memcmp(&f[k], "stsz", 4) == 0) {
                    samples = be32(&f[k + 12]);
                    break;
                }
            }
        }
        pos += size_t(sz);
    }
    return ftyp && mdat && moov && pos == f.size();
}

bool mkv_valid(const std::vector<uint8_t>& f) {
    if (f.size() < 64 || be32(&f[0]) != 0x1A45DFA3u) return false;
    // Segment size must have been patched (not the "unknown size" placeholder)
    for (size_t k = 0; k + 12 < f.size() && k < 256; ++k) {
        if (be32(&f[k]) == 0x18538067u) {
            if (f[k + 4] != 0x01) return false;
            uint64_t sz = 0;
            for (int i = 0; i < 7; ++i) sz = (sz << 8) | f[k + 5 + i];
            return sz != 0x00FFFFFFFFFFFFFFull && k + 12 + sz == f.size();
        }
    }
    return false;
}

struct ColorCam {
    lanvid::Sender tx;
    uint8_t b, g, r;
};

}  // namespace

TEST(multicam_three_cameras_iso_recording_and_video_bus) {
    const auto probe = lv::create_video_encoder(lv::VideoCodecId::kH264, lv::VideoEncoderConfig{320, 240, 30.0, 2000, 30, true});
    const bool have_h264 = probe != nullptr;
    const std::string out_dir = tmp_dir("iso");
    const std::string bus_name = "LanVidVideoBusTest_" + std::to_string(lv::now_us() % 1000000);

    lv::MultiCamManager mgr;
    lv::MultiCamConfig cfg;
    cfg.bind_ip = "127.0.0.1";
    cfg.base_port = 0;  // ephemeral: all three phones send to the same port
    cfg.max_slots = 4;
    cfg.video_bus_name = bus_name;
    cfg.vcam_count = 4;
    REQUIRE(mgr.start(cfg));
    const uint16_t port = mgr.base_port();
    REQUIRE(port != 0);
    REQUIRE(mgr.video_bus_open());
    mgr.set_slot_label(0, "CAM 1 • Wide");
    mgr.set_slot_label(1, "CAM 2 • Close");
    mgr.set_slot_label(2, "CAM 3 • Stage");

    // Three "phones": each its own socket (own source port), each a distinct solid colour.
    const uint8_t colors[3][3] = {{40, 40, 220}, {40, 200, 40}, {220, 60, 40}};  // BGR: red, green, blue
    std::vector<std::unique_ptr<ColorCam>> cams;
    for (int c = 0; c < 3; ++c) {
        auto cam = std::make_unique<ColorCam>();
        cam->b = colors[c][0];
        cam->g = colors[c][1];
        cam->r = colors[c][2];
        auto sc = lanvid::Sender::default_config("127.0.0.1", port);
        sc.width = 320;
        sc.height = 240;
        sc.fps = 30.0;
        sc.codec = have_h264 ? LV_CODEC_H264 : LV_CODEC_LANVID_DCT;
        sc.bitrate_kbps = 2000;
        REQUIRE(cam->tx.start(sc).is_ok());
        cams.push_back(std::move(cam));
    }

    lv::IsoSessionConfig session;
    session.output_dir = out_dir;
    session.session_name = "UnitTest";
    session.container = lv::IsoContainer::kMp4;

    std::vector<uint8_t> frame(320 * 240 * 4);
    bool rec_started = false;
    const uint64_t t0 = lv::now_us();
    uint64_t next = t0;
    while (lv::now_us() - t0 < 3'500'000) {
        for (auto& cam : cams) {
            for (size_t p = 0; p < frame.size(); p += 4) {
                frame[p] = cam->b;
                frame[p + 1] = cam->g;
                frame[p + 2] = cam->r;
                frame[p + 3] = 255;
            }
            cam->tx.push_frame(frame.data(), 320, 240, 320 * 4, LV_PIXEL_FORMAT_BGRA8888);
        }
        if (!rec_started && lv::now_us() - t0 > 800'000) {
            REQUIRE(mgr.rec_start_all(session));  // REC ALL once all three are streaming
            rec_started = true;
        }
        next += 33'333;
        lv::sleep_until_us(next, [] {});
    }

    // 1) three independent slots, all streaming
    int streaming = 0;
    for (uint32_t i = 0; i < mgr.slot_count(); ++i) {
        const auto info = mgr.slot_info(i);
        if (info.streaming) ++streaming;
        if (i < 3) {
            CHECK(info.bound);
            CHECK(info.width == 320 && info.height == 240);
            CHECK(info.recording);
        }
    }
    CHECK(streaming == 3);

    // 2) each slot's frames are in its own LanVidVideoBus_v1 channel, never mixed: colour per channel
    lv::VideoBus reader;
    REQUIRE(reader.open(bus_name.c_str()));
    std::vector<uint8_t> px(lv::kVideoBusFrameBytes);
    int matched = 0;
    bool used[3] = {false, false, false};
    for (uint32_t i = 0; i < 3; ++i) {
        lv::VideoBus::FrameInfo fi;
        CHECK(reader.read_latest(i, px.data(), px.size(), fi));
        CHECK(fi.width == 320 && fi.height == 240 && fi.format == lv::VideoBusFormat::kBGRA);
        CHECK(std::string(fi.label).rfind("CAM " + std::to_string(i + 1), 0) == 0);
        // centre pixel -> which camera?
        const uint8_t* c = &px[(size_t(120) * fi.stride) + 160 * 4];
        for (int k = 0; k < 3; ++k) {
            if (std::abs(int(c[0]) - colors[k][0]) < 40 && std::abs(int(c[1]) - colors[k][1]) < 40 &&
                std::abs(int(c[2]) - colors[k][2]) < 40) {
                CHECK(!used[k]);  // a colour may appear in exactly one channel
                used[k] = true;
                ++matched;
                // the slot's preview must show the same camera as its bus channel
                lv::Image prev;
                uint64_t seq = 0;
                CHECK(mgr.latest_frame(i, prev, seq));
                const uint8_t* q = &prev.data[size_t(120) * prev.stride + 160 * 4];
                CHECK(std::abs(int(q[0]) - colors[k][0]) < 40 && std::abs(int(q[2]) - colors[k][2]) < 40);
            }
        }
    }
    CHECK(matched == 3);
    // slot 4 has no camera: the virtual device must fall back to the placeholder
    lv::VideoBus::FrameInfo idle;
    CHECK(!reader.read_latest(3, px.data(), px.size(), idle));
    CHECK(std::string(idle.label) == "CAM 4");

    // 3) per-camera ISO files, independent and correctly closed
    const std::string dir = mgr.session_dir();
    mgr.rec_stop_all();
    for (auto& cam : cams) cam->tx.stop();
    std::vector<std::string> files;
    for (const auto& e : fs::directory_iterator(dir)) files.push_back(e.path().filename().string());
    std::printf("    [multicam] port=%u slots streaming=%d bus matched=%d | session %s -> %zu files (h264=%d)\n",
                unsigned(port), streaming, matched, fs::path(dir).filename().string().c_str(), files.size(),
                int(have_h264));
    if (have_h264) {
        for (int c = 1; c <= 3; ++c) {
            std::string found;
            for (const auto& fn : files)
                if (fn.rfind("CAM" + std::to_string(c) + "_", 0) == 0) found = fn;
            CHECK(!found.empty());
            if (found.empty()) continue;
            const auto data = read_file(dir + "/" + found);
            uint32_t samples = 0;
            CHECK(mp4_valid(data, samples));
            CHECK(samples >= 30);  // >= ~1 s of video
            std::printf("      %s: %zu bytes, %u video samples\n", found.c_str(), data.size(), samples);
        }
        CHECK(files.size() == 3);
    }
    mgr.stop();
    std::error_code ec;
    fs::remove_all(out_dir, ec);
}

TEST(iso_recorder_mp4_mkv_mov_containers_close_cleanly) {
    auto enc = lv::create_video_encoder(lv::VideoCodecId::kH264, lv::VideoEncoderConfig{320, 240, 30.0, 1500, 15, true});
    if (!enc) {
        std::printf("    [iso] SKIPPED (no H.264 encoder on this build)\n");
        return;
    }
    const std::string dir = tmp_dir("iso_containers");
    const lv::IsoContainer kinds[3] = {lv::IsoContainer::kMp4, lv::IsoContainer::kMkv, lv::IsoContainer::kMov};
    lv::Image img;
    img.allocate(320, 240, lv::PixelOrder::kBGRA);
    for (auto kind : kinds) {
        lv::IsoRecorder rec;
        lv::IsoRecorderConfig rc;
        rc.path = dir + "/CAM1_Test." + lv::iso_container_extension(kind);
        rc.container = kind;
        rc.width = 320;
        rc.height = 240;
        rc.audio_channels = 2;
        rc.timecode_start_frame = 3600 * 30;  // 01:00:00:00
        REQUIRE(rec.open(rc));
        std::vector<int16_t> pcm(1600 * 2, 1000);
        for (int f = 0; f < 45; ++f) {
            for (size_t p = 0; p < img.data.size(); ++p) img.data[p] = uint8_t((p / 4 + f * 7) & 0xFF);
            lv::EncodedVideoPacket pkt;
            if (!enc->encode_image(img, pkt)) continue;
            CHECK(rec.write_video(pkt.data.data(), pkt.data.size(), pkt.is_keyframe, uint64_t(f) * 33333));
            CHECK(rec.write_audio(pcm.data(), 1600, uint64_t(f) * 33333));
        }
        CHECK(rec.close());
        const auto st = rec.stats();
        const auto data = read_file(rc.path);
        CHECK(st.video_frames >= 40);
        CHECK(data.size() == st.bytes_written || kind == lv::IsoContainer::kMkv);
        if (kind == lv::IsoContainer::kMkv) {
            CHECK(mkv_valid(data));
        } else {
            uint32_t samples = 0;
            CHECK(mp4_valid(data, samples));
            CHECK(samples == st.video_frames);
        }
        std::printf("    [iso %s] %llu frames, %zu bytes, timecode %s\n", lv::iso_container_extension(kind),
                    (unsigned long long)st.video_frames, data.size(), lv::iso_timecode_string(rc.timecode_start_frame, 30).c_str());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(video_bus_slots_isolated_and_placeholder) {
    const std::string name = "LanVidVideoBusIso_" + std::to_string(lv::now_us() % 1000000);
    lv::VideoBus host, reader;
    REQUIRE(host.open(name.c_str()));
    REQUIRE(reader.open(name.c_str()));
    std::vector<uint8_t> f(64 * 48 * 4), out(lv::kVideoBusFrameBytes);
    for (uint32_t s = 0; s < lv::kVideoBusSlots; ++s) {
        std::fill(f.begin(), f.end(), uint8_t(10 + s * 20));
        host.set_slot_info(s, (std::string("CAM ") + std::to_string(s + 1)).c_str(), "phone", true, false);
        CHECK(host.publish(s, lv::VideoBusFormat::kBGRA, 64, 48, f.data(), 0, lv::now_us()));
    }
    for (uint32_t s = 0; s < lv::kVideoBusSlots; ++s) {
        lv::VideoBus::FrameInfo fi;
        CHECK(reader.read_latest(s, out.data(), out.size(), fi));
        CHECK(fi.width == 64 && fi.height == 48 && out[0] == uint8_t(10 + s * 20) && out[64 * 48 * 4 - 1] == uint8_t(10 + s * 20));
    }
    // a disconnected camera reports "no fresh frame" -> placeholder card is rendered by the driver
    host.set_slot_info(1, "CAM 2", "phone", false, false);
    lv::VideoBus::FrameInfo fi;
    CHECK(!reader.read_latest(1, out.data(), out.size(), fi));
    std::vector<uint8_t> card(1280 * 720 * 4);
    lv::video_bus_render_placeholder_bgra(card.data(), 1280, 720, "LanVid Cam 2", "No Signal / Standby", 0);
    // lavender background, darker text pixels in the middle band
    CHECK(card[2] > 200 && card[0] == 255);
    int dark = 0;
    for (size_t y = 340; y < 380; ++y)
        for (size_t x = 300; x < 980; ++x) dark += card[(y * 1280 + x) * 4 + 2] < 150 ? 1 : 0;
    CHECK(dark > 200);
    CHECK(std::string(lv::video_bus_device_name(lv::kVideoBusProgramSlot)) == "LanVid Program Out");
    // 4K NV12 fits, 4K BGRA does not
    std::vector<uint8_t> big(3840 * 2160 * 3 / 2, 128);
    CHECK(host.publish(2, lv::VideoBusFormat::kNV12, 3840, 2160, big.data(), 0, 1));
    CHECK(!host.publish(2, lv::VideoBusFormat::kBGRA, 3840, 2160, big.data(), 0, 1));
}

// Remote phone control from LanVid Video (lens / focus / quality preset) over the Tally channel:
// packet round-trip, Studio -> Camera delivery, and de-duplication of the 3x redundant sends.
TEST(camera_remote_control_lens_focus_quality_roundtrip) {
    lv::CameraControlPayload in;
    in.camera_id = 7;
    in.revision = 42;
    in.lens = lv::kLensTele;
    in.focus_auto = 0;
    in.focus_pos = 733;
    in.quality = lv::kQuality4K;
    in.zoom_x100 = 250;
    uint8_t wire[lv::kCameraControlSize] = {};
    lv::write_camera_control(wire, in);
    lv::CameraControlPayload out;
    REQUIRE(lv::parse_camera_control(wire, sizeof(wire), out));
    CHECK(out.camera_id == 7 && out.revision == 42 && out.lens == lv::kLensTele && out.focus_auto == 0);
    CHECK(out.focus_pos == 733 && out.quality == lv::kQuality4K && out.zoom_x100 == 250);
    CHECK(!lv::parse_camera_control(wire, sizeof(wire) - 1, out));

    lv::TallyIntercomEngine studio, camera;
    REQUIRE(studio.start_studio(0, "127.0.0.1"));
    std::atomic<int> calls{0};
    std::atomic<int> last_lens{-1}, last_quality{-1}, last_focus{-1};
    camera.camera_set_control_callback([&](const lv::CameraControlPayload& c) {
        ++calls;
        last_lens = c.lens;
        last_quality = c.quality;
        last_focus = c.focus_pos;
    });
    REQUIRE(camera.start_camera("127.0.0.1", studio.bound_port(), 3, "CAM 3"));
    for (int i = 0; i < 100 && studio.studio_cameras().empty(); ++i) {
        camera.poll();
        studio.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(!studio.studio_cameras().empty());

    lv::CameraControlPayload ctl;
    ctl.lens = lv::kLensUltraWide;
    ctl.quality = lv::kQuality360p;
    ctl.focus_auto = 0;
    ctl.focus_pos = 120;
    REQUIRE(studio.studio_set_camera_control(3, ctl));
    for (int i = 0; i < 60 && calls.load() == 0; ++i) {
        studio.poll();
        camera.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    for (int i = 0; i < 20; ++i) {  // let the redundant copies arrive too
        studio.poll();
        camera.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(calls.load() == 1);  // 3x redundant packets -> one callback
    CHECK(last_lens.load() == lv::kLensUltraWide && last_quality.load() == lv::kQuality360p && last_focus.load() == 120);
    CHECK(camera.camera_last_control().lens == lv::kLensUltraWide);

    ctl.lens = lv::kLensFront;
    ctl.quality = lv::kQuality1080p;
    REQUIRE(studio.studio_set_camera_control(3, ctl));
    for (int i = 0; i < 60 && calls.load() < 2; ++i) {
        studio.poll();
        camera.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(calls.load() == 2 && last_lens.load() == lv::kLensFront && last_quality.load() == lv::kQuality1080p);
    CHECK(!studio.studio_set_camera_control(99, ctl));  // unknown camera
    camera.stop();
    studio.stop();
}

TEST(video_playout_buffer_fixed_delay_absorbs_wifi_jitter) {
    lv::VideoPlayoutConfig cfg{};
    cfg.fixed_delay_mode = true;
    cfg.target_delay_ms = 33;
    cfg.adaptive_max_ms = 200;
    cfg.idr_rate_limit_ms = 500;
    lv::VideoPlayoutBuffer buf(cfg);

    std::atomic<int> idr_requests{0};
    buf.set_idr_request_callback([&]() { idr_requests.fetch_add(1, std::memory_order_relaxed); });

    auto make_frame = [](uint8_t marker) {
        lv::Image img;
        img.allocate(16, 16, lv::PixelOrder::kBGRA);
        std::memset(img.data.data(), marker, img.data.size());
        return img;
    };

    // Simulate 20 jittered frames spaced 33.333 ms in media time with +0..18 ms Wi-Fi arrival jitter.
    const uint64_t base_us = 10'000'000ULL;
    const uint32_t jitter_offsets_ms[] = {0, 12, 4, 18, 2, 15, 7, 1, 14, 6};
    uint32_t next_push = 0;
    uint64_t out_seq = 0;
    lv::Image out;
    int released = 0;
    for (uint64_t step_ms = 0; step_ms <= 750; step_ms += 10) {
        const uint64_t sim_us = base_us + step_ms * 1000ULL;
        while (next_push < 20) {
            const uint32_t media_ts = 1'000'000u + next_push * 33333u;
            const uint64_t arrival_us =
                base_us + uint64_t(next_push) * 33333ULL + uint64_t(jitter_offsets_ms[next_push % 10]) * 1000ULL;
            if (arrival_us > sim_us) break;
            buf.push_frame(make_frame(uint8_t(10 + next_push)), next_push + 1, media_ts, arrival_us,
                           (next_push % 10 == 0), false);
            ++next_push;
        }
        if (buf.poll_frame(sim_us, out, out_seq)) {
            ++released;
        }
    }
    CHECK(released >= 18);

    // Delayed frame gap -> Frame Hold keeps last clean image without changing out_seq.
    const uint64_t prev_seq = out_seq;
    const uint8_t prev_px = out.data[0];
    CHECK(!buf.poll_frame(base_us + 800'000ULL, out, out_seq));
    CHECK(out_seq == prev_seq);
    CHECK(out.data[0] == prev_px);

    // Push 5 corrupt P-frames 100 ms apart -> dropped cleanly, IDR requests rate-limited (<= 1 / 500 ms).
    for (int k = 0; k < 5; ++k) {
        const uint64_t t_us = base_us + 900'000ULL + uint64_t(k) * 100'000ULL;
        buf.push_frame(make_frame(0xEE), 100u + uint32_t(k), uint32_t(900'000u + k * 100'000u), t_us, false, true);
    }
    auto st = buf.stats();
    CHECK(st.fixed_mode);
    CHECK(st.target_delay_ms == 33);
    CHECK(st.frames_dropped_corrupt == 5);
    CHECK(idr_requests.load() >= 1 && idr_requests.load() <= 2);

    // Adaptive Wi-Fi mode clamps delay cleanly within [33, 200] ms.
    buf.set_delay(40, false);
    st = buf.stats();
    CHECK(!st.fixed_mode);
    CHECK(st.target_delay_ms == 40);
    CHECK(st.effective_delay_ms >= 33.0 && st.effective_delay_ms <= 200.0);
}

TEST(video_config_sync_bidirectional_and_camera_badge_roundtrip) {
    // 1. Wire serialization roundtrip (64 bytes)
    lv::VideoConfigSyncPayload tx{};
    tx.config_revision = 42;
    tx.origin_id = 0x12345678u;
    tx.camera_id = 7;
    tx.assigned_cam_number = 3;
    tx.resolution_preset = lv::kQuality4K;
    tx.target_fps = 50;
    tx.codec = uint8_t(lv::VideoCodecId::kH265);
    tx.bitrate_kbps = 65000;
    tx.video_delay_ms = 50;
    tx.fixed_delay_mode = 1;
    tx.camera_lens = lv::kLensTele;
    tx.flags = lv::kVideoConfigFlagHasBadgeColor;
    tx.badge_accent_rgba[0] = 139;
    tx.badge_accent_rgba[1] = 92;
    tx.badge_accent_rgba[2] = 246;
    tx.badge_accent_rgba[3] = 255;
    std::snprintf(tx.assigned_cam_tag, sizeof(tx.assigned_cam_tag), "CAM 3");

    uint8_t wire[lv::kVideoConfigSyncSize]{};
    lv::write_video_config_sync(wire, tx);
    lv::VideoConfigSyncPayload rx{};
    REQUIRE(lv::parse_video_config_sync(wire, sizeof(wire), rx));
    CHECK(rx.config_revision == 42);
    CHECK(rx.origin_id == 0x12345678u);
    CHECK(rx.camera_id == 7);
    CHECK(rx.assigned_cam_number == 3);
    CHECK(rx.resolution_preset == lv::kQuality4K);
    CHECK(rx.target_fps == 50);
    CHECK(rx.codec == uint8_t(lv::VideoCodecId::kH265));
    CHECK(rx.bitrate_kbps == 65000);
    CHECK(rx.video_delay_ms == 50);
    CHECK(rx.fixed_delay_mode == 1);
    CHECK(rx.camera_lens == lv::kLensTele);
    CHECK(rx.badge_accent_rgba[0] == 139 && rx.badge_accent_rgba[2] == 246);
    CHECK(std::string(rx.assigned_cam_tag) == "CAM 3");

    // 2. Live bidirectional sync between Studio and Phone + Echo Guard
    lv::TallyIntercomEngine studio;
    lv::TallyIntercomEngine phone;
    REQUIRE(studio.start_studio(0, "127.0.0.1"));
    const uint16_t port = studio.bound_port();
    REQUIRE(port != 0);

    std::atomic<int> phone_rx_count{0};
    std::atomic<int> idr_count{0};
    lv::VideoConfigSyncPayload phone_last{};
    phone.set_video_config_sync_callback([&](const lv::VideoConfigSyncPayload& p) {
        if ((p.flags & lv::kVideoConfigFlagRequestIdr) != 0) {
            idr_count.fetch_add(1);
            return;
        }
        phone_last = p;
        phone_rx_count.fetch_add(1);
    });

    std::atomic<int> studio_rx_count{0};
    lv::VideoConfigSyncPayload studio_last{};
    studio.set_video_config_sync_callback([&](const lv::VideoConfigSyncPayload& p) {
        studio_last = p;
        studio_rx_count.fetch_add(1);
    });

    REQUIRE(phone.start_camera("127.0.0.1", port, 7, "Pixel 9 Pro"));
    for (int i = 0; i < 60 && studio.studio_cameras().empty(); ++i) {
        phone.poll();
        studio.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    REQUIRE(!studio.studio_cameras().empty());

    // Studio assigns CAM 4 + 35 Mbps + 33 ms Fixed delay -> Phone receives once (3x redundant deduped)
    lv::VideoConfigSyncPayload assign{};
    assign.config_revision = 10;
    assign.origin_id = studio.origin_id();
    assign.camera_id = 7;
    assign.assigned_cam_number = 4;
    assign.resolution_preset = lv::kQuality1080p;
    assign.target_fps = 60;
    assign.codec = uint8_t(lv::VideoCodecId::kH264);
    assign.bitrate_kbps = 35000;
    assign.video_delay_ms = 33;
    assign.fixed_delay_mode = 1;
    assign.camera_lens = lv::kLensWide;
    std::snprintf(assign.assigned_cam_tag, sizeof(assign.assigned_cam_tag), "CAM 4");
    REQUIRE(studio.send_video_config_sync(7, assign));

    for (int i = 0; i < 50 && phone_rx_count.load() == 0; ++i) {
        studio.poll();
        phone.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(phone_rx_count.load() == 1);
    CHECK(phone_last.assigned_cam_number == 4);
    CHECK(std::string(phone_last.assigned_cam_tag) == "CAM 4");
    CHECK(phone_last.bitrate_kbps == 35000);

    // Phone sends local lens/fps update back to Studio -> Studio updates camera entry
    lv::VideoConfigSyncPayload from_phone = assign;
    from_phone.config_revision = 11;
    from_phone.origin_id = phone.origin_id();
    from_phone.flags = lv::kVideoConfigFlagFromCamera;
    from_phone.target_fps = 50;
    from_phone.camera_lens = lv::kLensUltraWide;
    REQUIRE(phone.send_video_config_sync(7, from_phone));
    for (int i = 0; i < 50 && studio_rx_count.load() == 0; ++i) {
        phone.poll();
        studio.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(studio_rx_count.load() == 1);
    CHECK(studio_last.target_fps == 50);
    CHECK(studio_last.camera_lens == lv::kLensUltraWide);

    // Studio requests immediate IDR keyframe -> Phone callback sees kVideoConfigFlagRequestIdr once
    // (3x redundant packets deduped) and MUST NOT clobber phone's stored VideoConfigSync!
    REQUIRE(studio.studio_request_keyframe(7));
    for (int i = 0; i < 40; ++i) {
        studio.poll();
        phone.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(idr_count.load() == 1);
    CHECK(phone_rx_count.load() == 1);
    CHECK(phone.last_video_config_sync().target_fps == 50);
    CHECK(phone.last_video_config_sync().camera_lens == lv::kLensUltraWide);

    phone.stop();
    studio.stop();
}

TEST(video_playout_buffer_pooled_copy_and_multicam_direct_bgra) {
    // 1. Verify push_frame_copy() recycles pooled buffers cleanly across 90 frames @ 60 fps
    //    with 100 ms fixed delay and +/-15 ms Wi-Fi arrival jitter (zero drops, smooth output).
    lv::VideoPlayoutConfig cfg{};
    cfg.fixed_delay_mode = true;
    cfg.target_delay_ms = 100;
    lv::VideoPlayoutBuffer buf(cfg);

    lv::Image src;
    src.allocate(64, 36, lv::PixelOrder::kBGRA);

    const uint64_t base_us = 5'000'000ull;
    const uint32_t jitter_ms[] = {0, 14, 3, 15, 7, 1, 12, 5, 11, 2};
    uint32_t next_push = 0;
    uint64_t out_seq = 0;
    std::shared_ptr<const lv::Image> held;
    int released = 0;
    for (uint64_t step_ms = 0; step_ms <= 1700; step_ms += 4) {
        const uint64_t sim_us = base_us + step_ms * 1000ull;
        while (next_push < 90) {
            const uint32_t media_ts = 2'000'000u + next_push * 16667u;
            const uint64_t arrival_us =
                base_us + uint64_t(next_push) * 16667ull + uint64_t(jitter_ms[next_push % 10]) * 1000ull;
            if (arrival_us > sim_us) break;
            std::memset(src.data.data(), int(20 + (next_push & 0x7F)), src.data.size());
            buf.push_frame_copy(src, next_push + 1, media_ts, arrival_us, (next_push % 30 == 0), false);
            ++next_push;
        }
        if (buf.poll_frame_shared(sim_us, held, out_seq) && held && held->width == 64) {
            ++released;
        }
    }
    const auto st = buf.stats();
    CHECK(released >= 88);
    CHECK(st.frames_dropped_late == 0);
    CHECK(st.frames_dropped_corrupt == 0);

    // 2. Verify MultiCamManager::copy_latest_frame_bgra() zero-alloc direct copy API
    lv::MultiCamManager mgr;
    lv::MultiCamConfig mcfg;
    mcfg.bind_ip = "127.0.0.1";
    mcfg.base_port = 0;
    mcfg.max_slots = 2;
    mcfg.publish_video_bus = false;
    mcfg.video_delay_ms = 10;
    mcfg.video_fixed_delay = true;
    REQUIRE(mgr.start(mcfg));

    lv::SenderConfig sc;
    sc.dest_ip = "127.0.0.1";
    sc.dest_port = mgr.base_port();
    sc.codec = lv::VideoCodecId::kLanVidDct;
    sc.fec_group_size = 0;
    sc.threads = 1;
    lv::UdpSender tx(sc);
    REQUIRE(tx.init());

    lv::Image frame;
    frame.allocate(64, 48, lv::PixelOrder::kBGRA);
    std::memset(frame.data.data(), 0x5A, frame.data.size());
    lv::CodecParams cp;
    cp.width = 64;
    cp.height = 48;
    cp.quality = 85;
    cp.slice_height = 16;

    for (uint32_t f = 1; f <= 5; ++f) {
        tx.send_frame(frame, cp, f, f * 16667u);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    uint64_t seq = 0;
    int w = 0, h = 0;
    // Buffer too small -> returns -1 and populates w/h without advancing seq
    uint8_t tiny[16]{};
    int rc = 0;
    for (int tries = 0; tries < 40 && rc == 0; ++tries) {
        rc = mgr.copy_latest_frame_bgra(0, tiny, sizeof(tiny), w, h, seq);
        if (rc == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(rc == -1);
    CHECK(w == 64 && h == 48);
    CHECK(seq == 0);

    // Adequately sized buffer -> returns 1 and advances seq; immediate re-call returns 0
    std::vector<uint8_t> dst(size_t(w) * size_t(h) * 4u);
    CHECK(mgr.copy_latest_frame_bgra(0, dst.data(), dst.size(), w, h, seq) == 1);
    CHECK(seq > 0);
    CHECK(mgr.copy_latest_frame_bgra(0, dst.data(), dst.size(), w, h, seq) == 0);
    mgr.stop();
}

// iOS cameras send their microphone as Float32 mono, Android as PCM16: both must reach the slot's audio output and meter.
TEST(multicam_float32_microphone_reaches_slot_audio) {
    lv::MultiCamManager mgr;
    lv::MultiCamConfig cfg;
    cfg.bind_ip = "127.0.0.1";
    cfg.base_port = 0;
    cfg.max_slots = 2;
    REQUIRE(mgr.start(cfg));
    auto sc = lanvid::Sender::default_config("127.0.0.1", mgr.base_port());
    sc.width = 320;
    sc.height = 240;
    sc.codec = LV_CODEC_LANVID_DCT;
    lanvid::Sender tx;
    REQUIRE(tx.start(sc).is_ok());

    const std::vector<float> tone(480, 0.5f);
    std::vector<int16_t> pcm(240 * 2);
    int popped = 0, loud = 0;
    for (int i = 0; i < 100; ++i) {
        CHECK(tx.push_audio(tone.data(), int(tone.size()), 48000, 1, LV_AUDIO_FORMAT_F32).is_ok());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        while (mgr.pop_slot_audio_pcm16(0, pcm.data(), 240) > 0) {
            ++popped;
            if (pcm[100] > 16000 && pcm[100] < 16800) ++loud;
        }
    }
    CHECK(popped > 20);
    CHECK(loud > 20);
    const float peak = mgr.slot_info(0).audio_peak_dbfs;
    CHECK(peak > -7.0f && peak < -5.0f);
    tx.stop();
    mgr.stop();
}
