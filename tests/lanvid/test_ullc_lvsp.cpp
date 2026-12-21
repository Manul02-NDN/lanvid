#include "mini_test.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

#include "lanvid/lanvid_sdk.h"
#include "net/ullc_lvsp_control.hpp"

TEST(ullc_lvsp_stream_id_and_mdns_txt_parser) {
    const uint16_t sid1 = lv_ullc_stream_id_from_uuid("9f4a8b12-40c1-4e77-92d0-pixel8pro001");
    const uint16_t sid2 = lv_ullc_stream_id_from_uuid("9f4a8b12-40c1-4e77-92d0-pixel8pro001");
    const uint16_t sid3 = lv_ullc_stream_id_from_uuid("3a71c904-88b2-41f0-a511-galaxys21002");
    CHECK(sid1 >= 1u);
    CHECK(sid1 == sid2);
    CHECK(sid1 != sid3);
    CHECK(lv_ullc_stream_id_from_uuid("") >= 1u);

    // Synthesize RFC 6762/6763 DNS-SD response for `Cam1._lanvid._tcp.local.` with TXT + SRV + A
    std::vector<uint8_t> pkt = {
        0x00, 0x00, 0x84, 0x00, // Standard mDNS authoritative response
        0x00, 0x00, 0x00, 0x03, // ANCOUNT = 3 (TXT + SRV + A)
        0x00, 0x00, 0x00, 0x00
    };
    auto append_name = [&](const std::vector<std::string>& labels) {
        for (const auto& l : labels) {
            pkt.push_back(static_cast<uint8_t>(l.size()));
            pkt.insert(pkt.end(), l.begin(), l.end());
        }
        pkt.push_back(0u);
    };
    auto append_u16_be = [&](uint16_t v) {
        pkt.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        pkt.push_back(static_cast<uint8_t>(v & 0xFFu));
    };
    auto append_u32_be = [&](uint32_t v) {
        pkt.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
        pkt.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
        pkt.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        pkt.push_back(static_cast<uint8_t>(v & 0xFFu));
    };

    // RR 1: TXT
    append_name({"Cam1", "_lanvid", "_tcp", "local"});
    append_u16_be(16u); // TXT
    append_u16_be(1u);
    append_u32_be(120u);
    const std::vector<std::string> kvs = {
        "uuid=9f4a8b12-40c1-4e77-92d0-pixel8pro001",
        "name=Pixel 8 Pro",
        "codecs=ullc12.2,hevc,h264",
        "lvsp=5029",
        "os=android"
    };
    std::vector<uint8_t> txt_rdata;
    for (const auto& kv : kvs) {
        txt_rdata.push_back(static_cast<uint8_t>(kv.size()));
        txt_rdata.insert(txt_rdata.end(), kv.begin(), kv.end());
    }
    append_u16_be(static_cast<uint16_t>(txt_rdata.size()));
    pkt.insert(pkt.end(), txt_rdata.begin(), txt_rdata.end());

    // RR 2: SRV
    append_name({"Cam1", "_lanvid", "_tcp", "local"});
    append_u16_be(33u); // SRV
    append_u16_be(1u);
    append_u32_be(120u);
    append_u16_be(6u + 12u);
    append_u16_be(0u);
    append_u16_be(0u);
    append_u16_be(5029u);
    append_name({"cam1", "local"}); // 1+4 + 1+5 + 1 = 12 bytes

    // RR 3: A (10.20.30.40)
    append_name({"cam1", "local"});
    append_u16_be(1u); // A
    append_u16_be(1u);
    append_u32_be(120u);
    append_u16_be(4u);
    pkt.insert(pkt.end(), {10u, 20u, 30u, 40u});

    LV_DiscoveredCamera cam{};
    REQUIRE(lv::parse_mdns_lanvid_response(pkt.data(), pkt.size(), "127.0.0.1", cam));
    CHECK(std::strcmp(cam.uuid, "9f4a8b12-40c1-4e77-92d0-pixel8pro001") == 0);
    CHECK(std::strcmp(cam.name, "Pixel 8 Pro") == 0);
    CHECK(std::strcmp(cam.os, "android") == 0);
    CHECK(std::strcmp(cam.ip, "10.20.30.40") == 0);
    CHECK(cam.lvsp_port == 5029u);
    CHECK(cam.supports_ullc == 1u);
    CHECK(cam.stream_id == sid1);

    // Android 16 style multicast mDNS response:
    // A-record precedes SRV, NSEC records interspersed, plus dual-interface cellular CGNAT (100.80.178.12 rmnet)
    // must never override the LAN Wi-Fi IPv4 (10.20.30.42).
    static const uint8_t kAndroid16Mdns[] = {
        0x00,0x00,0x84,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x06,0x07,'_','l','a','n','v','i','d',
        0x04,'_','t','c','p',0x05,'l','o','c','a','l',0x00,0x00,0x0c,0x00,0x01,0x00,0x00,0x11,0x94,
        0x00,0x15,0x12,'P','i','x','e','l',' ','8',' ','P','r','o',' ','(','9','f','4','a',')',0xc0,
        0x0c,0x10,'A','n','d','r','o','i','d','_','T','E','S','T','0','0','0','1',0xc0,0x19,0x00,0x2f,
        0x80,0x01,0x00,0x00,0x00,0x78,0x00,0x08,0xc0,0x3f,0x00,0x04,0x40,0x00,0x00,0x08,0xc0,0x3f,
        0x00,0x01,0x80,0x01,0x00,0x00,0x00,0x78,0x00,0x04,100,80,178,12,0xc0,0x2a,0x00,0x21,
        0x80,0x01,0x00,0x00,0x00,0x78,0x00,0x08,0x00,0x00,0x00,0x00,0x13,0xa5,0xc0,0x3f,0xc0,0x2a,
        0x00,0x2f,0x80,0x01,0x00,0x00,0x00,0x78,0x00,0x09,0xc0,0x2a,0x00,0x05,0x00,0x00,0x80,0x00,
        0x40,0xc0,0x2a,0x00,0x10,0x80,0x01,0x00,0x00,0x11,0x94,0x00,0x6a,0x19,'c','o','d','e','c',
        's','=','u','l','l','c','1','2','.','2',',','h','e','v','c',',','h','2','6','4',0x0a,'o','s',
        '=','a','n','d','r','o','i','d',0x09,'l','v','s','p','=','5','0','2','9',0x10,'n','a','m','e',
        '=','P','i','x','e','l',' ','8',' ','P','r','o',0x29,'u','u','i','d','=','9','f','4','a','8',
        'b','1','2','-','4','0','c','1','-','4','e','7','7','-','9','2','d','0','-','p','i','x','e',
        'l','8','p','r','o','0','0','1',0xc0,0x3f,0x00,0x1c,0x80,0x01,0x00,0x00,0x00,0x78,0x00,0x10,
        0xfe,0x80,0x00,0x00,0x00,0x00,0x00,0x00,0x02,0x00,0x5e,0xff,0xfe,0x00,0x53,0x01
    };
    LV_DiscoveredCamera p8_cam{};
    REQUIRE(lv::parse_mdns_lanvid_response(kAndroid16Mdns, sizeof(kAndroid16Mdns), "10.20.30.42", p8_cam));
    CHECK(std::strcmp(p8_cam.ip, "10.20.30.42") == 0);
    CHECK(std::strcmp(p8_cam.name, "Pixel 8 Pro") == 0);
    CHECK(std::strcmp(p8_cam.os, "android") == 0);
    CHECK(p8_cam.lvsp_port == 5029u);
    CHECK(p8_cam.supports_ullc == 1u);
}

