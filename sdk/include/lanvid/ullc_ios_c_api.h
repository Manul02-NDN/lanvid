#pragma once
/*
 * Gate M6 — Live Apple Metal (MSL 2.4) ULLC v12.2 iOS Transmitter C ABI
 *
 * Exposes `ullc::UllcIosLiveTransmitter` and on-device `T30` + `T31` silicon/AWDL
 * certification self-tests through `LanVidCore.xcframework` with 100% public Apple SDKs.
 */

#include <stddef.h>
#include <stdint.h>

#include "lanvid_export.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LvIosUllcTxHandle LvIosUllcTxHandle;

typedef struct LV_IosUllcTxConfig {
    char     dst_ip[64];
    uint16_t dst_port;              /* Default 51220 */
    uint16_t stream_id;             /* Deterministic fnv1a_16_nonzero(camera_uuid) */
    uint32_t width;                 /* 1920 or 1280 */
    uint32_t height;                /* 1080 or 720 */
    uint32_t on_air_kbps;           /* ProgramOnAir target kbps (25000..65000) */
    uint32_t preview_kbps;          /* PreviewOffAir target kbps (12000) */
    uint8_t  auto_tally_bitrate;    /* 1 = switch on_air_kbps <-> preview_kbps on Tally */
    uint8_t  initial_tally_on_air;  /* 1 = ProgramOnAir, 0 = PreviewOffAir */
    uint8_t  initial_epoch_id;      /* 1..255 */
    uint8_t  enable_warm_standby;   /* 1 = 300 kbps keepalive on 5 s C(t) silence */
    uint8_t  enable_core_motion;    /* 1 = 100 Hz CMMotionManager gyro ring on physical iPhone */
    uint8_t  audit_slot_hash;       /* 1 = closed-loop 64-bit FNV-1a audit against PC C(t) */
    uint16_t target_fps;            /* 24 / 25 / 30 / 50 / 60 (0 = default 60 fps) */
} LV_IosUllcTxConfig;

typedef struct LV_IosUllcTxStats {
    uint64_t frames_captured;
    uint64_t frames_encoded;
    uint64_t frames_dropped_busy;
    uint64_t pkts_sent;
    uint64_t fec_repair_sent;
    uint64_t ctrl_cs6_rx;
    uint64_t ctrl_dscp48_rx;
    uint64_t hash_checks;
    uint64_t hash_matches;
    uint64_t hash_mismatches;
    uint64_t idr_frames_sent;
    uint64_t awdl_excursions_observed;
    uint64_t imu_samples_rx;
    uint64_t ois_4dof_accepted;
    uint32_t whip_holdoff_remaining;
    uint32_t last_rx_fec_healed;
    uint32_t last_delta_q4;
    uint32_t last_hold_delay_us;
    uint16_t canonical_ctrl_port;
    uint16_t cs4_video_port;
    uint32_t active_width;
    uint32_t active_height;
    uint32_t target_kbps;
    uint8_t  last_tally_on_air;
    uint8_t  active_epoch_id;
    uint8_t  clean_slot_count;      /* [0..5] CleanConfirmed slots (`5/5` steady-state) */
    int8_t   pinned_slot_idx;
    uint8_t  thermal_state;         /* NSProcessInfoThermalState (0=nominal..3=critical) */
    uint8_t  probe_sub_shift;       /* 2 = 1/4 (1020 WG), 3 = 1/8 (510 WG thermal) */
    uint8_t  warm_standby;
    uint8_t  ref_excludes_l2_active;
    uint8_t  metal_active;
    uint8_t  reserved_b[3];
    double   avg_metal_gpu_ms;
    double   last_metal_gpu_ms;
    double   avg_b0_ready_ms;
    double   avg_rans_ms;
    double   avg_total_enc_ms;
    double   inst_bitrate_mbps;
    double   avg_bitrate_mbps;
    double   rtt_p50_ms;
    double   max_awdl_gap_ms;
    double   t_hal_p50_ms;
    double   t_hal_p95_ms;
    double   t_hal_max_ms;
    double   t_queue_p50_ms;
    double   t_queue_p95_ms;
    double   t_queue_max_ms;
    double   sensor_fps;
    double   last_exposure_ms;
    double   last_iso;
    double   last_omega_deg_s;
    char     gpu_name[64];
} LV_IosUllcTxStats;

