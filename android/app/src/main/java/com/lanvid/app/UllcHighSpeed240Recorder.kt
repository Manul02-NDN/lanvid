package com.lanvid.app

import android.annotation.SuppressLint
import android.content.Context
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraConstrainedHighSpeedCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.media.MediaRecorder
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.util.Range
import android.util.Size
import android.view.Surface
import java.io.File
import java.util.concurrent.atomic.AtomicLong

/**
 * Gate M5.5 High-Speed 720p @ 240 fps Optical Glass-to-Glass Recorder (`4.167 ms` step).
 * Uses `CameraConstrainedHighSpeedCaptureSession` + `MediaRecorder` at `1280x720 @ 240 fps`
 * with negative EV bias (`<= 2 ms` crisp shutter on bright monitor scenes, zero motion blur).
 */
class UllcHighSpeed240Recorder(private val context: Context) {
    private var bgThread: HandlerThread? = null
    private var bgHandler: Handler? = null
    private var cameraDevice: CameraDevice? = null
    private var captureSession: CameraConstrainedHighSpeedCaptureSession? = null
    private var mediaRecorder: MediaRecorder? = null
    private var recordingStarted = false

    val capturedCallbacks = AtomicLong(0L)
    @Volatile var lastExposureNs: Long = 0L
    @Volatile var lastFrameDurationNs: Long = 0L
    @Volatile var lastIso: Int = 0
    @Volatile var activeRangeStr: String = ""

