#pragma once
/*
 * LanVid Video SDK — Public ABI Types, Enumerations & Fixed-Layout Structs
 * Pure video + 2-channel stereo audio protocol (zero CrossLink AoIP/MIDI/Grid dependencies).
 */

#include <stddef.h>
#include <stdint.h>

#include "lanvid_export.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Pixel Formats ---- */
typedef enum LV_PixelFormat {
    LV_PIXEL_FORMAT_BGRA8888 = 0, /* 32-bit packed B,G,R,A (Windows D3D11 / Apple CoreVideo) */
    LV_PIXEL_FORMAT_RGBA8888 = 1, /* 32-bit packed R,G,B,A (OpenGL / Vulkan / Android Surface) */
    LV_PIXEL_FORMAT_I420     = 2, /* Planar Y, U, V 4:2:0 (uv_pixel_stride = 1) */
    LV_PIXEL_FORMAT_NV12     = 3, /* Bi-planar Y + interleaved UV 4:2:0 (Apple VideoToolbox / Android) */
    LV_PIXEL_FORMAT_NV21     = 4  /* Bi-planar Y + interleaved VU 4:2:0 (Android legacy camera) */
} LV_PixelFormat;

/* ---- Stereo Audio Sample Formats (1-2 channels alongside video) ---- */
#define LV_AUDIO_MAX_CHANNELS 2

typedef enum LV_AudioFormat {
    LV_AUDIO_FORMAT_PCM16 = 0, /* Interleaved signed 16-bit little-endian PCM (1-2 ch) */
    LV_AUDIO_FORMAT_F32   = 1  /* Interleaved 32-bit IEEE float [-1.0, 1.0] (1-2 ch) */
} LV_AudioFormat;

/* ---- SDK Error Codes ---- */
typedef enum LV_ErrorCode {
    LV_OK                   =  0,
    LV_ERR_INVALID_ARG      = -1,
    LV_ERR_NOT_INITIALIZED  = -2,
    LV_ERR_NOT_RUNNING      = -3,
    LV_ERR_SOCKET           = -4,
    LV_ERR_CODEC            = -5,
    LV_ERR_BUFFER_TOO_SMALL = -6,
    LV_ERR_UNSUPPORTED      = -7,
    LV_ERR_INTERNAL         = -8
} LV_ErrorCode;

/* ---- Stream Lifecycle States ---- */
typedef enum LV_StreamState {
    LV_STATE_STOPPED   = 0,
    LV_STATE_STARTING  = 1,
    LV_STATE_RUNNING   = 2, /* Socket bound / listening or sender active */
    LV_STATE_CONNECTED = 3, /* Actively exchanging frames / telemetry */
    LV_STATE_ERROR     = 4
} LV_StreamState;

/* ---- Video Codecs ---- */
#ifndef LV_CODEC_TYPE_DEFINED
#define LV_CODEC_TYPE_DEFINED
typedef enum LV_CodecType {
    LV_CODEC_LANVID_DCT = 0, /* Intra-only slice-parallel AVX2/NEON DCT (< 2 ms latency) */
    LV_CODEC_H264       = 1, /* Zero-latency hardware/software H.264 (AVC) Annex-B */
    LV_CODEC_H265       = 2, /* Zero-latency hardware/software H.265 (HEVC) Annex-B */
    LV_CODEC_ULLC       = 3  /* ULLC v12.2 zero-keyframe sub-frame UDP codec (signaling ID) */
} LV_CodecType;
#endif

/* ---- Chroma Subsampling ---- */
typedef enum LV_ChromaFormat {
    LV_CHROMA_420 = 0,
    LV_CHROMA_422 = 1,
    LV_CHROMA_444 = 2
} LV_ChromaFormat;

/* ---- Concealment Modes ---- */
typedef enum LV_ConcealmentMode {
    LV_CONCEALMENT_GRAY       = 0,
    LV_CONCEALMENT_PREV_FRAME = 1
} LV_ConcealmentMode;

