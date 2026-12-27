package com.lanvid.app

import android.annotation.SuppressLint
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioPlaybackCaptureConfiguration
import android.media.AudioRecord
import android.media.MediaRecorder
import android.media.audiofx.AcousticEchoCanceler
import android.media.projection.MediaProjection
import android.os.Build
import android.os.SystemClock
import android.util.Log
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Low-latency 48 kHz Stereo PCM16 audio streamer (5 ms = 240 frames per UDP packet)
 * supporting both Microphone and Android 10+ internal system audio (AudioPlaybackCapture).
 */
class AudioInputStreamer {
    private val lock = Any()
    private val running = AtomicBoolean(false)
    private var worker: Thread? = null
    @Volatile private var activeRecorder: AudioRecord? = null
    @Volatile private var micSource = false

    /** Runs before the microphone opens: the intercom output must already be up by then. */
    @Volatile var beforeMicStart: (() -> Unit)? = null

    // The intercom takes its voice from this one capture: a second AudioRecord would make the HAL reconfigure the input.
    private val tapQueue = ArrayBlockingQueue<FloatArray>(20) // 100 ms
    @Volatile var tapEnabled = false
        set(v) {
            tapQueue.clear()
            field = v
        }
    val isMicCapturing: Boolean get() = micSource && running.get() && worker?.isAlive == true

    /** Next 5 ms of 48 kHz mono microphone, or null on timeout. */
    fun pollTap(timeoutMs: Long): FloatArray? = tapQueue.poll(timeoutMs, TimeUnit.MILLISECONDS)

    @SuppressLint("MissingPermission")
    fun start(mediaProjection: MediaProjection? = null): Boolean {
        stop()
        micSource = mediaProjection == null
        if (micSource) runCatching { beforeMicStart?.invoke() }
        val sampleRate = 48000
        val channels = 2
        val chunkFrames = 240 // 5.0 ms per UDP packet
        val minBuf = AudioRecord.getMinBufferSize(
            sampleRate,
            AudioFormat.CHANNEL_IN_STEREO,
            AudioFormat.ENCODING_PCM_16BIT
        ).coerceAtLeast(chunkFrames * channels * 4)

        val format = AudioFormat.Builder()
            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
            .setSampleRate(sampleRate)
            .setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
            .build()

        val recorder: AudioRecord = try {
            if (mediaProjection != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                val capCfg = AudioPlaybackCaptureConfiguration.Builder(mediaProjection)
                    .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                    .addMatchingUsage(AudioAttributes.USAGE_GAME)
                    .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                    .build()
                AudioRecord.Builder()
                    .setAudioFormat(format)
                    .setBufferSizeInBytes(minBuf)
                    .setAudioPlaybackCaptureConfig(capCfg)
                    .build()
            } else {
                AudioRecord.Builder()
                    .setAudioSource(MediaRecorder.AudioSource.VOICE_COMMUNICATION)
                    .setAudioFormat(format)
                    .setBufferSizeInBytes(minBuf)
                    .build()
            }
        } catch (_: Exception) {
            return false
        }

        if (recorder.state != AudioRecord.STATE_INITIALIZED) {
            recorder.release()
            return false
        }

        // Gate M9: Explicitly attach hardware AcousticEchoCanceler on the mic capture session
        // so pre-warmed loudspeaker intercom (USAGE_VOICE_COMMUNICATION) never feeds back into the camera mic.
        val aec: AcousticEchoCanceler? = if (micSource && AcousticEchoCanceler.isAvailable()) {
            runCatching {
                AcousticEchoCanceler.create(recorder.audioSessionId)?.apply {
                    enabled = true
                    Log.i("LanVidAudioIn", "Hardware AEC attached (session=${recorder.audioSessionId}, enabled=$enabled)")
                }
            }.getOrNull()
        } else null

        synchronized(lock) {
            activeRecorder = recorder
            running.set(true)
            try {
                recorder.startRecording()
            } catch (_: Exception) {
                running.set(false)
                activeRecorder = null
                runCatching { aec?.release() }
                recorder.release()
                return false
            }
            worker = Thread({
                android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO)
                val pcm = ShortArray(chunkFrames * channels)
                var lastReadMs = 0L
                var maxGapMs = 0L
                var reportMs = SystemClock.elapsedRealtime()
                try {
                    while (running.get()) {
                        val read = recorder.read(pcm, 0, pcm.size)
                        if (read < 0) {
                            break // Error / stopped / device disconnected
                        }
                        if (read > 0) {
                            val frames = read / channels
                            if (frames > 0) {
                                val now = SystemClock.elapsedRealtime()
                                if (lastReadMs != 0L) maxGapMs = maxOf(maxGapMs, now - lastReadMs)
                                lastReadMs = now
                                if (now - reportMs >= 10_000L) {
                                    Log.i("LanVidAudioIn", "max gap between reads $maxGapMs ms")
                                    maxGapMs = 0L
                                    reportMs = now
                                }
                                val audioTs = android.media.AudioTimestamp()
                                val audioPtsUs = if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.N &&
                                    recorder.getTimestamp(audioTs, android.media.AudioTimestamp.TIMEBASE_MONOTONIC) == android.media.AudioRecord.SUCCESS &&
                                    audioTs.nanoTime > 0L) {
                                    audioTs.nanoTime / 1000L
                                } else {
                                    System.nanoTime() / 1000L
                                }
                                LanVidNative.nativePushAudioPcm16(pcm, frames, sampleRate, channels, audioPtsUs)
                                if (tapEnabled) {
                                    // Non-blocking: a slow intercom never delays the programme audio.
                                    tapQueue.offer(FloatArray(frames) { i -> (pcm[2 * i] + pcm[2 * i + 1]) / 65536f })
                                }
                            }
                        }
                    }
                } finally {
                    runCatching { aec?.release() }
                    try { recorder.stop() } catch (_: Exception) {}
                    try { recorder.release() } catch (_: Exception) {}
                    if (activeRecorder === recorder) {
                        activeRecorder = null
                    }
                }
            }, "LanVidAudioIn").apply { start() }
        }
        return true
    }

    fun stop() {
        running.set(false)
        val rec: AudioRecord?
        val t: Thread?
        synchronized(lock) {
            rec = activeRecorder
            t = worker
            worker = null
        }
        // Unblock any blocking recorder.read() immediately
        if (rec != null) {
            try { rec.stop() } catch (_: Exception) {}
        }
        try { t?.join(500) } catch (_: InterruptedException) {}
    }
}
