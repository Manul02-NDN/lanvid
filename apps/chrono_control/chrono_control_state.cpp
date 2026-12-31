#include "chrono_control_state.hpp"

#include <lanvid/fs_utf8.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace chrono_control {

namespace {

std::string profiles_file_path_utf8() {
    const std::string dir = lanvid::fs::user_appdata_dir("LanVid/ChronoControl");
    return dir + "/profiles.json";
}

}  // namespace

ChronoControlState::ChronoControlState() {
    for (int i = 0; i < kPreampChannels; ++i) {
        char nm[16];
        std::snprintf(nm, sizeof(nm), "CH %03d", i + 1);
        preamps_[i].name      = nm;
        preamps_[i].peak_dbfs = -120.0f;
    }
    for (int c = 0; c < kXeonCores; ++c) {
        cores_[c].core_id = c;
        if (c <= 1)      cores_[c].plane_role = 0;
        else if (c <= 3) cores_[c].plane_role = 1;
        else if (c <= 9) cores_[c].plane_role = 2;
        else             cores_[c].plane_role = 3;
        cores_[c].hist_max_us.fill(0.0f);
        cores_[c].hist_p99_us.fill(0.0f);
    }
    // Default 1:1 matrix identity patch locally until server state arrives
    for (int i = 0; i < kMatrixSize; ++i) {
        matrix_bits_[i][static_cast<size_t>(i >> 6)] |= (1ULL << (i & 63));
    }
    quick_air_.peaks_dbfs.fill(-120.0f);
    quick_air_.entries.push_back(QuickAirSessionEntry{"builtin", "builtin", "★ Вбудований музичний ансамбль (0 файлів)", 64});
    load_profiles_from_disk();
    if (!profiles_.empty() && !profiles_[0].endpoint.empty()) {
        endpoint_text_ = profiles_[0].endpoint;
        if (!profiles_[0].username.empty()) username_ = profiles_[0].username;
    }
    start_worker();
}

ChronoControlState::~ChronoControlState() {
    pfl_engine_.stop();
    stop_worker();
}

void ChronoControlState::set_endpoint_text(const std::string& ep_str) {
    endpoint_text_ = ep_str;
    std::lock_guard<std::mutex> lk(mtx_);
    worker_ep_ = ServerEndpoint::parse(ep_str);
}

void ChronoControlState::set_credentials(const std::string& user, const std::string& pass) {
    username_ = user;
    password_ = pass;
    std::lock_guard<std::mutex> lk(mtx_);
    worker_user_ = user;
    worker_pass_ = pass;
}

void ChronoControlState::trigger_connect() {
    connecting_    = true;
    status_banner_ = lang_uk_ ? ("Підключення до " + endpoint_text_ + "…")
                              : ("Connecting to " + endpoint_text_ + "…");
    {
        std::lock_guard<std::mutex> lk(mtx_);
        worker_ep_    = ServerEndpoint::parse(endpoint_text_);
        worker_user_  = username_;
        worker_pass_  = password_;
        poll_enabled_ = true;
        want_login_   = true;
    }
    cv_.notify_one();
}

void ChronoControlState::trigger_disconnect() {
    connected_     = false;
    authenticated_ = false;
    connecting_    = false;
    auth_role_.clear();
    status_banner_ = lang_uk_ ? "Відключено від сервера" : "Disconnected";
    // Reset live meters honestly to -120.0 dBFS silence on disconnect!
    if (!demo_mode_) {
        for (auto& p : preamps_) p.peak_dbfs = -120.0f;
        quick_air_.peaks_dbfs.fill(-120.0f);
        quick_air_.active = false;
        health_.pa_peak_l_dbfs = -120.0f;
        health_.pa_peak_r_dbfs = -120.0f;
        health_.audiod_online  = false;
    }
    {
        std::lock_guard<std::mutex> lk(mtx_);
        poll_enabled_ = false;
        want_login_   = false;
        coalesced_preamps_.clear();
        coalesced_cfx_params_.clear();
        coalesced_matrix_.clear();
        coalesced_iem_.clear();
        coalesced_aux_master_.clear();
    }
    enqueue_job([](ChronoApiClient& api) {
        api.set_bearer_token({});
        api.disconnect_keepalive();
    });
}

void ChronoControlState::trigger_discover_lan() {
    status_banner_ = lang_uk_ ? "Пошук сервера ChronoOS Xeon у LAN…" : "Discovering ChronoOS Xeon on LAN…";
    enqueue_job([this](ChronoApiClient& api) {
        const std::string ep = api.discover_server_udp(350);
        std::lock_guard<std::mutex> lk(mtx_);
        inbox_.has_discovered = true;
        inbox_.discovered_ep  = ep;
    });
}

void ChronoControlState::trigger_pull_lvdiag(const std::string& save_utf8_path) {
    if (save_utf8_path.empty()) return;
    status_banner_ = lang_uk_ ? "Завантаження діагностики .lvdiag…" : "Downloading .lvdiag…";
    enqueue_job([this, save_utf8_path](ChronoApiClient& api) {
        auto r = api.pull_lvdiag();
        bool ok = false;
        if (r.ok && !r.body.empty()) {
            auto ofs = lanvid::fs::open_ofstream_utf8(save_utf8_path, std::ios::binary | std::ios::trunc);
            if (ofs.is_open()) {
                ofs.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
                ok = ofs.good();
            }
        }
        std::lock_guard<std::mutex> lk(mtx_);
        inbox_.has_auth_event = true;
        inbox_.connected      = r.ok || connected_;
        inbox_.authenticated  = authenticated_;
        inbox_.auth_role      = auth_role_;
        inbox_.banner         = ok ? ("Збережено діагностику: " + save_utf8_path)
                                   : ("Помилка експорту .lvdiag: " + r.error);
    });
}

void ChronoControlState::set_demo_mode(bool on) {
    demo_mode_ = on;
    if (!on && !connected_) {
        for (auto& p : preamps_) p.peak_dbfs = -120.0f;
        health_.pa_peak_l_dbfs = -120.0f;
        health_.pa_peak_r_dbfs = -120.0f;
    }
}

void ChronoControlState::pump_ui_tick() {
    WorkerInbox local{};
    {
        std::lock_guard<std::mutex> lk(mtx_);
        std::swap(local, inbox_);
    }
    if (local.has_discovered) {
        if (!local.discovered_ep.empty()) {
            set_endpoint_text(local.discovered_ep);
            status_banner_ = (lang_uk_ ? "Знайдено ChronoOS: " : "Discovered ChronoOS: ") + local.discovered_ep;
            trigger_connect();
        } else {
            status_banner_ = lang_uk_ ? "Сервер ChronoOS не відповів на LAN-пошук" : "No ChronoOS beacon found on LAN";
        }
    }
    if (local.has_auth_event) {
        connected_     = local.connected;
        authenticated_ = local.authenticated;
        connecting_    = local.connecting;
        if (!local.auth_role.empty()) auth_role_ = local.auth_role;
        if (!local.banner.empty())    status_banner_ = local.banner;
        if (!connected_ && !demo_mode_) {
            for (auto& p : preamps_) p.peak_dbfs = -120.0f;
            health_.pa_peak_l_dbfs = -120.0f;
            health_.pa_peak_r_dbfs = -120.0f;
        }
    }
    if (local.has_telemetry) apply_telemetry_json(local.telemetry_js);
    if (local.has_audio)     apply_audio_state_json(local.audio_js);
    if (local.has_cfx)       apply_cfx_state_json(local.cfx_js);
    if (local.has_iem)       apply_iem_state_json(local.iem_js);
    if (local.has_fabric)    apply_fabric_state_json(local.fabric_js);
    if (local.has_ptp)       apply_ptp_ltc_json(local.ptp_js);
    if (local.has_quick_air) apply_quick_air_json(local.quick_air_js);
}