TEST(ullc_lvsp_tcp_start_reconfig_epoch_stop_and_discovery) {
    struct CamCtx {
        std::atomic<int>      starts{0};
        std::atomic<int>      reconfigs{0};
        std::atomic<int>      stops{0};
        std::atomic<int>      cam_ctrls{0};
        std::atomic<uint32_t> last_kbps{0};
        std::atomic<uint32_t> last_w{0};
        std::atomic<uint8_t>  last_lens{255};
        std::atomic<uint16_t> last_zoom{0};
        std::atomic<int16_t>  last_ev{-32768};
        std::atomic<uint8_t>  last_af{0};
        std::string           got_rx_ip;
    } ctx;

    LvUllcCamServerHandle* srv = lv_ullc_cam_server_create(
        "9f4a8b12-40c1-4e77-92d0-pixel8pro001",
        "Pixel 8 Pro Test",
        "ullc12.2,hevc,h264",
        5035u);
    REQUIRE(srv != nullptr);
    const uint16_t cam_port = lv_ullc_cam_server_port(srv);
    CHECK(cam_port >= 5035u);

    lv_ullc_cam_server_set_callbacks(
        srv,
        [](const LV_UllcStartCmd* cmd, LV_UllcStartAck* out_ack, void* ud) -> int {
            auto* c = static_cast<CamCtx*>(ud);
            c->got_rx_ip = cmd->rx_ipv4;
            c->last_kbps.store(cmd->on_air_kbps);
            c->last_w.store(cmd->width);
            c->starts.fetch_add(1);
            out_ack->canonical_ctrl_port = 54321u;
            out_ack->epoch_id            = 1u;
            out_ack->sensor_fps_x10      = 600u;
            out_ack->t_hal_p50_us        = 42860u;
            return 0;
        },
        [](const LV_UllcReconfigCmd* cmd, void* ud) {
            auto* c = static_cast<CamCtx*>(ud);
            c->last_kbps.store(cmd->on_air_kbps);
            c->last_w.store(cmd->width);
            c->reconfigs.fetch_add(1);
        },
        [](const LV_UllcStopCmd*, void* ud) {
            auto* c = static_cast<CamCtx*>(ud);
            c->stops.fetch_add(1);
        },
        &ctx);

    lv_ullc_cam_server_set_camera_ctrl_callback(
        srv,
        [](const LV_UllcCameraCtrlCmd* cmd, void* ud) {
            auto* c = static_cast<CamCtx*>(ud);
            c->last_lens.store(cmd->lens);
            c->last_zoom.store(cmd->zoom_x100);
            c->last_ev.store(cmd->ev_x10);
            c->last_af.store(cmd->af_mode);
            c->cam_ctrls.fetch_add(1);
        },
        &ctx);

    // 1) Discovery & manual IP query
    LV_DiscoveredCamera qcam{};
    REQUIRE(lv_camera_query_ip("127.0.0.1", cam_port, &qcam, 500) == LV_OK);
    CHECK(std::strcmp(qcam.name, "Pixel 8 Pro Test") == 0);
    CHECK(qcam.supports_ullc == 1u);
#if defined(__APPLE__)
    const char* host_os = "macos";
#elif defined(_WIN32)
    const char* host_os = "windows";
#else
    const char* host_os = "linux";
#endif
    CHECK(std::strcmp(qcam.os, host_os) == 0);

    LV_DiscoveredCamera dcams[8]{};
    const int dcnt = lv_camera_discover(120, dcams, 8);
    CHECK(dcnt >= 1);
    bool udp_os_ok = false;
    for (int i = 0; i < dcnt; ++i) {
        if (std::strcmp(dcams[i].name, "Pixel 8 Pro Test") == 0) {
            udp_os_ok = (std::strcmp(dcams[i].os, host_os) == 0);
        }
    }
    CHECK(udp_os_ok);

    // 2) Multi-NIC safe getsockname() TCP connect + LVSP_ULLC_START
    LvUllcPcClientHandle* cli = lv_ullc_pc_client_create();
    REQUIRE(cli != nullptr);
    char routed_ip[48]{};
    REQUIRE(lv_ullc_pc_client_connect_and_get_routed_ip(cli, "127.0.0.1", cam_port, routed_ip, sizeof(routed_ip), 500) == LV_OK);
    CHECK(std::strcmp(routed_ip, "127.0.0.1") == 0);

    LV_UllcStartCmd scmd{};
    scmd.stream_id          = qcam.stream_id;
    scmd.rx_udp_port        = 51220u;
    scmd.rx_audio_port      = 5006u;
    scmd.rx_intercom_port   = 5022u;
    scmd.width              = 1920u;
    scmd.height             = 1080u;
    scmd.fps                = 60u;
    scmd.on_air_kbps        = 35000u;
    scmd.preview_kbps       = 12000u;
    scmd.initial_tally      = 2u;
    scmd.auto_tally_bitrate = 1u;

    LV_UllcStartAck ack{};
    REQUIRE(lv_ullc_pc_client_send_start(cli, &scmd, &ack, 500) == LV_OK);
    CHECK(ack.canonical_ctrl_port == 54321u);
    CHECK(ack.t_hal_p50_us == 42860u);
    CHECK(ctx.starts.load() == 1);
    CHECK(ctx.got_rx_ip == "127.0.0.1");

    // 3) Hot LVSP_ULLC_RECONFIG (switch 1080p -> 720p @ 50 Mbps)
    LV_UllcReconfigCmd rcmd{};
    rcmd.stream_id          = qcam.stream_id;
    rcmd.auto_tally_bitrate = 1u;
    rcmd.on_air_kbps        = 50000u;
    rcmd.preview_kbps       = 12000u;
    rcmd.width              = 1280u;
    rcmd.height             = 720u;
    rcmd.fps                = 60u;
    REQUIRE(lv_ullc_pc_client_send_reconfig(cli, &rcmd) == LV_OK);
    for (int w = 0; w < 40 && ctx.reconfigs.load() == 0; ++w) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(ctx.reconfigs.load() == 1);
    CHECK(ctx.last_w.load() == 1280u);
    CHECK(ctx.last_kbps.load() == 50000u);

    // 4) Camera -> PC LVSP_ULLC_EPOCH_INFO (lens switch + tx_frames_sent firewall telemetry)
    LV_UllcEpochInfo ep{};
    ep.stream_id      = qcam.stream_id;
    ep.epoch_id       = 2u;
    ep.thermal_level  = 3u;
    ep.width          = 1280u;
    ep.height         = 720u;
    ep.fx_q4          = 1400u * 16u;
    ep.fy_q4          = 1400u * 16u;
    ep.sensor_fps_x10 = 600u;
    ep.t_hal_p50_us   = 42500u;
    ep.tx_frames_sent = 128ull;
    CHECK(lv_ullc_cam_server_broadcast_epoch_info(srv, &ep) >= 1);

    LV_UllcEpochInfo rx_ep{};
    bool got_ep = false;
    for (int w = 0; w < 40; ++w) {
        if (lv_ullc_pc_client_poll_epoch_info(cli, &rx_ep) > 0) {
            got_ep = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(got_ep);
    CHECK(rx_ep.epoch_id == 2u);
    CHECK(rx_ep.thermal_level == 3u);
    CHECK(rx_ep.tx_frames_sent == 128ull);

    // 4b) Studio -> Camera remote camera control (persistent Primary socket + concurrent stateless Secondary direct)
    LV_UllcCameraCtrlCmd ccmd1{};
    lv_ullc_camera_ctrl_init(&ccmd1);
    ccmd1.stream_id = qcam.stream_id;
    ccmd1.lens      = LV_ULLC_CAM_LENS_TELE;
    ccmd1.zoom_x100 = 500u;
    ccmd1.ev_x10    = -10;
    ccmd1.af_mode   = LV_ULLC_CAM_AF_LOCK;
    ccmd1.ctrl_seq  = 1u;
    REQUIRE(lv_ullc_pc_client_send_camera_ctrl(cli, &ccmd1) == LV_OK);
    for (int w = 0; w < 40 && ctx.cam_ctrls.load() < 1; ++w) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(ctx.cam_ctrls.load() == 1);
    CHECK(ctx.last_lens.load() == LV_ULLC_CAM_LENS_TELE);
    CHECK(ctx.last_zoom.load() == 500u);
    CHECK(ctx.last_ev.load() == -10);
    CHECK(ctx.last_af.load() == LV_ULLC_CAM_AF_LOCK);

    LV_UllcCameraCtrlCmd ccmd2{};
    lv_ullc_camera_ctrl_init(&ccmd2);
    ccmd2.stream_id = qcam.stream_id;
    ccmd2.lens      = LV_ULLC_CAM_LENS_ULTRAWIDE;
    ccmd2.zoom_x100 = 50u;
    ccmd2.ev_x10    = 15;
    ccmd2.af_mode   = LV_ULLC_CAM_AF_AUTO;
    ccmd2.ctrl_seq  = 2u;
    REQUIRE(lv_ullc_pc_client_send_camera_ctrl_direct("127.0.0.1", cam_port, &ccmd2, 500) == LV_OK);
    for (int w = 0; w < 40 && ctx.cam_ctrls.load() < 2; ++w) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(ctx.cam_ctrls.load() == 2);
    CHECK(ctx.last_lens.load() == LV_ULLC_CAM_LENS_ULTRAWIDE);
    CHECK(ctx.last_zoom.load() == 50u);
    CHECK(ctx.last_ev.load() == 15);
    CHECK(ctx.last_af.load() == LV_ULLC_CAM_AF_AUTO);

    lv_ullc_pc_client_destroy(cli);

    // 5) Stateless last-consumer LVSP_ULLC_STOP (works even after Primary failover!)
    LV_UllcStopCmd stop_cmd{qcam.stream_id, 0u};
    REQUIRE(lv_ullc_pc_client_send_stop_direct("127.0.0.1", cam_port, &stop_cmd, 500) == LV_OK);
    for (int w = 0; w < 40 && ctx.stops.load() == 0; ++w) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(ctx.stops.load() == 1);

    lv_ullc_cam_server_destroy(srv);
}

TEST(ullc_lvsp_9_simultaneous_cameras_discovery_mux) {
    static constexpr int kNumCams = 9;
    std::vector<LvUllcCamServerHandle*> srvs(kNumCams, nullptr);
    std::vector<std::string> uuids(kNumCams);
    std::vector<std::string> names(kNumCams);
    std::vector<uint16_t> ports(kNumCams, 0u);

    for (int i = 0; i < kNumCams; ++i) {
        uuids[i] = "9cam-sender-test-uuid-slot-0" + std::to_string(i + 1);
        names[i] = "Studio Physical Cam " + std::to_string(i + 1);
        srvs[i]  = lv_ullc_cam_server_create(uuids[i].c_str(), names[i].c_str(),
                                             "ullc12.2,hevc,h264", static_cast<uint16_t>(5029 + i));
        REQUIRE(srvs[i] != nullptr);
        ports[i] = lv_ullc_cam_server_port(srvs[i]);
        CHECK(ports[i] >= 5029u);
        for (int j = 0; j < i; ++j) {
            CHECK(ports[i] != ports[j]);
        }
    }

    LV_DiscoveredCamera found[16]{};
    const int n = lv_camera_discover(180, found, 16);
    CHECK(n >= kNumCams);

    int matched = 0;
    for (int i = 0; i < kNumCams; ++i) {
        bool hit = false;
        for (int k = 0; k < n; ++k) {
            if (std::strcmp(found[k].uuid, uuids[i].c_str()) == 0) {
                CHECK(found[k].lvsp_port == ports[i]);
                CHECK(std::strcmp(found[k].name, names[i].c_str()) == 0);
                CHECK(found[k].supports_ullc == 1u);
                hit = true;
                break;
            }
        }
        if (hit) ++matched;
    }
    CHECK(matched == kNumCams);

    for (int i = 0; i < kNumCams; ++i) {
        lv_ullc_cam_server_destroy(srvs[i]);
    }
}

TEST(ullc_lvsp_color_ctrl_v2_and_hdmi_fallback) {
    struct ColorCtx {
        LvUllcCamServerHandle* srv = nullptr;
        std::atomic<int>       calls{0};
        std::atomic<int16_t>   ev_x100{0};
        std::atomic<uint16_t>  wb_k{5600u};
        std::atomic<int16_t>   wb_tint{0};
        std::atomic<uint8_t>   wb_mode{0u};
        std::atomic<uint8_t>   role{0u};
        std::atomic<uint32_t>  seq{0u};
    } ctx;

    LvUllcCamServerHandle* srv = lv_ullc_cam_server_create(
        "auto-match-color-ctrl-v2-uuid",
        "Pixel 8 Pro ColorMatch",
        "ullc12.2,hevc,h264",
        5048u);
    REQUIRE(srv != nullptr);
    ctx.srv = srv;
    const uint16_t port = lv_ullc_cam_server_port(srv);

    LV_UllcPhysColorTelemetry init_st{};
    lv_ullc_phys_color_telemetry_init(&init_st);
    init_st.phys_caps_mask    = LV_CAM_PHYS_CAP_REPORTED | LV_CAM_PHYS_CAP_EV | LV_CAM_PHYS_CAP_AE_LOCK |
                                LV_CAM_PHYS_CAP_WB_KELVIN | LV_CAM_PHYS_CAP_WB_LOCK;
    init_st.min_ev_x100       = -200;
    init_st.max_ev_x100       = 200;
    init_st.applied_ev_x100   = 0;
    init_st.applied_wb_kelvin = 5500u;
    init_st.antibanding_50hz  = 1u;
    CHECK(lv_ullc_cam_server_update_phys_color_state(srv, &init_st, 0) == 0);

    lv_ullc_cam_server_set_color_ctrl_callback(
        srv,
        [](const LV_UllcCameraColorCtrlCmd* cmd, void* ud) {
            auto* c = static_cast<ColorCtx*>(ud);
            if (cmd->studio_match_role <= LV_STUDIO_MATCH_ROLE_SLAVE) c->role.store(cmd->studio_match_role);
            if (cmd->ev_x100 != LV_ULLC_COLOR_EV_UNCHANGED) c->ev_x100.store(cmd->ev_x100);
            if (cmd->wb_mode != LV_ULLC_WB_UNCHANGED) c->wb_mode.store(cmd->wb_mode);
            if (cmd->wb_kelvin != 0u) c->wb_k.store(cmd->wb_kelvin);
            if (cmd->wb_tint != LV_ULLC_COLOR_TINT_UNCHANGED) c->wb_tint.store(cmd->wb_tint);
            c->seq.store(cmd->ctrl_seq);
            c->calls.fetch_add(1);

            LV_UllcPhysColorTelemetry st{};
            lv_ullc_phys_color_telemetry_init(&st);
            st.phys_caps_mask    = LV_CAM_PHYS_CAP_REPORTED | LV_CAM_PHYS_CAP_EV | LV_CAM_PHYS_CAP_WB_KELVIN;
            st.applied_ev_x100   = std::clamp<int16_t>(c->ev_x100.load(), -200, 200);
            if (c->ev_x100.load() > 200 || c->ev_x100.load() < -200) st.limit_flags |= LV_CAM_PHYS_LIM_EV_CLAMPED;
            st.applied_wb_kelvin = c->wb_k.load();
            st.applied_wb_tint   = c->wb_tint.load();
            st.studio_match_role = c->role.load();
            st.antibanding_50hz  = 1u;
            st.applied_ctrl_seq  = cmd->ctrl_seq;
            (void)lv_ullc_cam_server_update_phys_color_state(c->srv, &st, 1);
        },
        &ctx);

    // 1) Persistent Primary client send_color_ctrl + poll_phys_color_state
    LvUllcPcClientHandle* cli = lv_ullc_pc_client_create();
    REQUIRE(cli != nullptr);
    char routed[48]{};
    REQUIRE(lv_ullc_pc_client_connect_and_get_routed_ip(cli, "127.0.0.1", port, routed, sizeof(routed), 500) == LV_OK);

    LV_UllcCameraColorCtrlCmd cmd1{};
    lv_ullc_camera_color_ctrl_init(&cmd1);
    cmd1.studio_match_role = LV_STUDIO_MATCH_ROLE_SLAVE;
    cmd1.ev_x100           = -85;
    cmd1.wb_mode           = LV_ULLC_WB_MANUAL;
    cmd1.wb_kelvin         = 4400u;
    cmd1.wb_tint           = 18;
    cmd1.ctrl_seq          = 77u;
    REQUIRE(lv_ullc_pc_client_send_color_ctrl(cli, &cmd1) == LV_OK);

    LV_UllcPhysColorTelemetry got_st{};
    bool polled = false;
    for (int w = 0; w < 40; ++w) {
        if (lv_ullc_pc_client_poll_phys_color_state(cli, &got_st) > 0) {
            polled = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(polled);
    CHECK(got_st.applied_ev_x100 == -85);
    CHECK(got_st.applied_wb_kelvin == 4400u);
    CHECK(got_st.applied_wb_tint == 18);
    CHECK(got_st.studio_match_role == LV_STUDIO_MATCH_ROLE_SLAVE);
    CHECK(got_st.antibanding_50hz == 1u);
    CHECK(got_st.applied_ctrl_seq == 77u);

    // 2) Stateless direct send_color_ctrl_direct (with EV saturation clamp feedback)
    LV_UllcCameraColorCtrlCmd cmd2{};
    lv_ullc_camera_color_ctrl_init(&cmd2);
    cmd2.ev_x100  = 275; // exceeds +2.00 EV hardware limit -> clamped to +200 with LV_CAM_PHYS_LIM_EV_CLAMPED
    cmd2.wb_mode  = LV_ULLC_WB_MANUAL;
    cmd2.wb_kelvin= 6500u;
    cmd2.wb_tint  = -25;
    cmd2.ctrl_seq = 78u;
    LV_UllcPhysColorTelemetry ack_st{};
    REQUIRE(lv_ullc_pc_client_send_color_ctrl_direct("127.0.0.1", port, &cmd2, &ack_st, 500) == LV_OK);
    CHECK(ack_st.applied_ev_x100 == 200);
    CHECK((ack_st.limit_flags & LV_CAM_PHYS_LIM_EV_CLAMPED) != 0u);
    CHECK(ack_st.applied_wb_kelvin == 6500u);
    CHECK(ack_st.applied_wb_tint == -25);
    CHECK(ack_st.applied_ctrl_seq == 78u);

    // 3) Simulate raw HDMI capture card (`ezcap Game Link Raw`: LV_CAM_PHYS_CAP_REPORTED with 0 hardware controls)
    LV_UllcPhysColorTelemetry hdmi_st{};
    lv_ullc_phys_color_telemetry_init(&hdmi_st);
    hdmi_st.phys_caps_mask = LV_CAM_PHYS_CAP_REPORTED; // 0x80 alone => 0 physical controls!
    (void)lv_ullc_cam_server_update_phys_color_state(srv, &hdmi_st, 0);

    LV_UllcPhysColorTelemetry queried{};
    REQUIRE(lv_ullc_pc_client_query_phys_color_direct("127.0.0.1", port, &queried, 500) == LV_OK);
    CHECK(queried.phys_caps_mask == LV_CAM_PHYS_CAP_REPORTED);
    CHECK((queried.phys_caps_mask & 0x1Fu) == 0u);

    lv_ullc_pc_client_destroy(cli);
    lv_ullc_cam_server_destroy(srv);
}

#if defined(__APPLE__)
TEST(ullc_ios_c_api_m6_metal_tx_and_selftest) {
    LV_IosUllcTxConfig cfg{};
    lv_ios_ullc_tx_config_default(&cfg);
    CHECK(cfg.dst_port == 51220u);
    CHECK(cfg.width == 1920u);
    CHECK(cfg.height == 1080u);
    CHECK(cfg.on_air_kbps == 35000u);

    LvIosUllcTxHandle* tx = lv_ios_ullc_tx_create();
    if (tx != nullptr) {
        cfg.dst_port           = 51298u;
        cfg.stream_id          = 42u;
        cfg.enable_core_motion = 0u;
        REQUIRE(lv_ios_ullc_tx_start(tx, &cfg) == LV_OK);
        CHECK(lv_ios_ullc_tx_is_running(tx) == 1);
        CHECK(lv_ios_ullc_tx_canonical_ctrl_port(tx) > 0u);
        CHECK(lv_ios_ullc_tx_cs4_video_port(tx) > 0u);
        CHECK(lv_ios_ullc_tx_cs4_video_port(tx) != lv_ios_ullc_tx_canonical_ctrl_port(tx));

        std::vector<uint8_t> py(1920 * 1080, 120u), pcb(960 * 540, 128u), pcr(960 * 540, 128u);
        for (int f = 0; f < 4; ++f) {
            py[size_t(f * 64)] = static_cast<uint8_t>(140 + f);
            CHECK(lv_ios_ullc_tx_push_planar_yuv420(
                      tx, py.data(), 1920, pcb.data(), pcr.data(), 960, 1920, 1080, 100'000'000LL + f * 16'666'667LL, 8'333'333LL) == LV_OK);
            std::this_thread::sleep_for(std::chrono::milliseconds(14));
        }

        const uint8_t ep2 = lv_ios_ullc_tx_bump_epoch_lens(tx, 760.0f, 760.0f, 960.0f, 540.0f, 0);
        CHECK(ep2 == 2u);
        lv_ios_ullc_tx_set_thermal_state(tx, 2); // .serious -> 1/8 probe

        LV_IosUllcTxStats st{};
        REQUIRE(lv_ios_ullc_tx_get_stats(tx, &st) == LV_OK);
        CHECK(st.metal_active == 1u);
        CHECK(st.frames_encoded >= 2ull);
        CHECK(st.pkts_sent > 20ull);
        CHECK(st.active_epoch_id == 2u);
        CHECK(st.thermal_state == 2u);

        lv_ios_ullc_tx_stop(tx);
        CHECK(lv_ios_ullc_tx_is_running(tx) == 0);
        lv_ios_ullc_tx_destroy(tx);

        char report[4096]{};
        REQUIRE(lv_ios_ullc_run_m6_selftest(nullptr, report, sizeof(report)) == LV_OK);
        CHECK(std::strstr(report, "[PASS] T30") != nullptr);
        CHECK(std::strstr(report, "[PASS] T31") != nullptr);
    }
}
#endif
