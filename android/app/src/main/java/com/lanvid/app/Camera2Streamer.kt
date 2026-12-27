package com.lanvid.app

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.ImageFormat
import android.graphics.Rect
import android.graphics.SurfaceTexture
import android.hardware.camera2.CameraAccessException
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraConstrainedHighSpeedCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.ColorSpaceTransform
import android.hardware.camera2.params.MeteringRectangle
import android.hardware.camera2.params.RggbChannelVector
import android.media.ImageReader
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.util.Range
import android.util.Rational
import android.util.Size
import android.view.Surface
import java.nio.ByteBuffer
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import kotlin.math.abs
import kotlin.math.roundToInt

/** Multi-level hardware image stabilization (OIS + EIS / Preview Stabilization on Android 13+). */
enum class StabilizationLevel(
    val title: String,
    val shortBadge: String,
    val cropPct: Int,
    val latencyMs: Int,
    val subtitle: String
) {
    OFF("Вимк.", "EIS Вимк", 0, 0, "Без кропу · 0 мс буфера · штатив / стаб"),
    STANDARD("Стандарт", "OIS Станд", 5, 16, "Оптична OIS · мінімальний кроп (~5%)"),
    CINEMATIC("Кіно", "EIS Кіно", 10, 33, "Плавна відеостабілізація EIS (~10% кроп)"),
    ACTIVE("Активна", "EIS Актив", 15, 50, "Зйомка з рук та в русі (~15% кроп)"),
    ULTRA("Макс", "EIS Макс", 20, 66, "Максимальна OIS + EIS екшн-стабілізація")
}

/**
 * Direct Camera2 YUV_420_888 streamer: pushes plane ByteBuffers directly into liblanvid_core.so
 * via JNI GetDirectBufferAddress with ZERO RGB conversion and ARM64 NEON slice encoding.
 *
 * Includes multi-level hardware stabilization (OIS + EIS), continuous optical/digital zoom,
 * tap-to-focus & AE metering, vertical EV exposure compensation, manual focus pull, and AE/AF lock.
 */
class Camera2Streamer(private val context: Context) {
    companion object {
        /** ISP noise reduction mode: "" = per-device default (MINIMAL on Pixel), "minimal" or "fast" from `--es ullc_nr`. */
        @Volatile @JvmStatic var nrModeOverride: String = ""
    }

    private val cameraLock = Any()
    private val mainHandler = Handler(Looper.getMainLooper())
    private val sessionGen = AtomicLong(0L)
    private val isClosing = AtomicBoolean(false)
    private val yuvRxCounter = AtomicLong(0L)
    @Volatile var lastStartMonoMs: Long = 0L
        private set

    private var bgThread: HandlerThread? = null
    @Volatile private var bgHandler: Handler? = null
    private var encodeThread: HandlerThread? = null
    @Volatile private var encodeHandler: Handler? = null

    private var cameraDevice: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var reader: ImageReader? = null
    private var hsGlCapturer: UllcHighSpeedGlCapturer? = null
    private var ahbSurface: Surface? = null
    @Volatile private var ahbReaderActive: Boolean = false
    private var activeChars: CameraCharacteristics? = null
    private var activeReqBuilder: CaptureRequest.Builder? = null

    // Lock-free volatile mirrors so UI thread checks NEVER block on synchronized(cameraLock)
    @Volatile private var sessionOpenVolatile: Boolean = false
    @Volatile private var sessionIsHighSpeedVolatile: Boolean = false
    @Volatile private var imageProfile: Int = 0 // 0=LowLightClean(Auto 3DNR), 1=StudioSharp, 2=HardwareHevc
    @Volatile private var highSpeedLowLightFallback: Boolean = false
    @Volatile private var highIsoStartMs: Long = 0L
    @Volatile private var lastObservedIso: Int = 100
    @Volatile private var lastTelemetryPushMs: Long = 0L
    @Volatile private var lastDynamicEdgeOff: Boolean = false
    @Volatile private var lastReqWidth: Int = 1920
    @Volatile private var lastReqHeight: Int = 1080
    @Volatile private var lastReqFront: Boolean = false
    @Volatile private var lastReqFps: Int = 60
    @Volatile private var lastReqRot: Int = Surface.ROTATION_0
    @Volatile private var lastReqOnPreview: ((Int, Int, Int, Int, Int) -> Unit)? = null
    @Volatile private var lastReqOnError: ((String) -> Unit)? = null
    @Volatile private var sessionOpenedUltraVolatile: Boolean = false
    @Volatile private var activeSensorZoomLowerVolatile: Float = 1.0f
    @Volatile private var activeSensorHasReg60Volatile: Boolean = true

    // Coalesced high-frequency Camera2 repeating-request flags (prevents 120-240 Hz slider IPC backlog)
    private val repeatingFlushScheduled = AtomicBoolean(false)
    @Volatile private var dirtyZoom = false
    @Volatile private var dirtyEv = false
    @Volatile private var dirtyManualFocus = false
    @Volatile private var dirtyManualControls = false
    @Volatile private var dirtyStudioColor = false

    @Volatile var lastPreviewSurface: Surface? = null
        private set
    @Volatile var lastPreviewSurfaceTexture: SurfaceTexture? = null
        private set

    fun attachPreviewSurface(surface: Surface?, st: SurfaceTexture? = null) {
        lastPreviewSurface = surface
        lastPreviewSurfaceTexture = st
    }

    fun isCameraSessionOpen(): Boolean =
        sessionOpenVolatile && !isClosing.get()

    fun totalFramesDelivered(): Long {
        val ahb = if (ahbReaderActive) {
            try { LanVidNative.nativeUllcAhbRxCount() } catch (_: Throwable) { 0L }
        } else 0L
        return yuvRxCounter.get() + ahb
    }

    // Reusable direct buffers (accessed exclusively on CameraEncode thread)
    private var reusableY: ByteBuffer? = null
    private var reusableU: ByteBuffer? = null
    private var reusableV: ByteBuffer? = null

    @Volatile private var streamFramesEnabled: Boolean = false
    @Volatile var outputWidth: Int = 1280
        private set
    @Volatile var outputHeight: Int = 720
        private set
    @Volatile var sensorBufferWidth: Int = 1280
        private set
    @Volatile var sensorBufferHeight: Int = 720
        private set
    @Volatile var streamRotationDeg: Int = 90
        private set

    // Stabilization & Touch state preserved across session restarts
    @Volatile var stabilizationLevel: StabilizationLevel = StabilizationLevel.STANDARD
        private set
    @Volatile var gimbalMode: Boolean = false
        private set
    @Volatile var pipelineProfile: Int = 0 // 0 = STAGE_ULL (<=20 ms), 1 = BROADCAST_HQ (<=100 ms)
        private set
    @Volatile var activeHardwareStabilization: StabilizationLevel = StabilizationLevel.OFF
        private set
    @Volatile var currentZoomRatio: Float = 1.0f
        private set
    @Volatile var minZoomRatio: Float = 1.0f
        private set
    @Volatile var maxZoomRatio: Float = 8.0f
        private set

    // Manual exposure / WB / focus state preserved across rotation & resume session restarts
    @Volatile private var savedManualExposure: Boolean = false
    @Volatile private var savedIso: Int = 400
    @Volatile private var savedShutterAngleDeg: Int = 180
    @Volatile private var savedFps: Int = 60
    @Volatile private var savedManualWb: Boolean = false
    @Volatile private var savedWbKelvin: Int = 5600
    @Volatile private var savedWbTint: Int = 0
    @Volatile private var savedAwbLocked: Boolean = false
    @Volatile private var savedAeLocked: Boolean = false
    @Volatile private var savedManualFocus: Boolean = false
    @Volatile private var savedFocusNorm: Float = 0.5f
    @Volatile private var savedExposureEv: Float = 0.0f

    // Studio Auto Camera Match physical ISP calibration & feedback state
    @Volatile private var studioMatchRoleVolatile: Int = 0
    @Volatile private var pendingStudioCtrlSeq: Long = 0L
    @Volatile private var confirmedStudioCtrlSeq: Long = 0L
    @Volatile private var lastConvergedAwbTransform: ColorSpaceTransform? = null
    @Volatile private var lastConvergedAwbGains: RggbChannelVector? = null
    @Volatile private var slewedWbGains: RggbChannelVector? = null
    @Volatile private var hsManualWbUnsupported: Boolean = false
    @Volatile private var lastReportedPhysMs: Long = 0L
    @Volatile private var lastReportedEvX100: Int = Int.MIN_VALUE
    @Volatile private var lastReportedWbK: Int = -1
    @Volatile private var lastReportedRole: Int = -1
    @Volatile private var lastReportedSeq: Long = -1L

    // ULLC Lab (Gate M1) raw capture state (isolated from live network streaming)
    private data class LabMetaEntry(
        var rawTsNs: Long = 0L,
        var exposureNs: Long = 0L,
        var iso: Float = 0f,
        var lensFocus: Float = 0f,
        var focalMm: Float = 0f,
        var fx: Float = 0f,
        var fy: Float = 0f,
        var cx: Float = 0f,
        var cy: Float = 0f
    )
    private val labMetaLock = Any()
    private val labMetaRing = Array(24) { LabMetaEntry() }
    private var labMetaWriteIdx: Int = 0
    @Volatile private var labCaptureActive: Boolean = false
    @Volatile var ullcCameraMode: Boolean = true
    @Volatile var ullcLiveTxActive: Boolean = false
    @Volatile private var labTsIsRealtime: Boolean = true
    @Volatile private var labOisActive: Boolean = false
    @Volatile private var labAeLocked: Boolean = false
    @Volatile private var labFixedExpNs: Long = 10_000_000L
    @Volatile private var labOutDir: String = ""
    @Volatile private var labSceneTag: String = "static_tripod"
    private var labProgressCb: ((Int, Int) -> Unit)? = null
    private var labDoneCb: ((String) -> Unit)? = null
    @Volatile private var labMaxFrames: Int = 360
    @Volatile private var lastConvergedFocusDist: Float = -1f
    @Volatile private var lastAeExpNs: Long = 10_000_000L
    @Volatile private var lastAeIso: Int = 400
    @Volatile private var lastAeBoost: Int = 100
    @Volatile private var labCropScaleS: Float = 1.0f
    private var labPreviewLumaCtr: Int = 0
    @Volatile var labPreviewMeanY: Float = 0f
        private set
    @Volatile var labPredictedIso10ms: Int = 400
        private set
    @Volatile var labPreviewAeBoost: Int = 100
        private set
    @Volatile var labActivePhysicalId: String = ""
        private set
    @Volatile var currentFxPx: Float = 1400f
        private set
    @Volatile var currentFyPx: Float = 1400f
        private set
    private var prevUllcPhysId: String = ""

    fun setStreamingEnabled(enabled: Boolean) {
        streamFramesEnabled = enabled
    }

    private fun ensureHandlersLocked(): Pair<Handler, Handler> {
        val bh = if (bgHandler != null && bgThread?.isAlive == true) {
            bgHandler!!
        } else {
            // ARCH-03: Elevate CameraBackground priority so One UI Freeform focus loss never throttles Camera2 capture!
            val t = HandlerThread("CameraBackground", android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY).apply { start() }
            bgThread = t
            Handler(t.looper).also { bgHandler = it }
        }
        val eh = if (encodeHandler != null && encodeThread?.isAlive == true) {
            encodeHandler!!
        } else {
            val t = HandlerThread("CameraEncode", android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY).apply { start() }
            encodeThread = t
            Handler(t.looper).also { encodeHandler = it }
        }
        return bh to eh
    }

    private fun closeResourcesLocked() {
        sessionOpenVolatile = false
        sessionIsHighSpeedVolatile = false
        repeatingFlushScheduled.set(false)
        dirtyZoom = false
        dirtyEv = false
        dirtyManualFocus = false
        dirtyManualControls = false
        dirtyStudioColor = false
        hsManualWbUnsupported = false
        bgHandler?.removeCallbacks(flushPendingControlsRunnable)

        activeReqBuilder = null
        activeChars = null

        val s = session
        session = null
        if (s != null) {
            try { s.stopRepeating() } catch (_: Exception) {}
            try { s.close() } catch (_: Exception) {}
        }

        val cam = cameraDevice
        cameraDevice = null
        if (cam != null) {
            try { cam.close() } catch (_: Exception) {}
        }

        val r = reader
        reader = null
        if (r != null) {
            try { r.close() } catch (_: Exception) {}
        }

        val hs = hsGlCapturer
        hsGlCapturer = null
        if (hs != null) {
            try { hs.release() } catch (_: Exception) {}
        }

        if (ahbReaderActive) {
            ahbReaderActive = false
            try { LanVidNative.nativeUllcAhbDestroyReader() } catch (_: Exception) {}
        }
        val ahbS = ahbSurface
        ahbSurface = null
        if (ahbS != null) {
            try { ahbS.release() } catch (_: Exception) {}
        }
    }