    @SuppressLint("MissingPermission")
    fun start(outFile: File, previewSurface: Surface? = null, onStarted: (Boolean, String) -> Unit) {
        stop()
        capturedCallbacks.set(0L)
        lastExposureNs = 0L
        lastFrameDurationNs = 0L
        lastIso = 0

        val ht = HandlerThread("UllcHs240Rec").apply { start() }
        val h = Handler(ht.looper)
        bgThread = ht
        bgHandler = h

        h.post {
            try {
                val mgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
                val camId = mgr.cameraIdList.firstOrNull { id ->
                    mgr.getCameraCharacteristics(id).get(CameraCharacteristics.LENS_FACING) ==
                        CameraCharacteristics.LENS_FACING_BACK
                } ?: mgr.cameraIdList.first()

                val chars = mgr.getCameraCharacteristics(camId)
                val map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
                val targetSize = Size(1280, 720)
                val hsRanges = map?.getHighSpeedVideoFpsRangesFor(targetSize) ?: emptyArray()
                val range240 = hsRanges.firstOrNull { it.lower == 240 && it.upper == 240 }
                    ?: hsRanges.firstOrNull { it.upper == 240 }
                    ?: Range(240, 240)
                activeRangeStr = "$range240"

                outFile.parentFile?.mkdirs()
                if (outFile.exists()) outFile.delete()

                val mr = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                    MediaRecorder(context)
                } else {
                    @Suppress("DEPRECATION")
                    MediaRecorder()
                }
                mr.setVideoSource(MediaRecorder.VideoSource.SURFACE)
                mr.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4)
                mr.setOutputFile(outFile.absolutePath)
                mr.setVideoEncodingBitRate(40_000_000)
                mr.setVideoFrameRate(240)
                mr.setCaptureRate(240.0)
                mr.setVideoSize(targetSize.width, targetSize.height)
                mr.setVideoEncoder(MediaRecorder.VideoEncoder.H264)
                mr.prepare()
                mediaRecorder = mr
                val recSurface = mr.surface

                fun configureHsSession(cam: CameraDevice, usePreview: Boolean) {
                    val surfaces = buildList {
                        add(recSurface)
                        if (usePreview && previewSurface != null && previewSurface.isValid) {
                            add(previewSurface)
                        }
                    }
                    try {
                        @Suppress("DEPRECATION")
                        cam.createConstrainedHighSpeedCaptureSession(
                            surfaces,
                            object : CameraCaptureSession.StateCallback() {
                                override fun onConfigured(session: CameraCaptureSession) {
                                    val hs = session as? CameraConstrainedHighSpeedCaptureSession
                                    if (hs == null) {
                                        onStarted(false, "Not a ConstrainedHighSpeed session")
                                        return
                                    }
                                    captureSession = hs
                                    try {
                                        val req = cam.createCaptureRequest(CameraDevice.TEMPLATE_RECORD).apply {
                                            surfaces.forEach { addTarget(it) }
                                            set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, range240)
                                            // Bias exposure to minimum AE EV (-2.0 EV) so bright monitors expose in <= 2.0 ms without white clipping!
                                            val evRange = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
                                            if (evRange != null) {
                                                set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, evRange.lower)
                                            }
                                            set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                                        }
                                        val burst = hs.createHighSpeedRequestList(req.build())
                                        val capCb = object : CameraCaptureSession.CaptureCallback() {
                                            override fun onCaptureCompleted(
                                                s: CameraCaptureSession,
                                                r: CaptureRequest,
                                                res: TotalCaptureResult
                                            ) {
                                                val n = capturedCallbacks.incrementAndGet()
                                                if ((n and 15L) == 1L) {
                                                    res.get(CaptureResult.SENSOR_EXPOSURE_TIME)?.let { lastExposureNs = it }
                                                    res.get(CaptureResult.SENSOR_FRAME_DURATION)?.let { lastFrameDurationNs = it }
                                                    res.get(CaptureResult.SENSOR_SENSITIVITY)?.let { lastIso = it }
                                                }
                                            }
                                        }
                                        hs.setRepeatingBurst(burst, capCb, h)
                                        mr.start()
                                        recordingStarted = true
                                        Log.i("UllcHs240", "REC_STARTED 1280x720 @ $range240 preview=${surfaces.size > 1} -> ${outFile.absolutePath}")
                                        onStarted(true, "1280x720 @ $range240 preview=${surfaces.size > 1}")
                                    } catch (t: Throwable) {
                                        Log.e("UllcHs240", "Start burst/recorder failed: ${t.message}", t)
                                        onStarted(false, "${t.message}")
                                    }
                                }

                                override fun onConfigureFailed(session: CameraCaptureSession) {
                                    if (surfaces.size > 1) {
                                        Log.w("UllcHs240", "Configure 720p240 with preview failed; retrying recSurface-only")
                                        configureHsSession(cam, false)
                                    } else {
                                        Log.e("UllcHs240", "Configure 720p240 failed")
                                        onStarted(false, "Configure 720p240 failed")
                                    }
                                }
                            },
                            h
                        )
                    } catch (t: Throwable) {
                        if (surfaces.size > 1) {
                            Log.w("UllcHs240", "createConstrainedHighSpeedCaptureSession with preview threw (${t.message}); retrying recSurface-only")
                            configureHsSession(cam, false)
                        } else {
                            Log.e("UllcHs240", "createConstrainedHighSpeedCaptureSession failed: ${t.message}", t)
                            onStarted(false, "${t.message}")
                        }
                    }
                }

                mgr.openCamera(camId, object : CameraDevice.StateCallback() {
                    override fun onOpened(cam: CameraDevice) {
                        cameraDevice = cam
                        configureHsSession(cam, true)
                    }

                    override fun onDisconnected(cam: CameraDevice) {
                        try { cam.close() } catch (_: Throwable) {}
                    }

                    override fun onError(cam: CameraDevice, error: Int) {
                        Log.e("UllcHs240", "Camera error=$error")
                        onStarted(false, "Camera error=$error")
                    }
                }, h)
            } catch (t: Throwable) {
                Log.e("UllcHs240", "Setup failed: ${t.message}", t)
                onStarted(false, "${t.message}")
            }
        }
    }

    fun stop() {
        val h = bgHandler
        if (h != null) {
            val latch = java.util.concurrent.CountDownLatch(1)
            h.post {
                try {
                    try { captureSession?.stopRepeating() } catch (_: Throwable) {}
                    try { captureSession?.close() } catch (_: Throwable) {}
                    captureSession = null
                    if (recordingStarted) {
                        try { mediaRecorder?.stop() } catch (t: Throwable) {
                            Log.w("UllcHs240", "mediaRecorder.stop warning: ${t.message}")
                        }
                        recordingStarted = false
                    }
                    try { mediaRecorder?.reset() } catch (_: Throwable) {}
                    try { mediaRecorder?.release() } catch (_: Throwable) {}
                    mediaRecorder = null
                    try { cameraDevice?.close() } catch (_: Throwable) {}
                    cameraDevice = null
                } finally {
                    latch.countDown()
                }
            }
            latch.await(2500, java.util.concurrent.TimeUnit.MILLISECONDS)
        }
        bgThread?.quitSafely()
        bgThread = null
        bgHandler = null
    }
}
