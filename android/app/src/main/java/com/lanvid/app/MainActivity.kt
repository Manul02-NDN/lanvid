package com.lanvid.app

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.WindowManager
import java.io.File
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.lanvid.app.ui.BroadcastScreen
import com.lanvid.app.ui.LanVidBroadcastTheme

class MainActivity : ComponentActivity() {
    private lateinit var cameraStreamer: Camera2Streamer
    private val micStreamer = AudioInputStreamer()
    private val pendingPairingUri = mutableStateOf<Uri?>(null)
    private var ullcWifiLock: WifiManager.WifiLock? = null
    private val ullcHandler = Handler(Looper.getMainLooper())
    private var ullcStopRunnable: Runnable? = null
    private var hs240Recorder: UllcHighSpeed240Recorder? = null
    private var hs240StopRunnable: Runnable? = null
    private var hs240TickRunnable: Runnable? = null

    private val g2gPx3OverlayVisible = mutableStateOf(false)
    private val g2gOverlayPhase = mutableStateOf("IDLE") // IDLE, COUNTDOWN, RECORDING, DONE, ERROR
    private val g2gOverlayText = mutableStateOf("")
    private val ullcTxHudVisible = mutableStateOf(false)
    private val ullcTxHudText = mutableStateOf("")
    private var ullcTxTelemetryRunnable: Runnable? = null

    private fun stopUllcTxNow() {
        ullcStopRunnable?.let { ullcHandler.removeCallbacks(it) }
        ullcStopRunnable = null
        ullcTxTelemetryRunnable?.let { ullcHandler.removeCallbacks(it) }
        ullcTxTelemetryRunnable = null
        ullcTxHudVisible.value = false
        cameraStreamer.ullcLiveTxActive = false
        cameraStreamer.stop()
        val summary = LanVidNative.nativeUllcTxGetSummary()
        LanVidNative.nativeUllcTxStop()
        try {
            val outF = File(getExternalFilesDir(null), "ullc_tx_report.txt")
            outF.writeText(summary + "\n")
        } catch (_: Throwable) {}
        Log.i("UllcLiveTx", "ULLC_TX_DONE: $summary")
        try { ullcWifiLock?.release() } catch (_: Throwable) {}
        ullcWifiLock = null
    }

    private fun startHs240WithCountdown(outName: String, durSec: Int, countdownSec: Int) {
        hs240StopRunnable?.let { ullcHandler.removeCallbacks(it) }
        hs240TickRunnable?.let { ullcHandler.removeCallbacks(it) }
        val statusF = File(getExternalFilesDir(null), "hs240_status.txt")
        val outFile = File(getExternalFilesDir(null), outName)
        try { outFile.delete() } catch (_: Throwable) {}
        try { statusF.writeText("COUNTDOWN $outName\n") } catch (_: Throwable) {}

        if (countdownSec <= 0) {
            beginHs240Now(outName, durSec)
            return
        }

        var rem = countdownSec
        g2gOverlayPhase.value = "COUNTDOWN"
        g2gOverlayText.value = "Тримайте нерухомо! Старт через $rem с..."
        val tick = object : Runnable {
            override fun run() {
                rem -= 1
                if (rem > 0) {
                    g2gOverlayText.value = "Тримайте нерухомо! Старт через $rem с..."
                    ullcHandler.postDelayed(this, 1000L)
                } else {
                    beginHs240Now(outName, durSec)
                }
            }
        }
        hs240TickRunnable = tick
        ullcHandler.postDelayed(tick, 1000L)
    }