void ChronoControlState::set_quick_air_source_mode(int src0_alsa_1_mt) {
    if (src0_alsa_1_mt == 0) {
        quick_air_.source = 0;
    } else {
        const auto& ent = quick_air_.entries.empty()
            ? QuickAirSessionEntry{"builtin", "builtin", "", 64}
            : quick_air_.entries[static_cast<size_t>(std::clamp<int>(quick_air_.selected_entry, 0, static_cast<int>(quick_air_.entries.size()) - 1))];
        quick_air_.source = (ent.kind == "builtin") ? 1 : 2;
    }
    if (quick_air_.active) {
        quick_air_.active = false;
        toggle_quick_air_broadcast();
    }
}

void ChronoControlState::set_quick_air_channels(int ch) {
    quick_air_.channels = std::clamp(ch, 1, 256);
    if (quick_air_.active) {
        quick_air_.active = false;
        toggle_quick_air_broadcast();
    }
}

void ChronoControlState::select_quick_air_entry(int idx) {
    if (quick_air_.entries.empty()) return;
    const int n = static_cast<int>(quick_air_.entries.size());
    quick_air_.selected_entry = ((idx % n) + n) % n;
    const auto& ent = quick_air_.entries[static_cast<size_t>(quick_air_.selected_entry)];
    quick_air_.source = (ent.kind == "builtin") ? 1 : 2;
    if (ent.kind != "builtin" && ent.channels > 0) {
        quick_air_.channels = std::clamp(ent.channels, 1, 256);
    }
    if (quick_air_.active) {
        quick_air_.active = false;
        toggle_quick_air_broadcast();
    }
}