/* ---- Zero-Copy Video Frame View (delivered to receiver video callback) ---- */
typedef struct LV_VideoFrameView {
    const uint8_t* data;
    size_t size;
    int32_t width;
    int32_t height;
    int32_t stride;
    int32_t pixel_format; /* LV_PixelFormat (BGRA8888 or RGBA8888) */
    uint32_t frame_id;
    uint32_t timestamp_us;
    uint16_t slices_ok;
    uint16_t slices_total;
    uint8_t quality;
    uint8_t codec;        /* LV_CodecType */
    uint8_t is_keyframe;  /* 1 for IDR / intra frame */
    uint8_t reserved;
} LV_VideoFrameView;

/* ---- Zero-Copy Stereo Audio Chunk View (1-2 ch delivered to receiver audio callback) ---- */
typedef struct LV_AudioChunkView {
    const void* data;
    int32_t num_frames;
    int32_t sample_rate;
    int32_t channels;     /* 1 (mono) or 2 (stereo) */
    int32_t audio_format; /* LV_AudioFormat */
    uint32_t seq_id;
    uint32_t timestamp_us;
} LV_AudioChunkView;

/* ---- Multi-Plane YUV Descriptor (I420 / NV12 / NV21 zero-copy input) ---- */
typedef struct LV_YuvPlanes {
    const uint8_t* plane_y;
    const uint8_t* plane_u; /* For NV12/NV21, may point to interleaved UV/VU plane */
    const uint8_t* plane_v; /* Optional for NV12/NV21 (derived automatically if NULL) */
    int32_t y_stride;
    int32_t u_stride;
    int32_t v_stride;
    int32_t uv_pixel_stride; /* 1 for I420, 2 for NV12/NV21 */
    int32_t pixel_format;    /* LV_PIXEL_FORMAT_I420 / NV12 / NV21 */
} LV_YuvPlanes;

/* ---- SDK Video Sender Configuration ---- */
typedef struct LV_SenderConfig {
    char dest_ip[64];
    uint16_t dest_port;
    uint16_t reserved_port;
    int32_t width;
    int32_t height;
    double fps;
    int32_t quality;            /* 1..100 (default 80) */
    int32_t chroma;             /* LV_ChromaFormat (default LV_CHROMA_420) */
    int32_t slice_height;       /* default 16 */
    int32_t mtu;                /* default 1400 */
    int32_t enable_crc;         /* default 1 */
    int32_t fec_group_size;     /* 0=off, 6..8 recommended for Wi-Fi */
    int32_t adaptive_quality;   /* 0=off, 1=AIMD enabled */
    int32_t q_min;              /* default 35 */
    int32_t q_max;              /* default 85 */
    int32_t threads;            /* 0=auto */
    double pace_mbps;           /* 0=unpaced */
    int32_t codec;              /* LV_CodecType (default LV_CODEC_LANVID_DCT) */
    uint32_t bitrate_kbps;      /* Target bitrate for H.264/H.265 (default 8000 kbps) */
    uint32_t keyframe_interval; /* IDR interval in frames for H.264/H.265 (default 120) */
} LV_SenderConfig;

/* ---- SDK Video Receiver Configuration ---- */
typedef struct LV_ReceiverConfig {
    char bind_ip[64];         /* default "0.0.0.0" */
    uint16_t bind_port;       /* default 5000 (0 = OS ephemeral) */
    uint16_t discovery_port;  /* default 5099 */
    int32_t output_format;    /* LV_PIXEL_FORMAT_BGRA8888 or LV_PIXEL_FORMAT_RGBA8888 */
    int32_t decode_threads;   /* 0=auto */
    int32_t conceal_mode;     /* LV_ConcealmentMode */
    double frame_timeout_ms;  /* default 25.0 */
    double audio_target_ms;   /* default 12.0 (stereo jitter buffer target) */
    int32_t enable_os_audio;  /* 0=use audio callback/pull (SDK default), 1=OS audio playback */
    int32_t enable_discovery; /* 1=respond to LAN video discovery scans */
    char device_name[128];    /* friendly name advertised on LAN */
} LV_ReceiverConfig;