    private fun beginHs240Now(outName: String, durSec: Int) {
        val statusF = File(getExternalFilesDir(null), "hs240_status.txt")
        val outFile = File(getExternalFilesDir(null), outName)
        try { statusF.writeText("STARTING $outName dur=${durSec}s\n") } catch (_: Throwable) {}

        hs240StopRunnable?.let { ullcHandler.removeCallbacks(it) }
        hs240TickRunnable?.let { ullcHandler.removeCallbacks(it) }
        hs240Recorder?.stop()
        cameraStreamer.ullcLiveTxActive = true
        cameraStreamer.stop()

        g2gOverlayPhase.value = "RECORDING"
        g2gOverlayText.value = "ЗАПИС 720p @ 240 FPS: ${durSec} с..."

        ullcHandler.postDelayed({
            try { cameraStreamer.lastPreviewSurfaceTexture?.setDefaultBufferSize(1280, 720) } catch (_: Throwable) {}
            val rec = hs240Recorder ?: UllcHighSpeed240Recorder(this).also { hs240Recorder = it }
            rec.start(outFile, cameraStreamer.lastPreviewSurface) { ok, info ->
                if (!ok) {
                    cameraStreamer.ullcLiveTxActive = false
                    g2gOverlayPhase.value = "ERROR"
                    g2gOverlayText.value = "Помилка 240 fps: $info"
                    try { statusF.writeText("ERROR $info\n") } catch (_: Throwable) {}
                    Log.e("UllcHs240", "HS240_ERROR: $info")
                    return@start
                }
                try { statusF.writeText("RECORDING $info\n") } catch (_: Throwable) {}

                var secLeft = durSec
                val secTicker = object : Runnable {
                    override fun run() {
                        secLeft -= 1
                        if (secLeft > 0 && g2gOverlayPhase.value == "RECORDING") {
                            g2gOverlayText.value = "🔴 ЗАПИС 720p @ 240 FPS — залишилось $secLeft с"
                            ullcHandler.postDelayed(this, 1000L)
                        }
                    }
                }
                hs240TickRunnable = secTicker
                g2gOverlayText.value = "🔴 ЗАПИС 720p @ 240 FPS — залишилось $durSec с"
                ullcHandler.postDelayed(secTicker, 1000L)

                val stopRun = Runnable {
                    hs240TickRunnable?.let { ullcHandler.removeCallbacks(it) }
                    val cbCount = rec.capturedCallbacks.get()
                    val expMs = rec.lastExposureNs / 1_000_000.0
                    val fdMs = rec.lastFrameDurationNs / 1_000_000.0
                    val iso = rec.lastIso
                    val rng = rec.activeRangeStr
                    rec.stop()
                    cameraStreamer.ullcLiveTxActive = false
                    val bytes = if (outFile.exists()) outFile.length() else 0L
                    val msg = "DONE file=${outFile.absolutePath} bytes=$bytes hal_frames=$cbCount range=$rng exp_ms=${"%.3f".format(java.util.Locale.US, expMs)} frame_dur_ms=${"%.3f".format(java.util.Locale.US, fdMs)} iso=$iso"
                    try { statusF.writeText(msg + "\n") } catch (_: Throwable) {}
                    g2gOverlayPhase.value = "DONE"
                    g2gOverlayText.value = "✅ ГОТОВО! ($cbCount кадрів @ 240 fps) — підключіть USB до Mac!"
                    Log.i("UllcHs240", "HS240_DONE: $msg")
                }
                hs240StopRunnable = stopRun
                ullcHandler.postDelayed(stopRun, durSec * 1000L)
            }
        }, 250L)
    }

    private fun handleHs240Intent(it: Intent?) {
        if (it == null) return
        val outName = it.getStringExtra("ullc_hs240_out") ?: return
        val durSec = it.getIntExtra("ullc_hs240_sec", 18).coerceIn(1, 120)
        val delaySec = it.getIntExtra("ullc_hs240_delay_sec", 0).coerceIn(0, 60)
        g2gPx3OverlayVisible.value = true
        startHs240WithCountdown(outName, durSec, delaySec)
    }

    private fun handleUllcTxIntent(it: Intent?) {
        if (it == null) return
        it.getStringExtra("ullc_nr")?.let { nr -> Camera2Streamer.nrModeOverride = nr }
        if (it.getBooleanExtra("ullc_tx_stop", false)) {
            stopUllcTxNow()
            return
        }
        if (it.getBooleanExtra("ullc_g2g_px3", false)) {
            val statusF = File(getExternalFilesDir(null), "hs240_status.txt")
            val outFile = File(getExternalFilesDir(null), "g2g_240fps.mp4")
            try { statusF.delete() } catch (_: Throwable) {}
            try { outFile.delete() } catch (_: Throwable) {}
            g2gPx3OverlayVisible.value = true
            g2gOverlayPhase.value = "IDLE"
            g2gOverlayText.value = "Наведіть на ВСІ 4 панелі в ряд (Стимул | Monitor | PVW | PGM) і тисніть [СТАРТ]"
            return
        }
        if (it.hasExtra("ullc_hs240_out")) {
            handleHs240Intent(it)
            return
        }
        val dst = it.getStringExtra("ullc_dst") ?: return
        val port = it.getIntExtra("ullc_port", 51480)
        val sid = it.getIntExtra("ullc_stream_id", 1)
        val mbps = it.getIntExtra("ullc_mbps", 35)
        val durSec = it.getIntExtra("ullc_duration_sec", 60)
        val lossPct = it.getIntExtra("ullc_loss_pct", 0)
        val auditHash = it.getBooleanExtra("ullc_audit_hash", true)

        try {
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
            if (wm != null && ullcWifiLock == null) {
                val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                    WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                } else {
                    @Suppress("DEPRECATION")
                    WifiManager.WIFI_MODE_FULL_HIGH_PERF
                }
                ullcWifiLock = wm.createWifiLock(mode, "LanVidUllcLiveTx").apply {
                    setReferenceCounted(false)
                    acquire()
                }
            }
        } catch (t: Throwable) {
            Log.w("UllcLiveTx", "WifiLock acquire failed: ${t.message}")
        }

