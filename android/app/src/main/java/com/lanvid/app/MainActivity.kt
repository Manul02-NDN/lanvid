package com.lanvid.app

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.lanvid.app.ui.BroadcastScreen
import com.lanvid.app.ui.LanVidBroadcastTheme

class MainActivity : ComponentActivity() {
    private lateinit var cameraStreamer: Camera2Streamer
    private val micStreamer = AudioInputStreamer()
    private val pendingPairingUri = mutableStateOf<Uri?>(null)
    private val intentGimbalMode = mutableStateOf<Boolean?>(null)
    private val intentPipelineProfile = mutableStateOf<Int?>(null)

    private fun applyArch03IntentExtras(srcIntent: Intent?) {
        val extras = srcIntent?.extras ?: return
        val prefs = getSharedPreferences("lanvid_arch03", MODE_PRIVATE)
        if (extras.containsKey("gimbal_mode")) {
            val gm = extras.getBoolean("gimbal_mode", false)
            intentGimbalMode.value = gm
            prefs.edit().putBoolean("gimbal_mode", gm).apply()
            if (::cameraStreamer.isInitialized) cameraStreamer.setGimbalMode(gm)
        }
        if (extras.containsKey("pipeline_profile")) {
            val pp = if (extras.getInt("pipeline_profile", 0) != 0) 1 else 0
            intentPipelineProfile.value = pp
            prefs.edit().putInt("pipeline_profile", pp).apply()
            if (::cameraStreamer.isInitialized) cameraStreamer.setPipelineProfile(pp)
            LanVidNative.nativeSetPipelineProfile(pp)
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
        applyArch03IntentExtras(intent)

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
                val extGimbal by intentGimbalMode
                val extProfile by intentPipelineProfile

                Box(Modifier.fillMaxSize()) {
                    BroadcastScreen(
                        cameraStreamer = cameraStreamer,
                        micStreamer = micStreamer,
                        hasCameraPermission = hasCamPerm,
                        pairingUri = pairingUri,
                        onConsumePairingUri = { pendingPairingUri.value = null },
                        intentGimbalMode = extGimbal,
                        intentPipelineProfile = extProfile
                    )
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        if (intent.data?.scheme.equals("lanvid", ignoreCase = true)) {
            pendingPairingUri.value = intent.data
        }
        applyArch03IntentExtras(intent)
    }

    override fun onDestroy() {
        cameraStreamer.ullcLiveTxActive = false
        LanVidNative.nativeUllcTxStop()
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