/* ---- Unified Video + Stereo Audio Telemetry Snapshot ---- */
typedef struct LV_StreamStats {
    int32_t state;               /* LV_StreamState */
    int32_t width;
    int32_t height;
    int32_t active_quality;
    double fps;
    double bitrate_mbps;
    double latency_p50_ms;
    double latency_p99_ms;
    double encode_ms;
    double packet_loss_pct;
    uint64_t frames_total;
    uint64_t frames_concealed;
    uint64_t packets_total;
    uint64_t fec_recovered;
    uint64_t crc_errors;
    uint64_t late_packets;
    uint64_t audio_packets;      /* stereo audio packets */
    double audio_kbps;
    double audio_buffer_ms;
    int32_t active_codec;        /* LV_CodecType */
    int32_t codec_is_hardware;   /* 1 if HW accelerated encoder/decoder active */
    uint32_t target_bitrate_kbps;/* Active target bitrate for H.264/H.265 */
    uint32_t reserved_u32;
    char codec_backend[64];      /* Active backend string */
} LV_StreamStats;

/* ---- Discovered LAN Video Peer ---- */
typedef struct LV_DiscoveredPeer {
    char ip[64];
    uint16_t port;
    uint16_t reserved;
    uint32_t rtt_ms;
    char name[128];
    char os[32];
    char simd[32];
} LV_DiscoveredPeer;

/* ---- Cross-Platform Network Interface Enumeration (Ethernet + Wi-Fi + USB-LAN) ---- */
typedef enum LV_NetInterfaceType {
    LV_NET_IFACE_OTHER        = 0,
    LV_NET_IFACE_ETHERNET     = 1,
    LV_NET_IFACE_WIFI         = 2,
    LV_NET_IFACE_USB_ETHERNET = 3,
    LV_NET_IFACE_VIRTUAL      = 4
} LV_NetInterfaceType;

typedef struct LvNetInterfaceInfo {
    char     id[128];
    char     system_name[64];
    char     friendly_name[128];
    uint8_t  type;               /* LV_NetInterfaceType */
    uint8_t  is_up;              /* 1 = active connected link with valid IPv4 */
    uint16_t reserved;
    char     ipv4_address[32];
    char     subnet_mask[32];
    char     mac_address[24];
    uint32_t link_speed_mbps;
    uint32_t if_index;
} LvNetInterfaceInfo;

/* ---- Gate M5.2 LVSP ULLC v12.2 Control Signaling & mDNS/NSD Camera Discovery ---- */
#define LV_DEFAULT_LVSP_CTRL_PORT 5029
#define LV_CAMERA_DISCOVERY_PORT  5028

typedef struct LV_DiscoveredCamera {
    char     uuid[48];          /* Stable 128-bit camera UUID */
    char     name[64];          /* Camera model / friendly name */
    char     ip[48];            /* Routable IPv4 address */
    char     codecs[48];        /* Advertised codecs CSV, e.g. "ullc12.2,hevc,h264" */
    uint16_t lvsp_port;         /* LVSP TCP control port (default 5029) */
    uint16_t stream_id;         /* Deterministic fnv1a_16_nonzero(uuid) in [1..65535] */
    uint8_t  supports_ullc;     /* 1 if "ullc12.2" present in codecs */
    uint8_t  tally_state;       /* 0 = Standby/Ready, 1 = Preview, 2 = Program ON AIR */
    uint16_t rtt_ms;            /* Discovery round-trip time in ms */
    char     os[16];            /* Camera platform: "ios", "android", "macos", ... ("" = unknown / older camera) */
} LV_DiscoveredCamera;

