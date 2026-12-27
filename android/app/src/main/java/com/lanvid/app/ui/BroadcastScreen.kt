package com.lanvid.app.ui

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.graphics.Matrix
import android.graphics.RectF
import android.graphics.SurfaceTexture
import android.annotation.SuppressLint
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioRecord
import android.media.MediaRecorder
import android.media.audiofx.AcousticEchoCanceler
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import android.os.BatteryManager
import android.os.Build
import android.os.PowerManager
import android.util.DisplayMetrics
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.TextureView
import android.view.WindowManager
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.calculateZoom
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import com.lanvid.app.*
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.util.UUID
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.random.Random

private enum class TallyVisual(val badgeLabel: String) {
    OFF("STBY"),
    PREVIEW("PRV"),
    PROGRAM("PGM")
}

private data class TrafficState(
    val live: Boolean = false,
    val elapsedSec: Long = 0L,
    val instantMbps: Double = 0.0,
    val peakMbps: Double = 0.0,
    val totalBytes: Double = 0.0,
    val historyMbps: List<Float> = emptyList()
) {
    val timerText: String
        get() {
            val h = elapsedSec / 3600
            val m = (elapsedSec % 3600) / 60
            val s = elapsedSec % 60
            return "%02d:%02d:%02d".format(h, m, s)
        }
    val instantMBps: Double get() = instantMbps / 8.0
    val totalDataText: String
        get() = when {
            totalBytes >= 1_000_000_000.0 -> "%.2f GB".format(totalBytes / 1_000_000_000.0)
            totalBytes >= 1_000_000.0 -> "%.1f MB".format(totalBytes / 1_000_000.0)
            else -> "%.0f KB".format(totalBytes / 1_000.0)
        }
}

private data class QuadArgs(
    val ip: String,
    val port: Int,
    val w: Int,
    val h: Int,
    val fps: Int
)

/** RFC 5737 documentation addresses (192.0.2/24, 198.51.100/24, 203.0.113/24) are never real studio PCs:
 *  treat them as "no destination yet" so mDNS auto-discovery may replace them. */
private fun isDocumentationPlaceholderIp(ip: String): Boolean {
    val t = ip.trim()
    return t.startsWith("192.0.2.") || t.startsWith("198.51.100.") || t.startsWith("203.0.113.")
}

private fun getDisplayRotation(context: Context): Int {
    return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
        runCatching { context.display.rotation }.getOrDefault(Surface.ROTATION_0)
    } else {
        @Suppress("DEPRECATION")
        (context.getSystemService(Context.WINDOW_SERVICE) as? WindowManager)?.defaultDisplay?.rotation
            ?: Surface.ROTATION_0
    }
}

/**
 * Applies a mathematically distortion-free aspect-ratio Matrix to TextureView (Crop or Fit),
 * eliminating vertical/horizontal camera stretching on tall 20:9 / 19.5:9 screens.
 */
private fun configureCameraTextureTransform(
    textureView: TextureView,
    viewW: Int,
    viewH: Int,
    bufW: Int,
    bufH: Int,
    orientedW: Int,
    orientedH: Int,
    displayRotation: Int,
    cropToFill: Boolean
) {
    if (viewW <= 0 || viewH <= 0 || bufW <= 0 || bufH <= 0 || orientedW <= 0 || orientedH <= 0) return
    val vw = viewW.toFloat()
    val vh = viewH.toFloat()
    val cx = vw / 2f
    val cy = vh / 2f
    val matrix = Matrix()

    if (displayRotation == Surface.ROTATION_90 || displayRotation == Surface.ROTATION_270) {
        val viewRect = RectF(0f, 0f, vw, vh)
        val bufferRect = RectF(0f, 0f, bufH.toFloat(), bufW.toFloat())
        bufferRect.offset(cx - bufferRect.centerX(), cy - bufferRect.centerY())
        matrix.setRectToRect(viewRect, bufferRect, Matrix.ScaleToFit.FILL)
        val scale = if (cropToFill) {
            max(vh / bufH.toFloat(), vw / bufW.toFloat())
        } else {
            min(vh / bufH.toFloat(), vw / bufW.toFloat())
        }
        matrix.postScale(scale, scale, cx, cy)
        matrix.postRotate(90f * (displayRotation - 2), cx, cy)
    } else {
        val ow = orientedW.toFloat()
        val oh = orientedH.toFloat()
        val targetScale = if (cropToFill) {
            max(vw / ow, vh / oh)
        } else {
            min(vw / ow, vh / oh)
        }
        val sx = (ow * targetScale) / vw
        val sy = (oh * targetScale) / vh
        matrix.setScale(sx, sy, cx, cy)
        if (displayRotation == Surface.ROTATION_180) {
            matrix.postRotate(180f, cx, cy)
        }
    }
    textureView.setTransform(matrix)
}

private fun computeScaledHevcBitrateKbps(
    width: Int,
    height: Int,
    fps: Int,
    requestedKbps: Int,
    pipelineProfile: Int
): Int {
    if (pipelineProfile == 0) return requestedKbps.coerceIn(250, 150_000)
    val areaRatio = (width.coerceAtLeast(64).toDouble() * height.coerceAtLeast(64).toDouble()) / (1920.0 * 1080.0)
    val areaFactor = (0.20 + 0.80 * areaRatio).coerceIn(0.25, 2.50)
    val fpsRatio = fps.coerceIn(15, 120).toDouble() / 30.0
    val fpsFactor = (0.50 + 0.50 * fpsRatio).coerceIn(0.60, 2.50)
    val scaledKbps = (18_000.0 * areaFactor * fpsFactor + 0.5).toInt().coerceIn(1500, 80_000)
    return if (requestedKbps <= 0 || requestedKbps >= scaledKbps) {
        scaledKbps
    } else {
        requestedKbps.coerceAtLeast(scaledKbps / 2)
    }
}