        ullcStopRunnable?.let { ullcHandler.removeCallbacks(it) }
        ullcTxTelemetryRunnable?.let { ullcHandler.removeCallbacks(it) }
        // Gate M7 bench extras: ullc_width=1280 starts at 720p; ullc_thermal_at_sec/ullc_thermal_status inject a
        // PowerManager thermal status after N s (thermal guard test without heating the phone); ullc_thermal_seq is a
        // list of "second:status" steps, e.g. "10:4,20:3,30:0".
        val reqWidth = it.getIntExtra("ullc_width", 1920)
        val ok = if (reqWidth <= 1280) {
            LanVidNative.nativeUllcTxStartEx(dst, port, sid, 1280, 720, mbps * 1000, 12000, true, true, false)
        } else {
            LanVidNative.nativeUllcTxStart(dst, port, sid, mbps, lossPct, auditHash)
        }
        val thermAt = it.getIntExtra("ullc_thermal_at_sec", -1)
        val thermSt = it.getIntExtra("ullc_thermal_status", 3)
        if (ok && thermAt >= 0) {
            ullcHandler.postDelayed({ LanVidNative.nativeUllcTxSetThermalStatus(thermSt) }, thermAt * 1000L)
            val thermOff = it.getIntExtra("ullc_thermal_off_sec", -1)
            if (thermOff > thermAt) ullcHandler.postDelayed({ LanVidNative.nativeUllcTxSetThermalStatus(0) }, thermOff * 1000L)
        }
        if (ok) {
            it.getStringExtra("ullc_thermal_seq")?.split(',')?.forEach { step ->
                val sec = step.substringBefore(':').trim().toLongOrNull()
                val status = step.substringAfter(':', "").trim().toIntOrNull()
                if (sec != null && status != null) {
                    ullcHandler.postDelayed({ LanVidNative.nativeUllcTxSetThermalStatus(status) }, sec * 1000L)
                }
            }
        }
        cameraStreamer.ullcLiveTxActive = ok
        cameraStreamer.applyManualControls(
            manualExposure = true, // Lock 6.67ms shutter @ 60fps so black stimulus phases never stretch exposure or drop 60fps->30fps!
            iso = 640,
            shutterAngleDeg = 144,
            fps = 60,
            manualWb = false,
            wbKelvin = 5600,
            manualFocus = false,
            focusNormalized = 0.5f
        )
        cameraStreamer.start(
            width = 1920,
            height = 1080,
            frontFacing = false,
            targetFps = 60,
            previewSurface = cameraStreamer.lastPreviewSurface,
            streamEnabled = false,
            onError = { err -> Log.e("UllcLiveTx", "Camera2 start error: $err") }
        )
        Log.i("UllcLiveTx", "Started ULLC M5.1 Low-Latency TX (TEMPLATE_PREVIEW) -> $dst:$port sid=$sid mbps=$mbps dur=${durSec}s loss=${lossPct}% audit=$auditHash ok=$ok")

        if (ok) {
            ullcTxHudVisible.value = true
            ullcTxHudText.value = "📡 ULLC TX LIVE → $dst:$port (TEMPLATE_PREVIEW 1080p60)"
            val telTick = object : Runnable {
                override fun run() {
                    if (!cameraStreamer.ullcLiveTxActive) return
                    val s = LanVidNative.nativeUllcTxGetSummary()
                    ullcTxHudText.value = "📡 ULLC TX → $dst:$port\n$s"
                    try {
                        File(getExternalFilesDir(null), "ullc_tx_report.txt").writeText(s + "\n")
                    } catch (_: Throwable) {}
                    ullcHandler.postDelayed(this, 1500L)
                }
            }
            ullcTxTelemetryRunnable = telTick
            ullcHandler.postDelayed(telTick, 1500L)
        }