typedef struct LV_UllcStartCmd {
    uint16_t stream_id;         /* fnv1a_16_nonzero(camera_uuid) */
    uint16_t rx_udp_port;       /* PC Primary UDP port in [51220..51235] */
    uint16_t rx_audio_port;     /* Companion LVSP 48 kHz mic audio UDP port (e.g. 5006, 0=none) */
    uint16_t rx_intercom_port;  /* Companion duplex Opus Intercom/Tally UDP port (e.g. 5022, 0=none) */
    char     rx_ipv4[48];       /* Multi-NIC safe PC IPv4 obtained via getsockname() on LVSP TCP socket */
    uint32_t width;             /* 1920 or 1280 */
    uint32_t height;            /* 1080 or 720 */
    uint32_t fps;               /* 60 */
    uint32_t on_air_kbps;       /* 25000 .. 65000 */
    uint32_t preview_kbps;      /* 12000 (when auto_tally_bitrate=1) */
    uint8_t  initial_tally;     /* 0 = Standby, 1 = PreviewOffAir, 2 = ProgramOnAir */
    uint8_t  auto_tally_bitrate;/* 1 = switch on_air_kbps <-> preview_kbps automatically */
    uint16_t reserved;
} LV_UllcStartCmd;

typedef struct LV_UllcStartAck {
    int32_t  status;               /* 0 = OK, negative = error */
    uint16_t stream_id;
    uint16_t canonical_ctrl_port;  /* Camera UDP port receiving QoS2 CS6 C(t) feedback */
    uint8_t  epoch_id;             /* Initial non-zero epoch_id (1..255) */
    uint8_t  thermal_level;        /* Android PowerManager thermal status (0..6) */
    uint16_t sensor_fps_x10;       /* e.g. 600 = 60.0 fps */
    uint32_t t_hal_p50_us;         /* Measured camera HAL pipeline latency in us */
    char     camera_uuid[48];
    char     camera_name[64];
} LV_UllcStartAck;

typedef struct LV_UllcReconfigCmd {
    uint16_t stream_id;
    uint8_t  auto_tally_bitrate;
    uint8_t  reserved;
    uint32_t on_air_kbps;
    uint32_t preview_kbps;
    uint32_t width;
    uint32_t height;
    uint32_t fps;
} LV_UllcReconfigCmd;

typedef struct LV_UllcEpochInfo {
    uint16_t stream_id;
    uint8_t  epoch_id;             /* Incremented on lens (0.5x/1x/5x/Front) or resolution switch */
    uint8_t  thermal_level;        /* 0 = normal, >= 3 = THERMAL_STATUS_SEVERE */
    uint32_t width;
    uint32_t height;
    uint32_t fx_q4;                /* Focal length X in 1/16 px */
    uint32_t fy_q4;                /* Focal length Y in 1/16 px */
    uint16_t sensor_fps_x10;
    uint16_t reserved;             /* Gate M9: bit8=battery_valid, bit7=charging, bits[6:0]=battery_pct (0..100) */
    uint32_t t_hal_p50_us;         /* Live t_hal_p50 for OBS Lip-Sync Photon-to-OBS readout */
    uint64_t tx_frames_sent;       /* Confirmed camera TX frames for Windows Firewall UDP block detector */
} LV_UllcEpochInfo;

#define LV_ULLC_BATTERY_VALID_BIT    0x0100u
#define LV_ULLC_BATTERY_CHARGING_BIT 0x0080u
#define LV_ULLC_BATTERY_PCT_MASK     0x007Fu

static inline uint16_t lv_ullc_pack_battery(int battery_pct, int charging) {
    if (battery_pct < 0 || battery_pct > 100) return 0u;
    return (uint16_t)(LV_ULLC_BATTERY_VALID_BIT |
                      (charging ? LV_ULLC_BATTERY_CHARGING_BIT : 0u) |
                      ((unsigned int)battery_pct & LV_ULLC_BATTERY_PCT_MASK));
}

static inline int lv_ullc_unpack_battery(uint16_t packed, uint8_t* out_pct, uint8_t* out_charging) {
    if ((packed & LV_ULLC_BATTERY_VALID_BIT) == 0u) {
        if (out_pct) *out_pct = 255u;
        if (out_charging) *out_charging = 0u;
        return 0;
    }
    unsigned int pct = (unsigned int)(packed & LV_ULLC_BATTERY_PCT_MASK);
    if (pct > 100u) pct = 100u;
    if (out_pct) *out_pct = (uint8_t)pct;
    if (out_charging) *out_charging = (packed & LV_ULLC_BATTERY_CHARGING_BIT) ? 1u : 0u;
    return 1;
}