    private fun pickStrictAspectSize(
        yuvSizes: Array<Size>?,
        previewSizes: Array<Size>?,
        reqW: Int,
        reqH: Int
    ): Size {
        if (yuvSizes.isNullOrEmpty()) return Size(reqW, reqH)
        val targetRatio = reqW.toDouble() / reqH.coerceAtLeast(1).toDouble()
        val previewSet = previewSizes?.toSet()

        val strictCommon = yuvSizes.filter { s ->
            val r = s.width.toDouble() / s.height.coerceAtLeast(1).toDouble()
            abs(r - targetRatio) <= 0.03 && (previewSet == null || previewSet.contains(s))
        }
        val strictAny = if (strictCommon.isNotEmpty()) strictCommon else yuvSizes.filter { s ->
            val r = s.width.toDouble() / s.height.coerceAtLeast(1).toDouble()
            abs(r - targetRatio) <= 0.03
        }
        val pool = if (strictAny.isNotEmpty()) strictAny else yuvSizes.toList()
        return pool.minByOrNull { s ->
            abs(s.width - reqW) + abs(s.height - reqH)
        } ?: Size(reqW, reqH)
    }

    private fun pickBestFpsRange(chars: CameraCharacteristics, targetFps: Int): Range<Int>? {
        val ranges = chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: return null
        val desired = targetFps.coerceIn(15, 60)
        // ARCH-03: Strictly lock fixed [targetFps, targetFps] (e.g. [30,30] or [60,60]) when available so
        // Samsung Exynos ISP never stretches 33.3 ms -> 50.0 ms (20 fps) during gimbal motion or pans.
        return ranges.firstOrNull { it.lower == desired && it.upper == desired }
            ?: ranges.filter { it.lower == it.upper && it.upper >= desired }.minByOrNull { it.upper }
            ?: ranges.filter { it.lower == it.upper && it.upper <= desired }.maxByOrNull { it.upper }
            ?: ranges.firstOrNull { it.upper == desired && it.lower >= (desired / 2) }
            ?: ranges.firstOrNull { it.lower <= desired && it.upper >= desired }
            ?: ranges.filter { it.upper <= desired }.maxWithOrNull(compareBy<Range<Int>>({ it.upper }, { it.lower }))
            ?: ranges.minByOrNull { abs(it.upper - desired) }
    }

    private fun maxExposureNsForFps(targetFps: Int): Long {
        val fps = targetFps.coerceIn(15, 60)
        val frameNs = 1_000_000_000L / fps.toLong()
        return when {
            fps >= 55 -> frameNs.coerceAtMost(16_000_000L)
            fps >= 28 -> frameNs.coerceAtMost(30_000_000L)
            else -> frameNs
        }
    }

    fun setGimbalMode(enabled: Boolean) {
        gimbalMode = enabled
        val h = bgHandler ?: return
        h.post {
            synchronized(cameraLock) {
                val s = session ?: return@synchronized
                val req = activeReqBuilder ?: return@synchronized
                val chars = activeChars ?: return@synchronized
                activeHardwareStabilization = applyStabilizationToBuilder(req, chars, stabilizationLevel)
                try {
                    submitRepeatingSafe(s, req, labCaptureCallback, h)
                } catch (_: Exception) {}
            }
        }
    }

    fun setPipelineProfile(profile: Int) {
        pipelineProfile = if (profile != 0) 1 else 0
    }

    private fun applyStabilizationToBuilder(
        req: CaptureRequest.Builder,
        chars: CameraCharacteristics,
        level: StabilizationLevel
    ): StabilizationLevel {
        val oisModes = chars.get(CameraCharacteristics.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION) ?: IntArray(0)
        val videoModes = chars.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES) ?: IntArray(0)
        val hasOis = oisModes.contains(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)
        val hasVideoEis = videoModes.contains(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON)
        val hasPreviewEis = Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            videoModes.contains(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_PREVIEW_STABILIZATION)