        if (ok && durSec > 0) {
            val stopRun = Runnable { stopUllcTxNow() }
            ullcStopRunnable = stopRun
            ullcHandler.postDelayed(stopRun, durSec * 1000L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        }
        if (intent?.data?.scheme.equals("lanvid", ignoreCase = true)) {
            pendingPairingUri.value = intent?.data
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
        WindowCompat.getInsetsController(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        LanVidNative.nativeInit()
        cameraStreamer = Camera2Streamer(this)
        if (intent?.hasExtra("ullc_dst") == true || intent?.hasExtra("ullc_hs240_out") == true) {
            cameraStreamer.ullcLiveTxActive = true
            ullcHandler.postDelayed({ handleUllcTxIntent(intent) }, 450L)
        } else if (intent?.getBooleanExtra("ullc_g2g_px3", false) == true) {
            handleUllcTxIntent(intent)
        }

        setContent {
            LanVidBroadcastTheme {
                var hasCamPerm by remember {
                    mutableStateOf(
                        checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED
                    )
                }
                val permLauncher = rememberLauncherForActivityResult(
                    ActivityResultContracts.RequestMultiplePermissions()
                ) { grants ->
                    hasCamPerm = grants[Manifest.permission.CAMERA] == true ||
                        checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED
                }
                LaunchedEffect(Unit) {
                    if (!hasCamPerm) {
                        val perms = mutableListOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO)
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                            perms += Manifest.permission.POST_NOTIFICATIONS
                        }
                        permLauncher.launch(perms.toTypedArray())
                    }
                }
                val pairingUri by pendingPairingUri
                val showG2g by g2gPx3OverlayVisible
                val phase by g2gOverlayPhase
                val msgText by g2gOverlayText
                val showTxHud by ullcTxHudVisible
                val txHudMsg by ullcTxHudText

                Box(Modifier.fillMaxSize()) {
                    BroadcastScreen(
                        cameraStreamer = cameraStreamer,
                        micStreamer = micStreamer,
                        hasCameraPermission = hasCamPerm,
                        pairingUri = pairingUri,
                        onConsumePairingUri = { pendingPairingUri.value = null }
                    )

                    if (showTxHud && !showG2g) {
                        Box(
                            Modifier
                                .align(Alignment.Center)
                                .padding(20.dp)
                                .clip(RoundedCornerShape(16.dp))
                                .background(Color(0xE60B192C))
                                .padding(horizontal = 20.dp, vertical = 16.dp)
                        ) {
                            Text(
                                text = txHudMsg,
                                color = Color(0xFF69F0AE),
                                fontSize = 13.sp,
                                fontWeight = FontWeight.SemiBold
                            )
                        }
                    }

                    if (showG2g) {
                        val bannerBg = when (phase) {
                            "DONE" -> Color(0xE6009944)
                            "RECORDING" -> Color(0xE6CC1818)
                            "COUNTDOWN" -> Color(0xE6CC7A00)
                            "ERROR" -> Color(0xE6B00020)
                            else -> Color(0xCC101824)
                        }
                        Box(
                            Modifier
                                .align(Alignment.TopCenter)
                                .padding(top = 18.dp, start = 16.dp, end = 16.dp)
                                .clip(RoundedCornerShape(12.dp))
                                .background(bannerBg)
                                .padding(horizontal = 18.dp, vertical = 10.dp)
                        ) {
                            Text(
                                text = msgText,
                                color = Color.White,
                                fontSize = 15.sp,
                                fontWeight = FontWeight.Bold
                            )
                        }

                        if (phase == "IDLE" || phase == "DONE" || phase == "ERROR") {
                            Box(
                                Modifier
                                    .align(Alignment.BottomCenter)
                                    .padding(bottom = 26.dp)
                                    .clip(RoundedCornerShape(16.dp))
                                    .background(Color(0xFF00C853))
                                    .clickable {
                                        startHs240WithCountdown("g2g_240fps.mp4", 18, 3)
                                    }
                                    .padding(horizontal = 28.dp, vertical = 16.dp)
                            ) {
                                Text(
                                    text = if (phase == "DONE") "🎬 ПОВТОРИТИ ЗАПИС 240 FPS (18 с)" else "🎬 СТАРТ 240 FPS (3 с → 18 с)",
                                    color = Color.Black,
                                    fontSize = 17.sp,
                                    fontWeight = FontWeight.ExtraBold
                                )
                            }
                        }
                    }
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        if (intent.data?.scheme.equals("lanvid", ignoreCase = true)) {
            pendingPairingUri.value = intent.data
        }
        handleUllcTxIntent(intent)
    }

    override fun onDestroy() {
        ullcStopRunnable?.let { ullcHandler.removeCallbacks(it) }
        ullcTxTelemetryRunnable?.let { ullcHandler.removeCallbacks(it) }
        hs240StopRunnable?.let { ullcHandler.removeCallbacks(it) }
        hs240TickRunnable?.let { ullcHandler.removeCallbacks(it) }
        hs240Recorder?.stop()
        hs240Recorder = null
        cameraStreamer.ullcLiveTxActive = false
        LanVidNative.nativeUllcTxStop()
        try { ullcWifiLock?.release() } catch (_: Throwable) {}
        ullcWifiLock = null
        cameraStreamer.release()
        micStreamer.stop()
        LanVidNative.nativeStopSender()
        LanVidNative.nativeStopReceiver()
        LanVidNative.nativeTallyDisconnect()
        LanVidNative.nativeIntercomDisconnect()
        LanVidNative.nativeSetReceiverSurface(null)
        super.onDestroy()
    }
}