typedef struct LV_UllcStopCmd {
    uint16_t stream_id;
    uint16_t reason;               /* 0 = last PC consumer closed, 1 = codec switch */
} LV_UllcStopCmd;

/* Studio PC -> Camera remote lens / zoom / AF / AE / EV control over LVSP (:5029). */
#define LV_ULLC_CAM_LENS_WIDE        0u
#define LV_ULLC_CAM_LENS_ULTRAWIDE   1u
#define LV_ULLC_CAM_LENS_TELE        2u
#define LV_ULLC_CAM_LENS_FRONT       3u
#define LV_ULLC_CAM_LENS_UNCHANGED   255u

#define LV_ULLC_CAM_AF_UNCHANGED     0u
#define LV_ULLC_CAM_AF_AUTO          1u
#define LV_ULLC_CAM_AF_LOCK          2u
#define LV_ULLC_CAM_AF_MANUAL        3u

#define LV_ULLC_CAM_AE_AUTO          0u
#define LV_ULLC_CAM_AE_LOCK          1u
#define LV_ULLC_CAM_AE_UNCHANGED     255u

#define LV_ULLC_CAM_EV_UNCHANGED     (-32768)
#define LV_ULLC_CAM_FLAG_RESET_AUTO  0x01u

typedef struct LV_UllcCameraCtrlCmd {
    uint16_t stream_id;
    uint8_t  lens;         /* 0=Wide (1x), 1=UltraWide (0.5x), 2=Tele (5x), 3=Front, 255=unchanged */
    uint8_t  af_mode;      /* 0=unchanged, 1=Auto AF, 2=AF Lock, 3=Manual focus_permil */
    uint8_t  ae_lock;      /* 0=Auto AE, 1=Lock AE, 255=unchanged */
    uint8_t  flags;        /* bit0 = reset all to auto (1x, AF, AE auto, 0.0 EV) */
    uint16_t zoom_x100;    /* 0=unchanged, else 50..800 (100 = 1.00x) */
    uint16_t focus_permil; /* 0..1000 when af_mode==3 */
    int16_t  ev_x10;       /* -30..+30 (-3.0..+3.0 EV); -32768 = unchanged */
    uint32_t ctrl_seq;     /* Monotonic command counter */
} LV_UllcCameraCtrlCmd;

static inline void lv_ullc_camera_ctrl_init(LV_UllcCameraCtrlCmd* cmd) {
    if (!cmd) return;
    cmd->stream_id    = 0u;
    cmd->lens         = LV_ULLC_CAM_LENS_UNCHANGED;
    cmd->af_mode      = LV_ULLC_CAM_AF_UNCHANGED;
    cmd->ae_lock      = LV_ULLC_CAM_AE_UNCHANGED;
    cmd->flags        = 0u;
    cmd->zoom_x100    = 0u;
    cmd->focus_permil = 500u;
    cmd->ev_x10       = (int16_t)LV_ULLC_CAM_EV_UNCHANGED;
    cmd->ctrl_seq     = 0u;
}

/* ---- Studio Auto Camera Match: Physical ISP / UVC Color & Exposure Control (LVSP V2) ---- */
#define LV_STUDIO_MATCH_ROLE_OFF     0u
#define LV_STUDIO_MATCH_ROLE_MASTER  1u
#define LV_STUDIO_MATCH_ROLE_SLAVE   2u
#define LV_STUDIO_MATCH_ROLE_KEEP    255u

#define LV_ULLC_WB_AUTO              0u
#define LV_ULLC_WB_LOCK              1u
#define LV_ULLC_WB_MANUAL            2u
#define LV_ULLC_WB_UNCHANGED         255u

#define LV_ULLC_COLOR_EV_UNCHANGED   (-32768)
#define LV_ULLC_COLOR_TINT_UNCHANGED (-32768)
#define LV_ULLC_COLOR_UVC_UNCHANGED  (-1)

#define LV_ULLC_COLOR_FLAG_RESET_AUTO       0x01u
#define LV_ULLC_COLOR_FLAG_ANTIBANDING_50HZ 0x02u

