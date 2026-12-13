#include "lanvid/ullc_ios_c_api.h"
#include "lanvid/lanvid_types.h"

#include <cstdio>
#include <cstring>
#include <new>
#include <string>

#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
#include "ullc/ios_live_tx.hpp"
#endif

struct LvIosUllcTxHandle {
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    ullc::UllcIosLiveTransmitter tx;
#else
    int unused = 0;
#endif
};

extern "C" {

void lv_ios_ullc_tx_config_default(LV_IosUllcTxConfig* cfg) {
    if (!cfg) return;
    std::memset(cfg, 0, sizeof(*cfg));
    std::snprintf(cfg->dst_ip, sizeof(cfg->dst_ip), "127.0.0.1");
    cfg->dst_port             = 51220u;
    cfg->stream_id            = 1u;
    cfg->width                = 1920u;
    cfg->height               = 1080u;
    cfg->on_air_kbps          = 35000u;
    cfg->preview_kbps         = 12000u;
    cfg->auto_tally_bitrate   = 1u;
    cfg->initial_tally_on_air = 1u;
    cfg->initial_epoch_id     = 1u;
    cfg->enable_warm_standby  = 0u;
    cfg->enable_core_motion   = 1u;
    cfg->audit_slot_hash      = 0u;
    cfg->target_fps           = 60u;
}

LvIosUllcTxHandle* lv_ios_ullc_tx_create(void) {
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    return new (std::nothrow) LvIosUllcTxHandle();
#else
    return nullptr;
#endif
}

void lv_ios_ullc_tx_destroy(LvIosUllcTxHandle* handle) {
    if (!handle) return;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    handle->tx.stop();
#endif
    delete handle;
}

int lv_ios_ullc_tx_start(LvIosUllcTxHandle* handle, const LV_IosUllcTxConfig* cfg) {
    if (!handle || !cfg) return LV_ERR_INVALID_ARG;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    ullc::IosLiveTxConfig ucfg{};
    ucfg.dst_ipv4             = cfg->dst_ip;
    ucfg.dst_port             = cfg->dst_port ? cfg->dst_port : 51220u;
    ucfg.stream_id            = cfg->stream_id ? cfg->stream_id : 1u;
    ucfg.width                = cfg->width ? cfg->width : 1920u;
    ucfg.height               = cfg->height ? cfg->height : 1080u;
    ucfg.target_fps           = (cfg->target_fps >= 15u && cfg->target_fps <= 60u) ? cfg->target_fps : 60u;
    ucfg.on_air_kbps          = cfg->on_air_kbps ? cfg->on_air_kbps : 35000u;
    ucfg.preview_kbps         = cfg->preview_kbps ? cfg->preview_kbps : 12000u;
    ucfg.auto_tally_bitrate   = (cfg->auto_tally_bitrate != 0u);
    ucfg.initial_tally_on_air = cfg->initial_tally_on_air ? 1u : 0u;
    ucfg.initial_epoch_id     = cfg->initial_epoch_id ? cfg->initial_epoch_id : 1u;
    ucfg.enable_warm_standby  = (cfg->enable_warm_standby != 0u);
    ucfg.enable_core_motion   = (cfg->enable_core_motion != 0u);
    ucfg.audit_slot_hash      = (cfg->audit_slot_hash != 0u);
    return handle->tx.start(ucfg) ? LV_OK : LV_ERR_CODEC;
#else
    (void)handle;
    (void)cfg;
    return LV_ERR_UNSUPPORTED;
#endif
}

void lv_ios_ullc_tx_stop(LvIosUllcTxHandle* handle) {
    if (!handle) return;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    handle->tx.stop();
#endif
}

int lv_ios_ullc_tx_is_running(const LvIosUllcTxHandle* handle) {
    if (!handle) return 0;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    return handle->tx.is_running() ? 1 : 0;
#else
    return 0;
#endif
}

uint16_t lv_ios_ullc_tx_canonical_ctrl_port(const LvIosUllcTxHandle* handle) {
    if (!handle) return 0u;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    return handle->tx.canonical_ctrl_port();
#else
    return 0u;
#endif
}

uint16_t lv_ios_ullc_tx_cs4_video_port(const LvIosUllcTxHandle* handle) {
    if (!handle) return 0u;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    return handle->tx.cs4_video_port();
#else
    return 0u;
#endif
}

uint8_t lv_ios_ullc_tx_reconfigure(LvIosUllcTxHandle* handle,
                                   uint32_t on_air_kbps,
                                   uint32_t preview_kbps,
                                   int      auto_tally_bitrate,
                                   uint32_t width,
                                   uint32_t height) {
    return lv_ios_ullc_tx_reconfigure_ex(handle, on_air_kbps, preview_kbps, auto_tally_bitrate, width, height, 0u);
}

uint8_t lv_ios_ullc_tx_reconfigure_ex(LvIosUllcTxHandle* handle,
                                      uint32_t on_air_kbps,
                                      uint32_t preview_kbps,
                                      int      auto_tally_bitrate,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t target_fps) {
    if (!handle) return 0u;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    return handle->tx.reconfigure(on_air_kbps, preview_kbps, auto_tally_bitrate != 0, width, height, target_fps);
#else
    (void)on_air_kbps; (void)preview_kbps; (void)auto_tally_bitrate; (void)width; (void)height; (void)target_fps;
    return 0u;
#endif
}

uint8_t lv_ios_ullc_tx_bump_epoch_lens(LvIosUllcTxHandle* handle,
                                       float fx_px,
                                       float fy_px,
                                       float cx_px,
                                       float cy_px,
                                       int   is_front_camera) {
    if (!handle) return 0u;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    return handle->tx.bump_epoch_for_lens_switch(fx_px, fy_px, cx_px, cy_px, is_front_camera != 0);
#else
    (void)fx_px; (void)fy_px; (void)cx_px; (void)cy_px; (void)is_front_camera;
    return 0u;
#endif
}

void lv_ios_ullc_tx_set_thermal_state(LvIosUllcTxHandle* handle, int ns_thermal_state) {
    if (!handle) return;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    handle->tx.set_thermal_state(ns_thermal_state);
#else
    (void)ns_thermal_state;
#endif
}

void lv_ios_ullc_tx_notify_keepalive(LvIosUllcTxHandle* handle) {
    if (!handle) return;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    handle->tx.notify_lvsp_keepalive();
#endif
}

int lv_ios_ullc_tx_push_sample_buffer(LvIosUllcTxHandle* handle,
                                      const void* cm_sample_buffer,
                                      const void* session_sync_clock,
                                      int64_t did_output_host_ns,
                                      int64_t exposure_ns,
                                      float   iso,
                                      float   fx_px,
                                      float   fy_px,
                                      float   cx_px,
                                      float   cy_px,
                                      int     is_front_camera) {
    if (!handle || !cm_sample_buffer) return LV_ERR_INVALID_ARG;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    const bool ok = handle->tx.push_sample_buffer(
        const_cast<void*>(cm_sample_buffer),
        const_cast<void*>(session_sync_clock),
        did_output_host_ns,
        exposure_ns,
        iso,
        fx_px,
        fy_px,
        cx_px,
        cy_px,
        is_front_camera != 0);
    return ok ? LV_OK : LV_ERR_NOT_RUNNING;
#else
    (void)session_sync_clock; (void)did_output_host_ns; (void)exposure_ns;
    (void)iso; (void)fx_px; (void)fy_px; (void)cx_px; (void)cy_px; (void)is_front_camera;
    return LV_ERR_UNSUPPORTED;
#endif
}

int lv_ios_ullc_tx_push_planar_yuv420(LvIosUllcTxHandle* handle,
                                      const uint8_t* y_plane, int y_stride,
                                      const uint8_t* cb_plane, const uint8_t* cr_plane, int uv_stride,
                                      int width, int height,
                                      int64_t pts_host_ns,
                                      int64_t exposure_ns) {
    if (!handle || !y_plane || !cb_plane || !cr_plane) return LV_ERR_INVALID_ARG;
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    const bool ok = handle->tx.push_planar_yuv420(
        y_plane, y_stride, cb_plane, cr_plane, uv_stride, width, height, pts_host_ns, exposure_ns);
    return ok ? LV_OK : LV_ERR_NOT_RUNNING;
#else
    (void)y_stride; (void)uv_stride; (void)width; (void)height; (void)pts_host_ns; (void)exposure_ns;
    return LV_ERR_UNSUPPORTED;
#endif
}

int lv_ios_ullc_tx_get_stats(const LvIosUllcTxHandle* handle, LV_IosUllcTxStats* out_stats) {
    if (!handle || !out_stats) return LV_ERR_INVALID_ARG;
    std::memset(out_stats, 0, sizeof(*out_stats));
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    const ullc::IosLiveTxStats st = handle->tx.stats();
    out_stats->frames_captured          = st.frames_captured;
    out_stats->frames_encoded           = st.frames_encoded;
    out_stats->frames_dropped_busy      = st.frames_dropped_busy;
    out_stats->pkts_sent                = st.pkts_sent;
    out_stats->fec_repair_sent          = st.fec_repair_sent;
    out_stats->ctrl_cs6_rx              = st.ctrl_cs6_rx;
    out_stats->ctrl_dscp48_rx           = st.ctrl_dscp48_rx;
    out_stats->hash_checks              = st.hash_checks;
    out_stats->hash_matches             = st.hash_matches;
    out_stats->hash_mismatches          = st.hash_mismatches;
    out_stats->idr_frames_sent          = st.idr_frames_sent;
    out_stats->awdl_excursions_observed = st.awdl_excursions_observed;
    out_stats->imu_samples_rx           = st.imu_samples_rx;
    out_stats->ois_4dof_accepted        = st.ois_4dof_accepted;
    out_stats->whip_holdoff_remaining   = st.whip_holdoff_remaining;
    out_stats->last_rx_fec_healed       = st.last_rx_fec_healed;
    out_stats->last_delta_q4            = st.last_delta_q4;
    out_stats->last_hold_delay_us       = st.last_hold_delay_us;
    out_stats->canonical_ctrl_port      = st.canonical_ctrl_port;
    out_stats->cs4_video_port           = st.cs4_video_port;
    out_stats->active_width             = st.active_width;
    out_stats->active_height            = st.active_height;
    out_stats->target_kbps              = st.target_kbps;
    out_stats->last_tally_on_air        = st.last_tally_on_air;
    out_stats->active_epoch_id          = st.active_epoch_id;
    out_stats->clean_slot_count         = st.clean_slot_count;
    out_stats->pinned_slot_idx          = st.pinned_slot_idx;
    out_stats->thermal_state            = st.thermal_state;
    out_stats->probe_sub_shift          = st.probe_sub_shift;
    out_stats->warm_standby             = st.warm_standby ? 1u : 0u;
    out_stats->ref_excludes_l2_active   = st.ref_excludes_l2_active ? 1u : 0u;
    out_stats->metal_active             = st.metal_active ? 1u : 0u;
    out_stats->avg_metal_gpu_ms         = st.avg_metal_gpu_ms;
    out_stats->last_metal_gpu_ms        = st.last_metal_gpu_ms;
    out_stats->avg_b0_ready_ms          = st.avg_b0_ready_ms;
    out_stats->avg_rans_ms              = st.avg_rans_ms;
    out_stats->avg_total_enc_ms         = st.avg_total_enc_ms;
    out_stats->inst_bitrate_mbps        = st.inst_bitrate_mbps;
    out_stats->avg_bitrate_mbps         = st.avg_bitrate_mbps;
    out_stats->rtt_p50_ms               = st.rtt_p50_ms;
    out_stats->max_awdl_gap_ms          = st.max_awdl_gap_ms;
    out_stats->t_hal_p50_ms             = st.t_hal_p50_ms;
    out_stats->t_hal_p95_ms             = st.t_hal_p95_ms;
    out_stats->t_hal_max_ms             = st.t_hal_max_ms;
    out_stats->t_queue_p50_ms           = st.t_queue_p50_ms;
    out_stats->t_queue_p95_ms           = st.t_queue_p95_ms;
    out_stats->t_queue_max_ms           = st.t_queue_max_ms;
    out_stats->sensor_fps               = st.sensor_fps;
    out_stats->last_exposure_ms         = st.last_exposure_ms;
    out_stats->last_iso                 = st.last_iso;
    out_stats->last_omega_deg_s          = st.last_omega_deg_s;
    std::snprintf(out_stats->gpu_name, sizeof(out_stats->gpu_name), "%s", st.gpu_name.c_str());
    return LV_OK;
#else
    return LV_ERR_UNSUPPORTED;
#endif
}

int lv_ios_ullc_tx_format_summary(const LvIosUllcTxHandle* handle, char* out_buf, size_t cap) {
    if (!handle || !out_buf || cap == 0u) return LV_ERR_INVALID_ARG;
    out_buf[0] = '\0';
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    const std::string s = handle->tx.format_summary();
    std::snprintf(out_buf, cap, "%s", s.c_str());
    return LV_OK;
#else
    return LV_ERR_UNSUPPORTED;
#endif
}

int lv_ios_ullc_run_m6_selftest(const char* pair_combo_bin_path,
                                char*       out_report_buf,
                                size_t      cap) {
    if (out_report_buf && cap > 0u) out_report_buf[0] = '\0';
#if defined(__APPLE__) && defined(LANVID_HAS_IOS_ULLC_TX)
    std::string report;
    const bool ok = ullc::run_ios_m6_on_device_selftest(pair_combo_bin_path, report);
    if (out_report_buf && cap > 0u) {
        std::snprintf(out_report_buf, cap, "%s", report.c_str());
    }
    return ok ? LV_OK : LV_ERR_CODEC;
#else
    (void)pair_combo_bin_path;
    return LV_ERR_UNSUPPORTED;
#endif
}

} // extern "C"