LV_API void lv_ios_ullc_tx_config_default(LV_IosUllcTxConfig* cfg);

LV_API LvIosUllcTxHandle* lv_ios_ullc_tx_create(void);
LV_API void lv_ios_ullc_tx_destroy(LvIosUllcTxHandle* handle);

/* Returns LV_OK (0) on success, negative LV_ErrorCode on error. */
LV_API int  lv_ios_ullc_tx_start(LvIosUllcTxHandle* handle, const LV_IosUllcTxConfig* cfg);
LV_API void lv_ios_ullc_tx_stop(LvIosUllcTxHandle* handle);
LV_API int  lv_ios_ullc_tx_is_running(const LvIosUllcTxHandle* handle);

LV_API uint16_t lv_ios_ullc_tx_canonical_ctrl_port(const LvIosUllcTxHandle* handle);
LV_API uint16_t lv_ios_ullc_tx_cs4_video_port(const LvIosUllcTxHandle* handle);

/* Hot LVSP_ULLC_RECONFIG without restarting sockets or Metal pipeline. Returns active epoch_id. */
LV_API uint8_t lv_ios_ullc_tx_reconfigure(LvIosUllcTxHandle* handle,
                                          uint32_t on_air_kbps,
                                          uint32_t preview_kbps,
                                          int      auto_tally_bitrate,
                                          uint32_t width,
                                          uint32_t height);

LV_API uint8_t lv_ios_ullc_tx_reconfigure_ex(LvIosUllcTxHandle* handle,
                                             uint32_t on_air_kbps,
                                             uint32_t preview_kbps,
                                             int      auto_tally_bitrate,
                                             uint32_t width,
                                             uint32_t height,
                                             uint32_t target_fps);

/* Hot physical lens switch (0.5x <-> 1x <-> Front): bumps epoch_id (1..255), clears slots & forces S_anchor. */
LV_API uint8_t lv_ios_ullc_tx_bump_epoch_lens(LvIosUllcTxHandle* handle,
                                              float fx_px,
                                              float fy_px,
                                              float cx_px,
                                              float cy_px,
                                              int   is_front_camera);

/* NSProcessInfoThermalStateDidChangeNotification hook (0=nominal, 1=fair, 2=serious, 3=critical). */
LV_API void lv_ios_ullc_tx_set_thermal_state(LvIosUllcTxHandle* handle, int ns_thermal_state);

LV_API void lv_ios_ullc_tx_notify_keepalive(LvIosUllcTxHandle* handle);

/* Zero-copy AVCaptureVideoDataOutput '420f' CMSampleBufferRef ingress (1-slot drop-oldest mailbox). */
LV_API int lv_ios_ullc_tx_push_sample_buffer(LvIosUllcTxHandle* handle,
                                             const void* cm_sample_buffer,
                                             const void* session_sync_clock,
                                             int64_t did_output_host_ns,
                                             int64_t exposure_ns,
                                             float   iso,
                                             float   fx_px,
                                             float   fy_px,
                                             float   cx_px,
                                             float   cy_px,
                                             int     is_front_camera);

/* Planar YUV420 ingress for headless tests & synthetic Topology A stress runs. */
LV_API int lv_ios_ullc_tx_push_planar_yuv420(LvIosUllcTxHandle* handle,
                                             const uint8_t* y_plane, int y_stride,
                                             const uint8_t* cb_plane, const uint8_t* cr_plane, int uv_stride,
                                             int width, int height,
                                             int64_t pts_host_ns,
                                             int64_t exposure_ns);

LV_API int lv_ios_ullc_tx_get_stats(const LvIosUllcTxHandle* handle, LV_IosUllcTxStats* out_stats);
LV_API int lv_ios_ullc_tx_format_summary(const LvIosUllcTxHandle* handle, char* out_buf, size_t cap);

/* Executes Gate M6 on-device T30 (Metal == CPU 0 LSB + stage profile) + T31 (AWDL 60f Slot Pinning + Darwin WMM).
 * Returns 0 on PASS, negative LV_ErrorCode on FAIL. */
LV_API int lv_ios_ullc_run_m6_selftest(const char* pair_combo_bin_path,
                                       char*       out_report_buf,
                                       size_t      cap);

#ifdef __cplusplus
}
#endif