/* Camera physical hardware capabilities bitmask (reported in LV_UllcPhysColorTelemetry.phys_caps_mask) */
#define LV_CAM_PHYS_CAP_EV           0x01u
#define LV_CAM_PHYS_CAP_AE_LOCK      0x02u
#define LV_CAM_PHYS_CAP_WB_KELVIN    0x04u
#define LV_CAM_PHYS_CAP_WB_LOCK      0x08u
#define LV_CAM_PHYS_CAP_UVC_PROCAMP  0x10u
#define LV_CAM_PHYS_CAP_REPORTED     0x80u /* Set whenever device explicitly probed capabilities (0x80 alone => HDMI capture card without HW controls) */

/* Camera physical limit / lock status bitmask (reported in LV_UllcPhysColorTelemetry.limit_flags) */
#define LV_CAM_PHYS_LIM_EV_CLAMPED   0x01u
#define LV_CAM_PHYS_LIM_WB_CLAMPED   0x02u
#define LV_CAM_PHYS_LIM_AE_LOCKED    0x04u
#define LV_CAM_PHYS_LIM_WB_LOCKED    0x08u

typedef struct LV_UllcCameraColorCtrlCmd {
    uint16_t stream_id;
    uint8_t  studio_match_role;     /* 0=Off, 1=Master Reference, 2=Auto-Matched Slave, 255=unchanged */
    uint8_t  ae_lock;               /* 0=Auto AE, 1=Lock AE, 255=unchanged */
    uint8_t  wb_mode;               /* 0=Auto AWB, 1=Lock AWB, 2=Manual Kelvin+Tint, 255=unchanged */
    uint8_t  flags;                 /* bit0=reset auto, bit1=keep 50Hz anti-banding */
    int16_t  ev_x100;               /* -300..+300 (-3.00..+3.00 EV, 0.01 EV precision); -32768=unchanged */
    uint16_t wb_kelvin;             /* 2200..9500 K when wb_mode==2; 0=unchanged */
    int16_t  wb_tint;               /* -150..+150 Green/Magenta when wb_mode==2; -32768=unchanged */
    int16_t  uvc_brightness_permil; /* 0..1000 for UVC VideoProcAmp; -1=unchanged */
    int16_t  uvc_contrast_permil;   /* 0..1000 for UVC VideoProcAmp; -1=unchanged */
    int16_t  uvc_saturation_permil; /* 0..1000 for UVC VideoProcAmp; -1=unchanged */
    int16_t  uvc_gain_permil;       /* 0..1000 for UVC VideoProcAmp; -1=unchanged */
    uint32_t ctrl_seq;              /* Monotonic command counter echoed in LV_UllcPhysColorTelemetry */
} LV_UllcCameraColorCtrlCmd;

static inline void lv_ullc_camera_color_ctrl_init(LV_UllcCameraColorCtrlCmd* cmd) {
    if (!cmd) return;
    cmd->stream_id             = 0u;
    cmd->studio_match_role     = LV_STUDIO_MATCH_ROLE_KEEP;
    cmd->ae_lock               = LV_ULLC_CAM_AE_UNCHANGED;
    cmd->wb_mode               = LV_ULLC_WB_UNCHANGED;
    cmd->flags                 = LV_ULLC_COLOR_FLAG_ANTIBANDING_50HZ;
    cmd->ev_x100               = (int16_t)LV_ULLC_COLOR_EV_UNCHANGED;
    cmd->wb_kelvin             = 0u;
    cmd->wb_tint               = (int16_t)LV_ULLC_COLOR_TINT_UNCHANGED;
    cmd->uvc_brightness_permil = (int16_t)LV_ULLC_COLOR_UVC_UNCHANGED;
    cmd->uvc_contrast_permil   = (int16_t)LV_ULLC_COLOR_UVC_UNCHANGED;
    cmd->uvc_saturation_permil = (int16_t)LV_ULLC_COLOR_UVC_UNCHANGED;
    cmd->uvc_gain_permil       = (int16_t)LV_ULLC_COLOR_UVC_UNCHANGED;
    cmd->ctrl_seq              = 0u;
}