void ChronoControlState::toggle_quick_air_broadcast() {
    const bool want = !quick_air_.active;
    quick_air_.active = want;
    QuickAirSessionEntry ent{"builtin", "builtin", "Вбудований ансамбль", quick_air_.channels};
    if (!quick_air_.entries.empty()) {
        ent = quick_air_.entries[static_cast<size_t>(std::clamp<int>(quick_air_.selected_entry, 0, static_cast<int>(quick_air_.entries.size()) - 1))];
    }
    const int src = quick_air_.source;
    const int ch  = quick_air_.channels;
    const int lp  = quick_air_.loop_enabled ? 1 : 0;
    status_banner_ = want
        ? ("Швидкий Ефір ЗАПУЩЕНО (" + std::to_string(ch) + " каналів у LAN)")
        : "Швидкий Ефір зупинено";

    if (poll_enabled_) {
        enqueue_job([this, want, src, ch, lp, ent](ChronoApiClient& api) {
            std::ostringstream js;
            js << "{\"action\":\"" << (want ? "start" : "stop") << "\",\"active\":" << (want ? 1 : 0)
               << ",\"channels\":" << ch << ",\"loop_enabled\":" << lp;
            if (src == 0) {
                js << ",\"source\":\"alsa\"";
            } else if (ent.kind == "vault") {
                js << ",\"source\":\"vault\",\"vault_file\":\"" << api_json::escape_json(ent.id) << "\"";
            } else if (ent.kind == "session") {
                js << ",\"source\":\"session\",\"session_id\":\"" << api_json::escape_json(ent.id) << "\"";
            } else {
                js << ",\"source\":\"builtin\"";
            }
            js << "}";
            api.http_post("/api/v1/quick-air/control", js.str(), 1500);
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::quick_air_transport(const std::string& act, uint64_t seek_frame) {
    if (poll_enabled_) {
        enqueue_job([this, act, seek_frame](ChronoApiClient& api) {
            std::ostringstream js;
            js << "{\"action\":\"" << api_json::escape_json(act) << "\",\"frame\":" << seek_frame << "}";
            api.http_post("/api/v1/quick-air/control", js.str(), 1000);
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::toggle_quick_air_loop() {
    quick_air_.loop_enabled = !quick_air_.loop_enabled;
    const int lp = quick_air_.loop_enabled ? 1 : 0;
    if (poll_enabled_) {
        enqueue_job([this, lp](ChronoApiClient& api) {
            api.http_post("/api/v1/quick-air/control",
                          "{\"action\":\"loop\",\"loop_enabled\":" + std::to_string(lp) + "}", 1000);
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::upload_quick_air_folder(const std::string& folder_utf8) {
    if (folder_utf8.empty()) return;
    status_banner_ = "Сканування папки WAV / RF64: " + folder_utf8 + "…";
    enqueue_job([this, folder_utf8](ChronoApiClient& api) {
        std::error_code ec;
        const auto root = lanvid::fs::utf8_to_path(folder_utf8);
        std::vector<std::filesystem::path> wavs;
        for (const auto& de : std::filesystem::directory_iterator(root, ec)) {
            if (ec || !de.is_regular_file(ec)) continue;
            std::string ext = lanvid::fs::path_to_utf8(de.path().extension());
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext == ".wav" || ext == ".rf64" || ext == ".bw64") {
                wavs.push_back(de.path());
            }
        }
        std::sort(wavs.begin(), wavs.end());
        if (wavs.empty()) {
            std::lock_guard<std::mutex> lk(mtx_);
            inbox_.has_auth_event = true;
            inbox_.connected      = connected_;
            inbox_.authenticated  = authenticated_;
            inbox_.banner         = "У вибраній папці немає файлів .wav / .rf64";
            return;
        }
        std::string title = lanvid::fs::path_to_utf8(root.filename());
        if (title.empty()) title = "Multitrack_" + std::to_string(wavs.size()) + "ch";

        auto cr = api.http_post("/api/v1/multitrack/session/create",
                                "{\"title\":\"" + api_json::escape_json(title) + "\",\"pin_to_ram\":true}", 3000);
        std::string sid;
        if (!cr.ok || !api_json::extract_json_string(cr.body, "session_id", sid) || sid.empty()) {
            std::lock_guard<std::mutex> lk(mtx_);
            inbox_.has_auth_event = true;
            inbox_.connected      = connected_;
            inbox_.authenticated  = authenticated_;
            inbox_.banner         = "Помилка створення мультитрек-сесії на сервері";
            return;
        }

        constexpr size_t kChunkSz = 1024U * 1024U; // 1 MiB streaming chunks
        std::vector<char> cbuf(kChunkSz);
        for (size_t i = 0; i < wavs.size(); ++i) {
            std::string raw_nm = lanvid::fs::path_to_utf8(wavs[i].filename());
            std::string safe_nm;
            char pfx[16];
            std::snprintf(pfx, sizeof(pfx), "%03zu_", i + 1);
            safe_nm = pfx;
            for (char ch : raw_nm) {
                const unsigned char uc = static_cast<unsigned char>(ch);
                safe_nm.push_back((std::isalnum(uc) || ch == '.' || ch == '_' || ch == '-') ? ch : '_');
            }
            {
                std::lock_guard<std::mutex> lk(mtx_);
                inbox_.has_auth_event = true;
                inbox_.connected      = true;
                inbox_.authenticated  = true;
                inbox_.banner         = "Завантаження " + std::to_string(i + 1) + "/" + std::to_string(wavs.size()) + ": " + raw_nm;
            }
            auto ifs = lanvid::fs::open_ifstream_utf8(lanvid::fs::path_to_utf8(wavs[i]), std::ios::binary);
            if (!ifs.is_open()) continue;
            uint64_t off = 0;
            while (ifs) {
                ifs.read(cbuf.data(), static_cast<std::streamsize>(cbuf.size()));
                const auto got = static_cast<size_t>(ifs.gcount());
                if (got == 0) break;
                const bool is_eof = ifs.eof() || (ifs.peek() == EOF);
                std::string up_path = "/api/v1/multitrack/upload?session_id=" + sid +
                                      "&name=" + safe_nm +
                                      "&offset=" + std::to_string(off) +
                                      "&eof=" + (is_eof ? "1" : "0");
                auto ur = api.http_post(up_path, std::string_view(cbuf.data(), got), 15000);
                if (!ur.ok) break;
                off += got;
            }
        }
        auto fr = api.http_post("/api/v1/multitrack/session/finalize",
                                "{\"session_id\":\"" + api_json::escape_json(sid) +
                                "\",\"title\":\"" + api_json::escape_json(title) + "\"}", 30000);
        auto qr = api.http_get("/api/v1/quick-air/status", 2000);
        std::lock_guard<std::mutex> lk(mtx_);
        if (qr.ok) {
            inbox_.has_quick_air = true;
            inbox_.quick_air_js  = std::move(qr.body);
        }
        inbox_.has_auth_event = true;
        inbox_.connected      = true;
        inbox_.authenticated  = true;
        inbox_.banner         = fr.ok
            ? ("Завантажено мультитрек «" + title + "» (" + std::to_string(wavs.size()) + " файлів)")
            : ("Помилка фіналізації мультитреку: " + fr.error);
    });
}

void ChronoControlState::reset_rt_jitter_peaks() {
    health_.worst_max_us = 0.0f;
    health_.worst_p99_us = 0.0f;
    for (auto& ci : cores_) {
        ci.jitter_max_us = 0.0f;
        ci.jitter_p99_us = 0.0f;
        ci.hist_max_us.fill(0.0f);
        ci.hist_p99_us.fill(0.0f);
    }
    status_banner_ = lang_uk_ ? "Скинуто пікові значення RT джитеру (CPU 4–9)" : "Reset RT wakeup jitter peaks";
    if (poll_enabled_) {
        enqueue_job([this](ChronoApiClient& api) {
            api.http_post("/api/v1/system/reset-rt-jitter", "{}", 1000);
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

bool ChronoControlState::get_crosspoint(int src, int dst) const noexcept {
    if (src < 0 || src >= kMatrixSize || dst < 0 || dst >= kMatrixSize) return false;
    return ((matrix_bits_[static_cast<size_t>(src)][static_cast<size_t>(dst >> 6)] >> (dst & 63)) & 1ULL) != 0ULL;
}

void ChronoControlState::set_crosspoint(int src, int dst, bool connected, bool send_net) {
    if (src < 0 || src >= kMatrixSize || dst < 0 || dst >= kMatrixSize) return;
    const uint64_t mask = 1ULL << (dst & 63);
    auto& word = matrix_bits_[static_cast<size_t>(src)][static_cast<size_t>(dst >> 6)];
    if (connected) word |= mask;
    else           word &= ~mask;

    if (send_net && poll_enabled_) {
        std::lock_guard<std::mutex> lk(mtx_);
        const int key = ((src & 0xFF) << 8) | (dst & 0xFF);
        coalesced_matrix_[key] = MatrixNetCmd{src, dst, connected};
        cv_.notify_one();
    }
}

void ChronoControlState::apply_identity_1to1_patch() {
    for (auto& row : matrix_bits_) row.fill(0ULL);
    for (int i = 0; i < kMatrixSize; ++i) {
        matrix_bits_[static_cast<size_t>(i)][static_cast<size_t>(i >> 6)] |= (1ULL << (i & 63));
    }
    if (poll_enabled_) {
        for (int i = 0; i < 32; ++i) {
            std::lock_guard<std::mutex> lk(mtx_);
            coalesced_matrix_[((i & 0xFF) << 8) | (i & 0xFF)] = MatrixNetCmd{i, i, true};
        }
        cv_.notify_one();
    }
    status_banner_ = lang_uk_ ? "Застосовано лінійний патч 1:1" : "Applied 1:1 linear matrix patch";
}

void ChronoControlState::clear_all_crosspoints() {
    for (auto& row : matrix_bits_) row.fill(0ULL);
    status_banner_ = lang_uk_ ? "Очищено локальну сітку кроспоінтів" : "Cleared matrix crosspoint view";
}

void ChronoControlState::set_preamp_gain(int ch0, float gain_db) {
    if (ch0 < 0 || ch0 >= kPreampChannels) return;
    auto& p   = preamps_[static_cast<size_t>(ch0)];
    p.gain_db = std::clamp(gain_db, -12.0f, 60.0f);
    if (poll_enabled_) {
        std::lock_guard<std::mutex> lk(mtx_);
        coalesced_preamps_[ch0] = PreampNetCmd{ch0, p.gain_db, p.phantom_48v, p.pad_20db, p.hpf_80hz, p.polarity_inv, p.muted};
        cv_.notify_one();
    }
}

void ChronoControlState::toggle_preamp_48v(int ch0) {
    if (ch0 < 0 || ch0 >= kPreampChannels) return;
    preamps_[static_cast<size_t>(ch0)].phantom_48v = !preamps_[static_cast<size_t>(ch0)].phantom_48v;
    set_preamp_gain(ch0, preamps_[static_cast<size_t>(ch0)].gain_db);
}

void ChronoControlState::toggle_preamp_pad(int ch0) {
    if (ch0 < 0 || ch0 >= kPreampChannels) return;
    preamps_[static_cast<size_t>(ch0)].pad_20db = !preamps_[static_cast<size_t>(ch0)].pad_20db;
    set_preamp_gain(ch0, preamps_[static_cast<size_t>(ch0)].gain_db);
}

void ChronoControlState::toggle_preamp_phase(int ch0) {
    if (ch0 < 0 || ch0 >= kPreampChannels) return;
    preamps_[static_cast<size_t>(ch0)].polarity_inv = !preamps_[static_cast<size_t>(ch0)].polarity_inv;
    set_preamp_gain(ch0, preamps_[static_cast<size_t>(ch0)].gain_db);
}

void ChronoControlState::toggle_preamp_hpf(int ch0) {
    if (ch0 < 0 || ch0 >= kPreampChannels) return;
    preamps_[static_cast<size_t>(ch0)].hpf_80hz = !preamps_[static_cast<size_t>(ch0)].hpf_80hz;
    set_preamp_gain(ch0, preamps_[static_cast<size_t>(ch0)].gain_db);
}

void ChronoControlState::toggle_preamp_mute(int ch0) {
    if (ch0 < 0 || ch0 >= kPreampChannels) return;
    preamps_[static_cast<size_t>(ch0)].muted = !preamps_[static_cast<size_t>(ch0)].muted;
    set_preamp_gain(ch0, preamps_[static_cast<size_t>(ch0)].gain_db);
}

void ChronoControlState::clear_clip_alerts(int ch0_or_all) {
    if (ch0_or_all >= 0 && ch0_or_all < kPreampChannels) {
        preamps_[static_cast<size_t>(ch0_or_all)].clip_latched = false;
    } else {
        for (auto& p : preamps_) p.clip_latched = false;
    }
    if (poll_enabled_) {
        enqueue_job([this, ch0_or_all](ChronoApiClient& api) {
            api.http_post("/api/v1/audio/clear_clips", "{\"ch\":" + std::to_string(ch0_or_all) + "}");
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::insert_cfx_capsule(int ch0, int slot0_3, uint16_t capsule_id) {
    if (ch0 < 0 || ch0 >= kDspChannels || slot0_3 < 0 || slot0_3 >= kDspSlots) return;
    auto& sl      = cfx_slots_[static_cast<size_t>(ch0)][static_cast<size_t>(slot0_3)];
    sl.capsule_id = (capsule_id <= kCfxCapsuleCount) ? capsule_id : 0;
    sl.bypassed   = false;
    sl.preset_index = 0;
    const auto* desc = find_cfx_capsule(sl.capsule_id);
    if (desc) sl.params = desc->defaults_norm;
    else      sl.params = {0.5f, 0.5f, 0.5f, 1.0f};

    if (poll_enabled_) {
        const std::string fname = desc ? (std::string(desc->name) + ".cfx") : "";
        const uint16_t cid      = sl.capsule_id;
        enqueue_job([this, ch0, slot0_3, cid, fname](ChronoApiClient& api) {
            api.http_post("/api/v1/dsp/cfx/insert", api_json::build_cfx_insert(ch0, slot0_3, cid, fname));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::toggle_cfx_bypass(int ch0, int slot0_3) {
    if (ch0 < 0 || ch0 >= kDspChannels || slot0_3 < 0 || slot0_3 >= kDspSlots) return;
    auto& sl    = cfx_slots_[static_cast<size_t>(ch0)][static_cast<size_t>(slot0_3)];
    sl.bypassed = !sl.bypassed;
    if (poll_enabled_) {
        const bool byp = sl.bypassed;
        enqueue_job([this, ch0, slot0_3, byp](ChronoApiClient& api) {
            api.http_post("/api/v1/dsp/cfx/bypass", api_json::build_cfx_bypass(ch0, slot0_3, byp));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::select_cfx_preset(int ch0, int slot0_3, int preset0_3) {
    if (ch0 < 0 || ch0 >= kDspChannels || slot0_3 < 0 || slot0_3 >= kDspSlots) return;
    auto& sl        = cfx_slots_[static_cast<size_t>(ch0)][static_cast<size_t>(slot0_3)];
    sl.preset_index = preset0_3 & 3;
    if (sl.preset_index == 0) {
        if (const auto* d = find_cfx_capsule(sl.capsule_id)) sl.params = d->defaults_norm;
    } else if (sl.preset_index == 1) {
        sl.params[0] = 0.55f; sl.params[1] = 0.62f; sl.params[2] = 0.70f;
    } else if (sl.preset_index == 2) {
        sl.params[0] = 0.58f; sl.params[1] = 0.55f; sl.params[2] = 0.35f;
    } else {
        sl.params[0] = 0.53f; sl.params[1] = 0.48f; sl.params[2] = 0.42f;
    }
    if (poll_enabled_) {
        const int pr = sl.preset_index;
        enqueue_job([this, ch0, slot0_3, pr](ChronoApiClient& api) {
            api.http_post("/api/v1/dsp/cfx/preset", api_json::build_cfx_preset(ch0, slot0_3, pr));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::set_cfx_param(int ch0, int slot0_3, int param0_3, float norm_val) {
    if (ch0 < 0 || ch0 >= kDspChannels || slot0_3 < 0 || slot0_3 >= kDspSlots || param0_3 < 0 || param0_3 >= 4) return;
    const float v = std::clamp(norm_val, 0.0f, 1.0f);
    cfx_slots_[static_cast<size_t>(ch0)][static_cast<size_t>(slot0_3)].params[static_cast<size_t>(param0_3)] = v;
    if (poll_enabled_) {
        std::lock_guard<std::mutex> lk(mtx_);
        const int key = ((ch0 & 63) << 4) | ((slot0_3 & 3) << 2) | (param0_3 & 3);
        coalesced_cfx_params_[key] = CfxParamNetCmd{ch0, slot0_3, param0_3, v};
        cv_.notify_one();
    }
}

void ChronoControlState::set_iem_master_db(int bus0_15, float db) {
    if (bus0_15 < 0 || bus0_15 >= kIemBuses) return;
    const float c = std::clamp(db, -60.0f, 12.0f);
    iem_buses_[static_cast<size_t>(bus0_15)].master_db = c;
    if (poll_enabled_) {
        std::lock_guard<std::mutex> lk(mtx_);
        coalesced_aux_master_[bus0_15] = static_cast<int>(std::lround(c * 10.0f));
        cv_.notify_one();
    }
}

void ChronoControlState::update_iem_bus_dsp(int bus0_15, const IemBusState& st) {
    if (bus0_15 < 0 || bus0_15 >= kIemBuses) return;
    iem_buses_[static_cast<size_t>(bus0_15)] = st;
    if (poll_enabled_) {
        std::lock_guard<std::mutex> lk(mtx_);
        coalesced_iem_[bus0_15] = IemNetCmd{bus0_15, st};
        cv_.notify_one();
    }
}

void ChronoControlState::toggle_remote_pfl(const std::string& bus_type, int bus_idx) {
    pfl_active_ = !pfl_active_;
    if (pfl_active_) {
        pfl_engine_.start(kRemotePflUdpPort);
        pfl_label_ = bus_type + " #" + std::to_string(bus_idx + 1);
    } else {
        pfl_engine_.stop();
        pfl_label_ = lang_uk_ ? "Вимкнено" : "Off";
    }
    if (poll_enabled_) {
        const bool act = pfl_active_;
        enqueue_job([this, bus_type, bus_idx, act](ChronoApiClient& api) {
            api.http_post("/api/v1/audio/pfl", api_json::build_remote_pfl(bus_type, bus_idx, act, "ulac256", kRemotePflUdpPort));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::toggle_rf64_recording() {
    const bool next = !health_.rf64_recording;
    health_.rf64_recording = next;
    if (poll_enabled_) {
        enqueue_job([this, next](ChronoApiClient& api) {
            api.http_post("/api/v1/audio/recorder", api_json::build_recorder_cmd(next, 30));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::toggle_on_air_lock() {
    const bool next = !health_.on_air_locked;
    health_.on_air_locked = next;
    if (poll_enabled_) {
        enqueue_job([this, next](ChronoApiClient& api) {
            api.http_post("/api/v1/audio/on_air", api_json::build_on_air_cmd(next));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::save_server_scene_slot(int slot0_63) {
    const int s = std::clamp(slot0_63, 0, 63);
    status_banner_ = (lang_uk_ ? "Збережено сцену сервера #" : "Saved server scene #") + std::to_string(s + 1);
    if (poll_enabled_) {
        enqueue_job([this, s](ChronoApiClient& api) {
            api.http_post("/api/v1/audio/scenes", api_json::build_scene_cmd("save", s, 0));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

void ChronoControlState::recall_server_scene_slot(int slot0_63, int morph_ms) {
    const int s = std::clamp(slot0_63, 0, 63);
    health_.active_scene_id = s;
    status_banner_ = (lang_uk_ ? "Викликано сцену сервера #" : "Recalled server scene #") + std::to_string(s + 1);
    if (poll_enabled_) {
        enqueue_job([this, s, morph_ms](ChronoApiClient& api) {
            api.http_post("/api/v1/audio/scenes", api_json::build_scene_cmd("recall", s, morph_ms));
            net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

bool ChronoControlState::save_local_scene_file(const std::string& utf8_path) {
    auto ofs = lanvid::fs::open_ofstream_utf8(utf8_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs << "{\n  \"format\": \"ChronoControlSceneV2\",\n  \"preamps\": [\n";
    for (int i = 0; i < 32; ++i) {
        const auto& p = preamps_[static_cast<size_t>(i)];
        ofs << "    {\"ch\":" << i << ",\"gain\":" << p.gain_db
            << ",\"p48\":" << (p.phantom_48v ? 1 : 0)
            << ",\"pad\":" << (p.pad_20db ? 1 : 0)
            << ",\"hpf\":" << (p.hpf_80hz ? 1 : 0)
            << ",\"phase\":" << (p.polarity_inv ? 1 : 0)
            << ",\"mute\":" << (p.muted ? 1 : 0) << "}" << (i + 1 < 32 ? "," : "") << "\n";
    }
    ofs << "  ],\n  \"cfx\": [\n";
    bool first = true;
    for (int c = 0; c < kDspChannels; ++c) {
        for (int s = 0; s < kDspSlots; ++s) {
            const auto& sl = cfx_slots_[static_cast<size_t>(c)][static_cast<size_t>(s)];
            if (sl.capsule_id == 0) continue;
            if (!first) ofs << ",\n";
            first = false;
            ofs << "    {\"ch\":" << c << ",\"slot\":" << s << ",\"id\":" << sl.capsule_id
                << ",\"byp\":" << (sl.bypassed ? 1 : 0) << ",\"pr\":" << sl.preset_index << "}";
        }
    }
    ofs << "\n  ]\n}\n";
    const bool ok = ofs.good();
    status_banner_ = ok ? ("Сцену збережено: " + utf8_path) : "Помилка запису файлу сцени";
    return ok;
}

bool ChronoControlState::load_local_scene_file(const std::string& utf8_path) {
    auto ifs = lanvid::fs::open_ifstream_utf8(utf8_path, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string js = ss.str();
    if (js.find("ChronoControlScene") == std::string::npos) return false;

    size_t pos = 0;
    while ((pos = js.find("{\"ch\":", pos)) != std::string::npos) {
        const size_t end = js.find('}', pos);
        if (end == std::string::npos) break;
        std::string_view obj(js.data() + pos, end - pos + 1);
        int ch = -1, slot = -1, cid = 0, p48 = 0, pad = 0, hpf = 0, ph = 0, mu = 0, byp = 0, pr = 0;
        float gain = 0.0f;
        api_json::extract_json_int(obj, "ch", ch);
        if (api_json::extract_json_int(obj, "slot", slot) && ch >= 0 && ch < kDspChannels && slot >= 0 && slot < kDspSlots) {
            api_json::extract_json_int(obj, "id", cid);
            api_json::extract_json_int(obj, "byp", byp);
            api_json::extract_json_int(obj, "pr", pr);
            insert_cfx_capsule(ch, slot, static_cast<uint16_t>(cid));
            if (byp != 0) toggle_cfx_bypass(ch, slot);
            if (pr > 0)   select_cfx_preset(ch, slot, pr);
        } else if (ch >= 0 && ch < kPreampChannels && api_json::extract_json_float(obj, "gain", gain)) {
            api_json::extract_json_int(obj, "p48", p48);
            api_json::extract_json_int(obj, "pad", pad);
            api_json::extract_json_int(obj, "hpf", hpf);
            api_json::extract_json_int(obj, "phase", ph);
            api_json::extract_json_int(obj, "mute", mu);
            auto& p = preamps_[static_cast<size_t>(ch)];
            p.phantom_48v  = (p48 != 0);
            p.pad_20db     = (pad != 0);
            p.hpf_80hz     = (hpf != 0);
            p.polarity_inv = (ph != 0);
            p.muted        = (mu != 0);
            set_preamp_gain(ch, gain);
        }
        pos = end + 1;
    }
    status_banner_ = "Завантажено сцену: " + utf8_path;
    return true;
}

void ChronoControlState::save_current_as_profile(const std::string& profile_name) {
    const std::string nm = profile_name.empty() ? endpoint_text_ : profile_name;
    for (auto& pr : profiles_) {
        if (pr.endpoint == endpoint_text_) {
            pr.name     = nm;
            pr.username = username_;
            save_profiles_to_disk();
            return;
        }
    }
    profiles_.insert(profiles_.begin(), ServerProfileEntry{nm, endpoint_text_, username_});
    if (profiles_.size() > 12) profiles_.resize(12);
    save_profiles_to_disk();
}

void ChronoControlState::select_profile(size_t idx) {
    if (idx >= profiles_.size()) return;
    set_endpoint_text(profiles_[idx].endpoint);
    if (!profiles_[idx].username.empty()) {
        set_credentials(profiles_[idx].username, password_);
    }
    trigger_connect();
}

void ChronoControlState::load_profiles_from_disk() {
    profiles_.clear();
    auto ifs = lanvid::fs::open_ifstream_utf8(profiles_file_path_utf8(), std::ios::binary);
    if (ifs.is_open()) {
        std::ostringstream ss;
        ss << ifs.rdbuf();
        const std::string js = ss.str();
        size_t pos = 0;
        while ((pos = js.find('{', pos)) != std::string::npos) {
            const size_t end = js.find('}', pos);
            if (end == std::string::npos) break;
            std::string_view obj(js.data() + pos, end - pos + 1);
            ServerProfileEntry e{};
            if (api_json::extract_json_string(obj, "endpoint", e.endpoint) && !e.endpoint.empty()) {
                if (!api_json::extract_json_string(obj, "name", e.name) || e.name.empty()) e.name = e.endpoint;
                api_json::extract_json_string(obj, "username", e.username);
                if (e.username.empty()) e.username = "admin";
                profiles_.push_back(std::move(e));
            }
            pos = end + 1;
        }
    }
    if (profiles_.empty()) {
        profiles_.push_back(ServerProfileEntry{"ChronoOS Stagebox (mDNS)", kDefaultServerEndpoint, "admin"});
    }
}

void ChronoControlState::save_profiles_to_disk() const {
    auto ofs = lanvid::fs::open_ofstream_utf8(profiles_file_path_utf8(), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return;
    ofs << "{\n  \"profiles\": [\n";
    for (size_t i = 0; i < profiles_.size(); ++i) {
        ofs << "    {\"name\":\"" << api_json::escape_json(profiles_[i].name)
            << "\",\"endpoint\":\"" << api_json::escape_json(profiles_[i].endpoint)
            << "\",\"username\":\"" << api_json::escape_json(profiles_[i].username) << "\"}"
            << (i + 1 < profiles_.size() ? "," : "") << "\n";
    }
    ofs << "  ]\n}\n";
}

void ChronoControlState::apply_telemetry_json(std::string_view js) {
    api_json::extract_json_string(js, "os_version", health_.os_version);
    api_json::extract_json_string(js, "kernel", health_.kernel_ver);
    api_json::extract_json_string(js, "hostname", health_.hostname);
    api_json::extract_json_string(js, "cpu_model", health_.cpu_model);
    api_json::extract_json_string(js, "eth0_ipv4", health_.eth0_ipv4);
    api_json::extract_json_string(js, "active_slot", health_.active_slot);
    api_json::extract_json_string(js, "standby_slot", health_.standby_slot);
    api_json::extract_json_string(js, "ecc_mode", health_.ecc_mode);
    api_json::extract_json_bool(js, "boot_ok", health_.boot_ok);
    api_json::extract_json_bool(js, "on_air_locked", health_.on_air_locked);
    api_json::extract_json_bool(js, "audiod_online", health_.audiod_online);
    api_json::extract_json_bool(js, "eth0_up", health_.eth0_up);
    api_json::extract_json_bool(js, "wg_up", health_.wg_up);
    api_json::extract_json_uint64(js, "uptime_sec", health_.uptime_sec);
    api_json::extract_json_uint64(js, "ecc_ce", health_.ecc_ce);
    api_json::extract_json_uint64(js, "ecc_ue", health_.ecc_ue);

    int pkg_mc = 0, nvme_mc = 0, lufs_x10 = -1200, tp_x10 = -1200;
    if (api_json::extract_json_int(js, "pkg_temp_mc", pkg_mc))  health_.pkg_temp_c  = static_cast<float>(pkg_mc) * 0.001f;
    if (api_json::extract_json_int(js, "nvme_temp_mc", nvme_mc)) health_.nvme_temp_c = static_cast<float>(nvme_mc) * 0.001f;
    if (api_json::extract_json_int(js, "lufs_i_x10", lufs_x10)) health_.lufs_i      = static_cast<float>(lufs_x10) * 0.1f;
    if (api_json::extract_json_int(js, "tp_dbtp_x10", tp_x10))  health_.true_peak_dbtp = static_cast<float>(tp_x10) * 0.1f;

    uint64_t free_b = 0;
    if (api_json::extract_json_uint64(js, "rec_free_bytes", free_b)) {
        health_.rec_free_gib = static_cast<float>(static_cast<double>(free_b) / (1024.0 * 1024.0 * 1024.0));
    }
    api_json::extract_json_float(js, "rec_free_hours", health_.rec_free_hours);

    float wp99 = 0.0f, wmax = 0.0f;
    if (api_json::extract_json_float(js, "rt_jitter_p99_us", wp99)) health_.worst_p99_us = wp99;
    if (api_json::extract_json_float(js, "rt_jitter_max_us", wmax)) health_.worst_max_us = wmax;

    std::vector<int> peaks64;
    if (api_json::extract_json_int_array(js, "peaks64", peaks64)) {
        for (size_t i = 0; i < peaks64.size() && i < 64; ++i) {
            preamps_[i].peak_dbfs = static_cast<float>(peaks64[i]) * 0.1f;
        }
    }

    // Parse 12 Xeon core entries in "cores":[{...},...]
    const size_t cpos = js.find("\"cores\":[");
    if (cpos != std::string_view::npos) {
        size_t p = cpos + 9;
        const size_t cend = js.find(']', p);
        while (p < cend && p != std::string_view::npos) {
            const size_t ob = js.find('{', p);
            if (ob == std::string_view::npos || ob >= cend) break;
            const size_t cb = js.find('}', ob);
            if (cb == std::string_view::npos || cb > cend) break;
            std::string_view cobj = js.substr(ob, cb - ob + 1);
            int cid = -1, plane = 0, uperm = 0, mhz = 0, tmc = 0;
            int jmin = 0, javg = 0, jp99 = 0, jmax = 0;
            if (api_json::extract_json_int(cobj, "id", cid) && cid >= 0 && cid < kXeonCores) {
                auto& ci = cores_[static_cast<size_t>(cid)];
                ci.core_id = cid;
                if (api_json::extract_json_int(cobj, "plane", plane))          ci.plane_role    = plane;
                if (api_json::extract_json_int(cobj, "usage_permille", uperm)) ci.usage_pct     = static_cast<float>(uperm) * 0.1f;
                if (api_json::extract_json_int(cobj, "mhz", mhz))              ci.freq_mhz      = mhz;
                if (api_json::extract_json_int(cobj, "temp_mc", tmc))          ci.temp_c        = static_cast<float>(tmc) * 0.001f;
                if (api_json::extract_json_int(cobj, "jitter_min_ns", jmin))   ci.jitter_min_us = static_cast<float>(jmin) * 0.001f;
                if (api_json::extract_json_int(cobj, "jitter_avg_ns", javg))   ci.jitter_avg_us = static_cast<float>(javg) * 0.001f;
                if (api_json::extract_json_int(cobj, "jitter_p99_ns", jp99))   ci.jitter_p99_us = static_cast<float>(jp99) * 0.001f;
                if (api_json::extract_json_int(cobj, "jitter_max_ns", jmax))   ci.jitter_max_us = static_cast<float>(jmax) * 0.001f;

                std::move(ci.hist_max_us.begin() + 1, ci.hist_max_us.end(), ci.hist_max_us.begin());
                std::move(ci.hist_p99_us.begin() + 1, ci.hist_p99_us.end(), ci.hist_p99_us.begin());
                ci.hist_max_us.back() = ci.jitter_max_us;
                ci.hist_p99_us.back() = ci.jitter_p99_us;
            }
            p = cb + 1;
        }
    }
}

void ChronoControlState::apply_audio_state_json(std::string_view js) {
    api_json::extract_json_bool(js, "audiod_online", health_.audiod_online);
    int rec_st = 0, rt_al = 0, davg = 0, dmax = 0, routes = 256, sc_id = 0;
    if (api_json::extract_json_int(js, "rf64_rec_state", rec_st))       health_.rf64_recording  = (rec_st == 2);
    if (api_json::extract_json_int(js, "rt_alloc_count", rt_al))        health_.rt_alloc_count  = static_cast<uint32_t>(rt_al);
    if (api_json::extract_json_int(js, "dsp_proc_us_avg", davg))        health_.dsp_proc_avg_us = static_cast<uint32_t>(davg);
    if (api_json::extract_json_int(js, "dsp_proc_us_max", dmax))        health_.dsp_proc_max_us = static_cast<uint32_t>(dmax);
    if (api_json::extract_json_int(js, "matrix_active_routes", routes)) health_.active_routes   = static_cast<uint32_t>(routes);
    if (api_json::extract_json_int(js, "active_scene_id", sc_id))       health_.active_scene_id = sc_id;
    api_json::extract_json_uint64(js, "rf64_written_frames", health_.rf64_frames);
    api_json::extract_json_string(js, "alsa_card_name", health_.alsa_card);
    api_json::extract_json_string(js, "rf64_filename", health_.rf64_filename);

    std::vector<int> pa_pk;
    if (api_json::extract_json_int_array(js, "stage_pa_peak_x10", pa_pk) && pa_pk.size() >= 2) {
        health_.pa_peak_l_dbfs = static_cast<float>(pa_pk[0]) * 0.1f;
        health_.pa_peak_r_dbfs = static_cast<float>(pa_pk[1]) * 0.1f;
    }

    // Parse "channels":[{...}] without overriding actively pending slider drags
    const size_t chpos = js.find("\"channels\":[");
    if (chpos != std::string_view::npos) {
        size_t p = chpos + 12;
        while (p < js.size()) {
            const size_t ob = js.find('{', p);
            if (ob == std::string_view::npos) break;
            const size_t cb = js.find('}', ob);
            if (cb == std::string_view::npos) break;
            std::string_view cobj = js.substr(ob, cb - ob + 1);
            int ch = -1;
            if (!api_json::extract_json_int(cobj, "ch", ch) || ch < 0 || ch >= kPreampChannels) break;

            bool has_pending = false;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                has_pending = (coalesced_preamps_.find(ch) != coalesced_preamps_.end());
            }
            auto& dst = preamps_[static_cast<size_t>(ch)];
            api_json::extract_json_string(cobj, "name", dst.name);
            int pk = -1200, clp = 0;
            if (api_json::extract_json_int(cobj, "peak_x10", pk)) dst.peak_dbfs = static_cast<float>(pk) * 0.1f;
            if (api_json::extract_json_int(cobj, "clip", clp))    dst.clip_latched = (clp != 0);
            if (!has_pending) {
                int pre = 0, p48 = 0, pad = 0, ph = 0, mu = 0;
                if (api_json::extract_json_int(cobj, "preamp_x10", pre))  dst.gain_db      = static_cast<float>(pre) * 0.1f;
                if (api_json::extract_json_int(cobj, "phantom_48v", p48)) dst.phantom_48v  = (p48 != 0);
                if (api_json::extract_json_int(cobj, "pad_on", pad))      dst.pad_20db     = (pad != 0);
                if (api_json::extract_json_int(cobj, "phase_inv", ph))    dst.polarity_inv = (ph != 0);
                if (api_json::extract_json_int(cobj, "muted", mu))        dst.muted        = (mu != 0);
            }
            p = cb + 1;
            if (p < js.size() && js[p] == ']') break;
        }
    }
}

void ChronoControlState::apply_cfx_state_json(std::string_view js) {
    size_t pos = 0;
    while ((pos = js.find("{\"ch\":", pos)) != std::string_view::npos) {
        const size_t next_ch = js.find("{\"ch\":", pos + 6);
        std::string_view blk = (next_ch != std::string_view::npos) ? js.substr(pos, next_ch - pos) : js.substr(pos);
        int ch = -1;
        if (api_json::extract_json_int(blk, "ch", ch) && ch >= 0 && ch < kDspChannels) {
            size_t sp = 0;
            while ((sp = blk.find("{\"slot\":", sp)) != std::string_view::npos) {
                const size_t se = blk.find('}', sp);
                if (se == std::string_view::npos) break;
                std::string_view sobj = blk.substr(sp, se - sp + 1);
                int slot = -1, cid = 0, pr = 0;
                bool byp = false;
                if (api_json::extract_json_int(sobj, "slot", slot) && slot >= 0 && slot < kDspSlots) {
                    auto& dst = cfx_slots_[static_cast<size_t>(ch)][static_cast<size_t>(slot)];
                    if (api_json::extract_json_int(sobj, "capsule_id", cid))   dst.capsule_id   = static_cast<uint16_t>(cid);
                    if (api_json::extract_json_bool(sobj, "bypassed", byp))    dst.bypassed     = byp;
                    if (api_json::extract_json_int(sobj, "preset_index", pr))  dst.preset_index = pr;
                    std::vector<int> px;
                    if (api_json::extract_json_int_array(sobj, "params_x1000", px)) {
                        for (size_t k = 0; k < 4 && k < px.size(); ++k) {
                            dst.params[k] = std::clamp(static_cast<float>(px[k]) * 0.001f, 0.0f, 1.0f);
                        }
                    }
                }
                sp = se + 1;
            }
        }
        if (next_ch == std::string_view::npos) break;
        pos = next_ch;
    }
}

void ChronoControlState::apply_iem_state_json(std::string_view js) {
    size_t pos = 0;
    while ((pos = js.find("{\"bus\":", pos)) != std::string_view::npos) {
        const size_t end = js.find('}', pos);
        if (end == std::string_view::npos) break;
        std::string_view bobj = js.substr(pos, end - pos + 1);
        int bus1 = 0;
        if (api_json::extract_json_int(bobj, "bus", bus1) && bus1 >= 1 && bus1 <= kIemBuses) {
            const int b = bus1 - 1;
            bool pending = false;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                pending = (coalesced_iem_.find(b) != coalesced_iem_.end());
            }
            if (!pending) {
                auto& dst = iem_buses_[static_cast<size_t>(b)];
                int mg = 0;
                bool eq = true, cmp = true, rev = false, lim = true;
                if (api_json::extract_json_int(bobj, "master_gain_x10", mg))  dst.master_db  = static_cast<float>(mg) * 0.1f;
                if (api_json::extract_json_bool(bobj, "eq_on", eq))           dst.eq_on      = eq;
                if (api_json::extract_json_bool(bobj, "comp_on", cmp))        dst.comp_on    = cmp;
                if (api_json::extract_json_bool(bobj, "reverb_on", rev))      dst.reverb_on  = rev;
                if (api_json::extract_json_bool(bobj, "limiter_on", lim))     dst.limiter_on = lim;
                api_json::extract_json_int(bobj, "low_db_x10", dst.low_db_x10);
                api_json::extract_json_int(bobj, "mid_db_x10", dst.mid_db_x10);
                api_json::extract_json_int(bobj, "high_db_x10", dst.high_db_x10);
                api_json::extract_json_int(bobj, "reverb_mix_pct", dst.reverb_mix_pct);
                api_json::extract_json_int(bobj, "width_pct", dst.width_pct);
                api_json::extract_json_int(bobj, "ceiling_db_x10", dst.ceiling_db_x10);
            }
        }
        pos = end + 1;
    }
}

void ChronoControlState::apply_fabric_state_json(std::string_view js) {
    fabric_nodes_.clear();
    size_t pos = 0;
    while ((pos = js.find("\"node_id\":", pos)) != std::string_view::npos) {
        const size_t ob = js.rfind('{', pos);
        const size_t next_n = js.find("\"node_id\":", pos + 10);
        std::string_view blk = (next_n != std::string_view::npos)
                                   ? js.substr(ob != std::string_view::npos ? ob : pos, next_n - (ob != std::string_view::npos ? ob : pos))
                                   : js.substr(ob != std::string_view::npos ? ob : pos);
        FabricNodeSummary n{};
        if (api_json::extract_json_string(blk, "node_id", n.node_id) && !n.node_id.empty()) {
            api_json::extract_json_string(blk, "ip", n.ip);
            api_json::extract_json_bool(blk, "is_stagebox", n.is_stagebox);
            size_t dp = 0;
            while ((dp = blk.find("\"dev_id\":", dp)) != std::string_view::npos) { ++n.device_count; dp += 9; }
            fabric_nodes_.push_back(std::move(n));
        }
        if (next_n == std::string_view::npos) break;
        pos = next_n;
    }
}

void ChronoControlState::apply_ptp_ltc_json(std::string_view js) {
    api_json::extract_json_string(js, "ltc_timecode", health_.ptp_ltc_tc);
}

void ChronoControlState::apply_quick_air_json(std::string_view js) {
    bool act = false, lp = true;
    int src = 1, ch = 64, mst = 0, sub = 0, ain = 2, sr = 48000;
    if (api_json::extract_json_bool(js, "active", act))       quick_air_.active = act;
    if (api_json::extract_json_bool(js, "loop_enabled", lp))  quick_air_.loop_enabled = lp;
    if (api_json::extract_json_int(js, "source", src) && act) quick_air_.source = src;
    if (api_json::extract_json_int(js, "channels", ch) && act && ch > 0) quick_air_.channels = ch;
    if (api_json::extract_json_int(js, "mt_state", mst))      quick_air_.mt_state = mst;
    if (api_json::extract_json_int(js, "subscribers", sub))   quick_air_.subscribers = static_cast<uint32_t>(std::max(0, sub));
    if (api_json::extract_json_int(js, "alsa_in_ch", ain))    quick_air_.alsa_in_ch = std::max(1, ain);
    if (api_json::extract_json_int(js, "mt_sample_rate", sr) && sr > 0) quick_air_.sample_rate = static_cast<uint32_t>(sr);
    api_json::extract_json_uint64(js, "mt_pos_frame", quick_air_.pos_frame);
    api_json::extract_json_uint64(js, "mt_total_frames", quick_air_.total_frames);
    api_json::extract_json_string(js, "label", quick_air_.label);
    api_json::extract_json_string(js, "alsa_card", quick_air_.alsa_card);

    std::vector<int> pks;
    if (api_json::extract_json_int_array(js, "peaks_x10", pks)) {
        for (size_t i = 0; i < 256; ++i) {
            quick_air_.peaks_dbfs[i] = (i < pks.size()) ? (static_cast<float>(pks[i]) * 0.1f) : -120.0f;
        }
    }

    // Rebuild available multitrack sessions + vault concerts list while preserving selected entry ID
    std::string prev_id = (!quick_air_.entries.empty() && quick_air_.selected_entry >= 0 &&
                           quick_air_.selected_entry < static_cast<int>(quick_air_.entries.size()))
                              ? quick_air_.entries[static_cast<size_t>(quick_air_.selected_entry)].id
                              : "builtin";
    std::vector<QuickAirSessionEntry> next_entries;
    next_entries.push_back(QuickAirSessionEntry{"builtin", "builtin", "★ Вбудований музичний ансамбль (0 файлів)", 64});

    const size_t spos = js.find("\"sessions\":[");
    if (spos != std::string_view::npos) {
        size_t p = spos + 12;
        const size_t vpos = js.find("\"vault_files\":[", p);
        const size_t send = (vpos != std::string_view::npos) ? vpos : js.size();
        while (p < send) {
            const size_t ob = js.find('{', p);
            if (ob == std::string_view::npos || ob >= send) break;
            const size_t cb = js.find('}', ob);
            if (cb == std::string_view::npos || cb > send) break;
            std::string_view sobj = js.substr(ob, cb - ob + 1);
            std::string sid, stitle;
            int sch = 64;
            if (api_json::extract_json_string(sobj, "id", sid) && !sid.empty() && sid != "builtin_ensemble") {
                api_json::extract_json_string(sobj, "title", stitle);
                api_json::extract_json_int(sobj, "channels", sch);
                next_entries.push_back(QuickAirSessionEntry{
                    "session", sid, (stitle.empty() ? sid : stitle) + " (" + std::to_string(sch) + " кан.)", sch});
            }
            p = cb + 1;
        }
    }
    const size_t vpos = js.find("\"vault_files\":[");
    if (vpos != std::string_view::npos) {
        size_t p = vpos + 15;
        while (p < js.size()) {
            const size_t ob = js.find('{', p);
            if (ob == std::string_view::npos) break;
            const size_t cb = js.find('}', ob);
            if (cb == std::string_view::npos) break;
            std::string_view vobj = js.substr(ob, cb - ob + 1);
            std::string vnm;
            if (api_json::extract_json_string(vobj, "name", vnm) && !vnm.empty()) {
                next_entries.push_back(QuickAirSessionEntry{"vault", vnm, "Архів RF64: " + vnm, 256});
            }
            p = cb + 1;
        }
    }
    quick_air_.entries = std::move(next_entries);
    quick_air_.selected_entry = 0;
    for (size_t i = 0; i < quick_air_.entries.size(); ++i) {
        if (quick_air_.entries[i].id == prev_id) {
            quick_air_.selected_entry = static_cast<int>(i);
            break;
        }
    }
}

void ChronoControlState::start_worker() {
    std::lock_guard<std::mutex> lk(mtx_);
    stop_worker_ = false;
    worker_ep_   = ServerEndpoint::parse(endpoint_text_);
    worker_user_ = username_;
    worker_pass_ = password_;
    worker_th_   = std::thread(&ChronoControlState::worker_loop, this);
}

void ChronoControlState::stop_worker() {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        stop_worker_ = true;
    }
    cv_.notify_all();
    if (worker_th_.joinable()) worker_th_.join();
}

void ChronoControlState::enqueue_job(std::function<void(ChronoApiClient&)> fn) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (jobs_.size() < 64) jobs_.push_back(std::move(fn));
    }
    cv_.notify_one();
}

void ChronoControlState::worker_loop() {
    ChronoApiClient api;
    auto last_fast_poll = std::chrono::steady_clock::now() - std::chrono::seconds(2);
    auto last_slow_poll = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    bool worker_authed  = false;

    while (true) {
        std::function<void(ChronoApiClient&)> job;
        std::unordered_map<int, PreampNetCmd>   pre_batch;
        std::unordered_map<int, CfxParamNetCmd> cfx_batch;
        std::unordered_map<int, MatrixNetCmd>   mtx_batch;
        std::unordered_map<int, IemNetCmd>      iem_batch;
        std::unordered_map<int, int>            aux_batch;
        ServerEndpoint ep;
        std::string user, pass;
        bool do_login = false;
        bool poll_on  = false;

        {
            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait_for(lk, std::chrono::milliseconds(60), [&]() {
                return stop_worker_ || want_login_ || !jobs_.empty() ||
                       !coalesced_preamps_.empty() || !coalesced_cfx_params_.empty() ||
                       !coalesced_matrix_.empty() || !coalesced_iem_.empty() ||
                       !coalesced_aux_master_.empty();
            });
            if (stop_worker_) break;
            ep       = worker_ep_;
            user     = worker_user_;
            pass     = worker_pass_;
            poll_on  = poll_enabled_;
            do_login = want_login_;
            want_login_ = false;
            if (!jobs_.empty()) {
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            pre_batch.swap(coalesced_preamps_);
            cfx_batch.swap(coalesced_cfx_params_);
            mtx_batch.swap(coalesced_matrix_);
            iem_batch.swap(coalesced_iem_);
            aux_batch.swap(coalesced_aux_master_);
        }

        api.set_endpoint(ep);

        if (do_login) {
            api.disconnect_keepalive();
            auto r = api.post_auth_login(user, pass, 1800);
            std::string tok, role;
            if (r.ok && api_json::extract_json_string(r.body, "token", tok) && !tok.empty()) {
                api_json::extract_json_string(r.body, "role", role);
                if (role.empty()) role = "Admin";
                api.set_bearer_token(tok);
                worker_authed = true;
                std::lock_guard<std::mutex> lk(mtx_);
                inbox_.has_auth_event = true;
                inbox_.connected      = true;
                inbox_.authenticated  = true;
                inbox_.connecting     = false;
                inbox_.auth_role      = role;
                inbox_.banner         = "Підключено до " + ep.to_string() + " (Роль: " + role + ")";
            } else {
                worker_authed = false;
                api.set_bearer_token({});
                std::lock_guard<std::mutex> lk(mtx_);
                inbox_.has_auth_event = true;
                inbox_.connected      = (r.status_code > 0);
                inbox_.authenticated  = false;
                inbox_.connecting     = false;
                inbox_.banner         = (r.status_code == 401 || r.status_code == 403)
                                            ? ("Помилка авторизації (" + std::to_string(r.status_code) + "): перевірте логін/пароль")
                                            : ("Немає зв'язку з " + ep.to_string() + " (" + r.error + ")");
            }
            last_fast_poll = std::chrono::steady_clock::now() - std::chrono::seconds(2);
            last_slow_poll = std::chrono::steady_clock::now() - std::chrono::seconds(5);
        }

        if (job) {
            job(api);
        }

        if (poll_on && worker_authed) {
            for (const auto& kv : pre_batch) {
                const auto& c = kv.second;
                api.http_post("/api/v1/cspl2/preamp",
                              api_json::build_cspl2_preamp(c.ch0 + 1, c.gain_db, c.p48, c.pad, c.hpf, c.phase, c.muted));
                net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
            }
            for (const auto& kv : cfx_batch) {
                const auto& c = kv.second;
                api.http_post("/api/v1/dsp/cfx/param", api_json::build_cfx_param(c.ch0, c.slot, c.pidx, c.val));
                net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
            }
            for (const auto& kv : mtx_batch) {
                const auto& c = kv.second;
                api.http_post("/api/v1/fabric/route", api_json::build_fabric_route(c.src, c.dst, c.connected, 0.0f));
                api.http_post("/api/v1/audio/matrix_xp", api_json::build_matrix_xp(c.src, c.dst, c.connected, 0.0f));
                net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
            }
            for (const auto& kv : aux_batch) {
                api.http_post("/api/v1/audio/aux", api_json::build_aux_master(kv.first + 1, kv.second));
                net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
            }
            for (const auto& kv : iem_batch) {
                const auto& st = kv.second.st;
                api.http_post("/api/v1/iem/bus-dsp",
                              api_json::build_iem_bus_dsp(kv.second.bus0 + 1, st.eq_on, st.comp_on, st.reverb_on,
                                                          st.limiter_on, st.low_db_x10, st.mid_db_x10, st.high_db_x10,
                                                          st.reverb_mix_pct, st.width_pct, st.ceiling_db_x10));
                net_sent_cmds_.fetch_add(1, std::memory_order_relaxed);
            }

            const auto now = std::chrono::steady_clock::now();
            if (now - last_fast_poll >= std::chrono::milliseconds(160)) {
                last_fast_poll = now;
                auto rt = api.get_telemetry();
                if (rt.ok) {
                    auto ra = api.get_audio_state();
                    auto rq = api.http_get("/api/v1/quick-air/status", 500);
                    std::lock_guard<std::mutex> lk(mtx_);
                    inbox_.has_telemetry = true;
                    inbox_.telemetry_js  = std::move(rt.body);
                    if (ra.ok) {
                        inbox_.has_audio = true;
                        inbox_.audio_js  = std::move(ra.body);
                    }
                    if (rq.ok) {
                        inbox_.has_quick_air = true;
                        inbox_.quick_air_js  = std::move(rq.body);
                    }
                } else if (rt.status_code == 401 || rt.status_code == 403) {
                    worker_authed = false;
                    std::lock_guard<std::mutex> lk(mtx_);
                    inbox_.has_auth_event = true;
                    inbox_.connected      = true;
                    inbox_.authenticated  = false;
                    inbox_.banner         = "Сесія завершилась (401) — увійдіть повторно";
                } else {
                    std::lock_guard<std::mutex> lk(mtx_);
                    inbox_.has_auth_event = true;
                    inbox_.connected      = false;
                    inbox_.authenticated  = false;
                    inbox_.banner         = "Втрачено зв'язок із " + ep.to_string() + " (" + rt.error + ")";
                    poll_enabled_         = false;
                }
            }

            if (worker_authed && (now - last_slow_poll >= std::chrono::milliseconds(900))) {
                last_slow_poll = now;
                auto rc = api.get_cfx_state();
                auto ri = api.get_iem_state();
                auto rf = api.get_fabric_state();
                auto rp = api.get_sync_ptp_ltc();
                std::lock_guard<std::mutex> lk(mtx_);
                if (rc.ok) { inbox_.has_cfx    = true; inbox_.cfx_js    = std::move(rc.body); }
                if (ri.ok) { inbox_.has_iem    = true; inbox_.iem_js    = std::move(ri.body); }
                if (rf.ok) { inbox_.has_fabric = true; inbox_.fabric_js = std::move(rf.body); }
                if (rp.ok) { inbox_.has_ptp    = true; inbox_.ptp_js    = std::move(rp.body); }
            }
        }
    }
}

}  // namespace chrono_control
