// ChronoControl Unit & Contract Verification Suite
// Verifies: 50/50 CFX catalog, JSON contracts with chrono_remoted v2.4.0,
// honest -120.0 dBFS silence floor (demo_mode == false), UTF-16 Cyrillic scene I/O,
// and 100% non-blocking async UI-thread slider/crosspoint coalescing.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include <lanvid/fs_utf8.hpp>

#include "cfx_catalog.hpp"
#include "chrono_api_client.hpp"
#include "chrono_control_state.hpp"

namespace {

int g_failures = 0;

void check_cond(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_cond((expr), #expr, __LINE__)

void test_catalog_and_defaults() {
    using namespace chrono_control;
    CHECK(kCfxCapsuleCount == 50);
    for (uint16_t id = 1; id <= 50; ++id) {
        const auto* cap = find_cfx_capsule(id);
        CHECK(cap != nullptr);
        if (!cap) continue;
        CHECK(cap->id == id);
        CHECK(cap->name != nullptr && std::strlen(cap->name) > 2);
        const char* cat_uk = cfx_category_label_ua(cap->category, true);
        CHECK(cat_uk != nullptr && std::strlen(cat_uk) > 2);
        for (int p = 0; p < 4; ++p) {
            CHECK(cap->param_labels_ua[p] != nullptr && std::strlen(cap->param_labels_ua[p]) >= 2);
            CHECK(cap->defaults_norm[p] >= 0.0f && cap->defaults_norm[p] <= 1.0f);
        }
    }

    // Verify 0 private LAN IPs hardcoded in default endpoint
    CHECK(std::string(kDefaultServerEndpoint) == "chrono.local:8080");
    auto ep = ServerEndpoint::parse("http://chrono.local:8080/");
    CHECK(ep.host == "chrono.local");
    CHECK(ep.port == 8080);
}

void test_json_contracts() {
    using namespace chrono_control::api_json;
    const std::string j_login  = build_auth_login("admin", "p\"ass\\word");
    const std::string j_route  = build_fabric_route(12, 34, true, 0.0f);
    const std::string j_xp     = build_matrix_xp(7, 8, false, -6.0f);
    const std::string j_pre    = build_cspl2_preamp(5, 24.5f, true, false, true, false, false);
    const std::string j_pfl    = build_remote_pfl("iem", 3, true, "pcm24", 50220);
    const std::string j_ins    = build_cfx_insert(0, 1, 16, "CompOpto-2ADual.cfx");
    const std::string j_byp    = build_cfx_bypass(0, 1, true);
    const std::string j_pre_cf = build_cfx_preset(0, 1, 2);
    const std::string j_prm    = build_cfx_param(0, 1, 3, 0.75f);
    const std::string j_iem    = build_iem_bus_dsp(2, true, true, false, true, 15, -10, 20, 18, 110, -10);
    const std::string j_aux    = build_aux_master(4, -35);
    const std::string j_rec    = build_recorder_cmd(true, 30);
    const std::string j_scn    = build_scene_cmd("recall", 5, 50);
    const std::string j_air    = build_on_air_cmd(true);

    for (const std::string* p : {&j_login, &j_route, &j_xp, &j_pre, &j_pfl, &j_ins, &j_byp,
                                 &j_pre_cf, &j_prm, &j_iem, &j_aux, &j_rec, &j_scn, &j_air}) {
        CHECK(is_valid_json_object(*p));
    }

    int ch = -1;
    bool p48 = false;
    float gain = 0.0f;
    CHECK(extract_json_int(j_pre, "channel", ch) && ch == 5);
    CHECK(extract_json_bool(j_pre, "phantom_48v", p48) && p48);
    CHECK(extract_json_float(j_pre, "gain_db", gain) && std::fabs(gain - 24.5f) < 0.05f);
}

void test_honest_silence_and_parsers() {
    using namespace chrono_control;
    ChronoControlState st;

    // Must boot with demo_mode == false, Quick-Air default = 64 channels, and honest -120.0 dBFS silence!
    CHECK(!st.demo_mode());
    CHECK(st.quick_air().channels == 64);
    CHECK(!st.quick_air().active);
    CHECK(st.health().pa_peak_l_dbfs <= -119.9f);
    CHECK(st.health().pa_peak_r_dbfs <= -119.9f);
    for (int i = 0; i < kPreampChannels; ++i) {
        CHECK(st.preamp(i).peak_dbfs <= -119.9f);
    }
    CHECK(st.pfl_engine().peak_l_dbfs() <= -119.9f);
    CHECK(st.pfl_engine().peak_r_dbfs() <= -119.9f);

    // Exact Telemetry JSON contract from live chrono_remoted v2.4.0
    const char* kTelemJson = R"JSON({
      "caller_role":"Admin","os_version":"2.4.0-carbon-rt","kernel":"6.12.123-chrono-rt","hostname":"chrono-os",
      "active_slot":"A","standby_slot":"B","boot_ok":1,"on_air_locked":1,"uptime_sec":4320,
      "pkg_temp_mc":43000,"nvme_temp_mc":38500,"ecc_mode":"S4ECD4ED","ecc_ce":0,"ecc_ue":0,
      "rec_free_bytes":476233105408,"rec_free_hours":3.52,"audiod_online":1,
      "rt_jitter_p99_us":4.10,"rt_jitter_max_us":6.20,
      "cores":[
        {"id":0,"plane":0,"usage_permille":42,"mhz":3100,"temp_mc":41000,"jitter_min_ns":0,"jitter_avg_ns":0,"jitter_p99_ns":0,"jitter_max_ns":0},
        {"id":4,"plane":2,"usage_permille":115,"mhz":3500,"temp_mc":44000,"jitter_min_ns":900,"jitter_avg_ns":1800,"jitter_p99_ns":3900,"jitter_max_ns":5700},
        {"id":9,"plane":2,"usage_permille":108,"mhz":3500,"temp_mc":43500,"jitter_min_ns":800,"jitter_avg_ns":1700,"jitter_p99_ns":4100,"jitter_max_ns":6200}
      ]
    })JSON";

    st.apply_telemetry_json(kTelemJson);
    CHECK(st.health().os_version == "2.4.0-carbon-rt");
    CHECK(st.health().active_slot == "A");
    CHECK(st.health().standby_slot == "B");
    CHECK(st.health().boot_ok);
    CHECK(st.health().on_air_locked);
    CHECK(st.health().audiod_online);
    CHECK(st.health().rt_alloc_count == 0);
    CHECK(st.core(4).jitter_max_us > 5.0f && st.core(4).jitter_max_us < 15.0f);
    CHECK(st.core(9).jitter_max_us > 6.0f && st.core(9).jitter_max_us < 15.0f);
    CHECK(st.health().worst_max_us < 15.0f);

    // Exact CFX & IEM state JSON contracts from live chrono_remoted v2.4.0
    const char* kCfxJson = R"JSON({
      "ok":true,"channels":[{"ch":0,"slots":[
        {"slot":0,"capsule_id":5,"bypassed":false,"preset_index":1,"params_x1000":[250,500,750,1000]}
      ]}]
    })JSON";
    st.apply_cfx_state_json(kCfxJson);
    CHECK(st.cfx_slot(0, 0).capsule_id == 5);
    CHECK(!st.cfx_slot(0, 0).bypassed);
    CHECK(st.cfx_slot(0, 0).preset_index == 1);
    CHECK(std::fabs(st.cfx_slot(0, 0).params[0] - 0.25f) < 0.01f);

    const char* kIemJson = R"JSON({
      "ok":true,"protocol":"CMON2","buses":[{"bus":1,"active":false,"master_gain_x10":-45,"eq_on":1,"comp_on":0,"reverb_on":1,"limiter_on":1,"reverb_mix_pct":28,"width_pct":125,"ceiling_db_x10":-10}]
    })JSON";
    st.apply_iem_state_json(kIemJson);
    CHECK(std::fabs(st.iem_bus(0).master_db - (-4.5f)) < 0.05f);
    CHECK(!st.iem_bus(0).comp_on);
    CHECK(st.iem_bus(0).reverb_on);
    CHECK(st.iem_bus(0).reverb_mix_pct == 28);
    CHECK(st.iem_bus(0).width_pct == 125);

    const char* kQuickAirJson = R"JSON({
      "ok":true,"active":true,"source":1,"channels":64,"subscribers":1,"loop_enabled":true,
      "mt_state":1,"mt_pos_frame":120000,"mt_total_frames":384000,"mt_sample_rate":48000,
      "alsa_card":"HDSPMx","alsa_in_ch":64,"label":"Ансамбль 64 кан. (Built-in)",
      "sessions":[{"id":"mt_1","title":"LiveShow","channels":32}],
      "vault_files":[{"name":"concert_2026.wav","channels":64}]
    })JSON";
    st.apply_quick_air_json(kQuickAirJson);
    CHECK(st.quick_air().active);
    CHECK(st.quick_air().source == 1);
    CHECK(st.quick_air().channels == 64);
    CHECK(st.quick_air().subscribers == 1);
    CHECK(st.quick_air().entries.size() >= 2);
}