typedef struct LV_UllcPhysColorTelemetry {
    uint16_t stream_id;
    uint8_t  phys_caps_mask;        /* LV_CAM_PHYS_CAP_* bitmask */
    uint8_t  limit_flags;           /* LV_CAM_PHYS_LIM_* bitmask */
    int16_t  applied_ev_x100;       /* Confirmed ISP / UVC exposure compensation (x100 EV) */
    uint16_t applied_wb_kelvin;     /* Confirmed ISP / UVC white balance temperature (Kelvin, 0 if unknown) */
    int16_t  applied_wb_tint;       /* Confirmed ISP / UVC white balance tint (-150..+150) */
    int16_t  min_ev_x100;           /* Device minimum EV compensation (x100 EV, e.g. -200) */
    int16_t  max_ev_x100;           /* Device maximum EV compensation (x100 EV, e.g. +200) */
    uint8_t  studio_match_role;     /* Active role badge on camera (0=Off, 1=Master, 2=Slave) */
    uint8_t  antibanding_50hz;      /* 1 when 50 Hz studio LED anti-banding is active */
    uint32_t applied_ctrl_seq;      /* Latest ctrl_seq confirmed applied on sensor / ISP */
    uint32_t updated_ms;            /* Monotonic camera timestamp (ms) */
} LV_UllcPhysColorTelemetry;

static inline void lv_ullc_phys_color_telemetry_init(LV_UllcPhysColorTelemetry* t) {
    if (!t) return;
    t->stream_id         = 0u;
    t->phys_caps_mask    = 0u;
    t->limit_flags       = 0u;
    t->applied_ev_x100   = 0;
    t->applied_wb_kelvin = 5600u;
    t->applied_wb_tint   = 0;
    t->min_ev_x100       = -200;
    t->max_ev_x100       = 200;
    t->studio_match_role = LV_STUDIO_MATCH_ROLE_OFF;
    t->antibanding_50hz  = 1u;
    t->applied_ctrl_seq  = 0u;
    t->updated_ms        = 0u;
}

/* ---- LVSP Opcodes 0x5E (Tally Update) & 0x5F (Diag Pull Snapshot); 0x5C..0x5D RESERVED ---- */
#define LV_LVSP_OP_TALLY_UPDATE       0x5Eu
#define LV_LVSP_OP_DIAG_PULL_SNAPSHOT 0x5Fu

/* ---- Mobile / Sender Image Profiles & Color Range ---- */
#define LV_IMAGE_PROFILE_LOW_LIGHT_CLEAN 0u /* Default: Hardware ISP 3DNR + clean shadows */
#define LV_IMAGE_PROFILE_STUDIO_SHARP    1u /* High-light studio crispness */
#define LV_IMAGE_PROFILE_HARDWARE_HEVC   2u /* Hardware HEVC/H.265 stream */

#define LV_COLOR_RANGE_FULL    0u /* Full 0..255 (420f / BT.709 Full) */
#define LV_COLOR_RANGE_LIMITED 1u /* Limited/Narrow 16..235 (420v / Video Range) */

/* ---- ARCH-03 Pipeline Profiles ---- */
#define LV_PROFILE_STAGE_ULL    0u /* Stage / Ultra-Low Latency (<= 20 ms) */
#define LV_PROFILE_BROADCAST_HQ 1u /* Broadcast HQ / Max Quality (<= 100 ms, Paced LVSP + Micro-ARQ + HEVC Main10) */

typedef struct LV_UllcTallyUpdateCmd {
    uint16_t stream_id;
    uint8_t  slot_idx;
    uint8_t  tally_state;   /* 0=STANDBY, 1=PREVIEW, 2=PROGRAM */
    uint8_t  flags;         /* bit0=REC_TRIGGER */
    uint8_t  reserved[3];
    uint32_t lease_epoch;   /* Monotonic lease epoch from Tally Arbiter */
} LV_UllcTallyUpdateCmd;

/* Returns human-readable static string describing an LV_ErrorCode. */
LV_API const char* lv_error_string(int err);

#ifdef __cplusplus
}
#endif