@Composable
fun BroadcastScreen(
    cameraStreamer: Camera2Streamer,
    micStreamer: AudioInputStreamer,
    hasCameraPermission: Boolean,
    pairingUri: Uri? = null,
    onConsumePairingUri: () -> Unit = {},
    intentGimbalMode: Boolean? = null,
    intentPipelineProfile: Int? = null
) {
    val context = LocalContext.current
    val configuration = LocalConfiguration.current
    val lifecycleOwner = LocalLifecycleOwner.current
    val scope = rememberCoroutineScope()
    val appVersion = remember { LanVidNative.nativeGetVersion() }
    val simdInfo = remember { LanVidNative.nativeGetSimdInfo() }

    var isAppResumed by remember { mutableStateOf(true) }
    var resumeEpoch by remember { mutableIntStateOf(0) }
    var cameraHealEpoch by remember { mutableIntStateOf(0) }
    var isTogglingLive by remember { mutableStateOf(false) }

    val prefs = remember { context.getSharedPreferences("lanvid_camera", Context.MODE_PRIVATE) }
    val cameraUuid = remember {
        val storedUuid = prefs.getString("cameraUuid", "")?.trim().orEmpty()
        if (storedUuid.length >= 16) storedUuid else UUID.randomUUID().toString().also {
            prefs.edit().putString("cameraUuid", it).apply()
        }
    }
    val ullcStreamId = remember(cameraUuid) {
        LanVidNative.nativeUllcStreamIdFromUuid(cameraUuid)
    }
    val cameraId = remember {
        val stored = prefs.getInt("cameraId", 0)
        if (stored > 0) stored else Random.nextInt(1000, 999_999).also {
            prefs.edit().putInt("cameraId", it).apply()
        }
    }
    var ullcLiveState by remember { mutableStateOf(UllcLiveState()) }
    var ullcControlledByUi by remember { mutableStateOf(false) }

    // ARCH-03 3-Tier Thermal Ladder (L0 -> L1 -> L2):
    // Combines PowerManager.OnThermalStatusChangedListener + real battery temp (BatteryManager.EXTRA_TEMPERATURE / 10f).
    //   L0 (< 41.0 C & < SEVERE): allow 4K/1440p -> 1080p supersampling in Broadcast HQ (thermal_tier = 0)
    //   L1 (41.0..45.5 C or SEVERE < 46.0 C): disable 4K supersampling ONLY, keep native 1920x1080 (thermal_tier = 1)
    //   L2 (>= 46.0 C sustained >= 10 s or CRITICAL): emergency step-down to 1280x720 (thermal_tier = 2)
    var rawPowerThermalStatus by remember { mutableIntStateOf(0) }
    var thermalBatteryTempC by remember { mutableStateOf(34.0f) }
    var hot46SinceMs by remember { mutableLongStateOf(0L) }
    var thermalTier by remember { mutableIntStateOf(0) }

    LaunchedEffect(Unit) {
        while (isActive) {
            val batIntent = runCatching {
                context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            }.getOrNull()
            val tenthsC = batIntent?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 340) ?: 340
            val tempC = tenthsC / 10.0f
            thermalBatteryTempC = tempC
            val nowMs = android.os.SystemClock.elapsedRealtime()
            if (tempC >= 46.0f) {
                if (hot46SinceMs == 0L) hot46SinceMs = nowMs
            } else {
                hot46SinceMs = 0L
            }
            val sustained46 = (hot46SinceMs != 0L) && (nowMs - hot46SinceMs >= 10_000L)
            val nextTier = when {
                sustained46 || rawPowerThermalStatus >= 4 -> 2
                tempC >= 41.0f || rawPowerThermalStatus >= 3 -> 1
                else -> 0
            }
            if (nextTier != thermalTier) {
                thermalTier = nextTier
                withContext(Dispatchers.IO) {
                    LanVidNative.nativeUllcTxSetThermalStatus(nextTier)
                }
            }
            delay(2000L)
        }
    }

    // Gate M5.2 Section 1.1 & 4.1: Standby LVSP Server + Android NSD `_lanvid._tcp` (offloaded to IO!) + Thermal Listener
    DisposableEffect(Unit) {
        val pm = context.applicationContext.getSystemService(Context.POWER_SERVICE) as? PowerManager
        val thermalListener = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q && pm != null) {
            PowerManager.OnThermalStatusChangedListener { status ->
                rawPowerThermalStatus = status
                val nowMs = android.os.SystemClock.elapsedRealtime()
                val sustained46 = (hot46SinceMs != 0L) && (nowMs - hot46SinceMs >= 10_000L)
                val tier = when {
                    sustained46 || status >= PowerManager.THERMAL_STATUS_CRITICAL -> 2
                    thermalBatteryTempC >= 41.0f || status >= PowerManager.THERMAL_STATUS_SEVERE -> 1
                    else -> 0
                }
                thermalTier = tier
                scope.launch(Dispatchers.IO) {
                    LanVidNative.nativeUllcTxSetThermalStatus(tier)
                }
            }.also { l ->
                runCatching {
                    val curStatus = pm.currentThermalStatus
                    rawPowerThermalStatus = curStatus
                    val tier = when {
                        curStatus >= PowerManager.THERMAL_STATUS_CRITICAL -> 2
                        thermalBatteryTempC >= 41.0f || curStatus >= PowerManager.THERMAL_STATUS_SEVERE -> 1
                        else -> 0
                    }
                    thermalTier = tier
                    scope.launch(Dispatchers.IO) {
                        LanVidNative.nativeUllcTxSetThermalStatus(tier)
                    }
                    pm.addThermalStatusListener(context.mainExecutor, l)
                }
            }
        } else null

        onDispose {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q && pm != null && thermalListener != null) {
                runCatching { pm.removeThermalStatusListener(thermalListener) }
            }
        }
    }

    LaunchedEffect(cameraUuid) {
        val appCtx = context.applicationContext
        val nsd = appCtx.getSystemService(Context.NSD_SERVICE) as? NsdManager
        val wm = appCtx.getSystemService(Context.WIFI_SERVICE) as? WifiManager
        var mcastLock: WifiManager.MulticastLock? = null
        var regListener: NsdManager.RegistrationListener? = null
        try {
            withContext(Dispatchers.IO) {
                mcastLock = runCatching {
                    wm?.createMulticastLock("LanVidCamMdns")?.apply {
                        setReferenceCounted(false)
                        acquire()
                    }
                }.getOrNull()
                val camName = Build.MODEL.ifBlank { "LanVid Camera" }
                val lvspPort = LanVidNative.nativeUllcCamServerStart(
                    cameraUuid,
                    camName,
                    "ullc12.2,hevc,h264",
                    5029
                )
                if (nsd != null && lvspPort > 0) {
                    val svc = NsdServiceInfo().apply {
                        serviceName = "$camName (${cameraUuid.take(4)})"
                        serviceType = "_lanvid._tcp."
                        port = lvspPort
                        runCatching {
                            setAttribute("uuid", cameraUuid)
                            setAttribute("name", camName)
                            setAttribute("codecs", "ullc12.2,hevc,h264")
                            setAttribute("lvsp", lvspPort.toString())
                            setAttribute("os", "android")
                        }
                    }
                    val rl = object : NsdManager.RegistrationListener {
                        override fun onServiceRegistered(info: NsdServiceInfo) = Unit
                        override fun onRegistrationFailed(info: NsdServiceInfo, err: Int) = Unit
                        override fun onServiceUnregistered(info: NsdServiceInfo) = Unit
                        override fun onUnregistrationFailed(info: NsdServiceInfo, err: Int) = Unit
                    }
                    regListener = rl
                    runCatching { nsd.registerService(svc, NsdManager.PROTOCOL_DNS_SD, rl) }
                }
            }
            while (isActive) delay(60_000L)
        } finally {
            withContext(NonCancellable + Dispatchers.IO) {
                if (nsd != null && regListener != null) {
                    runCatching { nsd.unregisterService(regListener) }
                }
                LanVidNative.nativeUllcCamServerStop()
                val ml = mcastLock
                if (ml != null && ml.isHeld) {
                    runCatching { ml.release() }
                }
            }
        }
    }
    val discovery = remember { LanPeerDiscovery(context) }
    DisposableEffect(lifecycleOwner) {
        val obs = LifecycleEventObserver { _, event ->
            when (event) {
                Lifecycle.Event.ON_RESUME -> {
                    isAppResumed = true
                    resumeEpoch++
                    discovery.start()
                    scope.launch(Dispatchers.IO) {
                        if (LanVidNative.senderStats().running) {
                            LanVidNative.nativeForceKeyframe()
                        }
                    }
                }
                Lifecycle.Event.ON_PAUSE -> {
                    isAppResumed = false
                    discovery.stop()
                }
                else -> Unit
            }
        }
        lifecycleOwner.lifecycle.addObserver(obs)
        discovery.start()
        onDispose {
            lifecycleOwner.lifecycle.removeObserver(obs)
            discovery.release()
        }
    }

    var ui by remember {
        mutableStateOf(
            HudUiState(
                destIp = prefs.getString("destIp", "") ?: "",
                destPort = prefs.getInt("destPort", 5006),
                destTallyPort = prefs.getInt("destTallyPort", 5022),
                destName = prefs.getString("destName", "") ?: "",
                extraVideoDestinations = (prefs.getString("extraVideoDests", "") ?: "")
                    .split(',').map { it.trim() }.filter { it.contains(':') },
                useSeparateIntercom = prefs.getBoolean("useSeparateIntercom", false),
                intercomIp = prefs.getString("intercomIp", "") ?: "",
                intercomPort = prefs.getInt("intercomPort", 5024),
                intercomName = prefs.getString("intercomName", "") ?: ""
            )
        )
    }
    // Persisted: a target the user picked (QR, peer tap, manual IP/port) survives app restarts and is
    // never silently replaced by whichever receiver happens to be discovered first.
    var userManuallyPickedIp by remember { mutableStateOf(prefs.getBoolean("destManual", false)) }
    LaunchedEffect(userManuallyPickedIp) { prefs.edit().putBoolean("destManual", userManuallyPickedIp).apply() }
    var selectedTool by remember { mutableStateOf<HudTool?>(null) }
    var showManualDeck by remember { mutableStateOf(false) }
    var showEncoderDrawer by remember { mutableStateOf(false) }
    var ullcCardExpanded by remember { mutableStateOf(false) }
    var badgeTooltipOpen by remember { mutableStateOf(false) }
    var hudHidden by remember { mutableStateOf(false) }
    var touchLocked by remember { mutableStateOf(false) }

    val videoPeers = discovery.videoPeers
    val intercomPeers = discovery.intercomPeers
    val scanning = discovery.scanning
    var txStats by remember { mutableStateOf(SenderStats()) }
    var rxStats by remember { mutableStateOf(ReceiverStats()) }
    var traffic by remember { mutableStateOf(TrafficState()) }
    var battery by remember { mutableIntStateOf(-1) }
    var batteryTempC by remember { mutableIntStateOf(34) }
    var proState by remember {
        mutableStateOf(
            ProCameraState(
                fps = (prefs.getString("videoFps", "60") ?: "60").let { if (it in listOf("24", "25", "30", "50", "60")) it else "60" },
                ullcAutoTally = ui.ullcProfile.autoTally,
                bitrateMbps = ui.bitrateMbps.toFloat(),
                syncedDelayMs = prefs.getInt("playoutDelayMs", 33).coerceIn(5, 500),
                syncedFixedDelay = prefs.getBoolean("playoutFixedDelay", true),
                micGain = prefs.getFloat("icMicGain", 1.0f).coerceIn(0f, 2f),
                ifbGain = prefs.getFloat("icIfbGain", 1.0f).coerceIn(0f, 2f),
                nrEnabled = prefs.getBoolean("icNrEnabled", true),
                nrIntensity = prefs.getFloat("icNrIntensity", 0.35f).coerceIn(0f, 1f),
                speechClarity = prefs.getBoolean("icSpeechClarity", true),
                icBitrateKbps = prefs.getInt("icBitrateKbps", 16).let { if (it in listOf(12, 16, 24)) it else 16 },
                icFrameMs = prefs.getInt("icFrameMs", 20).let { if (it == 10 || it == 20) it else 20 },
                icInbandFec = prefs.getBoolean("icInbandFec", true),
                icDtx = prefs.getBoolean("icDtx", false),
                icWifiRedundancy = prefs.getBoolean("icWifiRedundancy", true),
                icSpeakerOut = prefs.getBoolean("icSpeakerOut", true),
            )
        )
    }

    // Auto-dismiss transient informational status banners after 4.5 s so they never clutter the viewfinder
    LaunchedEffect(ui.statusMessage) {
        val msg = ui.statusMessage ?: return@LaunchedEffect
        val isError = msg.startsWith("Не вдалося") ||
            msg.startsWith("Помилка") ||
            msg.startsWith("Немає доступу") ||
            msg.startsWith("Кадри не надсилаються") ||
            msg.startsWith("Camera2 error") ||
            msg.startsWith("Failed")
        if (!isError) {
            delay(4500L)
            if (ui.statusMessage == msg) {
                ui = ui.copy(statusMessage = null)
            }
        }
    }

    var voiceConfigJob by remember { mutableStateOf<Job?>(null) }
    var lastAppliedSpeakerRoute by remember { mutableStateOf<Boolean?>(null) }

    fun applyIntercomVoiceConfig(state: ProCameraState, immediate: Boolean = false) {
        val routeChanged = state.intercomActive && lastAppliedSpeakerRoute != state.icSpeakerOut
        if (routeChanged) {
            lastAppliedSpeakerRoute = state.icSpeakerOut
        } else if (!state.intercomActive) {
            lastAppliedSpeakerRoute = null
        }
        voiceConfigJob?.cancel()
        voiceConfigJob = scope.launch(Dispatchers.IO) {
            if (!immediate) delay(45L)
            prefs.edit()
                .putFloat("icMicGain", state.micGain)
                .putFloat("icIfbGain", state.ifbGain)
                .putBoolean("icNrEnabled", state.nrEnabled)
                .putFloat("icNrIntensity", state.nrIntensity)
                .putBoolean("icSpeechClarity", state.speechClarity)
                .putInt("icBitrateKbps", state.icBitrateKbps)
                .putInt("icFrameMs", state.icFrameMs)
                .putBoolean("icInbandFec", state.icInbandFec)
                .putBoolean("icDtx", state.icDtx)
                .putBoolean("icWifiRedundancy", state.icWifiRedundancy)
                .putBoolean("icSpeakerOut", state.icSpeakerOut)
                .apply()
            LanVidNative.nativeIntercomSetVoiceConfig(
                micGain = state.micGain,
                nrEnabled = state.nrEnabled,
                nrIntensity = state.nrIntensity,
                speechClarity = state.speechClarity,
                bitrateKbps = state.icBitrateKbps,
                frameMs = state.icFrameMs,
                inbandFec = state.icInbandFec,
                dtx = state.icDtx,
                wifiRedundancy = state.icWifiRedundancy
            )
            if (state.intercomActive) {
                LanVidNative.nativeIntercomSetState(state.pttHeld || state.latchTalk, state.ifbMuted, state.ifbGain, 0f)
                if (routeChanged) {
                    val am = context.getSystemService(Context.AUDIO_SERVICE) as? AudioManager
                    if (am != null) IntercomAudioOut.applyRoute(am, state.icSpeakerOut)
                }
            }
        }
    }

    // Push persisted Intercom V2 voice profile & ULLC target FPS to native JNI once on startup
    LaunchedEffect(Unit) {
        applyIntercomVoiceConfig(proState, immediate = true)
        val initFps = (proState.fps.toIntOrNull() ?: 60).coerceIn(15, 60)
        withContext(Dispatchers.IO) {
            LanVidNative.nativeUllcTxSetTargetFps(initFps)
        }
    }
    var tallyControlConnected by remember { mutableStateOf(false) }
    var dedicatedIntercomConnected by remember { mutableStateOf(false) }

    // Interactive viewfinder touch state (reticle, EV, MF, Zoom, toast) — throttled during 240 Hz drags
    var reticleNorm by remember { mutableStateOf<Offset?>(null) }
    var touchToast by remember { mutableStateOf<String?>(null) }
    var toastDismissJob by remember { mutableStateOf<Job?>(null) }
    var lastToastScheduleMs by remember { mutableLongStateOf(0L) }

    fun postTouchToast(msg: String) {
        val now = android.os.SystemClock.uptimeMillis()
        if (touchToast == msg && now - lastToastScheduleMs < 160L) return
        lastToastScheduleMs = now
        if (touchToast != msg) {
            touchToast = msg
        }
        toastDismissJob?.cancel()
        toastDismissJob = scope.launch {
            delay(1800)
            touchToast = null
            if (!proState.aeAfLocked) reticleNorm = null
        }
    }

    var configSyncJob by remember { mutableStateOf<Job?>(null) }

    // Suspend active Wi-Fi discovery (UDP broadcast bursts, mDNS, MulticastLock) while live video
    // is streaming so Pixel's Wi-Fi radio has zero periodic scan spikes — matches iPhone behavior!
    LaunchedEffect(ui.senderActive, isAppResumed) {
        if (ui.senderActive) {
            discovery.pauseForStreaming()
        } else if (isAppResumed) {
            discovery.resumeAfterStreaming()
        }
    }

    fun pushLocalConfigSync(nextUi: HudUiState, nextPro: ProCameraState, immediate: Boolean = false) {
        if (!nextUi.senderActive && !nextPro.intercomActive) return
        val resIdx = when (nextUi.resolution) {
            ResolutionPreset.HD_720 -> 1
            ResolutionPreset.FHD_1080 -> 2
            ResolutionPreset.UHD_4K -> 3
        }
        val fpsInt = nextPro.fps.toIntOrNull() ?: 60
        configSyncJob?.cancel()
        configSyncJob = scope.launch(Dispatchers.IO) {
            if (!immediate) delay(150L)
            LanVidNative.nativeSendVideoConfigSync(
                camNum = nextPro.assignedCamNumber,
                camTag = nextPro.badgeDisplayText,
                resPreset = resIdx,
                fps = fpsInt,
                codec = nextUi.codec.id,
                bitrateKbps = (nextUi.bitrateMbps * 1000).toInt(),
                delayMs = nextPro.syncedDelayMs,
                fixedDelay = nextPro.syncedFixedDelay,
                lens = if (nextUi.source == CaptureSource.FRONT_CAM) 3 else 0
            )
        }
    }

    fun saveTargetPc(ip: String, port: Int, tallyPort: Int, name: String) {
        prefs.edit()
            .putString("destIp", ip)
            .putInt("destPort", port)
            .putInt("destTallyPort", tallyPort)
            .putString("destName", name)
            .apply()
    }

    fun saveRoutingPrefs(state: HudUiState) {
        prefs.edit()
            .putString("destIp", state.destIp)
            .putInt("destPort", state.destPort)
            .putInt("destTallyPort", state.destTallyPort)
            .putString("destName", state.destName)
            .putString("extraVideoDests", state.extraVideoDestinations.joinToString(","))
            .putBoolean("useSeparateIntercom", state.useSeparateIntercom)
            .putString("intercomIp", state.intercomIp)
            .putInt("intercomPort", state.intercomPort)
            .putString("intercomName", state.intercomName)
            .apply()
    }

    // Handle incoming lanvid:// QR pairing links (e.g. from LanVid Intercom Desk or Studio!)
    LaunchedEffect(pairingUri) {
        val uri = pairingUri ?: return@LaunchedEffect
        val role = uri.getQueryParameter("role")?.lowercase() ?: ""
        val ihost = uri.getQueryParameter("ihost")?.trim().orEmpty()
        val host = uri.getQueryParameter("host")?.trim().orEmpty()
        val name = uri.getQueryParameter("name")?.trim().orEmpty()
        val iport = (uri.getQueryParameter("iport") ?: uri.getQueryParameter("tport") ?: "5024")
            .toIntOrNull()?.coerceIn(1024, 65535) ?: 5024
        if (role == "intercom" || (ihost.isNotEmpty() && host.isEmpty())) {
            val targetIp = ihost.ifEmpty { host }
            if (targetIp.isNotEmpty()) {
                val nextUi = ui.copy(
                    useSeparateIntercom = true,
                    intercomIp = targetIp,
                    intercomPort = iport,
                    intercomName = name.ifEmpty { "LanVid Intercom" }
                )
                ui = nextUi
                saveRoutingPrefs(nextUi)
                proState = proState.copy(intercomActive = true)
                postTouchToast("Інтерком QR → $targetIp:$iport")
            }
        } else if (host.isNotEmpty()) {
            val vport = uri.getQueryParameter("vport")?.toIntOrNull()?.coerceIn(1024, 65535) ?: ui.destPort
            val tport = uri.getQueryParameter("tport")?.toIntOrNull()?.coerceIn(1024, 65535) ?: ui.destTallyPort
            var nextUi = ui.copy(
                destIp = host,
                destPort = vport,
                destTallyPort = tport,
                destName = name.ifEmpty { ui.destName }
            )
            if (ihost.isNotEmpty()) {
                nextUi = nextUi.copy(
                    useSeparateIntercom = true,
                    intercomIp = ihost,
                    intercomPort = iport,
                    intercomName = name.ifEmpty { "LanVid Intercom" }
                )
            }
            userManuallyPickedIp = true
            ui = nextUi
            saveRoutingPrefs(nextUi)
            postTouchToast("Підключено за QR → $host")
        }
        onConsumePairingUri()
    }

    fun applyExtraDestinationsToNative(extras: List<String>, primaryIp: String, primaryPort: Int) {
        LanVidNative.nativeSenderClearExtraDestinations()
        val primaryKey = "${primaryIp.trim()}:$primaryPort"
        for (entry in extras) {
            val clean = entry.trim()
            if (clean.isEmpty() || clean == primaryKey) continue
            val idx = clean.lastIndexOf(':')
            if (idx <= 0 || idx >= clean.length - 1) continue
            val ip = clean.substring(0, idx).trim()
            val port = clean.substring(idx + 1).trim().toIntOrNull() ?: continue
            if (ip.isNotEmpty() && port in 1..65535) {
                LanVidNative.nativeSenderAddDestination(ip, port)
            }
        }
    }

    // Keep extra multi-target fan-out destinations synced live with native sender!
    LaunchedEffect(ui.senderActive, ui.destIp, ui.destPort, ui.extraVideoDestinations) {
        withContext(Dispatchers.IO) {
            applyExtraDestinationsToNative(ui.extraVideoDestinations, ui.destIp, ui.destPort)
        }
    }

    // Auto-select ONLY from videoPeers (NEVER LanVid Intercom :5024 or audio receivers!)
    LaunchedEffect(videoPeers.size, ui.senderActive, proState.intercomActive) {
        if (ui.senderActive || proState.intercomActive || videoPeers.isEmpty()) return@LaunchedEffect
        if (ui.destIp.isNotBlank() && videoPeers.none { it.ip == ui.destIp && it.port == ui.destPort }) {
            // The current target must be absent for a while (app start, receiver restart, a few lost
            // announcements) before another receiver may take over; otherwise the first one to answer
            // (e.g. another PC's OBS) steals the camera. A peer-list change cancels and re-runs this.
            delay(8000L)
            if (ui.senderActive || proState.intercomActive) return@LaunchedEffect
        }
        val preferred = videoPeers.firstOrNull { it.role.equals("video", ignoreCase = true) }
            ?: videoPeers.firstOrNull()
            ?: return@LaunchedEffect
        val currentStillOnline = videoPeers.any { it.ip == ui.destIp && it.port == ui.destPort }
        if (ui.destIp.isBlank() || isDocumentationPlaceholderIp(ui.destIp) || (!userManuallyPickedIp && !currentStillOnline)) {
            val tp = if (preferred.tallyPort > 0) preferred.tallyPort else 5022
            ui = ui.copy(destIp = preferred.ip, destPort = preferred.port, destTallyPort = tp, destName = preferred.name)
            saveTargetPc(preferred.ip, preferred.port, tp, preferred.name)
        }
    }

    var cameraTextureView by remember { mutableStateOf<TextureView?>(null) }
    var cameraSurfaceTexture by remember { mutableStateOf<SurfaceTexture?>(null) }
    var cameraPreviewSurface by remember { mutableStateOf<Surface?>(null) }
    var viewW by remember { mutableIntStateOf(0) }
    var viewH by remember { mutableIntStateOf(0) }
    var camBufW by remember { mutableIntStateOf(1280) }
    var camBufH by remember { mutableIntStateOf(720) }
    var camOrientedW by remember { mutableIntStateOf(720) }
    var camOrientedH by remember { mutableIntStateOf(1280) }

    val displayRotation = remember(configuration.orientation, viewW, viewH) {
        getDisplayRotation(context)
    }

    // Re-apply aspect-preserving TextureView transform whenever geometry, crop mode, or rotation changes.
    LaunchedEffect(
        cameraTextureView,
        cameraSurfaceTexture,
        viewW,
        viewH,
        camBufW,
        camBufH,
        camOrientedW,
        camOrientedH,
        displayRotation,
        ui.previewCropToFill
    ) {
        val tv = cameraTextureView ?: return@LaunchedEffect
        cameraSurfaceTexture?.setDefaultBufferSize(camBufW, camBufH)
        configureCameraTextureTransform(
            textureView = tv,
            viewW = viewW,
            viewH = viewH,
            bufW = camBufW,
            bufH = camBufH,
            orientedW = camOrientedW,
            orientedH = camOrientedH,
            displayRotation = displayRotation,
            cropToFill = ui.previewCropToFill
        )
    }

    // 1a) Video Studio Tally / Presence Control Link (e.g. OBS :5022)
    // Automatically connects even in Standby as soon as OBS is discovered on LAN, so OBS immediately sees this
    // camera's IP/telemetry without relying on multicast/broadcast pinhole quirks!
    val studioControlNeeded = ui.mode == BroadcastMode.SENDER &&
        ui.destIp.isNotBlank() && !isDocumentationPlaceholderIp(ui.destIp)
    LaunchedEffect(studioControlNeeded, ui.destIp, ui.destTallyPort) {
        if (studioControlNeeded && ui.destIp.isNotBlank()) {
            val destIp = ui.destIp.trim()
            val tPort = if (ui.destTallyPort > 0) ui.destTallyPort else 5022
            val label = proState.cameraLabel
            val connected = withContext(Dispatchers.IO) {
                val ok = LanVidNative.nativeTallyConnect(destIp, tPort, cameraId, label)
                if (ok) {
                    if (proState.intercomActive && !ui.isIntercomSplit) {
                        LanVidNative.nativeIntercomSetState(proState.pttHeld || proState.latchTalk, proState.ifbMuted, proState.ifbGain, 0f)
                    } else if (!ui.isIntercomSplit) {
                        LanVidNative.nativeIntercomSetState(false, true, 0f, 0f)
                    }
                }
                ok
            }
            tallyControlConnected = connected
            if (!connected) return@LaunchedEffect
            proState = proState.copy(lastSyncRev = 0L)
            // Push camera's persisted static delay & video profile to Studio/OBS immediately on connect
            pushLocalConfigSync(ui, proState, immediate = true)
            launch {
                delay(450L)
                pushLocalConfigSync(ui, proState, immediate = true)
            }
            try {
                while (true) delay(1000L)
            } finally {
                tallyControlConnected = false
                withContext(NonCancellable + Dispatchers.IO) { LanVidNative.nativeTallyDisconnect() }
            }
        } else {
            tallyControlConnected = false
            withContext(Dispatchers.IO) { LanVidNative.nativeTallyDisconnect() }
            proState = proState.copy(tally = TallyStatus.STANDBY)
        }
    }

    // 1b) Dedicated Split Intercom Receiver Link (e.g. standalone LanVid Intercom :5024)
    val dedicatedIntercomNeeded = ui.mode == BroadcastMode.SENDER && proState.intercomActive && ui.isIntercomSplit
    LaunchedEffect(dedicatedIntercomNeeded, ui.effectiveIntercomIp, ui.effectiveIntercomPort) {
        if (dedicatedIntercomNeeded && ui.effectiveIntercomIp.isNotBlank()) {
            val icIp = ui.effectiveIntercomIp
            val icPort = ui.effectiveIntercomPort
            val label = proState.cameraLabel
            val connected = withContext(Dispatchers.IO) {
                val ok = LanVidNative.nativeIntercomConnect(icIp, icPort, cameraId, label)
                if (ok) {
                    LanVidNative.nativeIntercomSetState(proState.pttHeld || proState.latchTalk, proState.ifbMuted, proState.ifbGain, 0f)
                }
                ok
            }
            dedicatedIntercomConnected = connected
            if (!connected) return@LaunchedEffect
            try {
                while (true) delay(1000L)
            } finally {
                dedicatedIntercomConnected = false
                withContext(NonCancellable + Dispatchers.IO) { LanVidNative.nativeIntercomDisconnect() }
            }
        } else {
            dedicatedIntercomConnected = false
            withContext(Dispatchers.IO) { LanVidNative.nativeIntercomDisconnect() }
        }
    }

    // 1c) Unified Polling Loop for BOTH Tally (g_ti) and Dedicated Intercom (g_intercom)
    // Runs entirely on Dispatchers.IO with strict state diffing so idle Standby causes ZERO Main-thread wakeups or recompositions.
    val anyControlLinkUp = tallyControlConnected || dedicatedIntercomConnected
    LaunchedEffect(anyControlLinkUp) {
        if (!anyControlLinkUp) {
            if (proState.directorSpeaking || proState.duckingGain != 1.0f || proState.intercomDeskConfirmed || proState.chimeActive) {
                proState = proState.copy(
                    directorSpeaking = false,
                    duckingGain = 1.0f,
                    intercomDeskConfirmed = false,
                    chimeActive = false
                )
            }
            return@LaunchedEffect
        }
        withContext(Dispatchers.IO) {
            var prevIcTxBytes = 0L
            var prevIcRxBytes = 0L
            var prevRateNs = System.nanoTime()
            var lastMeterUiMs = 0L
            while (isActive) {
                val icActiveSnap = proState.intercomActive
                delay(if (icActiveSnap) 45L else 180L)
                val bat = battery.coerceIn(0, 100)
                val temp = batteryTempC
                val raw = LanVidNative.nativeTallyPollJson(bat, temp)
                if (raw.isEmpty()) continue

                runCatching {
                    val obj = JSONObject(raw)
                    val curPro = proState
                    val tVal = obj.optInt("tally", obj.optInt("state", 0))
                    val tState = when (tVal) {
                        2 -> TallyStatus.PROGRAM
                        1 -> TallyStatus.PREVIEW
                        else -> TallyStatus.STANDBY
                    }
                    val newNum = obj.optInt("assignedCamNumber", curPro.assignedCamNumber)
                    val newTag = obj.optString("assignedCamTag", curPro.assignedCamTag)
                    val syncRev = obj.optLong("syncRev", 0L)
                    val synced = obj.optBoolean("configSynced", false)
                    val prevSyncRev = curPro.lastSyncRev
                    val remoteSyncArrived = synced && syncRev > prevSyncRev
                    val syncDelayRaw = obj.optInt("syncDelayMs", 0)
                    val hasValidRemoteDelay = remoteSyncArrived && syncDelayRaw >= 5
                    val delayMs = if (hasValidRemoteDelay) {
                        syncDelayRaw.coerceIn(5, 500)
                    } else {
                        curPro.syncedDelayMs
                    }
                    val fixedDelay = if (hasValidRemoteDelay) {
                        obj.optBoolean("syncFixedDelay", curPro.syncedFixedDelay)
                    } else {
                        curPro.syncedFixedDelay
                    }
                    if (hasValidRemoteDelay) {
                        prefs.edit()
                            .putInt("playoutDelayMs", delayMs)
                            .putBoolean("playoutFixedDelay", fixedDelay)
                            .apply()
                    }
                    val nextLabel = newTag.ifBlank { obj.optString("label", curPro.cameraLabel) }
                        .ifBlank { curPro.cameraLabel }

                    val parsedGroups = buildList {
                        val arr = obj.optJSONArray("groups")
                        if (arr != null) {
                            for (i in 0 until arr.length()) {
                                val g = arr.optJSONObject(i) ?: continue
                                val gid = g.optInt("id", 0)
                                if (gid <= 0) continue
                                add(
                                    IsolatedIntercomGroup(
                                        id = gid,
                                        colorIdx = g.optInt("colorIdx", 0),
                                        memberCount = g.optInt("members", 0),
                                        speakingCount = g.optInt("speaking", 0),
                                        name = g.optString("name", "Group $gid").ifBlank { "Group $gid" }
                                    )
                                )
                            }
                        }
                    }

                    val nowNs = System.nanoTime()
                    val dtSec = ((nowNs - prevRateNs) / 1_000_000_000.0).coerceAtLeast(0.05)
                    val curTxB = obj.optLong("icTxBytes", 0L)
                    val curRxB = obj.optLong("icRxBytes", 0L)
                    val dtx = if (curTxB >= prevIcTxBytes) curTxB - prevIcTxBytes else 0L
                    val drx = if (curRxB >= prevIcRxBytes) curRxB - prevIcRxBytes else 0L
                    prevIcTxBytes = curTxB
                    prevIcRxBytes = curRxB
                    prevRateNs = nowNs

                    val remRec = obj.optBoolean("remoteRec", obj.optInt("rec", 0) != 0)
                    val dirSpeak = obj.optBoolean("directorSpeaking", obj.optInt("director_speaking", 0) != 0)
                    val deskConf = obj.optBoolean("deskConfirmed", curPro.intercomDeskConfirmed)
                    val chime = obj.optBoolean("chimeActive", false)
                    val grpId = obj.optInt("assignedGroupId", curPro.assignedGroupId)
                    val allowSw = obj.optBoolean("allowGroupSwitch", curPro.allowGroupSwitch)
                    val party = obj.optBoolean("groupPartyline", curPro.groupPartyline)
                    val nextSyncRev = maxOf(prevSyncRev, syncRev)

                    val structuralChanged =
                        remoteSyncArrived ||
                        tState != curPro.tally ||
                        remRec != curPro.remoteRec ||
                        dirSpeak != curPro.directorSpeaking ||
                        nextLabel != curPro.cameraLabel ||
                        newNum != curPro.assignedCamNumber ||
                        newTag != curPro.assignedCamTag ||
                        synced != curPro.configSynced ||
                        delayMs != curPro.syncedDelayMs ||
                        fixedDelay != curPro.syncedFixedDelay ||
                        nextSyncRev != curPro.lastSyncRev ||
                        deskConf != curPro.intercomDeskConfirmed ||
                        chime != curPro.chimeActive ||
                        grpId != curPro.assignedGroupId ||
                        allowSw != curPro.allowGroupSwitch ||
                        party != curPro.groupPartyline ||
                        parsedGroups != curPro.intercomGroups

                    val nowMs = android.os.SystemClock.elapsedRealtime()
                    val meterDue = curPro.intercomActive && (nowMs - lastMeterUiMs >= 300L)

                    if (!structuralChanged && !meterDue) return@runCatching
                    if (meterDue) lastMeterUiMs = nowMs

                    val duckQuant = if (curPro.intercomActive || dirSpeak) {
                        (kotlin.math.round(obj.optDouble("ducking", obj.optDouble("duck", 1.0)) * 50.0) / 50.0).toFloat()
                    } else 1.0f
                    val txKbpsQuant = if (curPro.intercomActive) kotlin.math.round(dtx * 8.0 / (dtSec * 1000.0)) else 0.0
                    val rxKbpsQuant = if (curPro.intercomActive) kotlin.math.round(drx * 8.0 / (dtSec * 1000.0)) else 0.0
                    val fecRec = if (curPro.intercomActive) obj.optLong("icFecRecovered", 0L) else curPro.icFecRecovered
                    val plcCon = if (curPro.intercomActive) obj.optLong("icPlcConcealed", 0L) else curPro.icPlcConcealed
                    val nrDbQuant = if (curPro.intercomActive) {
                        (kotlin.math.round(obj.optDouble("nrReductionDb", 0.0) * 5.0) / 5.0).toFloat()
                    } else 0.0f
                    val txPeakQuant = if (curPro.intercomActive) kotlin.math.round(obj.optDouble("txPeakDbfs", -120.0)).toFloat() else -120f
                    val rxPeakQuant = if (curPro.intercomActive) kotlin.math.round(obj.optDouble("rxPeakDbfs", -120.0)).toFloat() else -120f

                    val meterChanged =
                        duckQuant != curPro.duckingGain ||
                        txKbpsQuant != curPro.icTxKbps ||
                        rxKbpsQuant != curPro.icRxKbps ||
                        fecRec != curPro.icFecRecovered ||
                        plcCon != curPro.icPlcConcealed ||
                        nrDbQuant != curPro.icNrReductionDb ||
                        txPeakQuant != curPro.icTxPeakDbfs ||
                        rxPeakQuant != curPro.icRxPeakDbfs

                    if (!structuralChanged && !meterChanged) return@runCatching

                    var senderReconfig: (() -> Unit)? = null
                    withContext(Dispatchers.Main) {
                        val latestPro = proState
                        var updatedPro = latestPro.copy(
                            tally = tState,
                            remoteRec = remRec,
                            directorSpeaking = dirSpeak,
                            duckingGain = duckQuant,
                            cameraLabel = nextLabel,
                            assignedCamNumber = newNum,
                            assignedCamTag = newTag,
                            configSynced = synced,
                            syncedDelayMs = delayMs,
                            syncedFixedDelay = fixedDelay,
                            lastSyncRev = maxOf(latestPro.lastSyncRev, syncRev),
                            intercomDeskConfirmed = deskConf,
                            chimeActive = chime,
                            assignedGroupId = grpId,
                            allowGroupSwitch = allowSw,
                            groupPartyline = party,
                            intercomGroups = parsedGroups,
                            icTxKbps = txKbpsQuant,
                            icRxKbps = rxKbpsQuant,
                            icFecRecovered = fecRec,
                            icPlcConcealed = plcCon,
                            icNrReductionDb = nrDbQuant,
                            icTxPeakDbfs = txPeakQuant,
                            icRxPeakDbfs = rxPeakQuant,
                        )

                        if (remoteSyncArrived) {
                            val syncRes = obj.optInt("syncRes", -1)
                            val syncCodec = obj.optInt("syncCodec", -1)
                            val syncBitrateKbps = obj.optInt("syncBitrateKbps", 0)
                            val syncFps = obj.optInt("syncFps", 0)
                            val syncLens = obj.optInt("syncLens", -1)

                            if (syncFps >= 15 && syncBitrateKbps >= 1000 &&
                                !ullcLiveState.running && ui.codec != VideoCodecOption.ULLC
                            ) {
                                val targetRes = when (syncRes) {
                                    0, 1 -> ResolutionPreset.HD_720
                                    2 -> ResolutionPreset.FHD_1080
                                    3 -> ResolutionPreset.UHD_4K
                                    else -> ui.resolution
                                }
                                val targetCodec = when (syncCodec) {
                                    0 -> VideoCodecOption.DCT
                                    1 -> VideoCodecOption.H264
                                    2 -> VideoCodecOption.H265
                                    3 -> VideoCodecOption.ULLC
                                    else -> ui.codec
                                }
                                val targetBitrateMbps = (syncBitrateKbps / 1000.0).coerceIn(1.0, 150.0)
                                val targetSource = if (syncLens == 3) CaptureSource.FRONT_CAM
                                else if (syncLens in 0..2 && ui.source == CaptureSource.FRONT_CAM) CaptureSource.BACK_CAM
                                else ui.source

                                val prevFps = updatedPro.fps.toIntOrNull() ?: 60
                                val targetFps = syncFps.coerceIn(15, 120)
                                val codecChanged = (targetCodec != ui.codec)
                                val fpsChanged = (targetFps != prevFps)
                                val bitrateChanged = (targetBitrateMbps != ui.bitrateMbps)

                                ui = ui.copy(
                                    resolution = targetRes,
                                    codec = targetCodec,
                                    bitrateMbps = targetBitrateMbps,
                                    source = targetSource
                                )
                                updatedPro = updatedPro.copy(
                                    resolution = when (targetRes) {
                                        ResolutionPreset.UHD_4K -> "4K UHD"
                                        ResolutionPreset.FHD_1080 -> "1080p"
                                        ResolutionPreset.HD_720 -> "720p"
                                    },
                                    codec = when (targetCodec) {
                                        VideoCodecOption.ULLC -> "ULLC"
                                        VideoCodecOption.H265 -> "HEVC"
                                        VideoCodecOption.H264 -> "H.264"
                                        VideoCodecOption.DCT -> "DCT"
                                    },
                                    bitrateMbps = targetBitrateMbps.toFloat(),
                                    fps = targetFps.toString(),
                                    lens = if (syncLens == 3) "Front" else if (syncLens == 1) "0.5x" else if (syncLens == 2) "2x" else "1x"
                                )
                                if (ui.senderActive) {
                                    senderReconfig = {
                                        if (codecChanged) LanVidNative.nativeSetSenderCodec(targetCodec.id)
                                        if (fpsChanged) LanVidNative.nativeSetSenderFps(targetFps)
                                        if (bitrateChanged) LanVidNative.nativeSetSenderBitrateKbps((targetBitrateMbps * 1000).toInt())
                                        if (codecChanged || fpsChanged) LanVidNative.nativeForceKeyframe()
                                    }
                                }
                            }
                        }
                        if (updatedPro != latestPro) {
                            proState = updatedPro
                        }
                    }
                    senderReconfig?.invoke()
                }
            }
        }
    }

    // Intercom output, pre-warmed with silence: opened right before the camera microphone, closed when neither needs it.
    val intercomOut = remember { IntercomAudioOut(context.applicationContext) }
    DisposableEffect(Unit) {
        micStreamer.beforeMicStart = { intercomOut.open(proState.icSpeakerOut) }
        onDispose {
            micStreamer.beforeMicStart = null
            intercomOut.close()
        }
    }
    LaunchedEffect(ui.senderActive, proState.intercomActive) {
        if (!ui.senderActive && !proState.intercomActive) withContext(Dispatchers.IO) { intercomOut.close() }
    }

    // 2) Independent Full-Duplex Intercom V2 Audio Hardware (runs ONLY while proState.intercomActive == true!)
    val intercomLinkReady = if (ui.isIntercomSplit) dedicatedIntercomConnected else tallyControlConnected
    LaunchedEffect(ui.mode, proState.intercomActive, intercomLinkReady) {
        if (ui.mode != BroadcastMode.SENDER || !proState.intercomActive || !intercomLinkReady) {
            return@LaunchedEffect
        }
        withContext(Dispatchers.IO) {
            LanVidNative.nativeIntercomSetVoiceConfig(
                micGain = proState.micGain,
                nrEnabled = proState.nrEnabled,
                nrIntensity = proState.nrIntensity,
                speechClarity = proState.speechClarity,
                bitrateKbps = proState.icBitrateKbps,
                frameMs = proState.icFrameMs,
                inbandFec = proState.icInbandFec,
                dtx = proState.icDtx,
                wifiRedundancy = proState.icWifiRedundancy
            )
            LanVidNative.nativeIntercomSetState(proState.pttHeld || proState.latchTalk, proState.ifbMuted, proState.ifbGain, 0f)
        }
        val audioMgr = context.getSystemService(Context.AUDIO_SERVICE) as? AudioManager
        withContext(Dispatchers.IO) {
            if (audioMgr != null) IntercomAudioOut.applyRoute(audioMgr, proState.icSpeakerOut)
            intercomOut.open(proState.icSpeakerOut) // already open while the camera microphone streams
        }
        intercomOut.muted = proState.ifbMuted
        intercomOut.active = true

        val sr = 48000
        val framesPerChunk = 480 // 10 ms @ 48 kHz mono (exact 1:2 alignment with 20 ms Opus FEC packets)
        val hasMicPerm = context.checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
        val recBuf = AudioRecord.getMinBufferSize(sr, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_FLOAT)
            .coerceAtLeast(framesPerChunk * 4 * 2)
        var aec: AcousticEchoCanceler? = null
        // Own microphone, only while the camera microphone is not streaming (intercom without a live camera).
        @SuppressLint("MissingPermission")
        fun openOwnMic(): AudioRecord? =
                runCatching {
                    AudioRecord.Builder()
                        .setAudioSource(MediaRecorder.AudioSource.VOICE_COMMUNICATION)
                        .setAudioFormat(
                            AudioFormat.Builder()
                                .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
                                .setSampleRate(sr)
                                .setChannelMask(AudioFormat.CHANNEL_IN_MONO)
                                .build()
                        )
                        .setBufferSizeInBytes(recBuf)
                        .build()
                }.getOrNull()?.takeIf { it.state == AudioRecord.STATE_INITIALIZED }?.also { rec ->
                    if (AcousticEchoCanceler.isAvailable()) {
                        aec = runCatching {
                            AcousticEchoCanceler.create(rec.audioSessionId)?.apply { enabled = true }
                        }.getOrNull()
                    }
                    runCatching { rec.startRecording() }
                }

        val rxJob = launch {
            snapshotFlow { proState.ifbMuted }.collect { intercomOut.muted = it }
        }
        val txJob = launch(Dispatchers.IO) {
            if (!hasMicPerm) return@launch
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO)
            val txPcm = FloatArray(framesPerChunk)
            var own: AudioRecord? = null
            fun closeOwn() {
                runCatching { aec?.release() }
                aec = null
                runCatching { own?.stop() }
                runCatching { own?.release() }
                own = null
            }
            // Always feed the mic into the LanVidCore Voice DSP so STFT Spectral NR continuously tracks room noise and
            // Call Chime transmits cleanly with PTT off!
            try {
                while (isActive) {
                    if (micStreamer.isMicCapturing) {
                        if (own != null) closeOwn()
                        if (!micStreamer.tapEnabled) micStreamer.tapEnabled = true
                        val chunk = micStreamer.pollTap(50L) ?: continue
                        LanVidNative.nativeIntercomPushMic(chunk, chunk.size)
                        continue
                    }
                    val rec = own ?: openOwnMic().also { own = it }
                    if (rec == null) {
                        delay(500)
                        continue
                    }
                    val read = rec.read(txPcm, 0, framesPerChunk, AudioRecord.READ_BLOCKING)
                    if (read > 0) {
                        LanVidNative.nativeIntercomPushMic(txPcm, read)
                    } else if (read < 0) {
                        closeOwn()
                        delay(200)
                    }
                }
            } finally {
                micStreamer.tapEnabled = false
                closeOwn()
            }
        }
        try {
            rxJob.join()
            txJob.join()
        } finally {
            rxJob.cancel()
            txJob.cancel()
            withContext(NonCancellable + Dispatchers.IO) {
                txJob.join()
                intercomOut.active = false
                LanVidNative.nativeIntercomSetState(false, true, 0f, 0f)
            }
        }
    }

    // Gate M5.2 Live ULLC Remote/Local Session Synchronizer & Low-Latency Wi-Fi Lock
    // Runs on Dispatchers.IO: checks remote camCtrlRev / sessionRev at 120 ms latency while throttling
    // floating-point UI telemetry updates to 500 ms (and 0 updates/sec in Standby!).
    DisposableEffect(Unit) {
        val wm = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
        var wifiLowLatLock: WifiManager.WifiLock? = null
        val syncJob = scope.launch(Dispatchers.IO) {
            var lastHandledRev = -1L
            var lastHandledCamCtrlRev = LanVidNative.ullcLiveState().camCtrlRev
            var lastHandledColorCtrlRev = LanVidNative.ullcLiveState().colorCtrlRev
            var prevRunning = false
            var lastUiPublishMs = 0L
            while (isActive) {
                val st = LanVidNative.ullcLiveState()
                val curUiSt = ullcLiveState
                val ctrlChanged = (st.camCtrlRev != lastHandledCamCtrlRev) || (st.colorCtrlRev != lastHandledColorCtrlRev)
                val startOrRevEdge = st.running && (!prevRunning || st.sessionRev != lastHandledRev)
                val stopEdge = !st.running && prevRunning
                val structuralChanged =
                    st.running != curUiSt.running ||
                    st.remoteControlled != curUiSt.remoteControlled ||
                    st.tallyOnAir != curUiSt.tallyOnAir ||
                    st.width != curUiSt.width ||
                    st.height != curUiSt.height ||
                    st.fps != curUiSt.fps ||
                    st.thermalStatus != curUiSt.thermalStatus ||
                    st.warmStandby != curUiSt.warmStandby ||
                    st.cleanSlots != curUiSt.cleanSlots ||
                    st.epochId != curUiSt.epochId
                val nowMs = android.os.SystemClock.elapsedRealtime()
                val telemetryTickDue = st.running && (nowMs - lastUiPublishMs >= 500L)

                if (ctrlChanged || startOrRevEdge || stopEdge || structuralChanged || telemetryTickDue) {
                    lastUiPublishMs = nowMs
                    var startParallelMicArgs: QuadArgs? = null
                    var stopParallelMic = false

                    withContext(Dispatchers.Main) {
                        if (ullcLiveState != st) {
                            ullcLiveState = st
                        }

                        if (st.camCtrlRev != lastHandledCamCtrlRev) {
                            lastHandledCamCtrlRev = st.camCtrlRev
                            // Studio PC Remote Camera Control (works even when operator Touch Lock is engaged!)
                            if ((st.remCtrlFlags and 1) != 0) {
                                val wasFront = (ui.source == CaptureSource.FRONT_CAM)
                                val reopen = !wasFront && cameraStreamer.needsSessionReopenForZoom(1.0f)
                                proState = proState.copy(
                                    lens = "1x",
                                    zoomRatio = 1.0f,
                                    exposureEv = 0.0f,
                                    shutterLocked = false,
                                    isoLocked = false,
                                    focusLocked = false
                                )
                                cameraStreamer.setZoomRatio(1.0f)
                                cameraStreamer.resetAutoFocusAndExposure()
                                if (wasFront) {
                                    ui = ui.copy(source = CaptureSource.BACK_CAM)
                                } else if (reopen) {
                                    cameraHealEpoch++
                                } else if (st.running) {
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                    }
                                }
                                postTouchToast("Пульт ПК: Скидання (1× Авто)")
                            } else {
                                var toastMsg: String? = null
                                if (st.remLens in 0..3) {
                                    when (st.remLens) {
                                        3 -> {
                                            val wasFront = (ui.source == CaptureSource.FRONT_CAM)
                                            proState = proState.copy(lens = "Front", zoomRatio = 1.0f)
                                            cameraStreamer.setZoomRatio(1.0f)
                                            if (!wasFront) {
                                                ui = ui.copy(source = CaptureSource.FRONT_CAM)
                                            } else if (st.running) {
                                                scope.launch(Dispatchers.IO) {
                                                    LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                                }
                                            }
                                            toastMsg = "Пульт ПК: Front"
                                        }
                                        else -> {
                                            val (lbl, z) = when (st.remLens) {
                                                1 -> "0.5x" to 0.5f
                                                2 -> "5x" to 5.0f
                                                else -> "1x" to 1.0f
                                            }
                                            val effZoom = if (st.remZoomX100 in 50..800) (st.remZoomX100 / 100f) else z
                                            val wasFront = (ui.source == CaptureSource.FRONT_CAM)
                                            val reopen = !wasFront && cameraStreamer.needsSessionReopenForZoom(effZoom)
                                            proState = proState.copy(lens = lbl, zoomRatio = effZoom)
                                            cameraStreamer.setZoomRatio(effZoom)
                                            if (wasFront) {
                                                ui = ui.copy(source = CaptureSource.BACK_CAM)
                                            } else if (reopen) {
                                                cameraHealEpoch++
                                            } else if (st.running) {
                                                scope.launch(Dispatchers.IO) {
                                                    LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                                }
                                            }
                                            toastMsg = "Пульт ПК: Лінза ${lbl.replace("x", "×")}"
                                        }
                                    }
                                } else if (st.remZoomX100 in 50..800) {
                                    val z = st.remZoomX100 / 100f
                                    val reopen = (ui.source == CaptureSource.BACK_CAM) && cameraStreamer.needsSessionReopenForZoom(z)
                                    proState = proState.copy(zoomRatio = z)
                                    cameraStreamer.setZoomRatio(z)
                                    if (reopen) cameraHealEpoch++
                                    toastMsg = String.format("Пульт ПК: Зум %.1f×", z)
                                }
                                if (st.remEvX10 in -30..30) {
                                    val ev = st.remEvX10 / 10f
                                    proState = proState.copy(exposureEv = ev)
                                    cameraStreamer.setExposureCompensationEv(ev)
                                    if (toastMsg == null) {
                                        val sgn = if (ev >= 0f) "+" else ""
                                        toastMsg = String.format("Пульт ПК: %s%.1f EV", sgn, ev)
                                    }
                                }
                                if (st.remAeLock == 0 || st.remAeLock == 1) {
                                    cameraStreamer.setAeLock(st.remAeLock == 1)
                                    if (toastMsg == null) {
                                        toastMsg = if (st.remAeLock == 1) "Пульт ПК: AE Lock" else "Пульт ПК: AE Авто"
                                    }
                                }
                                when (st.remAfMode) {
                                    1 -> {
                                        proState = proState.copy(focusLocked = false)
                                        cameraStreamer.resetAutoFocusAndExposure()
                                        if (st.remEvX10 in -30..30) {
                                            cameraStreamer.setExposureCompensationEv(st.remEvX10 / 10f)
                                        }
                                        if (toastMsg == null) toastMsg = "Пульт ПК: Автофокус"
                                    }
                                    2 -> {
                                        proState = proState.copy(focusLocked = true)
                                        cameraStreamer.focusAndMeterAt(0.5f, 0.5f, lockAfter = true)
                                        if (toastMsg == null) toastMsg = "Пульт ПК: AF Lock"
                                    }
                                    3 -> {
                                        val fNorm = (st.remFocusPermil.coerceIn(0, 1000)) / 1000f
                                        proState = proState.copy(focusLocked = true, focusDist = fNorm)
                                        cameraStreamer.setManualFocusNormalized(fNorm)
                                        if (toastMsg == null) toastMsg = "Пульт ПК: Фокус ${(fNorm * 100).toInt()}%"
                                    }
                                }
                                if (toastMsg != null) postTouchToast(toastMsg)
                            }
                        }

                        if (st.colorCtrlRev != lastHandledColorCtrlRev) {
                            lastHandledColorCtrlRev = st.colorCtrlRev
                            val resetAuto = (st.remColorFlags and 0x01) != 0
                            val role = if (resetAuto && st.remMatchRole !in 1..2) 0 else st.remMatchRole.coerceIn(0, 2)
                            cameraStreamer.applyRemoteStudioColorControl(
                                matchRole = role,
                                aeLock = st.remColorAeLock,
                                wbMode = st.remColorWbMode,
                                flags = st.remColorFlags,
                                evX100 = st.remColorEvX100,
                                wbKelvin = st.remColorWbKelvin,
                                wbTint = st.remColorWbTint,
                                ctrlSeq = st.remColorCtrlSeq
                            )
                            var nextEv = proState.exposureEv
                            var nextWbK = proState.wbKelvin
                            var nextWbTint = proState.wbTint
                            var nextWbLock = proState.wbLocked
                            if (resetAuto) {
                                nextEv = 0f
                                nextWbK = 5600
                                nextWbTint = 0
                                nextWbLock = false
                            } else {
                                if (st.remColorEvX100 in -400..400) nextEv = st.remColorEvX100 / 100f
                                if (st.remColorWbMode == 0) {
                                    nextWbLock = false
                                } else if (st.remColorWbMode == 1) {
                                    nextWbLock = true
                                } else if (st.remColorWbMode == 2) {
                                    nextWbLock = true
                                    if (st.remColorWbKelvin in 2200..9500) nextWbK = st.remColorWbKelvin
                                    if (st.remColorWbTint in -150..150) nextWbTint = st.remColorWbTint
                                }
                            }
                            val prevRole = proState.studioMatchRole
                            proState = proState.copy(
                                studioMatchRole = role,
                                exposureEv = nextEv,
                                wbKelvin = nextWbK,
                                wbTint = nextWbTint,
                                wbLocked = nextWbLock
                            )
                            if (role != prevRole) {
                                when (role) {
                                    1 -> postTouchToast("★ Призначено еталоном кольору")
                                    2 -> postTouchToast("🎨 Автозведення кольору активне")
                                }
                            }
                        }

                        if (st.running && (!prevRunning || st.sessionRev != lastHandledRev)) {
                            lastHandledRev = st.sessionRev
                            prevRunning = true
                            ullcControlledByUi = true
                            cameraStreamer.ullcLiveTxActive = true
                            if (isAppResumed && !cameraStreamer.isCameraSessionOpen()) {
                                cameraHealEpoch++
                            }
                            if (wifiLowLatLock == null && wm != null) {
                                val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                                    WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                                } else {
                                    @Suppress("DEPRECATION")
                                    WifiManager.WIFI_MODE_FULL_HIGH_PERF
                                }
                                wifiLowLatLock = runCatching {
                                    wm.createWifiLock(mode, "LanVidUllcProd").apply {
                                        setReferenceCounted(false)
                                        acquire()
                                    }
                                }.getOrNull()
                            }
                            val targetRes = if (st.height <= 720) ResolutionPreset.HD_720 else ResolutionPreset.FHD_1080
                            if (ui.statusMessage?.startsWith("Кадри не надсилаються") == true) {
                                ui = ui.copy(statusMessage = null)
                            }
                            if (st.remoteControlled && st.rxIp.isNotBlank()) {
                                val nextProf = UllcBitrateProfile.fromKbps(st.onAirKbps, st.autoTally)
                                val remFps = st.fps.coerceIn(15, 60)
                                ui = ui.copy(
                                    codec = VideoCodecOption.ULLC,
                                    ullcProfile = nextProf,
                                    resolution = targetRes,
                                    bitrateMbps = (st.onAirKbps / 1000.0).coerceIn(3.0, 80.0),
                                    destIp = st.rxIp,
                                    destPort = st.audioPort.takeIf { it > 0 } ?: 5006,
                                    destTallyPort = st.icPort.takeIf { it > 0 } ?: 5022,
                                    senderActive = true
                                )
                                proState = proState.copy(
                                    codec = "ULLC",
                                    ullcAutoTally = st.autoTally,
                                    resolution = if (targetRes == ResolutionPreset.HD_720) "720p" else "1080p",
                                    fps = remFps.toString(),
                                    bitrateMbps = (st.onAirKbps / 1000f).coerceIn(3f, 80f)
                                )
                                cameraStreamer.setStreamingEnabled(false)
                                val hasMic = context.checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
                                if (hasMic && ui.audioSource == AudioSourceOption.MIC && st.audioPort > 0) {
                                    startParallelMicArgs = QuadArgs(st.rxIp, st.audioPort, st.width, st.height, remFps)
                                }
                            }
                        } else if (!st.running && prevRunning) {
                            prevRunning = false
                            lastHandledRev = st.sessionRev
                            cameraStreamer.ullcLiveTxActive = false
                            ullcControlledByUi = false
                            runCatching { if (wifiLowLatLock?.isHeld == true) wifiLowLatLock?.release() }
                            wifiLowLatLock = null
                            if (ui.codec == VideoCodecOption.ULLC && ui.senderActive) {
                                ui = ui.copy(senderActive = false, statusMessage = "Потік ULLC завершено • Режим очікування")
                                stopParallelMic = true
                            }
                        }
                    }

                    startParallelMicArgs?.let { ma ->
                        val aOk = LanVidNative.nativeStartSender(
                            ma.ip, ma.port, ma.w, ma.h, ma.fps, 80, 0, false, VideoCodecOption.ULLC.id, 128
                        )
                        if (aOk) micStreamer.start(null)
                    }
                    if (stopParallelMic) {
                        micStreamer.stop()
                        LanVidNative.nativeStopSender()
                    }
                }
                delay(if (st.running) 120L else 300L)
            }
        }
        onDispose {
            syncJob.cancel()
            runCatching { if (wifiLowLatLock?.isHeld == true) wifiLowLatLock?.release() }
        }
    }

    // ARCH-03: Sync ADB Intent / persisted gimbalMode & pipelineProfile into UI + Camera2 + Native TX.
    LaunchedEffect(intentGimbalMode, intentPipelineProfile) {
        val archPrefs = context.getSharedPreferences("lanvid_arch03", Context.MODE_PRIVATE)
        val gm = intentGimbalMode ?: archPrefs.getBoolean("gimbal_mode", ui.gimbalMode)
        val ppId = intentPipelineProfile ?: archPrefs.getInt("pipeline_profile", ui.pipelineProfile.id)
        val pp = if (ppId != 0) PipelineProfileOption.BROADCAST_HQ else PipelineProfileOption.STAGE_ULL
        if (gm != ui.gimbalMode || pp != ui.pipelineProfile) {
            ui = ui.copy(gimbalMode = gm, pipelineProfile = pp)
        }
        cameraStreamer.setGimbalMode(gm)
        cameraStreamer.setPipelineProfile(pp.id)
        withContext(Dispatchers.IO) {
            LanVidNative.nativeSetPipelineProfile(pp.id)
        }
    }

    // Hysteresis-guarded Camera2 thermal protection (ARCH-03 3-Tier Thermal Ladder):
    // L1 keeps native 1920x1080 (only disables 4K supersampling); L2 emergency steps down to 1280x720 + 30 fps.
    var thermalCamCap30 by remember { mutableStateOf(false) }
    LaunchedEffect(thermalTier) {
        if (thermalTier >= 2) {
            thermalCamCap30 = true
        } else if (thermalTier == 0) {
            thermalCamCap30 = false
        }
    }

    // Automatic Camera2 live-health watchdog: if the camera was ever evicted by another app, paused/resumed
    // inside a single Choreographer frame (`singleTop` onNewIntent), or stalled in vendor HAL, self-heal automatically.
    LaunchedEffect(isAppResumed, ui.mode, ui.source, hasCameraPermission, cameraPreviewSurface) {
        val surface = cameraPreviewSurface
        if (!isAppResumed ||
            ui.mode != BroadcastMode.SENDER ||
            ui.source == CaptureSource.SCREEN ||
            !hasCameraPermission ||
            surface == null ||
            !surface.isValid
        ) {
            return@LaunchedEffect
        }
        var lastDelivered = cameraStreamer.totalFramesDelivered()
        var stalledPolls = 0
        while (isActive) {
            delay(1500L)
            val sinceStartMs = android.os.SystemClock.elapsedRealtime() - cameraStreamer.lastStartMonoMs
            if (sinceStartMs < 2200L) {
                lastDelivered = cameraStreamer.totalFramesDelivered()
                stalledPolls = 0
                continue
            }
            val open = cameraStreamer.isCameraSessionOpen()
            val curDelivered = cameraStreamer.totalFramesDelivered()
            if (!open) {
                android.util.Log.w("UllcLiveTx", "Camera2 session closed while resumed — auto-reopening")
                cameraHealEpoch++
                stalledPolls = 0
            } else if (curDelivered <= lastDelivered) {
                stalledPolls++
                if (stalledPolls >= 2) {
                    android.util.Log.w("UllcLiveTx", "Camera2 frame delivery stalled (>3s) — auto-reopening")
                    cameraHealEpoch++
                    stalledPolls = 0
                }
            } else {
                stalledPolls = 0
            }
            lastDelivered = curDelivered
        }
    }

    // Restart live Camera2 viewfinder ONLY when lens, resolution, fps, codec pipeline (ULLC vs Legacy), surface, or resume changes.
    // NEVER restart Camera2 when LVSP_ULLC_START toggles ullcLiveState.running OR when tilting/rotating the phone in ULLC mode!
    val wantUllcCamMode = (ui.codec == VideoCodecOption.ULLC)
    cameraStreamer.ullcCameraMode = wantUllcCamMode
    val camSessionRotationKey = if (wantUllcCamMode) 0 else displayRotation
    val userReqFps = (proState.fps.toIntOrNull() ?: 60).coerceIn(15, 60)
    val effectiveCamFps = if (thermalCamCap30) minOf(userReqFps, 30) else userReqFps
    LaunchedEffect(
        isAppResumed,
        resumeEpoch,
        cameraHealEpoch,
        hasCameraPermission,
        ui.mode,
        ui.source,
        ui.resolution,
        thermalTier,
        effectiveCamFps,
        wantUllcCamMode,
        camSessionRotationKey,
        cameraPreviewSurface
    ) {
        val surface = cameraPreviewSurface
        if (isAppResumed &&
            ui.mode == BroadcastMode.SENDER &&
            ui.source != CaptureSource.SCREEN &&
            hasCameraPermission &&
            surface != null &&
            surface.isValid
        ) {
            // ARCH-03 3-Tier Thermal Ladder resolution guard:
            // L0: allow requested resolution (including 4K supersampling);
            // L1: disable 4K supersampling ONLY and keep native 1920x1080;
            // L2: emergency step-down to 1280x720.
            val thermalRes = when {
                thermalTier >= 2 -> ResolutionPreset.HD_720
                thermalTier == 1 && ui.resolution == ResolutionPreset.UHD_4K -> ResolutionPreset.FHD_1080
                else -> ui.resolution
            }
            val reqW = if (wantUllcCamMode) (if (thermalRes == ResolutionPreset.HD_720) 1280 else 1920) else thermalRes.width
            val reqH = if (wantUllcCamMode) (if (thermalRes == ResolutionPreset.HD_720) 720 else 1080) else thermalRes.height
            val reqFps = effectiveCamFps
            val pushLegacyYuv = ui.senderActive && !wantUllcCamMode
            cameraStreamer.start(
                width = reqW,
                height = reqH,
                frontFacing = ui.source == CaptureSource.FRONT_CAM,
                targetFps = reqFps,
                displayRotation = displayRotation,
                previewSurface = surface,
                streamEnabled = pushLegacyYuv,
                onPreviewConfigured = { bW, bH, oW, oH, _ ->
                    camBufW = bW
                    camBufH = bH
                    camOrientedW = oW
                    camOrientedH = oH
                    if (ullcLiveState.running) {
                        scope.launch(Dispatchers.IO) {
                            LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                        }
                    }
                    cameraSurfaceTexture?.setDefaultBufferSize(bW, bH)
                    cameraTextureView?.post {
                        val tv = cameraTextureView ?: return@post
                        configureCameraTextureTransform(
                            textureView = tv,
                            viewW = tv.width,
                            viewH = tv.height,
                            bufW = bW,
                            bufH = bH,
                            orientedW = oW,
                            orientedH = oH,
                            displayRotation = displayRotation,
                            cropToFill = ui.previewCropToFill
                        )
                    }
                }
            ) { err ->
                ui = ui.copy(statusMessage = err)
            }
        } else if (!cameraStreamer.ullcLiveTxActive || !hasCameraPermission || ui.mode != BroadcastMode.SENDER || ui.source == CaptureSource.SCREEN) {
            cameraStreamer.stop()
        }
    }

    // Screen capture MediaProjection launcher
    val projectionLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { res ->
        if (res.resultCode == Activity.RESULT_OK && res.data != null) {
            val dm: DisplayMetrics = context.resources.displayMetrics
            val capW = ui.resolution.width.coerceAtMost(1280)
            val capH = ((capW * dm.heightPixels / dm.widthPixels.coerceAtLeast(1)) and 0x7FFE).coerceIn(480, 1440)
            val snap = ui
            val resCode = res.resultCode
            val resData = res.data
            scope.launch {
                val ok = withContext(Dispatchers.IO) {
                    val started = LanVidNative.nativeStartSender(
                        snap.destIp,
                        snap.destPort,
                        capW,
                        capH,
                        proState.fps.toIntOrNull() ?: 60,
                        snap.quality,
                        snap.fecGroup,
                        snap.adaptive,
                        snap.codec.id,
                        (snap.bitrateMbps * 1000).toInt()
                    )
                    if (started) {
                        applyExtraDestinationsToNative(snap.extraVideoDestinations, snap.destIp, snap.destPort)
                    }
                    started
                }
                if (ok) {
                    val svcIntent = Intent(context, ScreenCaptureService::class.java).apply {
                        action = ScreenCaptureService.ACTION_START
                        putExtra(ScreenCaptureService.EXTRA_RESULT_CODE, resCode)
                        putExtra(ScreenCaptureService.EXTRA_RESULT_DATA, resData)
                        putExtra(ScreenCaptureService.EXTRA_WIDTH, capW)
                        putExtra(ScreenCaptureService.EXTRA_HEIGHT, capH)
                        putExtra(ScreenCaptureService.EXTRA_DPI, dm.densityDpi)
                        putExtra(ScreenCaptureService.EXTRA_AUDIO_MODE, snap.audioSource.id)
                    }
                    context.startForegroundService(svcIntent)
                    ui = ui.copy(
                        senderActive = true,
                        statusMessage = "Screen cast -> ${snap.destIp}:${snap.destPort}"
                    )
                } else {
                    ui = ui.copy(statusMessage = "Не вдалося запустити трансляцію екрана")
                }
            }
        } else {
            ui = ui.copy(statusMessage = "Screen capture permission denied")
        }
    }

    // Battery level, charging state & real device temperature monitor (offloaded to Dispatchers.IO)
    LaunchedEffect(Unit) {
        while (isActive) {
            val (nextBat, nextTemp) = withContext(Dispatchers.IO) {
                val bat = context.getSystemService(BatteryManager::class.java)
                    ?.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY) ?: -1
                val batIntent = runCatching {
                    context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
                }.getOrNull()
                val tenthsC = batIntent?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 340) ?: 340
                val tempC = if (tenthsC > 0) (tenthsC / 10).coerceIn(0, 100) else 34
                val batStatus = batIntent?.getIntExtra(BatteryManager.EXTRA_STATUS, -1) ?: -1
                val isCharging = batStatus == BatteryManager.BATTERY_STATUS_CHARGING ||
                    batStatus == BatteryManager.BATTERY_STATUS_FULL
                if (bat in 0..100) {
                    LanVidNative.nativeUllcTxSetBatteryStatus(bat, isCharging)
                }
                bat to tempC
            }
            if (battery != nextBat) battery = nextBat
            if (batteryTempC != nextTemp) batteryTempC = nextTemp
            delay(10_000)
        }
    }

    // 500 ms telemetry loop: completely dormant (0 JNI calls, 0 recompositions) while idle in Standby
    LaunchedEffect(Unit) {
        var liveStartMs = 0L
        var wasLive = false
        var noFramesWarned = false
        while (isActive) {
            delay(500)
            val liveNow = ui.isLive
            if (!liveNow && !wasLive) continue

            val modeSnap = ui.mode
            val codecSnap = ui.codec
            val ullcRunningSnap = ullcLiveState.running
            val needSenderStats = liveNow && modeSnap == BroadcastMode.SENDER && (codecSnap != VideoCodecOption.ULLC || !ullcRunningSnap)
            val needReceiverStats = liveNow && modeSnap == BroadcastMode.RECEIVER

            val (txS, rxS) = if (needSenderStats || needReceiverStats) {
                withContext(Dispatchers.IO) {
                    val s = if (needSenderStats) LanVidNative.senderStats() else txStats
                    val r = if (needReceiverStats) LanVidNative.receiverStats() else rxStats
                    s to r
                }
            } else {
                txStats to rxStats
            }
            if (needSenderStats && txStats != txS) txStats = txS
            if (needReceiverStats && rxStats != rxS) rxStats = rxS

            if (liveNow && !wasLive) {
                liveStartMs = System.currentTimeMillis()
                traffic = TrafficState(live = true)
                noFramesWarned = false
            } else if (!liveNow && wasLive) {
                traffic = traffic.copy(live = false, instantMbps = 0.0)
                wasLive = false
                continue
            }
            wasLive = liveNow

            if (liveNow && modeSnap == BroadcastMode.SENDER && ui.senderActive && !noFramesWarned &&
                codecSnap != VideoCodecOption.ULLC && !ullcRunningSnap &&
                txS.running && txS.framesSent == 0L && System.currentTimeMillis() - liveStartMs > 4000L
            ) {
                noFramesWarned = true
                ui = ui.copy(statusMessage = "Кадри не надсилаються: енкодер не видає відео. Спробуйте інший кодек або роздільність")
            }
            if (liveNow) {
                val instMbps = when {
                    modeSnap == BroadcastMode.SENDER && codecSnap == VideoCodecOption.ULLC && ullcRunningSnap ->
                        ullcLiveState.instMbps
                    modeSnap == BroadcastMode.SENDER -> txS.mbps
                    else -> rxS.mbps
                }
                traffic = traffic.copy(
                    live = true,
                    elapsedSec = ((System.currentTimeMillis() - liveStartMs) / 1000L).coerceAtLeast(0L),
                    instantMbps = instMbps,
                    peakMbps = maxOf(traffic.peakMbps, instMbps),
                    totalBytes = traffic.totalBytes + (instMbps * 1_000_000.0 / 8.0) * 0.5
                )
            }
        }
    }

    fun ensureIntercomActive(): Boolean {
        if (proState.intercomActive) return true
        if (ui.isIntercomSplit && ui.intercomIp.isNotBlank()) {
            proState = proState.copy(intercomActive = true)
            val hasMicPerm = context.checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
            postTouchToast(if (hasMicPerm) "Інтерком → ${ui.effectiveIntercomIp}:${ui.effectiveIntercomPort}" else "Інтерком: лише прослуховування")
            return true
        }
        var targetIp = ui.destIp
        var targetPort = ui.destPort
        var targetTallyPort = ui.destTallyPort
        var targetName = ui.destName
        if (targetIp.isBlank()) {
            val dedicatedIc = intercomPeers.firstOrNull { it.isIntercomPeer }
            if (dedicatedIc != null) {
                val nextUi = ui.copy(
                    useSeparateIntercom = true,
                    intercomIp = dedicatedIc.ip,
                    intercomPort = dedicatedIc.port,
                    intercomName = dedicatedIc.name
                )
                ui = nextUi
                saveRoutingPrefs(nextUi)
                proState = proState.copy(intercomActive = true)
                postTouchToast("Інтерком → ${dedicatedIc.name}")
                return true
            }
            val auto = videoPeers.firstOrNull()
            if (auto != null) {
                targetIp = auto.ip
                targetPort = auto.port
                targetTallyPort = if (auto.tallyPort > 0) auto.tallyPort else 5022
                targetName = auto.name
            } else {
                selectedTool = HudTool.NETWORK
                discovery.refreshNow()
                ui = ui.copy(statusMessage = "Приймач інтеркому не знайдено — вкажіть IP або відкрийте LanVid на ПК")
                return false
            }
        }
        if (targetIp != ui.destIp || targetPort != ui.destPort || targetName != ui.destName) {
            ui = ui.copy(destIp = targetIp, destPort = targetPort, destTallyPort = targetTallyPort, destName = targetName)
            saveTargetPc(targetIp, targetPort, targetTallyPort, targetName)
        }
        proState = proState.copy(intercomActive = true)
        val hasMicPerm = context.checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
        postTouchToast(if (hasMicPerm) "Інтерком увімкнено" else "Інтерком: лише прослуховування")
        return true
    }

    fun toggleIntercom() {
        if (proState.intercomActive) {
            proState = proState.copy(
                intercomActive = false,
                intercomDeskConfirmed = false,
                pttHeld = false,
                latchTalk = false,
                chimeActive = false,
                assignedGroupId = 0,
                intercomGroups = emptyList()
            )
            scope.launch(Dispatchers.IO) {
                LanVidNative.nativeIntercomSetState(false, true, 0f, 0f)
            }
            postTouchToast("Інтерком вимкнено")
        } else {
            ensureIntercomActive()
        }
    }

    fun stopVideoStream() {
        cameraStreamer.setStreamingEnabled(false)
        cameraStreamer.ullcLiveTxActive = false
        ullcControlledByUi = false
        ui = ui.copy(senderActive = false)
        scope.launch(Dispatchers.IO) {
            micStreamer.stop()
            if (ScreenCaptureService.isRunning) {
                context.stopService(Intent(context, ScreenCaptureService::class.java))
            }
            LanVidNative.nativeUllcTxStop()
            LanVidNative.nativeStopSender()
        }
    }

    fun stopAll() {
        cameraStreamer.setStreamingEnabled(false)
        cameraStreamer.ullcLiveTxActive = false
        ullcControlledByUi = false
        ui = ui.copy(senderActive = false, receiverActive = false)
        proState = proState.copy(intercomActive = false, pttHeld = false, latchTalk = false)
        scope.launch(Dispatchers.IO) {
            micStreamer.stop()
            if (ScreenCaptureService.isRunning) {
                context.stopService(Intent(context, ScreenCaptureService::class.java))
            }
            LanVidNative.nativeUllcTxStop()
            LanVidNative.nativeStopSender()
            LanVidNative.nativeStopReceiver()
            LanVidNative.nativeTallyDisconnect()
            LanVidNative.nativeIntercomDisconnect()
        }
    }

    fun toggleLive(overridePeer: LanPeer? = null) {
        if (isTogglingLive) return
        if (ui.mode == BroadcastMode.SENDER) {
            if (!ui.senderActive) {
                // Auto-resolve best discovered VIDEO receiver if none selected yet (never Intercom/Audio!)
                var targetIp = overridePeer?.ip ?: ui.destIp
                var targetPort = overridePeer?.port ?: ui.destPort
                var targetTallyPort = overridePeer?.tallyPort?.takeIf { it > 0 } ?: ui.destTallyPort
                var targetName = overridePeer?.name ?: ui.destName
                if (targetIp.isBlank()) {
                    val auto = videoPeers.firstOrNull { it.role.equals("video", ignoreCase = true) }
                        ?: videoPeers.firstOrNull()
                    if (auto != null) {
                        targetIp = auto.ip
                        targetPort = auto.port
                        targetTallyPort = if (auto.tallyPort > 0) auto.tallyPort else 5022
                        targetName = auto.name
                    } else {
                        selectedTool = HudTool.NETWORK
                        discovery.refreshNow()
                        ui = ui.copy(statusMessage = "ПК не знайдено — відкрийте OBS або LanVid Video на ПК у тій же Wi-Fi мережі")
                        return
                    }
                }
                if (targetIp != ui.destIp || targetPort != ui.destPort || targetName != ui.destName || targetTallyPort != ui.destTallyPort) {
                    ui = ui.copy(destIp = targetIp, destPort = targetPort, destTallyPort = targetTallyPort, destName = targetName)
                }
                saveTargetPc(targetIp, targetPort, targetTallyPort, targetName)

                if (ui.source == CaptureSource.SCREEN) {
                    val mpm = context.getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
                    projectionLauncher.launch(mpm.createScreenCaptureIntent())
                } else {
                    isTogglingLive = true
                    val encW = if (ui.codec == VideoCodecOption.ULLC) {
                        if (ui.resolution == ResolutionPreset.HD_720) 1280 else 1920
                    } else {
                        cameraStreamer.outputWidth.takeIf { it > 0 } ?: ui.resolution.width
                    }
                    val encH = if (ui.codec == VideoCodecOption.ULLC) {
                        if (ui.resolution == ResolutionPreset.HD_720) 720 else 1080
                    } else {
                        cameraStreamer.outputHeight.takeIf { it > 0 } ?: ui.resolution.height
                    }
                    val snap = ui
                    scope.launch {
                        if (snap.codec == VideoCodecOption.ULLC) {
                            val ullcPort = if (targetPort in 51220..51235) targetPort else (51220 + (ullcStreamId and 0xFFFF) % 16)
                            val launchFps = (proState.fps.toIntOrNull() ?: 60).coerceIn(15, 60)
                            val ok = withContext(Dispatchers.IO) {
                                LanVidNative.nativeUllcTxSetTargetFps(launchFps)
                                val uOk = LanVidNative.nativeUllcTxStartEx(
                                    dstIp = targetIp,
                                    dstPort = ullcPort,
                                    streamId = ullcStreamId,
                                    width = encW,
                                    height = encH,
                                    onAirKbps = snap.ullcProfile.onAirKbps,
                                    previewKbps = snap.ullcProfile.previewKbps,
                                    autoTallyBitrate = snap.ullcProfile.autoTally,
                                    initialTallyOnAir = true,
                                    enableWarmStandby = false
                                )
                                if (uOk && snap.audioSource == AudioSourceOption.MIC &&
                                    context.checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) {
                                    val audPort = if (targetPort in 51220..51235) 5006 else targetPort
                                    if (LanVidNative.nativeStartSender(targetIp, audPort, encW, encH, launchFps, 80, 0, false, VideoCodecOption.ULLC.id, 128)) {
                                        micStreamer.start(null)
                                    }
                                }
                                uOk
                            }
                            if (ok) {
                                ullcControlledByUi = true
                                cameraStreamer.ullcLiveTxActive = true
                                cameraStreamer.setStreamingEnabled(false)
                                ui = ui.copy(
                                    senderActive = true,
                                    statusMessage = "ULLC → $targetIp:$ullcPort (${encW}×${encH}@$launchFps)"
                                )
                            } else {
                                ui = ui.copy(statusMessage = "Не вдалося запустити ULLC v12.2 на $targetIp:$ullcPort")
                            }
                            isTogglingLive = false
                        } else {
                            val ok = withContext(Dispatchers.IO) {
                                val launchFps = proState.fps.toIntOrNull() ?: 60
                                val rawKbps = (snap.bitrateMbps * 1000).toInt()
                                val effKbps = if (snap.codec == VideoCodecOption.H265) {
                                    computeScaledHevcBitrateKbps(encW, encH, launchFps, rawKbps, snap.pipelineProfile.id)
                                } else rawKbps
                                LanVidNative.nativeSetPipelineProfile(snap.pipelineProfile.id)
                                val started = LanVidNative.nativeStartSender(
                                    targetIp,
                                    targetPort,
                                    encW,
                                    encH,
                                    launchFps,
                                    snap.quality,
                                    snap.fecGroup,
                                    snap.adaptive,
                                    snap.codec.id,
                                    effKbps
                                )
                                if (started) {
                                    applyExtraDestinationsToNative(snap.extraVideoDestinations, targetIp, targetPort)
                                }
                                started
                            }
                            if (ok) {
                                cameraStreamer.setStreamingEnabled(true)
                                if (snap.audioSource == AudioSourceOption.MIC) {
                                    withContext(Dispatchers.IO) { micStreamer.start(null) }
                                }
                                val extraSuffix = if (snap.activeVideoReceiverCount > 1) " (+${snap.activeVideoReceiverCount - 1})" else ""
                                val lbl = if (targetName.isNotBlank()) "$targetName ($targetIp:$targetPort)$extraSuffix" else "$targetIp:$targetPort$extraSuffix"
                                ui = ui.copy(
                                    senderActive = true,
                                    statusMessage = "В ЕФІРІ → $lbl · ${encW}×${encH}"
                                )
                            } else {
                                ui = ui.copy(statusMessage = "Не вдалося запустити передачу на $targetIp:$targetPort")
                            }
                            isTogglingLive = false
                        }
                    }
                }
            } else {
                stopVideoStream()
                ui = ui.copy(statusMessage = if (proState.intercomActive) "Відео зупинено • Інтерком активний" else "Ефір зупинено")
            }
        } else {
            if (!ui.receiverActive) {
                isTogglingLive = true
                val snap = ui
                scope.launch {
                    val ok = withContext(Dispatchers.IO) {
                        val started = LanVidNative.nativeStartReceiver(snap.listenPort, snap.audioLatencyMs.toDouble(), Build.MODEL)
                        if (started) {
                            LanVidNative.nativeSetVolume(snap.volume)
                            LanVidNative.nativeSetAudioLatencyMs(snap.audioLatencyMs)
                        }
                        started
                    }
                    ui = if (ok) {
                        ui.copy(
                            receiverActive = true,
                            statusMessage = "Listening on UDP :${snap.listenPort} (AAudio + Discovery)"
                        )
                    } else {
                        ui.copy(statusMessage = "Failed to bind UDP :${snap.listenPort}")
                    }
                    isTogglingLive = false
                }
            } else {
                stopAll()
                ui = ui.copy(statusMessage = "Receiver stopped")
            }
        }
    }

    val tally = when {
        ui.mode == BroadcastMode.SENDER && ui.codec == VideoCodecOption.ULLC && ullcLiveState.running -> {
            if (ullcLiveState.tallyOnAir != 0 || proState.tally == TallyStatus.PROGRAM) TallyVisual.PROGRAM
            else TallyVisual.PREVIEW
        }
        ui.mode == BroadcastMode.SENDER && (ui.senderActive || proState.intercomActive) -> when (proState.tally) {
            TallyStatus.PROGRAM -> TallyVisual.PROGRAM
            TallyStatus.PREVIEW -> TallyVisual.PREVIEW
            TallyStatus.STANDBY -> TallyVisual.OFF
        }
        ui.receiverActive -> TallyVisual.PREVIEW
        else -> TallyVisual.OFF
    }

    val safeInsets = WindowInsets.safeDrawing.union(WindowInsets.displayCutout)

    Box(
        Modifier
            .fillMaxSize()
            .background(Bm.bg)
    ) {
        // 1. Full-bleed aspect-ratio-preserving live preview (TextureView with Crop/Fit matrix in Camera mode)
        if (ui.mode == BroadcastMode.RECEIVER) {
            AndroidView(
                factory = { ctx ->
                    SurfaceView(ctx).apply {
                        holder.addCallback(object : SurfaceHolder.Callback {
                            override fun surfaceCreated(h: SurfaceHolder) {
                                LanVidNative.nativeSetReceiverSurface(h.surface)
                            }
                            override fun surfaceChanged(h: SurfaceHolder, f: Int, w: Int, ht: Int) {
                                LanVidNative.nativeSetReceiverSurface(h.surface)
                            }
                            override fun surfaceDestroyed(h: SurfaceHolder) {
                                LanVidNative.nativeSetReceiverSurface(null)
                            }
                        })
                    }
                },
                modifier = Modifier.fillMaxSize()
            )
        } else if (ui.source != CaptureSource.SCREEN) {
            AndroidView(
                factory = { ctx ->
                    TextureView(ctx).apply {
                        cameraTextureView = this
                        surfaceTextureListener = object : TextureView.SurfaceTextureListener {
                            override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
                                viewW = w
                                viewH = h
                                cameraSurfaceTexture = st
                                st.setDefaultBufferSize(camBufW, camBufH)
                                cameraPreviewSurface?.release()
                                cameraPreviewSurface = Surface(st).also {
                                    cameraStreamer.attachPreviewSurface(it, st)
                                }
                            }

                            override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) {
                                viewW = w
                                viewH = h
                            }

                            override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                                val oldSurface = cameraPreviewSurface
                                cameraPreviewSurface = null
                                cameraSurfaceTexture = null
                                cameraStreamer.attachPreviewSurface(null)
                                if (!cameraStreamer.ullcLiveTxActive) {
                                    cameraStreamer.stop {
                                        runCatching { oldSurface?.release() }
                                        runCatching { st.release() }
                                    }
                                    return false
                                }
                                return false
                            }

                            override fun onSurfaceTextureUpdated(st: SurfaceTexture) = Unit
                        }
                    }
                },
                modifier = Modifier.fillMaxSize()
            )
        } else {
            Box(Modifier.fillMaxSize().background(Color(0xFF0A0A0A)), contentAlignment = Alignment.Center) {
                Column(horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("SCREEN CAPTURE MODE", style = Bm.mono(16.sp, FontWeight.Bold), color = Bm.accent)
                    Text(
                        if (ui.senderActive) "Streaming MediaProjection -> ${ui.destIp}:${ui.destPort}"
                        else "Press GO LIVE to share Android screen",
                        style = Bm.mono(11.sp),
                        color = Bm.dim
                    )
                }
            }
        }

        val anyOverlayOpen = showManualDeck || showEncoderDrawer || selectedTool != null || ullcCardExpanded || badgeTooltipOpen
        val viewfinderTouchEnabled = ui.mode == BroadcastMode.SENDER &&
            ui.source != CaptureSource.SCREEN &&
            !touchLocked &&
            !anyOverlayOpen

        // 1.5. Persistent Interactive Camera Viewfinder Touch Layer (active BOTH with HUD visible AND when HUD is hidden,
        //      and strictly disabled whenever Touch Lock or ANY settings/drawer/popover window is open!).
        //      Unified single-node gesture state machine: 0 ms single-tap focus, double-tap auto reset,
        //      450 ms hold AE/AF lock, 1-finger vertical EV / horizontal MF, and 2-finger pinch zoom.
        val currentProRef by rememberUpdatedState(proState)
        val currentUiRef by rememberUpdatedState(ui)
        val currentUllcRunningRef by rememberUpdatedState(ullcLiveState.running)
        Box(
            Modifier
                .fillMaxSize()
                .pointerInput(viewfinderTouchEnabled) {
                    if (!viewfinderTouchEnabled) return@pointerInput
                    val slop = viewConfiguration.touchSlop.coerceAtLeast(14f)
                    val doubleTapDistPx = 56.dp.toPx()
                    var lastTapUpMs = 0L
                    var lastTapPos = Offset.Zero

                    awaitEachGesture {
                        val down = awaitFirstDown(requireUnconsumed = true)
                        val downPos = down.position
                        var gestureMode = 0 // 0=undecided tap, 1=vertical EV, 2=horizontal MF, 3=pinch, 4=long-pressed
                        var accumX = 0f
                        var accumY = 0f
                        var startEv = currentProRef.exposureEv
                        var startFocus = currentProRef.focusDist
                        var pinchedZoom: Float? = null

                        val longPressJob = scope.launch {
                            delay(450L)
                            if (gestureMode == 0) {
                                gestureMode = 4
                                val nx = (downPos.x / size.width.coerceAtLeast(1)).coerceIn(0.05f, 0.95f)
                                val ny = (downPos.y / size.height.coerceAtLeast(1)).coerceIn(0.05f, 0.95f)
                                reticleNorm = Offset(nx, ny)
                                proState = currentProRef.copy(aeAfLocked = true)
                                cameraStreamer.focusAndMeterAt(nx, ny, lockAfter = true)
                                postTouchToast("AE / AF заблоковано")
                            }
                        }

                        try {
                            do {
                                val event = awaitPointerEvent()
                                if (event.changes.any { it.isConsumed }) {
                                    gestureMode = -1
                                    break
                                }
                                val pressed = event.changes.filter { it.pressed }
                                if (pressed.size >= 2) {
                                    if (gestureMode == 0) longPressJob.cancel()
                                    gestureMode = 3
                                    val zoomDelta = event.calculateZoom()
                                    if (abs(zoomDelta - 1f) > 0.004f) {
                                        val isBack = (currentUiRef.source == CaptureSource.BACK_CAM)
                                        val minZ = if (isBack) minOf(0.5f, cameraStreamer.minZoomRatio) else 1.0f
                                        val nextZ = (currentProRef.zoomRatio * zoomDelta).coerceIn(minZ, cameraStreamer.maxZoomRatio)
                                        pinchedZoom = nextZ
                                        proState = currentProRef.copy(
                                            zoomRatio = nextZ,
                                            lens = when {
                                                !isBack -> "Front"
                                                nextZ < 0.85f -> "0.5x"
                                                nextZ >= 4.2f -> "5x"
                                                nextZ >= 1.85f -> "2x"
                                                else -> "1x"
                                            }
                                        )
                                        cameraStreamer.setZoomRatio(nextZ)
                                        postTouchToast("Зум ${"%.1f".format(nextZ)}×")
                                        event.changes.forEach { it.consume() }
                                    }
                                } else if (pressed.size == 1 && gestureMode != 3 && gestureMode != 4) {
                                    val ch = pressed.first()
                                    val dx = ch.position.x - ch.previousPosition.x
                                    val dy = ch.position.y - ch.previousPosition.y
                                    accumX += dx
                                    accumY += dy
                                    if (gestureMode == 0 && (abs(accumX) > slop || abs(accumY) > slop)) {
                                        longPressJob.cancel()
                                        gestureMode = if (abs(accumY) >= abs(accumX)) 1 else 2
                                        startEv = currentProRef.exposureEv
                                        startFocus = currentProRef.focusDist
                                    }
                                    if (gestureMode == 1) {
                                        val nextEv = (startEv - (accumY / (size.height.coerceAtLeast(300) * 0.45f)) * 3f).coerceIn(-3f, 3f)
                                        if (abs(nextEv - currentProRef.exposureEv) >= 0.02f) {
                                            proState = currentProRef.copy(exposureEv = nextEv, shutterLocked = false, isoLocked = false)
                                            cameraStreamer.setExposureCompensationEv(nextEv)
                                            postTouchToast("Експозиція %+.1f EV".format(nextEv))
                                        }
                                        ch.consume()
                                    } else if (gestureMode == 2) {
                                        val nextF = (startFocus + accumX / (size.width.coerceAtLeast(300) * 0.65f)).coerceIn(0f, 1f)
                                        if (abs(nextF - currentProRef.focusDist) >= 0.005f) {
                                            proState = currentProRef.copy(focusDist = nextF, focusLocked = true)
                                            cameraStreamer.setManualFocusNormalized(nextF)
                                            postTouchToast("Фокус MF ${(nextF * 100).toInt()}%")
                                        }
                                        ch.consume()
                                    }
                                }
                            } while (event.changes.any { it.pressed })
                        } finally {
                            longPressJob.cancel()
                        }

                        val finalZ = pinchedZoom
                        if (gestureMode == 3 && finalZ != null) {
                            val isBack = (currentUiRef.source == CaptureSource.BACK_CAM)
                            if (isBack && cameraStreamer.needsSessionReopenForZoom(finalZ)) {
                                cameraHealEpoch++
                            } else if (isBack && currentUllcRunningRef) {
                                scope.launch(Dispatchers.IO) {
                                    LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                }
                            }
                        } else if (gestureMode == 0) {
                            val nowMs = android.os.SystemClock.uptimeMillis()
                            val isDouble = (nowMs - lastTapUpMs <= 280L) &&
                                ((downPos - lastTapPos).getDistance() <= doubleTapDistPx)
                            if (isDouble) {
                                lastTapUpMs = 0L
                                reticleNorm = Offset(0.5f, 0.5f)
                                val cur = currentProRef
                                proState = cur.copy(
                                    aeAfLocked = false,
                                    exposureEv = 0f,
                                    focusLocked = false,
                                    isoLocked = false,
                                    shutterLocked = false,
                                    wbLocked = false
                                )
                                cameraStreamer.resetAutoFocusAndExposure()
                                cameraStreamer.applyManualControls(
                                    manualExposure = false,
                                    iso = cur.iso,
                                    shutterAngleDeg = cur.shutterAngleDeg,
                                    fps = cur.fps.toIntOrNull() ?: 60,
                                    manualWb = false,
                                    wbKelvin = cur.wbKelvin,
                                    manualFocus = false,
                                    focusNormalized = 0.5f
                                )
                                postTouchToast("AF / AE Авто · 0.0 EV")
                            } else {
                                lastTapUpMs = nowMs
                                lastTapPos = downPos
                                val nx = (downPos.x / size.width.coerceAtLeast(1)).coerceIn(0.05f, 0.95f)
                                val ny = (downPos.y / size.height.coerceAtLeast(1)).coerceIn(0.05f, 0.95f)
                                reticleNorm = Offset(nx, ny)
                                proState = currentProRef.copy(aeAfLocked = false, exposureEv = 0f, focusLocked = false)
                                cameraStreamer.focusAndMeterAt(nx, ny, lockAfter = false)
                                postTouchToast("Фокус і експозиція")
                            }
                        }
                    }
                }
        ) {
            // Animated Touch Focus & Exposure Reticle (visible in both normal HUD and clean feed)
            reticleNorm?.let { pt ->
                val tint = if (proState.aeAfLocked) Studio.amber else Studio.yellow
                Canvas(Modifier.fillMaxSize()) {
                    val px = pt.x * size.width
                    val py = pt.y * size.height
                    val boxSz = 64.dp.toPx()
                    drawRoundRect(
                        color = tint,
                        topLeft = Offset(px - boxSz / 2f, py - boxSz / 2f),
                        size = Size(boxSz, boxSz),
                        cornerRadius = CornerRadius(8.dp.toPx(), 8.dp.toPx()),
                        style = Stroke(width = 2.dp.toPx())
                    )
                    val barX = if (pt.x > 0.75f) px - boxSz * 0.8f else px + boxSz * 0.8f
                    val barH = 72.dp.toPx()
                    drawLine(Color.White.copy(alpha = 0.35f), Offset(barX, py - barH / 2f), Offset(barX, py + barH / 2f), strokeWidth = 2.5.dp.toPx())
                    val evNorm = ((proState.exposureEv + 3f) / 6f).coerceIn(0f, 1f)
                    val dotY = (py + barH / 2f) - evNorm * barH
                    drawCircle(tint, radius = 5.dp.toPx(), center = Offset(barX, dotY))
                }
            }
        }

        // 2. Operator-only frame guides overlay (rule of thirds + 90% broadcast safe area)
        if (!hudHidden && ui.frameGuides) {
            FrameGuidesOverlay(Modifier.fillMaxSize())
        }

        // 3. Broadcast Tally outer border
        TallyBorder(tally)

        // 4. Unified non-overlapping HUD Overlay (respects DisplayCutout + status/navigation bars)
        if (touchLocked) {
            // Gate M9: Operator Touch Lock — blocks accidental lens/stop/settings/gesture touches
            // while keeping Tally border and compact status pill visible; hold ~1 s to unlock.
            var holdUnlocking by remember { mutableStateOf(false) }
            Box(
                Modifier
                    .fillMaxSize()
                    .pointerInput(Unit) {
                        // Absorb all stray touches across the entire viewfinder
                        awaitEachGesture {
                            awaitFirstDown(requireUnconsumed = false)
                            do {
                                val ev = awaitPointerEvent()
                                ev.changes.forEach { it.consume() }
                            } while (ev.changes.any { it.pressed })
                        }
                    }
                    .windowInsetsPadding(safeInsets)
                    .padding(12.dp)
            ) {
                val dotCol = when (proState.tally) {
                    TallyStatus.PROGRAM -> Studio.red
                    TallyStatus.PREVIEW -> Studio.green
                    TallyStatus.STANDBY -> Studio.text3
                }
                val tallyLbl = when (proState.tally) {
                    TallyStatus.PROGRAM -> "ON AIR"
                    TallyStatus.PREVIEW -> "PREVIEW"
                    TallyStatus.STANDBY -> "STANDBY"
                }
                val batTxt = if (battery in 0..100) " · $battery%" else ""
                StudioStatusPill(
                    dotColor = dotCol,
                    title = "${proState.badgeDisplayText} · $tallyLbl",
                    detail = "${proState.resolution}${proState.fps} · ${"%.1f".format(traffic.instantMbps)}M$batTxt",
                    modifier = Modifier.align(Alignment.TopStart)
                )

                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    modifier = Modifier
                        .align(Alignment.BottomCenter)
                        .padding(bottom = 14.dp)
                        .background(
                            if (holdUnlocking) Studio.accent.copy(alpha = 0.85f) else Color.Black.copy(alpha = 0.68f),
                            RoundedCornerShape(999.dp)
                        )
                        .border(
                            1.dp,
                            if (holdUnlocking) Studio.accent else Color.White.copy(alpha = 0.25f),
                            RoundedCornerShape(999.dp)
                        )
                        .pointerInput(Unit) {
                            awaitEachGesture {
                                awaitFirstDown(requireUnconsumed = false)
                                holdUnlocking = true
                                val unlockJob = scope.launch {
                                    delay(950)
                                    touchLocked = false
                                    holdUnlocking = false
                                }
                                try {
                                    do {
                                        val ev = awaitPointerEvent()
                                        ev.changes.forEach { it.consume() }
                                    } while (ev.changes.any { it.pressed })
                                } finally {
                                    unlockJob.cancel()
                                    holdUnlocking = false
                                }
                            }
                        }
                        .padding(horizontal = 16.dp, vertical = 10.dp)
                ) {
                    Text(
                        if (holdUnlocking) "🔓 Розблокування..." else "🔒 Екран заблоковано · Утримуйте 1 с",
                        style = Bm.sans(12.sp, FontWeight.SemiBold),
                        color = Color.White,
                        maxLines = 1
                    )
                }
            }
        } else if (hudHidden) {
            // Clean Camera Image Mode: zero HUD cards/bars, full camera touchscreen gestures stay active below,
            // only transient gesture toast (if touching) and discreet corner button to restore HUD.
            Box(
                Modifier
                    .fillMaxSize()
                    .windowInsetsPadding(safeInsets)
                    .padding(12.dp)
            ) {
                touchToast?.let { toast ->
                    Text(
                        toast,
                        style = Bm.sans(11.5.sp, FontWeight.SemiBold),
                        color = Studio.primaryFg,
                        modifier = Modifier
                            .align(Alignment.TopCenter)
                            .padding(top = 6.dp)
                            .background(Studio.primaryBg, RoundedCornerShape(999.dp))
                            .padding(horizontal = 12.dp, vertical = 5.dp)
                    )
                }
                Surface(
                    onClick = { hudHidden = false },
                    color = Color.Black.copy(alpha = 0.62f),
                    shape = CircleShape,
                    border = BorderStroke(0.85.dp, Color.White.copy(alpha = 0.28f)),
                    modifier = Modifier
                        .align(Alignment.BottomEnd)
                        .heightIn(min = 40.dp)
                ) {
                    Box(
                        Modifier.padding(horizontal = 16.dp, vertical = 10.dp),
                        contentAlignment = Alignment.Center
                    ) {
                        Text(
                            "◉ HUD",
                            style = Bm.mono(12.sp, FontWeight.SemiBold),
                            color = Color.White.copy(alpha = 0.92f)
                        )
                    }
                }
            }
        } else {
            // Modal dismiss scrim behind open drawers/popovers: blocks 100% of drags/pinches from reaching
            // the camera viewfinder (no EV/MF changes!) and dismisses the open window on tap outside.
            if (anyOverlayOpen) {
                Box(
                    Modifier
                        .fillMaxSize()
                        .pointerInput(Unit) {
                            awaitEachGesture {
                                val down = awaitFirstDown(requireUnconsumed = false)
                                down.consume()
                                var moved = false
                                do {
                                    val ev = awaitPointerEvent()
                                    ev.changes.forEach { ch ->
                                        if ((ch.position - down.position).getDistance() > 18f) moved = true
                                        ch.consume()
                                    }
                                } while (ev.changes.any { it.pressed })
                                if (!moved) {
                                    selectedTool = null
                                    showManualDeck = false
                                    showEncoderDrawer = false
                                    ullcCardExpanded = false
                                    badgeTooltipOpen = false
                                }
                            }
                        }
                )
            }

            Column(
                Modifier
                    .fillMaxSize()
                    .windowInsetsPadding(safeInsets)
            ) {
                // 4a. Top Bar (status, tally, timer, bitrate, format, battery, HUD/mode toggle)
                TopHudBar(
                    ui = ui,
                    fpsLabel = proState.fps,
                    tally = tally,
                    traffic = traffic,
                    txStats = txStats,
                    rxStats = rxStats,
                    ullcLiveState = ullcLiveState,
                    battery = battery,
                    onHideHud = {
                        selectedTool = null
                        showManualDeck = false
                        showEncoderDrawer = false
                        ullcCardExpanded = false
                        badgeTooltipOpen = false
                        hudHidden = true
                    },
                    onTouchLock = {
                        selectedTool = null
                        showManualDeck = false
                        showEncoderDrawer = false
                        ullcCardExpanded = false
                        badgeTooltipOpen = false
                        touchLocked = true
                    },
                    onSwitchMode = {
                        stopAll()
                        selectedTool = null
                        showManualDeck = false
                        showEncoderDrawer = false
                        ullcCardExpanded = false
                        badgeTooltipOpen = false
                        ui = ui.copy(mode = if (ui.mode == BroadcastMode.SENDER) BroadcastMode.RECEIVER else BroadcastMode.SENDER)
                    }
                )

                // 4b. Sub-Top Bar (CAM label + MANUAL / ENC drawers) — strictly below TopHudBar
                if (ui.mode == BroadcastMode.SENDER) {
                    ProSubTopBar(
                        state = proState,
                        showManualDeck = showManualDeck,
                        showEncoderDrawer = showEncoderDrawer,
                        onToggleManual = {
                            showManualDeck = !showManualDeck
                            if (showManualDeck) {
                                showEncoderDrawer = false
                                selectedTool = null
                                ullcCardExpanded = false
                                badgeTooltipOpen = false
                            }
                        },
                        onToggleEncoder = {
                            showEncoderDrawer = !showEncoderDrawer
                            if (showEncoderDrawer) {
                                showManualDeck = false
                                selectedTool = null
                                ullcCardExpanded = false
                                badgeTooltipOpen = false
                            }
                        }
                    )
                }

                // 4c. Center HUD Overlay Zone (gestures live on Layer 1.5 below so open drawers NEVER leak touches!)
                Box(
                    Modifier
                        .weight(1f)
                        .fillMaxWidth()
                ) {
                    if (ui.mode == BroadcastMode.SENDER) {
                        CameraNumberBadge(
                            state = proState,
                            showTooltip = badgeTooltipOpen,
                            onTooltipChange = { open ->
                                badgeTooltipOpen = open
                                if (open) {
                                    ullcCardExpanded = false
                                    showManualDeck = false
                                    showEncoderDrawer = false
                                    selectedTool = null
                                }
                            },
                            onOpenNetwork = {
                                badgeTooltipOpen = false
                                selectedTool = HudTool.NETWORK
                            },
                            modifier = Modifier
                                .align(Alignment.TopEnd)
                                .padding(horizontal = 10.dp, vertical = 4.dp)
                        )
                    }

                    // Gate M5.2 Minimalist Rounded ULLC Pill + AE/AF Lock + Touch Gesture Toast
                    Column(
                        Modifier
                            .align(Alignment.TopCenter)
                            .padding(top = 6.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(5.dp)
                    ) {
                        if (ui.mode == BroadcastMode.SENDER && ui.codec == VideoCodecOption.ULLC) {
                            val effectiveTallyStatus = when (tally) {
                                TallyVisual.PROGRAM -> TallyStatus.PROGRAM
                                TallyVisual.PREVIEW -> TallyStatus.PREVIEW
                                TallyVisual.OFF -> TallyStatus.STANDBY
                            }
                            UllcMinimalStatusPill(
                                ullc = ullcLiveState,
                                tally = effectiveTallyStatus,
                                resolutionLabel = ui.resolution.label,
                                fpsLabel = proState.fps,
                                configuredMbps = ui.ullcProfile.onAirMbps,
                                tempC = batteryTempC,
                                expanded = ullcCardExpanded,
                                onExpandedChange = { open ->
                                    ullcCardExpanded = open
                                    if (open) {
                                        badgeTooltipOpen = false
                                        showManualDeck = false
                                        showEncoderDrawer = false
                                        selectedTool = null
                                    }
                                },
                                onSwitchToHevc = {
                                    ullcCardExpanded = false
                                    stopVideoStream()
                                    ui = ui.copy(codec = VideoCodecOption.H265, bitrateMbps = 25.0)
                                    proState = proState.copy(codec = "HEVC", bitrateMbps = 25f)
                                    postTouchToast("Перемкнено на апаратний HEVC")
                                }
                            )
                        }
                        if (proState.aeAfLocked) {
                            StudioPill("🔒 AE / AF LOCK", true) {
                                proState = proState.copy(aeAfLocked = false)
                                reticleNorm = null
                                cameraStreamer.resetAutoFocusAndExposure()
                                postTouchToast("AF / AE розблоковано")
                            }
                        }
                        touchToast?.let { toast ->
                            Text(
                                toast,
                                style = Bm.sans(11.5.sp, FontWeight.SemiBold),
                                color = Studio.primaryFg,
                                modifier = Modifier
                                    .background(Studio.primaryBg, RoundedCornerShape(999.dp))
                                    .padding(horizontal = 12.dp, vertical = 5.dp)
                            )
                        }
                    }

                    // Dismissible status / error banner (positioned strictly above Quick Zoom Strip, zero overlap)
                    ui.statusMessage?.let { msg ->
                        Surface(
                            onClick = { ui = ui.copy(statusMessage = null) },
                            color = Studio.hudSurface,
                            shape = RoundedCornerShape(12.dp),
                            border = BorderStroke(0.75.dp, Studio.borderStrong),
                            modifier = Modifier
                                .align(Alignment.BottomCenter)
                                .padding(start = 12.dp, end = 12.dp, bottom = 52.dp)
                        ) {
                            Text(
                                "$msg   ✕",
                                style = Bm.sans(11.sp, FontWeight.Medium),
                                color = Studio.text,
                                maxLines = 2,
                                overflow = TextOverflow.Ellipsis,
                                modifier = Modifier.padding(horizontal = 12.dp, vertical = 7.dp)
                            )
                        }
                    }

                    // Quick Stabilization & Zoom Strip above bottom dock when no drawer is open
                    if (ui.mode == BroadcastMode.SENDER && !showManualDeck && !showEncoderDrawer && selectedTool == null) {
                        Row(
                            Modifier
                                .align(Alignment.BottomCenter)
                                .fillMaxWidth()
                                .padding(horizontal = 10.dp, vertical = 6.dp),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Box(Modifier.absorbHudTouches()) {
                                StudioPill(proState.stabilizationLevel.shortBadge, proState.stabilizationLevel != StabilizationLevel.OFF) {
                                    val entries = StabilizationLevel.entries
                                    val next = entries[(entries.indexOf(proState.stabilizationLevel) + 1) % entries.size]
                                    proState = proState.copy(stabilizationLevel = next)
                                    cameraStreamer.setStabilization(next) { applied ->
                                        proState = proState.copy(activeStabilization = applied)
                                    }
                                    postTouchToast("Стабілізація: ${next.title}")
                                }
                            }

                            Row(
                                Modifier
                                    .absorbHudTouches()
                                    .background(Studio.hudBar, RoundedCornerShape(999.dp))
                                    .border(0.75.dp, Studio.borderStrong, RoundedCornerShape(999.dp))
                                    .padding(horizontal = 5.dp, vertical = 3.dp),
                                horizontalArrangement = Arrangement.spacedBy(3.dp),
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                listOf("0.5×" to 0.5f, "1×" to 1.0f, "5×" to 5.0f).forEach { (lbl, z) ->
                                    val active = ui.source == CaptureSource.BACK_CAM && abs(proState.zoomRatio - z) < 0.22f
                                    Surface(
                                        onClick = {
                                            val wasFront = (ui.source == CaptureSource.FRONT_CAM)
                                            val reopen = !wasFront && cameraStreamer.needsSessionReopenForZoom(z)
                                            proState = proState.copy(lens = lbl.replace("×", "x"), zoomRatio = z)
                                            cameraStreamer.setZoomRatio(z)
                                            if (wasFront) {
                                                ui = ui.copy(source = CaptureSource.BACK_CAM)
                                            } else if (reopen) {
                                                cameraHealEpoch++
                                            } else if (ullcLiveState.running) {
                                                scope.launch(Dispatchers.IO) {
                                                    LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                                }
                                            }
                                            postTouchToast("Лінза $lbl")
                                        },
                                        color = if (active) Studio.accentSoft else Color.Transparent,
                                        shape = RoundedCornerShape(999.dp),
                                        modifier = Modifier.heightIn(min = 32.dp)
                                    ) {
                                        Box(
                                            Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                                            contentAlignment = Alignment.Center
                                        ) {
                                            Text(
                                                lbl,
                                                style = Bm.mono(11.sp, if (active) FontWeight.Bold else FontWeight.Medium),
                                                color = if (active) Studio.accent else Studio.text2
                                            )
                                        }
                                    }
                                }
                                val frontActive = (ui.source == CaptureSource.FRONT_CAM)
                                Surface(
                                    onClick = {
                                        proState = proState.copy(lens = "Front", zoomRatio = 1.0f)
                                        cameraStreamer.setZoomRatio(1.0f)
                                        if (!frontActive) {
                                            ui = ui.copy(source = CaptureSource.FRONT_CAM)
                                        }
                                        postTouchToast("Фронтальна камера")
                                    },
                                    color = if (frontActive) Studio.accentSoft else Color.Transparent,
                                    shape = RoundedCornerShape(999.dp),
                                    modifier = Modifier.heightIn(min = 32.dp)
                                ) {
                                    Box(
                                        Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                                        contentAlignment = Alignment.Center
                                    ) {
                                        Text(
                                            "Front",
                                            style = Bm.mono(11.sp, if (frontActive) FontWeight.Bold else FontWeight.Medium),
                                            color = if (frontActive) Studio.accent else Studio.text2
                                        )
                                    }
                                }
                            }
                        }
                    }

                    if (ui.mode == BroadcastMode.SENDER && showManualDeck) {
                        ProManualDeckDrawer(
                            state = proState,
                            onClose = { showManualDeck = false },
                            onResetAuto = {
                                val wasFront = (ui.source == CaptureSource.FRONT_CAM)
                                val reopen = !wasFront && cameraStreamer.needsSessionReopenForZoom(1.0f)
                                proState = proState.copy(
                                    lens = "1x",
                                    zoomRatio = 1.0f,
                                    exposureEv = 0f,
                                    aeAfLocked = false,
                                    shutterLocked = false,
                                    isoLocked = false,
                                    wbLocked = false,
                                    focusLocked = false
                                )
                                reticleNorm = null
                                cameraStreamer.setZoomRatio(1.0f)
                                cameraStreamer.resetAutoFocusAndExposure()
                                cameraStreamer.applyManualControls(
                                    manualExposure = false,
                                    iso = 400,
                                    shutterAngleDeg = 180,
                                    fps = proState.fps.toIntOrNull() ?: 60,
                                    manualWb = false,
                                    wbKelvin = 5600,
                                    manualFocus = false,
                                    focusNormalized = 0.5f
                                )
                                if (wasFront) {
                                    ui = ui.copy(source = CaptureSource.BACK_CAM)
                                } else if (reopen) {
                                    cameraHealEpoch++
                                } else if (ullcLiveState.running) {
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                    }
                                }
                                postTouchToast("Камера: Скинуто в Авто (1×)")
                            },
                            onStateChange = { next ->
                                val prev = proState
                                proState = next
                                var nextUi = ui
                                if (next.lens != prev.lens) {
                                    val nextSource = if (next.lens == "Front") CaptureSource.FRONT_CAM else CaptureSource.BACK_CAM
                                    if (ui.source != nextSource) {
                                        nextUi = ui.copy(source = nextSource)
                                        ui = nextUi
                                    } else if (ullcLiveState.running) {
                                        scope.launch(Dispatchers.IO) {
                                            LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                        }
                                    }
                                    pushLocalConfigSync(nextUi, next)
                                }
                                val manualChanged = next.iso != prev.iso ||
                                    next.shutterAngleDeg != prev.shutterAngleDeg ||
                                    next.shutterLocked != prev.shutterLocked ||
                                    next.isoLocked != prev.isoLocked ||
                                    next.wbKelvin != prev.wbKelvin ||
                                    next.wbLocked != prev.wbLocked ||
                                    next.focusDist != prev.focusDist ||
                                    next.focusLocked != prev.focusLocked
                                if (manualChanged) {
                                    cameraStreamer.applyManualControls(
                                        manualExposure = next.isoLocked || next.shutterLocked,
                                        iso = next.iso,
                                        shutterAngleDeg = next.shutterAngleDeg,
                                        fps = next.fps.toIntOrNull() ?: 60,
                                        manualWb = next.wbLocked,
                                        wbKelvin = next.wbKelvin,
                                        manualFocus = next.focusLocked,
                                        focusNormalized = next.focusDist
                                    )
                                }
                            },
                            onStabilizationSelected = { lvl ->
                                proState = proState.copy(stabilizationLevel = lvl)
                                cameraStreamer.setStabilization(lvl) { applied ->
                                    proState = proState.copy(activeStabilization = applied)
                                }
                                postTouchToast("Стабілізація: ${lvl.title}")
                            },
                            onExposureEvChange = { ev ->
                                proState = proState.copy(exposureEv = ev, shutterLocked = false, isoLocked = false)
                                cameraStreamer.setExposureCompensationEv(ev)
                            },
                            onZoomRatioChange = { z ->
                                cameraStreamer.setZoomRatio(z)
                            },
                            onZoomChangeFinished = { z ->
                                val wasFront = (ui.source == CaptureSource.FRONT_CAM)
                                if (!wasFront && cameraStreamer.needsSessionReopenForZoom(z)) {
                                    cameraHealEpoch++
                                } else if (!wasFront && ullcLiveState.running) {
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeUllcTxBumpEpoch(cameraStreamer.currentFxPx, cameraStreamer.currentFyPx)
                                    }
                                }
                            },
                            modifier = Modifier.align(Alignment.CenterStart)
                        )
                    }

                    if (ui.mode == BroadcastMode.SENDER && showEncoderDrawer) {
                        ProEncoderDrawer(
                            state = proState,
                            onClose = { showEncoderDrawer = false },
                            onStateChange = { next ->
                                val prevPro = proState
                                val prevUi = ui
                                val prevFps = proState.fps
                                proState = next
                                if (next.syncedDelayMs != prevPro.syncedDelayMs || next.syncedFixedDelay != prevPro.syncedFixedDelay) {
                                    prefs.edit()
                                        .putInt("playoutDelayMs", next.syncedDelayMs)
                                        .putBoolean("playoutFixedDelay", next.syncedFixedDelay)
                                        .apply()
                                }
                                val nextRes = when (next.resolution) {
                                    "4K UHD" -> ResolutionPreset.UHD_4K
                                    "1080p" -> ResolutionPreset.FHD_1080
                                    else -> ResolutionPreset.HD_720
                                }
                                val nextCodec = when (next.codec) {
                                    "ULLC" -> VideoCodecOption.ULLC
                                    "HEVC", "H.265" -> VideoCodecOption.H265
                                    "H.264" -> VideoCodecOption.H264
                                    else -> VideoCodecOption.DCT
                                }
                                val nextFpsInt = (next.fps.toIntOrNull() ?: 60).coerceIn(15, 60)
                                if (next.fps != prevFps) {
                                    prefs.edit().putString("videoFps", next.fps).apply()
                                }
                                val nextProf = UllcBitrateProfile.fromKbps((next.bitrateMbps * 1000f).toInt(), next.ullcAutoTally)
                                val nextMbps = next.bitrateMbps.toDouble().coerceIn(1.0, 150.0)
                                val nextUi = ui.copy(
                                    resolution = nextRes,
                                    codec = nextCodec,
                                    ullcProfile = nextProf,
                                    bitrateMbps = nextMbps
                                )
                                ui = nextUi
                                pushLocalConfigSync(nextUi, next)
                                if (nextCodec == VideoCodecOption.ULLC) {
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeUllcTxSetTargetFps(nextFpsInt)
                                    }
                                    if (ullcLiveState.running) {
                                        scope.launch(Dispatchers.IO) {
                                            LanVidNative.nativeUllcTxReconfigure(
                                                nextProf.onAirKbps,
                                                nextProf.previewKbps,
                                                nextProf.autoTally,
                                                if (nextRes == ResolutionPreset.HD_720) 1280 else 1920,
                                                if (nextRes == ResolutionPreset.HD_720) 720 else 1080
                                            )
                                        }
                                    } else if (nextUi.senderActive && nextUi.destIp.isNotBlank()) {
                                        val encW = if (nextRes == ResolutionPreset.HD_720) 1280 else 1920
                                        val encH = if (nextRes == ResolutionPreset.HD_720) 720 else 1080
                                        val ullcPort = if (nextUi.destPort in 51220..51235) nextUi.destPort else (51220 + (ullcStreamId and 0xFFFF) % 16)
                                        scope.launch {
                                            val ok = withContext(Dispatchers.IO) {
                                                LanVidNative.nativeSetSenderCodec(VideoCodecOption.ULLC.id)
                                                LanVidNative.nativeUllcTxSetTargetFps(nextFpsInt)
                                                LanVidNative.nativeUllcTxStartEx(
                                                    dstIp = nextUi.destIp.trim(),
                                                    dstPort = ullcPort,
                                                    streamId = ullcStreamId,
                                                    width = encW,
                                                    height = encH,
                                                    onAirKbps = nextProf.onAirKbps,
                                                    previewKbps = nextProf.previewKbps,
                                                    autoTallyBitrate = nextProf.autoTally,
                                                    initialTallyOnAir = true,
                                                    enableWarmStandby = false
                                                )
                                            }
                                            if (ok) {
                                                ullcControlledByUi = true
                                                cameraStreamer.ullcLiveTxActive = true
                                                cameraStreamer.setStreamingEnabled(false)
                                                ui = ui.copy(statusMessage = "ULLC → ${nextUi.destIp.trim()}:$ullcPort (${encW}×${encH}@$nextFpsInt)")
                                            }
                                        }
                                    }
                                } else if (nextUi.senderActive) {
                                    val wasUllc = (prevUi.codec == VideoCodecOption.ULLC || ullcLiveState.running)
                                    val codecChanged = (nextCodec != prevUi.codec)
                                    val fpsChanged = (next.fps != prevFps)
                                    val brChanged = (nextMbps != prevUi.bitrateMbps)
                                    val resChanged = (nextRes != prevUi.resolution)
                                    val fpsVal = next.fps.toIntOrNull() ?: 60
                                    if (wasUllc) {
                                        cameraStreamer.ullcLiveTxActive = false
                                        ullcControlledByUi = false
                                        cameraStreamer.setStreamingEnabled(true)
                                        ui = ui.copy(statusMessage = null)
                                        scope.launch(Dispatchers.IO) {
                                            LanVidNative.nativeUllcTxStop()
                                            if (nextUi.destIp.isNotBlank()) {
                                                val encW = cameraStreamer.outputWidth.takeIf { it > 0 } ?: nextRes.width
                                                val encH = cameraStreamer.outputHeight.takeIf { it > 0 } ?: nextRes.height
                                                val vPort = if (nextUi.destPort in 51220..51235) 5006 else nextUi.destPort
                                                val rawKbps = (nextMbps * 1000).toInt()
                                                val effKbps = if (nextCodec == VideoCodecOption.H265) {
                                                    computeScaledHevcBitrateKbps(encW, encH, fpsVal, rawKbps, nextUi.pipelineProfile.id)
                                                } else rawKbps
                                                LanVidNative.nativeSetPipelineProfile(nextUi.pipelineProfile.id)
                                                LanVidNative.nativeStartSender(
                                                    nextUi.destIp.trim(), vPort, encW, encH,
                                                    fpsVal, nextUi.quality, nextUi.fecGroup, nextUi.adaptive,
                                                    nextCodec.id, effKbps
                                                )
                                                applyExtraDestinationsToNative(nextUi.extraVideoDestinations, nextUi.destIp, vPort)
                                            }
                                        }
                                    } else if (codecChanged || fpsChanged || brChanged || resChanged) {
                                        scope.launch(Dispatchers.IO) {
                                            if (codecChanged) LanVidNative.nativeSetSenderCodec(nextCodec.id)
                                            if (fpsChanged) LanVidNative.nativeSetSenderFps(fpsVal)
                                            if (brChanged) LanVidNative.nativeSetSenderBitrateKbps((nextMbps * 1000).toInt())
                                            if (codecChanged || fpsChanged || resChanged) LanVidNative.nativeForceKeyframe()
                                        }
                                    }
                                }
                            },
                            modifier = Modifier.align(Alignment.CenterEnd)
                        )
                    }

                    selectedTool?.let { tool ->
                        ToolPanel(
                            tool = tool,
                            ui = ui,
                            proState = proState,
                            appVersion = appVersion,
                            simdInfo = simdInfo,
                            txStats = txStats,
                            rxStats = rxStats,
                            ullcLiveState = ullcLiveState,
                            videoPeers = videoPeers,
                            intercomPeers = intercomPeers,
                            scanning = scanning,
                            onScanLan = { discovery.refreshNow() },
                            onClose = { selectedTool = null },
                            onSelectPeerAndGoLive = { peer ->
                                userManuallyPickedIp = true
                                selectedTool = null
                                toggleLive(overridePeer = peer)
                            },
                            onToggleExtraVideoDest = { key ->
                                val nextList = if (ui.extraVideoDestinations.contains(key)) {
                                    ui.extraVideoDestinations.filter { it != key }
                                } else {
                                    (ui.extraVideoDestinations + key).distinct().take(7)
                                }
                                val nextUi = ui.copy(extraVideoDestinations = nextList)
                                ui = nextUi
                                saveRoutingPrefs(nextUi)
                                postTouchToast(
                                    if (nextList.contains(key)) "Додано відео → $key" else "Прибрано відео: $key"
                                )
                            },
                            onSelectIntercomPeer = { peer ->
                                val nextUi = if (peer == null) {
                                    ui.copy(useSeparateIntercom = false)
                                } else {
                                    ui.copy(
                                        useSeparateIntercom = true,
                                        intercomIp = peer.ip,
                                        intercomPort = peer.port,
                                        intercomName = peer.name
                                    )
                                }
                                ui = nextUi
                                saveRoutingPrefs(nextUi)
                                postTouchToast(
                                    if (peer == null) "Інтерком: як у відео-студії"
                                    else "Інтерком → ${peer.name} (:${peer.port})"
                                )
                            },
                            onProStateChange = { next ->
                                val prevFps = proState.fps
                                proState = next
                                if (next.fps != prevFps) {
                                    val fpsVal = (next.fps.toIntOrNull() ?: 60).coerceIn(15, 60)
                                    prefs.edit().putString("videoFps", next.fps).apply()
                                    pushLocalConfigSync(ui, next)
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeUllcTxSetTargetFps(fpsVal)
                                        if (ui.senderActive && ui.codec != VideoCodecOption.ULLC) {
                                            LanVidNative.nativeSetSenderFps(fpsVal)
                                            LanVidNative.nativeForceKeyframe()
                                        }
                                    }
                                } else {
                                    applyIntercomVoiceConfig(next)
                                }
                            },
                            onUpdate = { next ->
                                val prevUi = ui
                                val endpointChanged = (next.destIp.trim() != prevUi.destIp.trim() || next.destPort != prevUi.destPort)
                                if (endpointChanged || next.destTallyPort != prevUi.destTallyPort ||
                                    next.extraVideoDestinations != prevUi.extraVideoDestinations ||
                                    next.useSeparateIntercom != prevUi.useSeparateIntercom ||
                                    next.intercomIp != prevUi.intercomIp || next.intercomPort != prevUi.intercomPort) {
                                    userManuallyPickedIp = true
                                    saveRoutingPrefs(next)
                                }
                                ui = next
                                if (next.imageProfile != prevUi.imageProfile) {
                                    cameraStreamer.setImageProfile(next.imageProfile.id)
                                }
                                if (next.gimbalMode != prevUi.gimbalMode) {
                                    cameraStreamer.setGimbalMode(next.gimbalMode)
                                    context.getSharedPreferences("lanvid_arch03", Context.MODE_PRIVATE)
                                        .edit().putBoolean("gimbal_mode", next.gimbalMode).apply()
                                }
                                if (next.pipelineProfile != prevUi.pipelineProfile) {
                                    cameraStreamer.setPipelineProfile(next.pipelineProfile.id)
                                    context.getSharedPreferences("lanvid_arch03", Context.MODE_PRIVATE)
                                        .edit().putInt("pipeline_profile", next.pipelineProfile.id).apply()
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeSetPipelineProfile(next.pipelineProfile.id)
                                    }
                                }
                                if (next.resolution != prevUi.resolution || next.codec != prevUi.codec || next.bitrateMbps != prevUi.bitrateMbps) {
                                    val syncedPro = proState.copy(
                                        resolution = when (next.resolution) {
                                            ResolutionPreset.UHD_4K -> "4K UHD"
                                            ResolutionPreset.FHD_1080 -> "1080p"
                                            ResolutionPreset.HD_720 -> "720p"
                                        },
                                        codec = when (next.codec) {
                                            VideoCodecOption.ULLC -> "ULLC"
                                            VideoCodecOption.H265 -> "HEVC"
                                            VideoCodecOption.H264 -> "H.264"
                                            VideoCodecOption.DCT -> "DCT"
                                        },
                                        ullcAutoTally = next.ullcProfile.autoTally,
                                        bitrateMbps = next.bitrateMbps.toFloat()
                                    )
                                    proState = syncedPro
                                    pushLocalConfigSync(next, syncedPro)
                                }
                                if (next.codec == VideoCodecOption.ULLC) {
                                    if (ullcLiveState.running &&
                                        (next.ullcProfile != prevUi.ullcProfile || next.resolution != prevUi.resolution)) {
                                        scope.launch(Dispatchers.IO) {
                                            LanVidNative.nativeUllcTxReconfigure(
                                                next.ullcProfile.onAirKbps,
                                                next.ullcProfile.previewKbps,
                                                next.ullcProfile.autoTally,
                                                if (next.resolution == ResolutionPreset.HD_720) 1280 else 1920,
                                                if (next.resolution == ResolutionPreset.HD_720) 720 else 1080
                                            )
                                        }
                                    } else if (!ullcLiveState.running && next.senderActive && next.destIp.isNotBlank()) {
                                        val encW = if (next.resolution == ResolutionPreset.HD_720) 1280 else 1920
                                        val encH = if (next.resolution == ResolutionPreset.HD_720) 720 else 1080
                                        val launchFps = (proState.fps.toIntOrNull() ?: 60).coerceIn(15, 60)
                                        val ullcPort = if (next.destPort in 51220..51235) next.destPort else (51220 + (ullcStreamId and 0xFFFF) % 16)
                                        scope.launch {
                                            val ok = withContext(Dispatchers.IO) {
                                                LanVidNative.nativeSetSenderCodec(VideoCodecOption.ULLC.id)
                                                LanVidNative.nativeUllcTxSetTargetFps(launchFps)
                                                LanVidNative.nativeUllcTxStartEx(
                                                    dstIp = next.destIp.trim(),
                                                    dstPort = ullcPort,
                                                    streamId = ullcStreamId,
                                                    width = encW,
                                                    height = encH,
                                                    onAirKbps = next.ullcProfile.onAirKbps,
                                                    previewKbps = next.ullcProfile.previewKbps,
                                                    autoTallyBitrate = next.ullcProfile.autoTally,
                                                    initialTallyOnAir = true,
                                                    enableWarmStandby = false
                                                )
                                            }
                                            if (ok) {
                                                ullcControlledByUi = true
                                                cameraStreamer.ullcLiveTxActive = true
                                                cameraStreamer.setStreamingEnabled(false)
                                                ui = ui.copy(statusMessage = "ULLC → ${next.destIp.trim()}:$ullcPort (${encW}×${encH}@$launchFps)")
                                            }
                                        }
                                    }
                                } else if (next.senderActive && next.codec != VideoCodecOption.ULLC) {
                                    val wasUllc = (prevUi.codec == VideoCodecOption.ULLC || ullcLiveState.running)
                                    val fpsVal = proState.fps.toIntOrNull() ?: 60
                                    val fecChanged = (next.fecGroup != prevUi.fecGroup)
                                    val aimdChanged = (next.adaptive != prevUi.adaptive)
                                    val codecChanged = (next.codec != prevUi.codec)
                                    val brChanged = (next.bitrateMbps != prevUi.bitrateMbps)
                                    val resChanged = (next.resolution != prevUi.resolution)
                                    if (wasUllc) {
                                        cameraStreamer.ullcLiveTxActive = false
                                        ullcControlledByUi = false
                                        cameraStreamer.setStreamingEnabled(true)
                                        ui = ui.copy(statusMessage = null)
                                    }
                                    scope.launch(Dispatchers.IO) {
                                        if (wasUllc) {
                                            LanVidNative.nativeUllcTxStop()
                                        }
                                        if ((wasUllc || endpointChanged) && next.destIp.isNotBlank()) {
                                            val encW = cameraStreamer.outputWidth.takeIf { it > 0 } ?: next.resolution.width
                                            val encH = cameraStreamer.outputHeight.takeIf { it > 0 } ?: next.resolution.height
                                            val vPort = if (next.destPort in 51220..51235) 5006 else next.destPort
                                            val rawKbps = (next.bitrateMbps * 1000).toInt()
                                            val effKbps = if (next.codec == VideoCodecOption.H265) {
                                                computeScaledHevcBitrateKbps(encW, encH, fpsVal, rawKbps, next.pipelineProfile.id)
                                            } else rawKbps
                                            LanVidNative.nativeSetPipelineProfile(next.pipelineProfile.id)
                                            LanVidNative.nativeStartSender(
                                                next.destIp.trim(), vPort, encW, encH,
                                                fpsVal, next.quality, next.fecGroup, next.adaptive,
                                                next.codec.id, effKbps
                                            )
                                            applyExtraDestinationsToNative(next.extraVideoDestinations, next.destIp, vPort)
                                        } else {
                                            if (codecChanged) LanVidNative.nativeSetSenderCodec(next.codec.id)
                                            if (brChanged) {
                                                val encW = cameraStreamer.outputWidth.takeIf { it > 0 } ?: next.resolution.width
                                                val encH = cameraStreamer.outputHeight.takeIf { it > 0 } ?: next.resolution.height
                                                val rawKbps = (next.bitrateMbps * 1000).toInt()
                                                val effKbps = if (next.codec == VideoCodecOption.H265) {
                                                    computeScaledHevcBitrateKbps(encW, encH, fpsVal, rawKbps, next.pipelineProfile.id)
                                                } else rawKbps
                                                LanVidNative.nativeSetSenderBitrateKbps(effKbps)
                                            }
                                            if (fecChanged) LanVidNative.nativeSetSenderFecGroup(next.fecGroup)
                                            if (aimdChanged) LanVidNative.nativeSetSenderAdaptive(next.adaptive)
                                            if (codecChanged || resChanged) LanVidNative.nativeForceKeyframe()
                                        }
                                    }
                                }
                            },
                            onSwitchMode = { next ->
                                if (next != ui.mode) {
                                    stopAll()
                                    ui = ui.copy(mode = next)
                                }
                            },
                            onVolumeChange = { v ->
                                ui = ui.copy(volume = v)
                                scope.launch(Dispatchers.IO) { LanVidNative.nativeSetVolume(v) }
                            },
                            onAudioLatencyChange = { ms ->
                                ui = ui.copy(audioLatencyMs = ms)
                                if (ui.receiverActive) {
                                    scope.launch(Dispatchers.IO) { LanVidNative.nativeSetAudioLatencyMs(ms) }
                                }
                            },
                            ullcLabSlot = { UllcLabMonitorSection(cameraStreamer) },
                            modifier = Modifier
                                .align(Alignment.BottomCenter)
                                .padding(horizontal = 10.dp, vertical = 6.dp)
                        )
                    }
                }

                // 4d. Sequential Bottom Stack: Intercom Strip -> Telemetry Row -> Bottom Action Deck (0 overlap!)
                Column(
                    Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 8.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    if (ui.mode == BroadcastMode.SENDER) {
                        ProIntercomStrip(
                            state = proState,
                            onToggleIntercom = { toggleIntercom() },
                            onEnsureIntercomActive = { ensureIntercomActive() },
                            onStateChange = { proState = it },
                            onIntercomChanged = { talk, listenMuted, rxGain ->
                                scope.launch(Dispatchers.IO) {
                                    LanVidNative.nativeIntercomSetState(talk, listenMuted, rxGain, 0f)
                                }
                            },
                            onJoinGroup = { gid ->
                                if (!proState.allowGroupSwitch) {
                                    postTouchToast("Групу призначає режисер")
                                } else {
                                    proState = proState.copy(assignedGroupId = gid)
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeIntercomRequestGroupJoin(gid)
                                    }
                                    val nm = proState.intercomGroups.firstOrNull { it.id == gid }?.name ?: "Режисер"
                                    postTouchToast("Група: $nm")
                                }
                            },
                            onTriggerChime = {
                                if (proState.intercomActive || ensureIntercomActive()) {
                                    proState = proState.copy(chimeActive = true)
                                    scope.launch(Dispatchers.IO) {
                                        LanVidNative.nativeIntercomTriggerCallChime()
                                    }
                                    postTouchToast("Сигнал виклику надіслано")
                                }
                            },
                            onToggleSpeaker = {
                                val next = proState.copy(icSpeakerOut = !proState.icSpeakerOut)
                                proState = next
                                applyIntercomVoiceConfig(next)
                                postTouchToast(if (next.icSpeakerOut) "Вивід: Динамік" else "Вивід: Слухавка / Гарнітура")
                            },
                            onToggleNr = {
                                val next = proState.copy(nrEnabled = !proState.nrEnabled)
                                proState = next
                                applyIntercomVoiceConfig(next)
                                postTouchToast(if (next.nrEnabled) "STFT NR: ${(next.nrIntensity * 100).toInt()}%" else "STFT NR вимкнено")
                            }
                        )
                    }

                    if (ui.showTimer || ui.showTraffic) {
                        TrafficAndTimerCard(
                            traffic = traffic,
                            isSender = ui.mode == BroadcastMode.SENDER,
                            showTimer = ui.showTimer,
                            showTraffic = ui.showTraffic,
                            modifier = Modifier.fillMaxWidth()
                        )
                    }
                }

                // 4e. Bottom Action Deck (5 equal-weight buttons + GO LIVE)
                BottomBar(
                    ui = ui,
                    selectedTool = selectedTool,
                    onSelectTool = { t ->
                        val next = if (selectedTool == t) null else t
                        selectedTool = next
                        if (next != null) {
                            showManualDeck = false
                            showEncoderDrawer = false
                            ullcCardExpanded = false
                            badgeTooltipOpen = false
                        }
                    },
                    onToggleLive = { toggleLive() }
                )
            }
        }
    }
}