void test_utf16_cyrillic_scene_io_and_async_coalescing() {
    using namespace chrono_control;
    ChronoControlState st;
    st.set_endpoint_text("127.0.0.1:59997"); // Unreachable offline port — must NEVER block UI thread!

    // Rapid 240-update burst on UI thread: must finish in < 25 ms even with unreachable server
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 80; ++i) {
        st.set_preamp_gain(0, -10.0f + 0.5f * static_cast<float>(i));
        st.set_cfx_param(0, 0, 1, static_cast<float>(i) / 80.0f);
        st.set_crosspoint(i % 16, (i + 1) % 16, (i % 2) == 0, true);
    }
    const auto dt_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - t0).count();
    CHECK(dt_us < 25000); // UI thread returned immediately (< 25 ms for 240 mutations!)
    CHECK(std::fabs(st.preamp(0).gain_db - 29.5f) < 0.05f);

    // UTF-16 Cyrillic local scene save/load roundtrip
    st.insert_cfx_capsule(2, 1, 23);
    const std::string base_dir = lanvid::fs::user_appdata_dir("LanVid\\ChronoControl\\_Тест_Кирилиця_Сцени");
    const std::filesystem::path dir_p = lanvid::fs::utf8_to_path(base_dir);
    CHECK(std::filesystem::exists(dir_p));
    const std::filesystem::path scene_p = dir_p / lanvid::fs::utf8_to_path("Ефір_Головна_Сцена_№1.chrctrl.json");
    const std::string scene_utf8 = lanvid::fs::path_to_utf8(scene_p);
    CHECK(st.save_local_scene_file(scene_utf8));
    CHECK(std::filesystem::exists(scene_p));

    ChronoControlState st2;
    CHECK(st2.load_local_scene_file(scene_utf8));
    CHECK(std::fabs(st2.preamp(0).gain_db - 29.5f) < 0.05f);
    CHECK(st2.cfx_slot(2, 1).capsule_id == 23);

    std::error_code ec;
    std::filesystem::remove_all(dir_p, ec);
}

}  // namespace

int main() {
    test_catalog_and_defaults();
    test_json_contracts();
    test_honest_silence_and_parsers();
    test_utf16_cyrillic_scene_io_and_async_coalescing();

    if (g_failures == 0) {
        std::printf("[PASS] chrono_control_tests: ALL CHECKS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] chrono_control_tests: %d failure(s)\n", g_failures);
    return 1;
}
