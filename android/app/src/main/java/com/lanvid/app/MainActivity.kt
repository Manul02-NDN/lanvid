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
import androidx.compose.runtime.*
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

    private fun handleUllcTxIntent(it: Intent?) {
        if (it == null) return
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
        val ok = LanVidNative.nativeUllcTxStart(dst, port, sid, mbps, lossPct, auditHash)
        cameraStreamer.ullcLiveTxActive = ok
        cameraStreamer.stabilizationLevel
        cameraStreamer.applyManualControls(
            manualExposure = true,
            iso = 800,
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
        Log.i("UllcLiveTx", "Started ULLC Live TX -> $dst:$port sid=$sid mbps=$mbps dur=${durSec}s loss=${lossPct}% audit=$auditHash ok=$ok")

        if (ok && durSec > 0) {
            val stopRun = Runnable {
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
            ullcStopRunnable = stopRun
            ullcHandler.postDelayed(stopRun, durSec * 1000L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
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
        if (intent?.hasExtra("ullc_dst") == true) {
            cameraStreamer.ullcLiveTxActive = true
            ullcHandler.postDelayed({ handleUllcTxIntent(intent) }, 400L)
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
                BroadcastScreen(
                    cameraStreamer = cameraStreamer,
                    micStreamer = micStreamer,
                    hasCameraPermission = hasCamPerm,
                    pairingUri = pairingUri,
                    onConsumePairingUri = { pendingPairingUri.value = null }
                )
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