        // ARCH-03 Gimbal / Tripod Mode: strictly disable BOTH EIS (zero digital crop) and OIS
        // so optical stabilization never fights a mechanical gimbal!
        if (gimbalMode) {
            if (oisModes.contains(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF) || hasOis) {
                req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)
            }
            if (videoModes.isNotEmpty() || hasVideoEis || hasPreviewEis) {
                req.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
            }
            return StabilizationLevel.OFF
        }

        return when (level) {
            StabilizationLevel.OFF -> {
                if (hasOis) req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)
                if (hasVideoEis || hasPreviewEis) {
                    req.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
                }
                StabilizationLevel.OFF
            }
            StabilizationLevel.STANDARD -> {
                if (hasOis) {
                    req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)
                    if (hasVideoEis || hasPreviewEis) {
                        req.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
                    }
                    StabilizationLevel.STANDARD
                } else if (hasVideoEis) {
                    req.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON)
                    StabilizationLevel.STANDARD
                } else {
                    StabilizationLevel.OFF
                }
            }
            StabilizationLevel.CINEMATIC -> {
                if (hasVideoEis) {
                    // Camera2 spec forbids enabling LENS_OPTICAL_STABILIZATION_MODE_ON alongside
                    // CONTROL_VIDEO_STABILIZATION_MODE != OFF (HAL manages hybrid OIS internally).
                    if (hasOis) req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)
                    req.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON)
                    StabilizationLevel.CINEMATIC
                } else if (hasOis) {
                    req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)
                    StabilizationLevel.STANDARD
                } else {
                    StabilizationLevel.OFF
                }
            }
            StabilizationLevel.ACTIVE, StabilizationLevel.ULTRA -> {
                if (hasPreviewEis && Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    if (hasOis) req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)
                    req.set(
                        CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE,
                        CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_PREVIEW_STABILIZATION
                    )
                    level
                } else if (hasVideoEis) {
                    if (hasOis) req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)
                    req.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON)
                    StabilizationLevel.CINEMATIC
                } else if (hasOis) {
                    req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)
                    StabilizationLevel.STANDARD
                } else {
                    StabilizationLevel.OFF
                }
            }
        }
    }

    private fun applyZoomToBuilder(req: CaptureRequest.Builder, chars: CameraCharacteristics, ratio: Float) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val range = chars.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE)
            val lo = range?.lower ?: 1.0f
            val hi = (range?.upper ?: 8.0f).coerceAtMost(10.0f)
            minZoomRatio = lo
            maxZoomRatio = hi
            val clamped = ratio.coerceIn(lo, hi)
            currentZoomRatio = clamped
            req.set(CaptureRequest.CONTROL_ZOOM_RATIO, clamped)
        } else {
            val maxDigital = (chars.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 4.0f).coerceAtMost(10.0f)
            minZoomRatio = 1.0f
            maxZoomRatio = maxDigital
            val clamped = ratio.coerceIn(1.0f, maxDigital)
            currentZoomRatio = clamped
            val activeArray = chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE) ?: return
            val cropW = (activeArray.width() / clamped).roundToInt().coerceAtLeast(2)
            val cropH = (activeArray.height() / clamped).roundToInt().coerceAtLeast(2)
            val dx = (activeArray.width() - cropW) / 2
            val dy = (activeArray.height() - cropH) / 2
            req.set(CaptureRequest.SCALER_CROP_REGION, Rect(dx, dy, dx + cropW, dy + cropH))
        }
    }

    fun setImageProfile(profile: Int) {
        val clamped = profile.coerceIn(0, 2)
        val changed = (imageProfile != clamped)
        imageProfile = clamped
        if (clamped != 0) {
            highSpeedLowLightFallback = false
            highIsoStartMs = 0L
        }
        LanVidNative.nativeSetCaptureTelemetry(
            imageProfile,
            0, // Camera2 YUV_420_888 Full Range (0..255)
            lastObservedIso,
            lastReqFps.toDouble()
        )
        if (changed && sessionOpenVolatile && !isClosing.get()) {
            // Re-apply edge/NR modes or seamlessly exit HighSpeed if dark + profile 0
            if (clamped == 0 && sessionIsHighSpeedVolatile && lastObservedIso >= 500) {
                highSpeedLowLightFallback = true
                reopenCurrentSessionForLowLight()
            } else {
                bgHandler?.post {
                    synchronized(cameraLock) {
                        val s = session ?: return@post
                        val req = activeReqBuilder ?: return@post
                        val chars = activeChars ?: return@post
                        if (s !is CameraConstrainedHighSpeedCaptureSession) {
                            applyIspNoiseAndEdgeModes(req, chars, lastObservedIso)
                            try {
                                s.setRepeatingRequest(req.build(), labCaptureCallback, bgHandler)
                            } catch (_: Exception) {}
                        }
                    }
                }
            }
        }
    }

    private fun applyIspNoiseAndEdgeModes(b: CaptureRequest.Builder, chars: CameraCharacteristics, iso: Int) {
        val nrModes = chars.get(CameraCharacteristics.NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES) ?: IntArray(0)
        val preferMinimalNr = nrModeOverride.equals("minimal", ignoreCase = true)
        when {
            preferMinimalNr && Build.VERSION.SDK_INT >= Build.VERSION_CODES.M &&
                nrModes.contains(CameraMetadata.NOISE_REDUCTION_MODE_MINIMAL) ->
                b.set(CaptureRequest.NOISE_REDUCTION_MODE, CameraMetadata.NOISE_REDUCTION_MODE_MINIMAL)
            nrModes.contains(CaptureRequest.NOISE_REDUCTION_MODE_HIGH_QUALITY) ->
                b.set(CaptureRequest.NOISE_REDUCTION_MODE, CaptureRequest.NOISE_REDUCTION_MODE_HIGH_QUALITY)
            nrModes.contains(CaptureRequest.NOISE_REDUCTION_MODE_FAST) ->
                b.set(CaptureRequest.NOISE_REDUCTION_MODE, CaptureRequest.NOISE_REDUCTION_MODE_FAST)
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.M &&
                nrModes.contains(CameraMetadata.NOISE_REDUCTION_MODE_MINIMAL) ->
                b.set(CaptureRequest.NOISE_REDUCTION_MODE, CameraMetadata.NOISE_REDUCTION_MODE_MINIMAL)
            nrModes.contains(CaptureRequest.NOISE_REDUCTION_MODE_OFF) ->
                b.set(CaptureRequest.NOISE_REDUCTION_MODE, CaptureRequest.NOISE_REDUCTION_MODE_OFF)
        }
        // Moderate sharpening (EDGE_MODE_FAST) — or OFF when ISO >= 800 in LowLightClean (profile 0).
        // NEVER EDGE_MODE_HIGH_QUALITY (which amplifies dark shot grain!).
        val edgeModes = chars.get(CameraCharacteristics.EDGE_AVAILABLE_EDGE_MODES) ?: IntArray(0)
        val wantEdgeOff = (imageProfile == 0 && iso >= 800)
        lastDynamicEdgeOff = wantEdgeOff
        when {
            wantEdgeOff && edgeModes.contains(CaptureRequest.EDGE_MODE_OFF) ->
                b.set(CaptureRequest.EDGE_MODE, CaptureRequest.EDGE_MODE_OFF)
            edgeModes.contains(CaptureRequest.EDGE_MODE_FAST) ->
                b.set(CaptureRequest.EDGE_MODE, CaptureRequest.EDGE_MODE_FAST)
            edgeModes.contains(CaptureRequest.EDGE_MODE_OFF) ->
                b.set(CaptureRequest.EDGE_MODE, CaptureRequest.EDGE_MODE_OFF)
        }
    }

    private fun reopenCurrentSessionForLowLight() {
        val errCb = lastReqOnError ?: {}
        mainHandler.post {
            if (!isClosing.get() && sessionOpenVolatile) {
                start(
                    width = lastReqWidth,
                    height = lastReqHeight,
                    frontFacing = lastReqFront,
                    targetFps = lastReqFps,
                    displayRotation = lastReqRot,
                    previewSurface = lastPreviewSurface,
                    streamEnabled = streamFramesEnabled,
                    onPreviewConfigured = lastReqOnPreview,
                    onError = errCb
                )
            }
        }
    }

    @SuppressLint("MissingPermission")
    fun start(
        width: Int,
        height: Int,
        frontFacing: Boolean,
        targetFps: Int = 60,
        displayRotation: Int = Surface.ROTATION_0,
        previewSurface: Surface? = null,
        streamEnabled: Boolean = true,
        onPreviewConfigured: ((bufW: Int, bufH: Int, orientedW: Int, orientedH: Int, rotDeg: Int) -> Unit)? = null,
        onError: (String) -> Unit
    ) {
        lastReqWidth = width
        lastReqHeight = height
        lastReqFront = frontFacing
        lastReqFps = targetFps
        lastReqRot = displayRotation
        lastReqOnPreview = onPreviewConfigured
        lastReqOnError = onError
        highIsoStartMs = 0L
        val gen = sessionGen.incrementAndGet()
        isClosing.set(false)
        lastStartMonoMs = SystemClock.elapsedRealtime()
        streamFramesEnabled = streamEnabled
        if (previewSurface != null && previewSurface.isValid) {
            lastPreviewSurface = previewSurface
        }
        val effectivePreview = previewSurface?.takeIf { it.isValid } ?: lastPreviewSurface?.takeIf { it.isValid }

        val reportError: (String) -> Unit = { msg ->
            mainHandler.post {
                if (gen == sessionGen.get() && !isClosing.get()) onError(msg)
            }
        }

        val (handler, encHandler) = synchronized(cameraLock) {
            ensureHandlersLocked()
        }

        handler.post {
            if (gen != sessionGen.get() || isClosing.get()) return@post
            synchronized(cameraLock) {
                closeResourcesLocked()
            }

            val mgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
            val targetFacing = if (frontFacing) {
                CameraCharacteristics.LENS_FACING_FRONT
            } else {
                CameraCharacteristics.LENS_FACING_BACK
            }
            val camId = try {
                val matching = mgr.cameraIdList.filter { id ->
                    mgr.getCameraCharacteristics(id).get(CameraCharacteristics.LENS_FACING) == targetFacing
                }
                val primaryId = matching.firstOrNull()
                if (!frontFacing && currentZoomRatio < 0.85f && primaryId != null) {
                    val pChars = mgr.getCameraCharacteristics(primaryId)
                    val zLo = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                        pChars.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE)?.lower ?: 1.0f
                    } else 1.0f
                    if (zLo < 0.85f) {
                        primaryId
                    } else {
                        // Devices without logical <1.0x zoom on cam "0" (e.g. standalone ultra-wide camera ID):
                        // pick the rear camera with the shortest focal length.
                        matching.minByOrNull { id ->
                            mgr.getCameraCharacteristics(id)
                                .get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)
                                ?.minOrNull() ?: 999f
                        } ?: primaryId
                    }
                } else {
                    primaryId ?: mgr.cameraIdList.firstOrNull()
                }
            } catch (e: Exception) {
                reportError("Немає доступу до списку камер: ${e.message}")
                return@post
            }

            if (camId == null) {
                reportError("Камеру не знайдено")
                return@post
            }

            val chars = try {
                mgr.getCameraCharacteristics(camId)
            } catch (e: Exception) {
                reportError("Не вдалося прочитати параметри камери: ${e.message}")
                return@post
            }

            val tsSrc = chars.get(CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE)
            labTsIsRealtime = (tsSrc == CameraMetadata.SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME)

            val actualFrontFacing =
                chars.get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_FRONT

            val sensorOrientation =
                chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: if (actualFrontFacing) 270 else 90
            val displayDeg = when (displayRotation) {
                Surface.ROTATION_90 -> 90
                Surface.ROTATION_180 -> 180
                Surface.ROTATION_270 -> 270
                else -> 0
            }
            val relRot = if (actualFrontFacing) {
                (sensorOrientation + displayDeg) % 360
            } else {
                (sensorOrientation - displayDeg + 360) % 360
            }

            val streamMap = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            val yuvSizes = streamMap?.getOutputSizes(ImageFormat.YUV_420_888)
            val previewSizes = streamMap?.getOutputSizes(SurfaceTexture::class.java)
            val chosenSize = pickStrictAspectSize(yuvSizes, previewSizes, width, height)

            val swapped = (relRot == 90 || relRot == 270)
            val orientedW = if (swapped) chosenSize.height else chosenSize.width
            val orientedH = if (swapped) chosenSize.width else chosenSize.height

            sensorBufferWidth = chosenSize.width
            sensorBufferHeight = chosenSize.height
            outputWidth = orientedW
            outputHeight = orientedH
            streamRotationDeg = relRot

            mainHandler.post {
                if (gen == sessionGen.get() && !isClosing.get()) {
                    onPreviewConfigured?.invoke(chosenSize.width, chosenSize.height, orientedW, orientedH, relRot)
                }
            }

            val fpsRange = pickBestFpsRange(chars, targetFps)
            val aeRangesTop = chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: emptyArray()
            val hasRegular60 = aeRangesTop.any { it.lower >= 60 && it.upper >= 60 }
            val hsSizes = streamMap?.highSpeedVideoSizes ?: emptyArray()
            val hsRanges = if (hsSizes.contains(chosenSize)) {
                streamMap?.getHighSpeedVideoFpsRangesFor(chosenSize) ?: emptyArray()
            } else emptyArray()

            // Gate M8-B Step 3: Unlock 1080p60 on devices like Galaxy S21 whose regular Camera2 session
            // is capped at 30 fps (!hasRegular60) while ConstrainedHighSpeed supports 1920x1080 @ 120/240 fps.
            // Safe fallback: if the selected lens (e.g. 0.5x ultrawide or Front) lacks HighSpeed 1080p120/240,
            // chosenHsRange stays null and we open a regular PRIVATE session at 30 fps without breaking the stream.
            val useUllcPipeline = (ullcCameraMode || ullcLiveTxActive) && !labCaptureActive
            // For 24 / 25 / 30 fps (`targetFps <= 30`), open a regular unbinned PRIVATE session even on Galaxy S21
            // so the main sensor gets full 33..41 ms low-light exposure and full HQ ISP sharpness.
            // For 50 / 60 fps (`targetFps > 30`) on S21 (`!hasRegular60`), open ConstrainedHighSpeed 120 -> 60/50
            // when using >= 1.0x primary lens; fall back cleanly to regular 30 fps PRIVATE session for 0.5x Ultra-Wide.
            val chosenHsRange: Range<Int>? = if (useUllcPipeline &&
                !highSpeedLowLightFallback &&
                targetFps > 30 && !hasRegular60 && hsRanges.isNotEmpty() && currentZoomRatio >= 0.85f
            ) {
                hsRanges.firstOrNull { it.lower == 120 && it.upper == 120 }
                    ?: hsRanges.firstOrNull { it.upper == 120 }
                    ?: hsRanges.firstOrNull { it.lower == 240 && it.upper == 240 }
                    ?: hsRanges.firstOrNull { it.upper == 240 }
            } else null

            if (gen != sessionGen.get() || isClosing.get()) return@post

            var hsCapLocal: UllcHighSpeedGlCapturer? = null
            var hsSurfaceLocal: Surface? = null
            var ahbSurfaceLocal: Surface? = null
            var ahbActiveLocal = false

            // Gate M8-B Step 2: Zero-copy AImageReader(PRIVATE, GPU_SAMPLED_IMAGE) -> Vulkan k0_ahb_to_planar.
            // Open directly in Standby whenever ULLC codec is selected so LVSP_ULLC_START starts in <16 ms with 0 Camera2 reopen!
            if (useUllcPipeline &&
                Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && LanVidNative.nativeUllcAhbSupported()
            ) {
                val isHs = (chosenHsRange != null)
                val decStep = if (isHs) (chosenHsRange.upper / 60).coerceAtLeast(1) else 1
                val maxImgs = if (isHs) (if (chosenHsRange.upper >= 240) 8 else 6) else 4
                val surf = LanVidNative.nativeUllcAhbCreateReader(
                    chosenSize.width,
                    chosenSize.height,
                    maxImgs,
                    isHs,
                    decStep,
                    labTsIsRealtime
                )
                if (surf != null && surf.isValid) {
                    ahbSurfaceLocal = surf
                    ahbActiveLocal = true
                    android.util.Log.i(
                        "UllcLiveTx",
                        "M8-B AHB zero-copy active: ${chosenSize.width}x${chosenSize.height} hs=$isHs hsRange=$chosenHsRange decimate=1/$decStep"
                    )
                } else {
                    try { LanVidNative.nativeUllcAhbDestroyReader() } catch (_: Exception) {}
                }
            }

            if (chosenHsRange != null && ahbSurfaceLocal == null) {
                val cap = UllcHighSpeedGlCapturer(
                    width = chosenSize.width,
                    height = chosenSize.height,
                    sensorFps = chosenHsRange.upper
                ) { yBuf, uBuf, vBuf, yStride, uvStride, tsNs, expNs ->
                    yuvRxCounter.incrementAndGet()
                    if (ullcLiveTxActive && gen == sessionGen.get() && !isClosing.get()) {
                        val nowMono = System.nanoTime()
                        val nowBoot = SystemClock.elapsedRealtimeNanos()
                        val sNow = if (labTsIsRealtime && abs(nowBoot - tsNs) <= abs(nowMono - tsNs)) nowBoot
                                   else if (abs(nowMono - tsNs) < abs(nowBoot - tsNs)) nowMono
                                   else nowBoot
                        val tHal = (sNow - (tsNs + expNs)).coerceAtLeast(0L)
                        LanVidNative.nativeUllcTxPushYuv420(
                            yBuf, uBuf, vBuf,
                            yStride, uvStride, 1,
                            chosenSize.width, chosenSize.height,
                            tsNs, expNs, tHal, nowMono
                        )
                    }
                }
                val surf = cap.initSync()
                if (surf != null && surf.isValid) {
                    hsCapLocal = cap
                    hsSurfaceLocal = surf
                } else {
                    cap.release()
                }
            }

            val ullcFrameWatchdog = AtomicLong(0L)
            val imgReader = if (ahbSurfaceLocal == null && hsSurfaceLocal == null) {
                try {
                    val maxImgs = if (useUllcPipeline) 3 else 4 // Shallow 3-buffer ring forces Tensor G3 liblyric inline 36ms ISP!
                    ImageReader.newInstance(chosenSize.width, chosenSize.height, ImageFormat.YUV_420_888, maxImgs)
                } catch (e: Exception) {
                    reportError("Помилка ImageReader: ${e.message}")
                    return@post
                }
            } else null

            imgReader?.setOnImageAvailableListener({ r ->
                val img = try { r.acquireLatestImage() } catch (_: Exception) { null } ?: return@setOnImageAvailableListener
                try {
                    if (gen != sessionGen.get() || isClosing.get()) return@setOnImageAvailableListener
                    ullcFrameWatchdog.incrementAndGet()
                    yuvRxCounter.incrementAndGet()
                    if (img.planes.size >= 3) {
                        val yPlane = img.planes[0]
                        val uPlane = img.planes[1]
                        val vPlane = img.planes[2]
                        val yBuf = ensureDirectReusable(yPlane.buffer, 0)
                        val uBuf = ensureDirectReusable(uPlane.buffer, 1)
                        val vBuf = ensureDirectReusable(vPlane.buffer, 2)
                        // Stamp exact post-acquireFence completion instant (when ISP DMA fence has signaled and YUV planes are mapped!)
                        val onAvailMonoNs = System.nanoTime()
                        val onAvailBootNs = SystemClock.elapsedRealtimeNanos()

                        if (!labCaptureActive && !ullcLiveTxActive && (++labPreviewLumaCtr % 15) == 0) {
                            val wImg = img.width
                            val hImg = img.height
                            val rs = yPlane.rowStride
                            val cap = yBuf.limit()
                            var sumY = 0L
                            var samples = 0
                            val gx = 32
                            val gy = 18
                            for (iy in 0 until gy) {
                                val ry = (iy * hImg) / gy + (hImg / (2 * gy))
                                val rowOff = ry * rs
                                for (ix in 0 until gx) {
                                    val rx = (ix * wImg) / gx + (wImg / (2 * gx))
                                    val idx = rowOff + rx
                                    if (idx in 0 until cap) {
                                        sumY += (yBuf.get(idx).toInt() and 0xFF)
                                        samples++
                                    }
                                }
                            }
                            if (samples > 0) {
                                labPreviewMeanY = sumY.toFloat() / samples.toFloat()
                            }
                        }

                        if (labCaptureActive) {
                            val rawTs = img.timestamp
                            val bootTs = if (labTsIsRealtime) {
                                rawTs
                            } else {
                                rawTs + (SystemClock.elapsedRealtimeNanos() - System.nanoTime())
                            }
                            var expNs = labFixedExpNs
                            var isoVal = 0f
                            var focusVal = 0f
                            var focalMm = 0f
                            var fx = 0f
                            var fy = 0f
                            var cx = img.width * 0.5f
                            var cy = img.height * 0.5f
                            synchronized(labMetaLock) {
                                val hit = labMetaRing.firstOrNull { it.rawTsNs == rawTs }
                                    ?: labMetaRing.maxByOrNull { it.rawTsNs }
                                if (hit != null && hit.rawTsNs > 0L) {
                                    expNs = hit.exposureNs
                                    isoVal = hit.iso
                                    focusVal = hit.lensFocus
                                    focalMm = hit.focalMm
                                    fx = hit.fx
                                    fy = hit.fy
                                    cx = hit.cx
                                    cy = hit.cy
                                }
                            }
                            val cnt = LanVidNative.nativeUllcLabPushYuv420(
                                yBuf, uBuf, vBuf,
                                yPlane.rowStride, uPlane.rowStride, uPlane.pixelStride,
                                bootTs, rawTs, expNs,
                                isoVal, focusVal, focalMm,
                                fx, fy, cx, cy
                            )
                            if (cnt > 0) {
                                if (cnt == 1 || cnt % 15 == 0 || cnt >= labMaxFrames) {
                                    val maxF = labMaxFrames
                                    mainHandler.post { labProgressCb?.invoke(cnt, maxF) }
                                }
                                if (cnt >= labMaxFrames) {
                                    stopUllcLabRawCapture()
                                }
                            }
                        }

                        if (ullcLiveTxActive) {
                            val rawTs = img.timestamp
                            var expNs = lastAeExpNs
                            synchronized(labMetaLock) {
                                val hit = labMetaRing.firstOrNull { it.rawTsNs == rawTs }
                                if (hit != null && hit.exposureNs > 0L) {
                                    expNs = hit.exposureNs
                                }
                            }
                            val sensorNowNs = if (labTsIsRealtime && abs(onAvailBootNs - rawTs) <= abs(onAvailMonoNs - rawTs)) {
                                onAvailBootNs
                            } else if (abs(onAvailMonoNs - rawTs) < abs(onAvailBootNs - rawTs)) {
                                onAvailMonoNs
                            } else {
                                onAvailBootNs
                            }
                            val tHalNs = (sensorNowNs - (rawTs + expNs)).coerceAtLeast(0L)
                            LanVidNative.nativeUllcTxPushYuv420(
                                yBuf, uBuf, vBuf,
                                yPlane.rowStride, uPlane.rowStride, uPlane.pixelStride,
                                img.width, img.height,
                                rawTs, expNs, tHalNs, onAvailMonoNs
                            )
                        }

                        if (streamFramesEnabled && !useUllcPipeline) {
                            val sensorPtsUs = if (img.timestamp > 0L) img.timestamp / 1000L else (System.nanoTime() / 1000L)
                            LanVidNative.nativePushYuv420(
                                yBuf,
                                uBuf,
                                vBuf,
                                img.width,
                                img.height,
                                yPlane.rowStride,
                                uPlane.rowStride,
                                vPlane.rowStride,
                                uPlane.pixelStride,
                                relRot,
                                actualFrontFacing,
                                sensorPtsUs
                            )
                        }
                    }
                } finally {
                    try { img.close() } catch (_: Exception) {}
                }
            }, encHandler)

            synchronized(cameraLock) {
                if (gen != sessionGen.get() || isClosing.get()) {
                    try { imgReader?.close() } catch (_: Exception) {}
                    try { hsCapLocal?.release() } catch (_: Exception) {}
                    if (ahbActiveLocal) {
                        try { LanVidNative.nativeUllcAhbDestroyReader() } catch (_: Exception) {}
                    }
                    try { ahbSurfaceLocal?.release() } catch (_: Exception) {}
                    return@post
                }
                reader = imgReader
                hsGlCapturer = hsCapLocal
                ahbSurface = ahbSurfaceLocal
                ahbReaderActive = ahbActiveLocal
                activeChars = chars
                sessionOpenedUltraVolatile = (!actualFrontFacing && currentZoomRatio < 0.85f)
                activeSensorZoomLowerVolatile = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    chars.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE)?.lower ?: 1.0f
                } else 1.0f
                activeSensorHasReg60Volatile = hasRegular60
            }

            try {
                mgr.openCamera(camId, object : CameraDevice.StateCallback() {
                    override fun onOpened(cam: CameraDevice) {
                        if (gen != sessionGen.get() || isClosing.get()) {
                            try { cam.close() } catch (_: Exception) {}
                            return
                        }
                        val captureSurf = ahbSurfaceLocal ?: hsSurfaceLocal
                        val useHs = (captureSurf != null && chosenHsRange != null)
                        val targets = synchronized(cameraLock) {
                            if (gen != sessionGen.get() || isClosing.get()) {
                                try { cam.close() } catch (_: Exception) {}
                                return
                            }
                            cameraDevice = cam
                            buildList {
                                if (useHs && captureSurf.isValid) {
                                    add(captureSurf)
                                    // Samsung Exynos ConstrainedHighSpeed requires a matching-size preview surface alongside the video surface
                                    if (effectivePreview != null && effectivePreview.isValid) {
                                        try { lastPreviewSurfaceTexture?.setDefaultBufferSize(chosenSize.width, chosenSize.height) } catch (_: Exception) {}
                                        add(effectivePreview)
                                    }
                                } else {
                                    if (ahbSurfaceLocal != null && ahbSurfaceLocal.isValid) {
                                        add(ahbSurfaceLocal)
                                    } else if (imgReader != null && imgReader.surface.isValid) {
                                        add(imgReader.surface)
                                    }
                                    // Always include live operator TextureView viewfinder surface when valid!
                                    if (effectivePreview != null && effectivePreview.isValid) {
                                        add(effectivePreview)
                                    }
                                }
                            }
                        }
                        if (targets.isEmpty()) {
                            synchronized(cameraLock) {
                                if (cameraDevice === cam) cameraDevice = null
                            }
                            try { cam.close() } catch (_: Exception) {}
                            return
                        }

                        // ARCH-02CD: Always use TEMPLATE_RECORD for production streaming (30fps & 60fps)
                        // so hardware ISP temporal 3DNR (NOISE_REDUCTION_MODE_HIGH_QUALITY) is active.
                        val templateType = CameraDevice.TEMPLATE_RECORD
                        val aeRanges = chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: emptyArray()
                        val clampedReqFps = targetFps.coerceIn(15, 60)
                        val hasExactFixedFpsRange = aeRanges.any { it.lower == clampedReqFps && it.upper == clampedReqFps }
                        val hasExplicit60Range = aeRanges.any { it.upper >= 60 }

                        fun applyUllcLowLatencyIspControls(b: CaptureRequest.Builder, forceStrictRange60: Boolean) {
                            // 1) Strictly disable electronic VDIS / Preview Stabilization lookahead;
                            // in Gimbal / Tripod Mode also force OIS OFF so it never fights a mechanical gimbal.
                            val videoStabModes = chars.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES) ?: IntArray(0)
                            if (videoStabModes.isNotEmpty()) {
                                b.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
                            }
                            val oisModes = chars.get(CameraCharacteristics.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION) ?: IntArray(0)
                            if (gimbalMode) {
                                if (oisModes.contains(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)) {
                                    b.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)
                                }
                                activeHardwareStabilization = StabilizationLevel.OFF
                            } else if (oisModes.contains(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)) {
                                b.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)
                                activeHardwareStabilization = StabilizationLevel.STANDARD
                            }
                            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                                val oisDataModes = chars.get(CameraCharacteristics.STATISTICS_INFO_AVAILABLE_OIS_DATA_MODES) ?: IntArray(0)
                                if (oisDataModes.contains(CameraMetadata.STATISTICS_OIS_DATA_MODE_ON)) {
                                    b.set(CaptureRequest.STATISTICS_OIS_DATA_MODE, CameraMetadata.STATISTICS_OIS_DATA_MODE_ON)
                                }
                            }
                            // 2) Hardware ISP temporal 3DNR (NOISE_REDUCTION_MODE_HIGH_QUALITY, fallback FAST)
                            // and moderate sharpening (EDGE_MODE_FAST, or OFF when ISO >= 800 in LowLightClean).
                            applyIspNoiseAndEdgeModes(b, chars, lastObservedIso)
                            val abModes = chars.get(CameraCharacteristics.COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES) ?: IntArray(0)
                            when {
                                abModes.contains(CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_HIGH_QUALITY) ->
                                    b.set(CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE, CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_HIGH_QUALITY)
                                abModes.contains(CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_FAST) ->
                                    b.set(CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE, CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_FAST)
                                abModes.contains(CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_OFF) ->
                                    b.set(CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE, CaptureRequest.COLOR_CORRECTION_ABERRATION_MODE_OFF)
                            }
                            val tmModes = chars.get(CameraCharacteristics.TONEMAP_AVAILABLE_TONE_MAP_MODES) ?: IntArray(0)
                            if (tmModes.contains(CaptureRequest.TONEMAP_MODE_HIGH_QUALITY)) {
                                b.set(CaptureRequest.TONEMAP_MODE, CaptureRequest.TONEMAP_MODE_HIGH_QUALITY)
                            } else if (tmModes.contains(CaptureRequest.TONEMAP_MODE_FAST)) {
                                b.set(CaptureRequest.TONEMAP_MODE, CaptureRequest.TONEMAP_MODE_FAST)
                            }
                            val hpModes = chars.get(CameraCharacteristics.HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES) ?: IntArray(0)
                            if (hpModes.contains(CaptureRequest.HOT_PIXEL_MODE_HIGH_QUALITY)) {
                                b.set(CaptureRequest.HOT_PIXEL_MODE, CaptureRequest.HOT_PIXEL_MODE_HIGH_QUALITY)
                            } else if (hpModes.contains(CaptureRequest.HOT_PIXEL_MODE_FAST)) {
                                b.set(CaptureRequest.HOT_PIXEL_MODE, CaptureRequest.HOT_PIXEL_MODE_FAST)
                            }
                            b.set(CaptureRequest.STATISTICS_FACE_DETECT_MODE, CaptureRequest.STATISTICS_FACE_DETECT_MODE_OFF)
                            applyAntibanding50Hz(b, chars)
                            // 3) Target selected 24 / 25 / 30 / 50 / 60 fps (full 33..41 ms exposure at 24..30 fps; 16.67 ms at 60 fps)
                            applyZoomToBuilder(b, chars, currentZoomRatio)
                            applySavedManualControlsToBuilder(b, chars)
                            if (hasExactFixedFpsRange) {
                                b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(clampedReqFps, clampedReqFps))
                            } else if (forceStrictRange60 && clampedReqFps >= 55) {
                                b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(60, 60))
                            } else if (fpsRange != null) {
                                b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, fpsRange)
                            }
                        }

                        val reqBuilder = try {
                            cam.createCaptureRequest(templateType).apply {
                                targets.forEach { addTarget(it) }
                                if (useHs) {
                                    set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, chosenHsRange)
                                    set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                                } else if (useUllcPipeline) {
                                    applyUllcLowLatencyIspControls(this, forceStrictRange60 = hasExplicit60Range)
                                } else {
                                    if (fpsRange != null) {
                                        set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, fpsRange)
                                    }
                                    applyAntibanding50Hz(this, chars)
                                    set(
                                        CaptureRequest.CONTROL_AF_MODE,
                                        CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO
                                    )
                                    activeHardwareStabilization = applyStabilizationToBuilder(
                                        this,
                                        chars,
                                        stabilizationLevel
                                    )
                                    applyZoomToBuilder(this, chars, currentZoomRatio)
                                    applySavedManualControlsToBuilder(this, chars)
                                    // Re-assert locked [targetFps, targetFps] AFTER antibanding & manual controls
                                    // so Samsung Exynos ISP never stretches 33.3 ms -> 50.0 ms (20 fps).
                                    if (hasExactFixedFpsRange) {
                                        set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(clampedReqFps, clampedReqFps))
                                    } else if (fpsRange != null) {
                                        set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, fpsRange)
                                    }
                                }
                            }
                        } catch (_: IllegalStateException) {
                            return
                        } catch (e: CameraAccessException) {
                            reportError("Помилка запиту камери: ${e.message}")
                            return
                        }

                        try {
                            val stateCb = object : CameraCaptureSession.StateCallback() {
                                override fun onConfigured(s: CameraCaptureSession) {
                                    if (gen != sessionGen.get() || isClosing.get()) {
                                        try { s.close() } catch (_: Exception) {}
                                        return
                                    }
                                    synchronized(cameraLock) {
                                        if (gen != sessionGen.get() || isClosing.get()) {
                                            try { s.close() } catch (_: Exception) {}
                                            return
                                        }
                                        session = s
                                        activeReqBuilder = reqBuilder
                                        sessionIsHighSpeedVolatile = (s is CameraConstrainedHighSpeedCaptureSession)
                                        sessionOpenVolatile = true
                                    }
                                    try {
                                        if (useHs && s is CameraConstrainedHighSpeedCaptureSession) {
                                            val burst = s.createHighSpeedRequestList(reqBuilder.build())
                                            s.setRepeatingBurst(burst, labCaptureCallback, handler)
                                        } else if (useUllcPipeline) {
                                            val startedStrict60 = try {
                                                s.setRepeatingRequest(reqBuilder.build(), labCaptureCallback, handler)
                                                true
                                            } catch (_: IllegalArgumentException) {
                                                false
                                            }
                                            if (!startedStrict60) {
                                                applyUllcLowLatencyIspControls(reqBuilder, forceStrictRange60 = false)
                                                s.setRepeatingRequest(reqBuilder.build(), labCaptureCallback, handler)
                                            } else if (!hasExplicit60Range && imgReader != null) {
                                                // Watchdog: if vendor HAL accepted Range(60,60) at Java level but silently
                                                // stalled frame delivery for 700 ms, fall back cleanly to HAL range + 16.67ms frameDuration!
                                                handler.postDelayed({
                                                    synchronized(cameraLock) {
                                                        if (gen == sessionGen.get() && !isClosing.get() &&
                                                            session === s && ullcFrameWatchdog.get() == 0L) {
                                                            android.util.Log.w("UllcLiveTx", "Range(60,60) stalled on vendor HAL; applying TEMPLATE_PREVIEW + 16.67ms frameDuration fallback")
                                                            try {
                                                                applyUllcLowLatencyIspControls(reqBuilder, forceStrictRange60 = false)
                                                                s.setRepeatingRequest(reqBuilder.build(), labCaptureCallback, handler)
                                                            } catch (_: Exception) {}
                                                        }
                                                    }
                                                }, 700L)
                                            }
                                        } else {
                                            s.setRepeatingRequest(reqBuilder.build(), labCaptureCallback, handler)
                                        }
                                    } catch (_: IllegalStateException) {
                                    } catch (e: CameraAccessException) {
                                        reportError("Помилка запуску камери: ${e.message}")
                                    } catch (e: Exception) {
                                        reportError("Помилка запуску камери: ${e.message}")
                                    }
                                }

                                override fun onConfigureFailed(s: CameraCaptureSession) {
                                    reportError("Не вдалося налаштувати Camera2 сесію")
                                }
                            }
                            @Suppress("DEPRECATION")
                            if (useHs) {
                                cam.createConstrainedHighSpeedCaptureSession(targets, stateCb, handler)
                            } else {
                                cam.createCaptureSession(targets, stateCb, handler)
                            }
                        } catch (_: IllegalStateException) {
                        } catch (e: CameraAccessException) {
                            reportError("Не вдалося створити сесію камери: ${e.message}")
                        }
                    }

                    override fun onDisconnected(cam: CameraDevice) {
                        synchronized(cameraLock) {
                            if (cameraDevice === cam) {
                                cameraDevice = null
                                session = null
                                sessionOpenVolatile = false
                                sessionIsHighSpeedVolatile = false
                            }
                        }
                        try { cam.close() } catch (_: Exception) {}
                    }

                    override fun onError(cam: CameraDevice, error: Int) {
                        synchronized(cameraLock) {
                            if (cameraDevice === cam) {
                                cameraDevice = null
                                session = null
                                sessionOpenVolatile = false
                                sessionIsHighSpeedVolatile = false
                            }
                        }
                        try { cam.close() } catch (_: Exception) {}
                        reportError("Camera2 error=$error")
                    }
                }, handler)
            } catch (_: IllegalStateException) {
            } catch (e: Exception) {
                reportError("Немає доступу до камери: ${e.message}")
                stop()
            }
        }
    }

    private fun submitRepeatingSafe(
        s: CameraCaptureSession,
        req: CaptureRequest.Builder,
        cb: CameraCaptureSession.CaptureCallback?,
        h: Handler?
    ) {
        if (s is CameraConstrainedHighSpeedCaptureSession) {
            val burst = s.createHighSpeedRequestList(req.build())
            s.setRepeatingBurst(burst, cb, h)
        } else {
            s.setRepeatingRequest(req.build(), cb, h)
        }
    }

    private val flushPendingControlsRunnable = Runnable {
        repeatingFlushScheduled.set(false)
        if (isClosing.get()) return@Runnable
        val h = bgHandler ?: return@Runnable
        val doZoom = dirtyZoom.also { dirtyZoom = false }
        val doEv = dirtyEv.also { dirtyEv = false }
        val doMf = dirtyManualFocus.also { dirtyManualFocus = false }
        val doManual = dirtyManualControls.also { dirtyManualControls = false }
        val doStudio = dirtyStudioColor.also { dirtyStudioColor = false }
        if (!doZoom && !doEv && !doMf && !doManual && !doStudio) return@Runnable

        var scheduleSlewFollowup = false
        synchronized(cameraLock) {
            val s = session ?: return@synchronized
            val req = activeReqBuilder ?: return@synchronized
            val chars = activeChars ?: return@synchronized
            val isHs = (s is CameraConstrainedHighSpeedCaptureSession)
            val prevZoom = req.let {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) it.get(CaptureRequest.CONTROL_ZOOM_RATIO) else null
            }
            val prevEvIdx = req.get(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION) ?: 0

            if (doZoom) {
                applyZoomToBuilder(req, chars, currentZoomRatio)
            }
            if ((doManual || doStudio) && !isHs) {
                scheduleSlewFollowup = applySavedManualControlsToBuilder(req, chars, smoothWbSlew = doStudio)
            } else {
                applyAntibanding50Hz(req, chars)
                if (doEv || doStudio) {
                    val range = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
                    val step = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)?.toFloat() ?: 0.333f
                    if (range != null && step > 0f) {
                        val index = (savedExposureEv / step).roundToInt().coerceIn(range.lower, range.upper)
                        req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
                        req.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, index)
                    }
                    if (chars.get(CameraCharacteristics.CONTROL_AE_LOCK_AVAILABLE) == true) {
                        req.set(CaptureRequest.CONTROL_AE_LOCK, savedAeLocked)
                    }
                }
                if (doStudio && isHs) {
                    // HighSpeed session WB control: try AWB_LOCK or TRANSFORM_MATRIX with graceful fallback
                    if (savedManualWb && !hsManualWbUnsupported) {
                        val targetGains = computeManualWbGains(savedWbKelvin, savedWbTint)
                        req.set(CaptureRequest.CONTROL_AWB_MODE, CaptureRequest.CONTROL_AWB_MODE_OFF)
                        req.set(CaptureRequest.COLOR_CORRECTION_MODE, CaptureRequest.COLOR_CORRECTION_MODE_TRANSFORM_MATRIX)
                        req.set(CaptureRequest.COLOR_CORRECTION_TRANSFORM, resolveValidColorTransform(chars, savedWbKelvin))
                        req.set(CaptureRequest.COLOR_CORRECTION_GAINS, targetGains)
                    } else {
                        req.set(CaptureRequest.CONTROL_AWB_MODE, CaptureRequest.CONTROL_AWB_MODE_AUTO)
                        if (chars.get(CameraCharacteristics.CONTROL_AWB_LOCK_AVAILABLE) == true) {
                            req.set(CaptureRequest.CONTROL_AWB_LOCK, savedAwbLocked || savedManualWb)
                        }
                    }
                }
                if (doMf && !isHs) {
                    val minFocusDist = chars.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
                    if (minFocusDist > 0f) {
                        req.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
                        val diopters = (1f - savedFocusNorm.coerceIn(0f, 1f)) * minFocusDist
                        req.set(CaptureRequest.LENS_FOCUS_DISTANCE, diopters)
                    }
                }
            }

            try {
                submitRepeatingSafe(s, req, labCaptureCallback, h)
                confirmedStudioCtrlSeq = pendingStudioCtrlSeq
            } catch (_: Exception) {
                if (isHs) {
                    if (savedManualWb && !hsManualWbUnsupported) {
                        hsManualWbUnsupported = true
                        req.set(CaptureRequest.CONTROL_AWB_MODE, CaptureRequest.CONTROL_AWB_MODE_AUTO)
                        if (chars.get(CameraCharacteristics.CONTROL_AWB_LOCK_AVAILABLE) == true) {
                            req.set(CaptureRequest.CONTROL_AWB_LOCK, true)
                        }
                        try {
                            submitRepeatingSafe(s, req, labCaptureCallback, h)
                            confirmedStudioCtrlSeq = pendingStudioCtrlSeq
                        } catch (_: Exception) {}
                    }
                    if (doZoom && prevZoom != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                        req.set(CaptureRequest.CONTROL_ZOOM_RATIO, prevZoom)
                    }
                    if (doEv) {
                        req.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, prevEvIdx)
                    }
                }
            }
        }
        if (scheduleSlewFollowup && !isClosing.get()) {
            h.postDelayed({
                if (!isClosing.get()) {
                    dirtyStudioColor = true
                    scheduleCoalescedRepeatingFlush()
                }
            }, 28L)
        }
        // If another touch sample arrived while cameraserver IPC was running, schedule one follow-up flush
        if (!isClosing.get() && (dirtyZoom || dirtyEv || dirtyManualFocus || dirtyManualControls || dirtyStudioColor)) {
            scheduleCoalescedRepeatingFlush()
        }
    }

    private fun scheduleCoalescedRepeatingFlush() {
        val h = bgHandler ?: return
        if (repeatingFlushScheduled.compareAndSet(false, true)) {
            if (!h.post(flushPendingControlsRunnable)) {
                repeatingFlushScheduled.set(false)
            }
        }
    }

    // MARK: - Live Multi-Level Stabilization & Touch Camera Controls

    fun setStabilization(level: StabilizationLevel, onApplied: ((StabilizationLevel) -> Unit)? = null) {
        stabilizationLevel = level
        val h = bgHandler ?: run {
            onApplied?.invoke(level)
            return
        }
        h.post {
            val applied = synchronized(cameraLock) {
                val s = session ?: return@post
                if (s is CameraConstrainedHighSpeedCaptureSession) return@post
                val req = activeReqBuilder ?: return@post
                val chars = activeChars ?: return@post
                val resolved = applyStabilizationToBuilder(req, chars, level)
                activeHardwareStabilization = resolved
                try {
                    submitRepeatingSafe(s, req, null, h)
                } catch (_: Exception) {}
                resolved
            }
            if (onApplied != null) mainHandler.post { onApplied(applied) }
        }
    }

    fun needsSessionReopenForZoom(nextRatio: Float): Boolean {
        if (!sessionOpenVolatile) return false
        val prevUltra = sessionOpenedUltraVolatile
        val nextUltra = (nextRatio < 0.85f)
        if (prevUltra == nextUltra) return false
        if (sessionIsHighSpeedVolatile) return true
        if (activeSensorZoomLowerVolatile >= 0.85f) return true
        if (!activeSensorHasReg60Volatile && prevUltra && !nextUltra) return true
        return false
    }

    fun setZoomRatio(ratio: Float) {
        currentZoomRatio = ratio
        dirtyZoom = true
        scheduleCoalescedRepeatingFlush()
    }

    fun focusAndMeterAt(normX: Float, normY: Float, lockAfter: Boolean = false) {
        val h = bgHandler ?: return
        h.post {
            synchronized(cameraLock) {
                val s = session ?: return@post
                if (s is CameraConstrainedHighSpeedCaptureSession) return@post
                val req = activeReqBuilder ?: return@post
                val chars = activeChars ?: return@post
                val activeRect = chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE) ?: return@post

                val cx = (normX.coerceIn(0.05f, 0.95f) * activeRect.width()).roundToInt()
                val cy = (normY.coerceIn(0.05f, 0.95f) * activeRect.height()).roundToInt()
                val halfW = (activeRect.width() * 0.08f).roundToInt().coerceAtLeast(40)
                val halfH = (activeRect.height() * 0.08f).roundToInt().coerceAtLeast(40)
                val region = MeteringRectangle(
                    (cx - halfW).coerceIn(0, activeRect.width() - 2),
                    (cy - halfH).coerceIn(0, activeRect.height() - 2),
                    (halfW * 2).coerceAtMost(activeRect.width()),
                    (halfH * 2).coerceAtMost(activeRect.height()),
                    MeteringRectangle.METERING_WEIGHT_MAX - 1
                )

                val maxAf = chars.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AF) ?: 0
                val maxAe = chars.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AE) ?: 0
                if (maxAf > 0) req.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(region))
                if (maxAe > 0) req.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(region))

                req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
                req.set(CaptureRequest.CONTROL_AE_LOCK, lockAfter)
                req.set(
                    CaptureRequest.CONTROL_AF_MODE,
                    if (lockAfter) CaptureRequest.CONTROL_AF_MODE_AUTO else CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO
                )
                req.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START)
                try {
                    s.capture(req.build(), null, h)
                    req.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
                    submitRepeatingSafe(s, req, labCaptureCallback, h)
                } catch (_: Exception) {}
            }
        }
    }

    fun setExposureCompensationEv(ev: Float) {
        savedExposureEv = ev
        savedManualExposure = false
        dirtyEv = true
        scheduleCoalescedRepeatingFlush()
    }

    fun setAeLock(locked: Boolean) {
        savedAeLocked = locked
        val h = bgHandler ?: return
        h.post {
            synchronized(cameraLock) {
                val s = session ?: return@post
                if (s is CameraConstrainedHighSpeedCaptureSession) return@post
                val req = activeReqBuilder ?: return@post
                req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
                req.set(CaptureRequest.CONTROL_AE_LOCK, locked)
                try {
                    submitRepeatingSafe(s, req, labCaptureCallback, h)
                } catch (_: Exception) {}
            }
        }
    }

    fun setManualFocusNormalized(focusNormalized: Float) {
        savedManualFocus = true
        savedFocusNorm = focusNormalized.coerceIn(0f, 1f)
        dirtyManualFocus = true
        scheduleCoalescedRepeatingFlush()
    }

    fun resetAutoFocusAndExposure() {
        savedManualExposure = false
        savedManualFocus = false
        savedExposureEv = 0.0f
        dirtyEv = false
        dirtyManualFocus = false
        val h = bgHandler ?: return
        h.post {
            synchronized(cameraLock) {
                val s = session ?: return@post
                if (s is CameraConstrainedHighSpeedCaptureSession) return@post
                val req = activeReqBuilder ?: return@post
                req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
                req.set(CaptureRequest.CONTROL_AE_LOCK, false)
                req.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, 0)
                req.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                req.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
                try {
                    submitRepeatingSafe(s, req, labCaptureCallback, h)
                } catch (_: Exception) {}
            }
        }
    }

    private fun applyAntibanding50Hz(req: CaptureRequest.Builder, chars: CameraCharacteristics): Boolean {
        val ab = chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_ANTIBANDING_MODES) ?: IntArray(0)
        return when {
            ab.contains(CaptureRequest.CONTROL_AE_ANTIBANDING_MODE_50HZ) -> {
                req.set(CaptureRequest.CONTROL_AE_ANTIBANDING_MODE, CaptureRequest.CONTROL_AE_ANTIBANDING_MODE_50HZ)
                true
            }
            ab.contains(CaptureRequest.CONTROL_AE_ANTIBANDING_MODE_AUTO) -> {
                req.set(CaptureRequest.CONTROL_AE_ANTIBANDING_MODE, CaptureRequest.CONTROL_AE_ANTIBANDING_MODE_AUTO)
                false
            }
            else -> false
        }
    }

    private fun illuminantCodeToKelvin(code: Int): Float = when (code) {
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_TUNGSTEN,
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_STANDARD_A -> 2856f
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_COOL_WHITE_FLUORESCENT -> 4150f
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_D50 -> 5003f
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_D55,
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_FINE_WEATHER,
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_FLASH -> 5500f
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_D65,
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_DAYLIGHT -> 6504f
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_CLOUDY_WEATHER -> 6000f
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_SHADE,
        CameraMetadata.SENSOR_REFERENCE_ILLUMINANT1_D75 -> 7500f
        else -> 5500f
    }

    private fun isValidCcm(ccm: ColorSpaceTransform?): Boolean {
        if (ccm == null) return false
        var diagSum = 0f
        for (i in 0..2) {
            val r = ccm.getElement(i, i)
            if (r.denominator == 0) return false
            diagSum += abs(r.toFloat())
        }
        return diagSum > 0.25f
    }

    private fun resolveValidColorTransform(chars: CameraCharacteristics, targetKelvin: Int): ColorSpaceTransform {
        val cached = lastConvergedAwbTransform
        if (isValidCcm(cached)) return cached!!

        val ccm1 = chars.get(CameraCharacteristics.SENSOR_COLOR_TRANSFORM1)
        val ccm2 = chars.get(CameraCharacteristics.SENSOR_COLOR_TRANSFORM2)
        if (isValidCcm(ccm1) && isValidCcm(ccm2)) {
            val ill1 = chars.get(CameraCharacteristics.SENSOR_REFERENCE_ILLUMINANT1) ?: 0
            val ill2 = (chars.get(CameraCharacteristics.SENSOR_REFERENCE_ILLUMINANT2) ?: Byte.MIN_VALUE).toInt()
            val m1 = 1_000_000f / illuminantCodeToKelvin(ill1)
            val m2 = 1_000_000f / illuminantCodeToKelvin(ill2)
            val mt = 1_000_000f / targetKelvin.coerceIn(2200, 9500).toFloat()
            val alpha = if (abs(m2 - m1) > 4f) ((mt - m1) / (m2 - m1)).coerceIn(0f, 1f) else 0.5f
            val elems = Array(9) { idx ->
                val col = idx % 3
                val row = idx / 3
                val v1 = ccm1!!.getElement(col, row).toFloat()
                val v2 = ccm2!!.getElement(col, row).toFloat()
                val v = v1 + alpha * (v2 - v1)
                Rational((v * 1024f).roundToInt(), 1024)
            }
            return ColorSpaceTransform(elems)
        }
        if (isValidCcm(ccm1)) return ccm1!!

        return ColorSpaceTransform(
            intArrayOf(
                1, 1,  0, 1,  0, 1,
                0, 1,  1, 1,  0, 1,
                0, 1,  0, 1,  1, 1
            )
        )
    }

    private fun computeManualWbGains(kelvin: Int, tint: Int): RggbChannelVector {
        val t = kelvin.coerceIn(2200, 9500).toFloat()
        val dm = (1_000_000f / 5500f) - (1_000_000f / t)
        val tintNorm = (tint.coerceIn(-150, 150)).toFloat() / 150f
        var r = (1.82f * kotlin.math.exp((dm * 0.0031f).toDouble()).toFloat()) * (1.0f + 0.14f * tintNorm)
        var b = (1.64f * kotlin.math.exp((-dm * 0.0033f).toDouble()).toFloat()) * (1.0f + 0.14f * tintNorm)
        var g = (1.0f - 0.10f * tintNorm).coerceAtLeast(0.75f)
        val minCh = minOf(r, g, b).coerceAtLeast(0.25f)
        r = (r / minCh).coerceIn(1.0f, 3.8f)
        g = (g / minCh).coerceIn(1.0f, 2.5f)
        b = (b / minCh).coerceIn(1.0f, 3.8f)
        return RggbChannelVector(r, g, g, b)
    }

    private fun estimateKelvinFromGains(gains: RggbChannelVector?): Int {
        if (gains == null || gains.red <= 0.05f || gains.blue <= 0.05f) return 5500
        val ratio = (gains.red / gains.blue).coerceIn(0.25f, 4.5f)
        val neutralRatio = 1.82f / 1.64f
        val dm = (kotlin.math.ln((ratio / neutralRatio).toDouble()).toFloat()) / 0.0064f
        val m = (1_000_000f / 5500f) - dm
        if (m <= 90f) return 9500
        return (1_000_000f / m).roundToInt().coerceIn(2200, 9500)
    }

    private fun applySavedManualControlsToBuilder(
        req: CaptureRequest.Builder,
        chars: CameraCharacteristics,
        smoothWbSlew: Boolean = false
    ): Boolean {
        var needsWbSlewMore = false
        val caps = chars.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: IntArray(0)
        val hasManualSensor = caps.contains(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR)
        applyAntibanding50Hz(req, chars)

        if (savedManualExposure && hasManualSensor) {
            req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_OFF)
            chars.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)?.let { isoRange ->
                req.set(CaptureRequest.SENSOR_SENSITIVITY, savedIso.coerceIn(isoRange.lower, isoRange.upper))
            }
            chars.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE)?.let { expRange ->
                val effFps = savedFps.coerceIn(15, 60)
                val denom = effFps.toDouble() * (360.0 / savedShutterAngleDeg.coerceIn(15, 360).toDouble())
                val rawExpNs = (1_000_000_000.0 / denom.coerceAtLeast(15.0)).toLong()
                val cappedExpNs = rawExpNs.coerceAtMost(maxExposureNsForFps(effFps))
                req.set(CaptureRequest.SENSOR_EXPOSURE_TIME, cappedExpNs.coerceIn(expRange.lower, expRange.upper))
            }
            req.set(CaptureRequest.SENSOR_FRAME_DURATION, (1_000_000_000L / savedFps.coerceIn(15, 60).toLong()))
        } else {
            req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
            val range = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
            val step = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)?.toFloat() ?: 0.333f
            if (range != null && step > 0f) {
                val idx = if (abs(savedExposureEv) > 0.005f) {
                    (savedExposureEv / step).roundToInt().coerceIn(range.lower, range.upper)
                } else 0
                req.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, idx)
            }
            if (chars.get(CameraCharacteristics.CONTROL_AE_LOCK_AVAILABLE) == true) {
                req.set(CaptureRequest.CONTROL_AE_LOCK, savedAeLocked)
            }
        }

        if (savedManualWb) {
            val targetGains = computeManualWbGains(savedWbKelvin, savedWbTint)
            val prevGains = slewedWbGains ?: lastConvergedAwbGains
            val appliedGains = if (smoothWbSlew && prevGains != null) {
                val dr = targetGains.red - prevGains.red
                val dg = targetGains.greenEven - prevGains.greenEven
                val db = targetGains.blue - prevGains.blue
                if (maxOf(abs(dr), abs(dg), abs(db)) > 0.06f) {
                    needsWbSlewMore = true
                    RggbChannelVector(
                        (prevGains.red + dr * 0.45f).coerceIn(1.0f, 3.8f),
                        (prevGains.greenEven + dg * 0.45f).coerceIn(1.0f, 2.5f),
                        (prevGains.greenOdd + dg * 0.45f).coerceIn(1.0f, 2.5f),
                        (prevGains.blue + db * 0.45f).coerceIn(1.0f, 3.8f)
                    )
                } else {
                    targetGains
                }
            } else {
                targetGains
            }
            slewedWbGains = appliedGains
            req.set(CaptureRequest.CONTROL_AWB_LOCK, false)
            req.set(CaptureRequest.CONTROL_AWB_MODE, CaptureRequest.CONTROL_AWB_MODE_OFF)
            req.set(CaptureRequest.COLOR_CORRECTION_MODE, CaptureRequest.COLOR_CORRECTION_MODE_TRANSFORM_MATRIX)
            req.set(CaptureRequest.COLOR_CORRECTION_TRANSFORM, resolveValidColorTransform(chars, savedWbKelvin))
            req.set(CaptureRequest.COLOR_CORRECTION_GAINS, appliedGains)
        } else {
            slewedWbGains = null
            req.set(CaptureRequest.CONTROL_AWB_MODE, CaptureRequest.CONTROL_AWB_MODE_AUTO)
            if (chars.get(CameraCharacteristics.CONTROL_AWB_LOCK_AVAILABLE) == true) {
                req.set(CaptureRequest.CONTROL_AWB_LOCK, savedAwbLocked)
            }
        }

        val minFocusDist = chars.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
        if (savedManualFocus && minFocusDist > 0f) {
            req.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
            req.set(CaptureRequest.LENS_FOCUS_DISTANCE, (1f - savedFocusNorm.coerceIn(0f, 1f)) * minFocusDist)
        } else {
            req.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
        }
        return needsWbSlewMore
    }

    /**
     * Applies Studio Auto Camera Match physical exposure & white balance commands over LVSP V2,
     * preserving 50 Hz studio LED anti-banding and sensor COLOR_CORRECTION_TRANSFORM.
     */
    fun applyRemoteStudioColorControl(
        matchRole: Int,
        aeLock: Int,
        wbMode: Int,
        flags: Int,
        evX100: Int,
        wbKelvin: Int,
        wbTint: Int,
        ctrlSeq: Long
    ) {
        if (matchRole in 0..2) {
            studioMatchRoleVolatile = matchRole
        }
        if ((flags and 0x01) != 0) {
            savedManualExposure = false
            savedExposureEv = 0f
            savedAeLocked = false
            savedManualWb = false
            savedAwbLocked = false
            savedWbKelvin = 5600
            savedWbTint = 0
            if (matchRole !in 1..2) studioMatchRoleVolatile = 0
        } else {
            if (evX100 in -600..600) {
                savedManualExposure = false
                savedExposureEv = evX100 / 100f
            }
            if (aeLock == 0 || aeLock == 1) {
                savedAeLocked = (aeLock == 1)
            }
            when (wbMode) {
                0 -> { // Auto AWB
                    savedManualWb = false
                    savedAwbLocked = false
                }
                1 -> { // AWB Lock
                    savedManualWb = false
                    savedAwbLocked = true
                }
                2 -> { // Manual Kelvin + Tint
                    savedManualWb = true
                    savedAwbLocked = false
                    if (wbKelvin in 2200..9500) savedWbKelvin = wbKelvin
                    if (wbTint in -150..150) savedWbTint = wbTint
                }
            }
        }
        pendingStudioCtrlSeq = ctrlSeq
        dirtyStudioColor = true
        scheduleCoalescedRepeatingFlush()
    }

    private fun reportPhysColorTelemetryFromResult(result: TotalCaptureResult) {
        val chars = synchronized(cameraLock) { activeChars } ?: return
        val awbMode = result.get(CaptureResult.CONTROL_AWB_MODE) ?: CameraMetadata.CONTROL_AWB_MODE_AUTO
        val resGains = result.get(CaptureResult.COLOR_CORRECTION_GAINS)
        val resCcm = result.get(CaptureResult.COLOR_CORRECTION_TRANSFORM)
        if (awbMode == CameraMetadata.CONTROL_AWB_MODE_AUTO) {
            if (isValidCcm(resCcm)) lastConvergedAwbTransform = resCcm
            if (resGains != null) lastConvergedAwbGains = resGains
        } else if (lastConvergedAwbTransform == null && isValidCcm(resCcm)) {
            lastConvergedAwbTransform = resCcm
        }

        val evRange = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
        val evStep = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)?.toFloat() ?: 0.333f
        val minEvX100 = if (evRange != null && evStep > 0f) (evRange.lower * evStep * 100f).roundToInt() else 0
        val maxEvX100 = if (evRange != null && evStep > 0f) (evRange.upper * evStep * 100f).roundToInt() else 0
        val appliedEvIdx = result.get(CaptureResult.CONTROL_AE_EXPOSURE_COMPENSATION) ?: 0
        val appliedEvX100 = if (evRange != null && evStep > 0f) (appliedEvIdx * evStep * 100f).roundToInt() else 0

        val caps = chars.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: IntArray(0)
        val hasManualPost = caps.contains(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_POST_PROCESSING)
        var physCaps = 0x80 // LV_CAM_PHYS_CAP_REPORTED
        if (evRange != null && evRange.upper > evRange.lower) physCaps = physCaps or 0x01 // EV
        if (chars.get(CameraCharacteristics.CONTROL_AE_LOCK_AVAILABLE) == true) physCaps = physCaps or 0x02 // AE_LOCK
        if (hasManualPost && !(sessionIsHighSpeedVolatile && hsManualWbUnsupported)) physCaps = physCaps or 0x04 // WB_KELVIN
        if (chars.get(CameraCharacteristics.CONTROL_AWB_LOCK_AVAILABLE) == true) physCaps = physCaps or 0x08 // WB_LOCK

        var limitFlags = 0
        if (evRange != null && evRange.upper > evRange.lower &&
            (appliedEvIdx <= evRange.lower || appliedEvIdx >= evRange.upper) && abs(savedExposureEv) > 0.25f) {
            limitFlags = limitFlags or 0x01
        }
        val aeLocked = (result.get(CaptureResult.CONTROL_AE_LOCK) == true)
        val awbLocked = (result.get(CaptureResult.CONTROL_AWB_LOCK) == true) || (awbMode == CameraMetadata.CONTROL_AWB_MODE_OFF)
        if (aeLocked) limitFlags = limitFlags or 0x04
        if (awbLocked) limitFlags = limitFlags or 0x08

        val appliedWbK = if (awbMode == CameraMetadata.CONTROL_AWB_MODE_OFF && savedManualWb) {
            savedWbKelvin
        } else {
            estimateKelvinFromGains(resGains ?: lastConvergedAwbGains)
        }
        val appliedTint = if (awbMode == CameraMetadata.CONTROL_AWB_MODE_OFF && savedManualWb) savedWbTint else 0
        if (savedManualWb && (savedWbKelvin <= 2250 || savedWbKelvin >= 9450)) {
            limitFlags = limitFlags or 0x02
        }
        val abMode = result.get(CaptureResult.CONTROL_AE_ANTIBANDING_MODE)
        val is50Hz = (abMode == CameraMetadata.CONTROL_AE_ANTIBANDING_MODE_50HZ || abMode == CameraMetadata.CONTROL_AE_ANTIBANDING_MODE_AUTO)
        val role = studioMatchRoleVolatile
        val seq = confirmedStudioCtrlSeq

        val nowMs = SystemClock.elapsedRealtime()
        val changed = (appliedEvX100 != lastReportedEvX100) ||
            (abs(appliedWbK - lastReportedWbK) >= 60) ||
            (role != lastReportedRole) ||
            (seq != lastReportedSeq)
        if (!changed && (nowMs - lastReportedPhysMs) < 450L) return

        lastReportedPhysMs = nowMs
        lastReportedEvX100 = appliedEvX100
        lastReportedWbK = appliedWbK
        lastReportedRole = role
        lastReportedSeq = seq
        try {
            LanVidNative.nativeUllcReportPhysColorState(
                physCaps = physCaps,
                limitFlags = limitFlags,
                appliedEvX100 = appliedEvX100,
                appliedWbKelvin = appliedWbK,
                appliedWbTint = appliedTint,
                minEvX100 = minEvX100,
                maxEvX100 = maxEvX100,
                matchRole = role,
                antibanding50Hz = is50Hz,
                appliedCtrlSeq = seq,
                broadcastNow = changed
            )
        } catch (_: Throwable) {}
    }

    /**
     * Applies manual exposure (ISO + shutter angle), white balance (Kelvin), and manual focus
     * live to the active Camera2 repeating request when hardware supports manual controls.
     */
    fun applyManualControls(
        manualExposure: Boolean,
        iso: Int,
        shutterAngleDeg: Int,
        fps: Int,
        manualWb: Boolean,
        wbKelvin: Int,
        manualFocus: Boolean,
        focusNormalized: Float
    ) {
        savedManualExposure = manualExposure
        savedIso = iso
        savedShutterAngleDeg = shutterAngleDeg
        savedFps = fps
        savedManualWb = manualWb
        savedWbKelvin = wbKelvin
        savedManualFocus = manualFocus
        savedFocusNorm = focusNormalized.coerceIn(0f, 1f)

        dirtyManualControls = true
        scheduleCoalescedRepeatingFlush()
    }

    private fun ensureDirectReusable(src: ByteBuffer, planeIdx: Int): ByteBuffer {
        if (src.isDirect && src.position() == 0) return src
        val dup = src.duplicate()
        dup.rewind()
        val needed = dup.remaining()
        var cached = when (planeIdx) {
            0 -> reusableY
            1 -> reusableU
            else -> reusableV
        }
        if (cached == null || cached.capacity() < needed) {
            cached = ByteBuffer.allocateDirect(needed)
            when (planeIdx) {
                0 -> reusableY = cached
                1 -> reusableU = cached
                else -> reusableV = cached
            }
        }
        cached.clear()
        cached.put(dup)
        cached.flip()
        return cached
    }

    // MARK: - ULLC Lab (Gate M1) Raw 1080p60 + IMU + OIS Capture

    private val labCaptureCallback = object : CameraCaptureSession.CaptureCallback() {
        override fun onCaptureCompleted(
            session: CameraCaptureSession,
            request: CaptureRequest,
            result: TotalCaptureResult
        ) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                result.get(CaptureResult.LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID)?.let {
                    if (it.isNotBlank()) labActivePhysicalId = it
                }
            }
            reportPhysColorTelemetryFromResult(result)

            if (!labCaptureActive && !ullcLiveTxActive) {
                result.get(CaptureResult.LENS_FOCUS_DISTANCE)?.let { lastConvergedFocusDist = it }
                val aeMode = result.get(CaptureResult.CONTROL_AE_MODE)
                if (aeMode != null && aeMode != CameraMetadata.CONTROL_AE_MODE_OFF) {
                    val eNs = result.get(CaptureResult.SENSOR_EXPOSURE_TIME)
                    val sIso = result.get(CaptureResult.SENSOR_SENSITIVITY)
                    val sBoost = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                        result.get(CaptureResult.CONTROL_POST_RAW_SENSITIVITY_BOOST) ?: 100
                    } else 100
                    if (eNs != null && eNs > 0L && sIso != null && sIso > 0) {
                        lastAeExpNs = eNs
                        if (ahbReaderActive) LanVidNative.nativeUllcAhbUpdateExposureNs(eNs)
                        lastAeIso = sIso
                        lastAeBoost = sBoost
                        labPreviewAeBoost = sBoost
                        labPredictedIso10ms = ((sIso.toDouble() * (sBoost.toDouble() / 100.0) * eNs.toDouble()) /
                            10_000_000.0).roundToInt().coerceAtLeast(50)
                    }
                }
                return
            }

            val rawTs = result.get(CaptureResult.SENSOR_TIMESTAMP) ?: return
            val expNs = result.get(CaptureResult.SENSOR_EXPOSURE_TIME) ?: labFixedExpNs
            if (expNs > 0L) {
                lastAeExpNs = expNs
                if (ahbReaderActive) LanVidNative.nativeUllcAhbUpdateExposureNs(expNs)
            }
            val sensorIso = (result.get(CaptureResult.SENSOR_SENSITIVITY) ?: 0).toFloat()
            val postBoost = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                (result.get(CaptureResult.CONTROL_POST_RAW_SENSITIVITY_BOOST) ?: 100)
            } else 100
            val effIso = sensorIso * (postBoost.toFloat() / 100f)
            val isoInt = sensorIso.toInt().coerceAtLeast(0)
            lastObservedIso = isoInt
            val nowMs = SystemClock.elapsedRealtime()
            if (nowMs - lastTelemetryPushMs >= 250L) {
                lastTelemetryPushMs = nowMs
                val frameDurNs = result.get(CaptureResult.SENSOR_FRAME_DURATION) ?: 0L
                val actualFps = if (frameDurNs > 1_000_000L) (1_000_000_000.0 / frameDurNs.toDouble()).coerceIn(1.0, 240.0)
                                else lastReqFps.toDouble()
                LanVidNative.nativeSetCaptureTelemetry(
                    imageProfile,
                    0, // Camera2 YUV_420_888 Full Range (0..255)
                    isoInt,
                    actualFps
                )
            }
            // Monitor ConstrainedHighSpeed (120->60): if ISO >= 700 continuously for > 1.5 s
            // (or LowLightClean profile 0 in dark ISO >= 500), seamlessly switch to TEMPLATE_RECORD with full ISP 3DNR!
            if (sessionIsHighSpeedVolatile && !highSpeedLowLightFallback && !isClosing.get()) {
                val darkThresh = if (imageProfile == 0) 500 else 700
                if (isoInt >= darkThresh) {
                    if (highIsoStartMs == 0L) {
                        highIsoStartMs = nowMs
                    } else if (nowMs - highIsoStartMs >= 1500L) {
                        highSpeedLowLightFallback = true
                        highIsoStartMs = 0L
                        reopenCurrentSessionForLowLight()
                    }
                } else {
                    highIsoStartMs = 0L
                }
            } else if (!sessionIsHighSpeedVolatile && imageProfile == 0) {
                // Dynamically toggle EDGE_MODE_OFF when ISO >= 800 in LowLightCleanAuto3DNR (hysteresis 650..800)
                val wantEdgeOff = if (lastDynamicEdgeOff) (isoInt >= 650) else (isoInt >= 800)
                if (wantEdgeOff != lastDynamicEdgeOff) {
                    val selfCb: CameraCaptureSession.CaptureCallback = this
                    bgHandler?.post {
                        synchronized(cameraLock) {
                            val s = session ?: return@post
                            val req = activeReqBuilder ?: return@post
                            val chars = activeChars ?: return@post
                            if (s !is CameraConstrainedHighSpeedCaptureSession) {
                                applyIspNoiseAndEdgeModes(req, chars, isoInt)
                                try {
                                    s.setRepeatingRequest(req.build(), selfCb, bgHandler)
                                } catch (_: Exception) {}
                            }
                        }
                    }
                }
            }
            val focus = result.get(CaptureResult.LENS_FOCUS_DISTANCE) ?: 0f
            val focalMm = result.get(CaptureResult.LENS_FOCAL_LENGTH) ?: 0f
            val intr = result.get(CaptureResult.LENS_INTRINSIC_CALIBRATION)

            // Exact projective crop geometry (x0, y0, wc, hc) & isotropic scale s = W_out / wc = H_out / hc
            // mapping full-sensor (e.g. 4:3 4080x3072) intrinsics and OIS shifts into 16:9 output pixels.
            val charsSnap = synchronized(cameraLock) { activeChars }
            val activeRect = charsSnap?.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
            val cropRect = result.get(CaptureResult.SCALER_CROP_REGION) ?: activeRect
            val outW = sensorBufferWidth.toFloat().coerceAtLeast(1f)
            val outH = sensorBufferHeight.toFloat().coerceAtLeast(1f)
            val outAspect = outW / outH

            var scaleS = 1f
            var x0 = 0f
            var y0 = 0f
            if (cropRect != null && cropRect.width() > 0 && cropRect.height() > 0) {
                val activeOffX = if (activeRect != null && cropRect.right <= activeRect.width()) {
                    activeRect.left.toFloat()
                } else 0f
                val activeOffY = if (activeRect != null && cropRect.bottom <= activeRect.height()) {
                    activeRect.top.toFloat()
                } else 0f
                val rx = cropRect.left.toFloat() + activeOffX
                val ry = cropRect.top.toFloat() + activeOffY
                val rw = cropRect.width().toFloat()
                val rh = cropRect.height().toFloat()
                val wc: Float
                val hc: Float
                if (rw / rh < outAspect) {
                    wc = rw
                    hc = rw / outAspect
                    x0 = rx
                    y0 = ry + 0.5f * (rh - hc)
                } else {
                    hc = rh
                    wc = rh * outAspect
                    x0 = rx + 0.5f * (rw - wc)
                    y0 = ry
                }
                scaleS = outW / wc
            }
            labCropScaleS = scaleS

            var fx = 0f
            var fy = 0f
            var cx = outW * 0.5f
            var cy = outH * 0.5f
            if (intr != null && intr.size >= 4) {
                fx = scaleS * intr[0]
                fy = scaleS * intr[1]
                cx = scaleS * (intr[2] - x0)
                cy = scaleS * (intr[3] - y0)
                if (fx > 100f && fy > 100f) {
                    currentFxPx = fx
                    currentFyPx = fy
                }
            }
            if (ullcLiveTxActive && labActivePhysicalId.isNotBlank() && labActivePhysicalId != prevUllcPhysId) {
                if (prevUllcPhysId.isNotBlank()) {
                    LanVidNative.nativeUllcTxBumpEpoch(currentFxPx, currentFyPx)
                }
                prevUllcPhysId = labActivePhysicalId
            }

            synchronized(labMetaLock) {
                val slot = labMetaRing[labMetaWriteIdx]
                slot.rawTsNs = rawTs
                slot.exposureNs = expNs
                slot.iso = effIso
                slot.lensFocus = focus
                slot.focalMm = focalMm
                slot.fx = fx
                slot.fy = fy
                slot.cx = cx
                slot.cy = cy
                labMetaWriteIdx = (labMetaWriteIdx + 1) % labMetaRing.size
            }

            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                val oisArr = result.get(CaptureResult.STATISTICS_OIS_SAMPLES)
                if (!oisArr.isNullOrEmpty()) {
                    val bootOffset = if (labTsIsRealtime) 0L else (SystemClock.elapsedRealtimeNanos() - System.nanoTime())
                    for (s in oisArr) {
                        if (labCaptureActive) {
                            LanVidNative.nativeUllcLabPushOis(
                                s.timestamp + bootOffset,
                                scaleS * s.xshift,
                                scaleS * s.yshift,
                                s.xshift,
                                s.yshift
                            )
                        }
                        if (ullcLiveTxActive) {
                            LanVidNative.nativeUllcTxPushOis(
                                s.timestamp + bootOffset,
                                scaleS * s.xshift,
                                scaleS * s.yshift
                            )
                        }
                    }
                }
            }
        }
    }

    fun startUllcLabRawCapture(
        outDir: String,
        sceneTag: String,
        maxFrames: Int = 360,
        lock10msShutter: Boolean = true,
        enableHardwareOis: Boolean = (sceneTag != "static_tripod"),
        isoOverride: Int = 400,
        onProgress: (Int, Int) -> Unit,
        onFinished: (String) -> Unit
    ): Boolean {
        if (labCaptureActive) return false
        val w = sensorBufferWidth
        val h = sensorBufferHeight
        if (w <= 0 || h <= 0) return false

        val snapAeExpNs = lastAeExpNs
        val snapAeIso = lastAeIso
        val snapAeBoost = lastAeBoost

        val allocFrames = LanVidNative.nativeUllcLabStartCapture(w, h, maxFrames, 500)
        if (allocFrames <= 0) return false

        synchronized(labMetaLock) {
            for (e in labMetaRing) e.rawTsNs = 0L
            labMetaWriteIdx = 0
        }
        labOutDir = outDir
        labSceneTag = sceneTag
        labMaxFrames = allocFrames
        labAeLocked = true
        labFixedExpNs = if (lock10msShutter) 10_000_000L else 0L
        labProgressCb = onProgress
        labDoneCb = onFinished

        val bg = synchronized(cameraLock) { bgHandler }
        bg?.post {
            synchronized(cameraLock) {
                val s = session ?: return@post
                if (s is CameraConstrainedHighSpeedCaptureSession) return@post
                val req = activeReqBuilder ?: return@post
                val chars = activeChars ?: return@post

                val tsSrc = chars.get(CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE)
                labTsIsRealtime = (tsSrc == CameraMetadata.SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME)

                // Pin zoom >= 1.0x so logical multi-camera never switches to ultrawide macro sensor
                if (currentZoomRatio < 1.0f) {
                    applyZoomToBuilder(req, chars, 1.0f)
                }

                // Strictly disable EIS during ULLC Lab ground-truth capture so pixels match IMU without warp,
                // and explicitly enable hardware OIS when requested (in CINEMATIC/ACTIVE modes preview had set
                // LENS_OPTICAL_STABILIZATION_MODE = OFF because Camera2 forbids OIS_ON + EIS_ON simultaneously!).
                val videoModes = chars.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES) ?: IntArray(0)
                if (videoModes.isNotEmpty()) {
                    req.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
                }
                val oisModes = chars.get(CameraCharacteristics.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION) ?: IntArray(0)
                if (enableHardwareOis && oisModes.contains(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)) {
                    req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)
                } else if (oisModes.contains(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)) {
                    req.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE, CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_OFF)
                }

                // Enable hardware OIS shift telemetry if exposed by Camera2 HAL
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                    val oisDataModes = chars.get(CameraCharacteristics.STATISTICS_INFO_AVAILABLE_OIS_DATA_MODES) ?: IntArray(0)
                    if (oisDataModes.contains(CameraMetadata.STATISTICS_OIS_DATA_MODE_ON)) {
                        req.set(CaptureRequest.STATISTICS_OIS_DATA_MODE, CameraMetadata.STATISTICS_OIS_DATA_MODE_ON)
                    }
                }
                labOisActive = (req.get(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE) == CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)

                // Lock AWB & AF at currently converged values so Cb/Cr gains never drift on color changes
                // and focus breathing never shifts focal length f_t during IMU homography takes!
                if (chars.get(CameraCharacteristics.CONTROL_AWB_LOCK_AVAILABLE) == true) {
                    req.set(CaptureRequest.CONTROL_AWB_LOCK, true)
                }
                val minFocusDist = chars.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
                if (minFocusDist > 0f) {
                    val convergedFocus = lastConvergedFocusDist
                    req.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
                    if (convergedFocus >= 0f) {
                        req.set(CaptureRequest.LENS_FOCUS_DISTANCE, convergedFocus.coerceIn(0f, minFocusDist))
                    }
                }

                if (lock10msShutter) {
                    val isoRange = chars.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)
                    val expRange = chars.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE)
                    if (isoRange != null && expRange != null) {
                        val targetExpNs = 10_000_000L.coerceIn(expRange.lower, expRange.upper)
                        // Full exposure invariant preserving Pixel POST_RAW_SENSITIVITY_BOOST:
                        // ISO_locked * (Boost_locked / 100) * 10ms == AE_ISO * (AE_Boost / 100) * AE_exp
                        val aeEquivIso = if (snapAeExpNs > 0L && snapAeIso > 0) {
                            ((snapAeIso.toDouble() * (snapAeBoost.toDouble() / 100.0) * snapAeExpNs.toDouble()) /
                                targetExpNs.toDouble()).roundToInt()
                        } else {
                            isoOverride
                        }
                        val desiredTotalIso = aeEquivIso.coerceIn(isoRange.lower, 3200)
                        val lockedSensorIso = desiredTotalIso.coerceIn(isoRange.lower, isoRange.upper)

                        req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_OFF)
                        req.set(CaptureRequest.SENSOR_SENSITIVITY, lockedSensorIso)
                        req.set(CaptureRequest.SENSOR_EXPOSURE_TIME, targetExpNs)
                        req.set(CaptureRequest.SENSOR_FRAME_DURATION, 16_666_667L)

                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                            val boostRange = chars.get(CameraCharacteristics.CONTROL_POST_RAW_SENSITIVITY_BOOST_RANGE)
                            if (boostRange != null) {
                                val neededBoost = ((desiredTotalIso.toDouble() * 100.0) / lockedSensorIso.toDouble())
                                    .roundToInt()
                                    .coerceIn(boostRange.lower, boostRange.upper)
                                req.set(CaptureRequest.CONTROL_POST_RAW_SENSITIVITY_BOOST, neededBoost)
                            }
                        }
                    }
                } else if (chars.get(CameraCharacteristics.CONTROL_AE_LOCK_AVAILABLE) == true) {
                    // Scene 4 (Low-Light): lock converged auto-exposure (including its post-RAW boost)
                    req.set(CaptureRequest.CONTROL_AE_LOCK, true)
                }

                try {
                    submitRepeatingSafe(s, req, labCaptureCallback, bg)
                } catch (_: Exception) {}
            }
            // Wait 180 ms (~11 frames) for Camera2 4-frame sensor pipeline & VCM spring ring-down
            // to settle completely before recording frame 0 into the raw buffer!
            bg.postDelayed({ labCaptureActive = true }, 180L)
        } ?: run {
            labCaptureActive = true
        }
        return true
    }

    fun stopUllcLabRawCapture() {
        if (!labCaptureActive) return
        labCaptureActive = false

        val dir = labOutDir
        val tag = labSceneTag
        val tsSourceStr = if (labTsIsRealtime) "BOOTTIME_REALTIME" else "MONOTONIC_SHIFTED_TO_BOOTTIME"
        val physId = labActivePhysicalId
        val cropS = labCropScaleS
        val oisOn = labOisActive
        val aeLock = labAeLocked
        val expNs = labFixedExpNs
        val done = labDoneCb
        labProgressCb = null
        labDoneCb = null

        // Restore normal camera stabilization & AE controls on CameraBackground
        val bg = synchronized(cameraLock) { bgHandler }
        bg?.post {
            synchronized(cameraLock) {
                val s = session ?: return@post
                if (s is CameraConstrainedHighSpeedCaptureSession) return@post
                val req = activeReqBuilder ?: return@post
                val chars = activeChars ?: return@post
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                    req.set(CaptureRequest.STATISTICS_OIS_DATA_MODE, CameraMetadata.STATISTICS_OIS_DATA_MODE_OFF)
                }
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                    val boostRange = chars.get(CameraCharacteristics.CONTROL_POST_RAW_SENSITIVITY_BOOST_RANGE)
                    if (boostRange != null) {
                        req.set(CaptureRequest.CONTROL_POST_RAW_SENSITIVITY_BOOST, 100.coerceIn(boostRange.lower, boostRange.upper))
                    }
                }
                req.set(CaptureRequest.CONTROL_AWB_LOCK, false)
                req.set(CaptureRequest.CONTROL_AE_LOCK, false)
                req.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                activeHardwareStabilization = applyStabilizationToBuilder(req, chars, stabilizationLevel)
                applySavedManualControlsToBuilder(req, chars)
                try {
                    submitRepeatingSafe(s, req, labCaptureCallback, bg)
                } catch (_: Exception) {}
            }
        }

        Thread {
            val devModel = "${Build.MANUFACTURER} ${Build.MODEL}"
            val osVer = "Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})"
            val summaryJson = LanVidNative.nativeUllcLabFinishCapture(
                dir, tag, devModel, osVer, tsSourceStr, physId, cropS, oisOn, aeLock, expNs
            )
            mainHandler.post { done?.invoke(summaryJson) }
        }.start()
    }

    /** Non-blocking stop: never stalls Android Main UI thread (teardown executes on CameraBackground). */
    fun stop(onStopped: (() -> Unit)? = null) {
        isClosing.set(true)
        sessionOpenVolatile = false
        sessionGen.incrementAndGet()
        val h = bgHandler
        if (h != null && bgThread?.isAlive == true) {
            h.removeCallbacks(flushPendingControlsRunnable)
            h.post {
                synchronized(cameraLock) {
                    closeResourcesLocked()
                }
                onStopped?.invoke()
            }
        } else {
            Thread {
                synchronized(cameraLock) {
                    closeResourcesLocked()
                }
                onStopped?.invoke()
            }.start()
        }
    }

    fun release() {
        isClosing.set(true)
        sessionGen.incrementAndGet()
        val tBg: HandlerThread?
        val tEnc: HandlerThread?
        synchronized(cameraLock) {
            closeResourcesLocked()
            tBg = bgThread
            bgThread = null
            bgHandler = null
            tEnc = encodeThread
            encodeThread = null
            encodeHandler = null
        }
        tBg?.quitSafely()
        tEnc?.quitSafely()
    }
}