@Composable
private fun FrameGuidesOverlay(modifier: Modifier) = Canvas(modifier) {
    val c = Color.White.copy(alpha = 0.40f)
    for (i in 1..2) {
        drawLine(c, Offset(size.width * i / 3f, 0f), Offset(size.width * i / 3f, size.height), strokeWidth = 1f)
        drawLine(c, Offset(0f, size.height * i / 3f), Offset(size.width, size.height * i / 3f), strokeWidth = 1f)
    }
    drawRect(
        color = c,
        topLeft = Offset(size.width * 0.05f, size.height * 0.05f),
        size = Size(size.width * 0.9f, size.height * 0.9f),
        style = Stroke(width = 1f)
    )
}

@Composable
private fun TopHudBar(
    ui: HudUiState,
    fpsLabel: String,
    tally: TallyVisual,
    traffic: TrafficState,
    txStats: SenderStats,
    rxStats: ReceiverStats,
    ullcLiveState: UllcLiveState,
    battery: Int,
    onHideHud: () -> Unit,
    onTouchLock: () -> Unit,
    onSwitchMode: () -> Unit
) {
    Row(
        Modifier
            .fillMaxWidth()
            .padding(horizontal = 8.dp, vertical = 5.dp)
            .absorbHudTouches()
            .background(Studio.hudBar, RoundedCornerShape(13.dp))
            .border(0.75.dp, Studio.borderStrong, RoundedCornerShape(13.dp))
            .padding(horizontal = 9.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        Row(
            Modifier
                .weight(1f)
                .horizontalScroll(rememberScrollState()),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            val dotColor = when {
                ui.senderActive -> Studio.green
                ui.receiverActive -> Studio.accent
                else -> Studio.text3
            }
            val statusLabel = when {
                ui.senderActive -> "Онлайн"
                ui.receiverActive -> "Прийом"
                else -> "LanVid"
            }
            StudioStatusPill(
                dotColor = dotColor,
                title = statusLabel,
                detail = if (ui.showTimer) traffic.timerText else null
            )
            TallyBadge(tally)
            if (ui.showTraffic) {
                val arrow = if (ui.mode == BroadcastMode.SENDER) "↑" else "↓"
                Chip("$arrow %.1f Мбіт/с".format(traffic.instantMbps), if (traffic.live) Studio.accent else Studio.text3)
            }
            if (ui.mode == BroadcastMode.SENDER) {
                val fmtLabel = when (ui.codec) {
                    VideoCodecOption.ULLC -> "${ui.resolution.label} · $fpsLabel · ULLC ${ui.ullcProfile.shortLabel}"
                    VideoCodecOption.DCT -> "${ui.resolution.label} · $fpsLabel · DCT Q${ui.quality}"
                    else -> "${ui.resolution.label} · $fpsLabel · ${ui.codec.shortLabel} ${ui.bitrateMbps.toInt()}M"
                }
                Text(fmtLabel, style = Bm.mono(10.sp), color = Studio.text2, maxLines = 1, softWrap = false)
                if (ui.senderActive) {
                    val liveFps = if (ui.codec == VideoCodecOption.ULLC && ullcLiveState.running) {
                        ullcLiveState.fps.toDouble()
                    } else {
                        txStats.fps
                    }
                    val targetFps = (fpsLabel.toDoubleOrNull() ?: 60.0) * 0.90
                    Chip("%.0f fps".format(liveFps), if (liveFps >= targetFps) Studio.green else Studio.amber)
                }
                if (ui.destIp.isNotBlank()) {
                    val extraTag = if (ui.activeVideoReceiverCount > 1) " +${ui.activeVideoReceiverCount - 1}" else ""
                    val pcLbl = if (ui.destName.isNotBlank()) "● ${ui.destName}$extraTag" else "● ${ui.destIp}:${ui.destPort}$extraTag"
                    Chip(pcLbl, Studio.green)
                }
            } else {
                Text("UDP :${ui.listenPort} · ${ui.audioLatencyMs} мс", style = Bm.mono(10.sp), color = Studio.text2, maxLines = 1, softWrap = false)
                if (ui.receiverActive) {
                    Chip("%.1f fps".format(rxStats.fps), if (rxStats.fps >= 55.0) Studio.green else Studio.amber)
                    Chip("E2E %.1f мс".format(rxStats.latP50), Studio.violet)
                }
            }
        }

        Text(
            if (battery >= 0) "$battery%" else "–",
            style = Bm.mono(10.sp),
            color = if (battery in 0..14) Studio.red else Studio.text2,
            maxLines = 1,
            softWrap = false
        )
        Surface(
            onClick = onTouchLock,
            color = Studio.surface2,
            shape = RoundedCornerShape(8.dp),
            modifier = Modifier.heightIn(min = 34.dp)
        ) {
            Box(
                Modifier.padding(horizontal = 9.dp, vertical = 5.dp),
                contentAlignment = Alignment.Center
            ) {
                Text(
                    "🔒",
                    style = Bm.sans(11.sp, FontWeight.Medium),
                    color = Studio.text2,
                    maxLines = 1,
                    softWrap = false
                )
            }
        }
        Surface(
            onClick = onHideHud,
            color = Studio.surface2,
            shape = RoundedCornerShape(8.dp),
            modifier = Modifier.heightIn(min = 34.dp)
        ) {
            Box(
                Modifier.padding(horizontal = 9.dp, vertical = 5.dp),
                contentAlignment = Alignment.Center
            ) {
                Text(
                    "HUD",
                    style = Bm.sans(10.5.sp, FontWeight.SemiBold),
                    color = Studio.text2,
                    maxLines = 1,
                    softWrap = false
                )
            }
        }
        Surface(
            onClick = onSwitchMode,
            color = Studio.accentSoft,
            shape = RoundedCornerShape(8.dp),
            modifier = Modifier.heightIn(min = 34.dp)
        ) {
            Box(
                Modifier.padding(horizontal = 9.dp, vertical = 5.dp),
                contentAlignment = Alignment.Center
            ) {
                Text(
                    if (ui.mode == BroadcastMode.SENDER) "RX" else "TX",
                    style = Bm.mono(10.5.sp, FontWeight.Bold),
                    color = Studio.accent,
                    maxLines = 1,
                    softWrap = false
                )
            }
        }
    }
}

@Composable
private fun TrafficAndTimerCard(
    traffic: TrafficState,
    isSender: Boolean,
    showTimer: Boolean,
    showTraffic: Boolean,
    modifier: Modifier = Modifier
) {
    Row(
        modifier
            .absorbHudTouches()
            .background(Studio.hudBar, RoundedCornerShape(12.dp))
            .border(0.75.dp, Studio.border, RoundedCornerShape(12.dp))
            .padding(horizontal = 11.dp, vertical = 7.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween
    ) {
        if (showTimer) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                Box(Modifier.size(7.dp).background(if (traffic.live) Studio.green else Studio.text3, CircleShape))
                Column {
                    Text(
                        if (traffic.live) "В ефірі" else "Очікування",
                        style = Bm.sans(9.5.sp, FontWeight.Medium),
                        color = Studio.text3,
                        maxLines = 1
                    )
                    Text(
                        traffic.timerText,
                        style = Bm.mono(12.sp, FontWeight.SemiBold),
                        color = Studio.text,
                        maxLines = 1
                    )
                }
            }
        }
        if (showTraffic) {
            val arrow = if (isSender) "↑" else "↓"
            Column(horizontalAlignment = Alignment.End) {
                Text(
                    "$arrow %.1f Мбіт/с (%.2f MB/s)".format(traffic.instantMbps, traffic.instantMBps),
                    style = Bm.mono(11.sp, FontWeight.SemiBold),
                    color = if (traffic.live) Studio.accent else Studio.text2,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
                Text(
                    "Пік %.1f Мбіт/с · Всього %s".format(traffic.peakMbps, traffic.totalDataText),
                    style = Bm.mono(9.5.sp),
                    color = Studio.text3,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }
    }
}

@Composable
private fun TallyBorder(tally: TallyVisual) {
    if (tally == TallyVisual.OFF) return
    val (width, color) = when (tally) {
        TallyVisual.OFF -> 0.dp to Color.Transparent
        TallyVisual.PREVIEW -> 4.dp to Studio.green
        TallyVisual.PROGRAM -> 6.dp to Studio.red
    }
    Box(
        Modifier
            .fillMaxSize()
            .padding(2.dp)
            .border(width, color, RoundedCornerShape(18.dp))
    )
}

@Composable
private fun TallyBadge(tally: TallyVisual, modifier: Modifier = Modifier) {
    val (fg, bg, border) = when (tally) {
        TallyVisual.OFF -> Triple(Studio.text2, Studio.surface2, Studio.border)
        TallyVisual.PREVIEW -> Triple(Studio.green, Studio.greenSoft, Studio.green)
        TallyVisual.PROGRAM -> Triple(Color.White, Studio.red, Studio.red)
    }
    Row(
        modifier
            .background(bg, RoundedCornerShape(999.dp))
            .border(0.75.dp, border, RoundedCornerShape(999.dp))
            .padding(horizontal = 8.dp, vertical = 3.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(4.dp)
    ) {
        Box(Modifier.size(6.dp).background(if (tally == TallyVisual.OFF) Studio.text3 else fg, CircleShape))
        Text(tally.badgeLabel, style = Bm.mono(10.sp, FontWeight.Bold), color = fg, maxLines = 1, softWrap = false)
    }
}
