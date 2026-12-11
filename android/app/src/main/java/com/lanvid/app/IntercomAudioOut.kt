package com.lanvid.app

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioDeviceInfo
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.os.Build

/**
 * Intercom loudspeaker path, opened once per camera session and kept playing silence until the intercom is switched on.
 *
 * Opening an output or changing the audio mode/route while the camera microphone records makes the Android audio HAL
 * restart the input (0.2 s lost on a Galaxy S21, 1.6 s on a Pixel 3). So the output and its route are set up before the
 * microphone starts, and AudioManager.mode is never touched.
 */
class IntercomAudioOut(private val context: Context) {
    private val lock = Any()
    private var session: Session? = null

    /** The intercom is on: play what the director says. Off: silence. */
    @Volatile var active = false
    @Volatile var muted = false

    private class Session(val track: AudioTrack) {
        @Volatile var run = true
        var thread: Thread? = null
    }

    val isOpen: Boolean get() = synchronized(lock) { session != null }

    fun open(speakerOut: Boolean) {
        synchronized(lock) {
            if (session != null) return
            val am = context.getSystemService(Context.AUDIO_SERVICE) as? AudioManager
            // With a headset attached the route waits for the intercom itself: taking a Bluetooth headset into call
            // mode would also move the programme microphone to it.
            if (am != null && !hasExternalOutput(am)) applyRoute(am, speakerOut)
            val minBuf = AudioTrack.getMinBufferSize(RATE, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_FLOAT)
            val track = runCatching {
                AudioTrack.Builder()
                    .setAudioAttributes(
                        AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                            .build()
                    )
                    .setAudioFormat(
                        AudioFormat.Builder()
                            .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
                            .setSampleRate(RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                            .build()
                    )
                    .setBufferSizeInBytes(minBuf.coerceAtLeast(CHUNK * 4 * 2))
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
                    .build()
            }.getOrNull() ?: return
            if (track.state != AudioTrack.STATE_INITIALIZED) {
                track.release()
                return
            }
            val s = Session(track)
            s.thread = Thread({ playLoop(s) }, "LanVidIntercomOut").apply { start() }
            session = s
        }
    }

    fun close() {
        synchronized(lock) {
            val s = session ?: return
            session = null
            s.run = false
            runCatching { s.thread?.join(500) }
            val am = context.getSystemService(Context.AUDIO_SERVICE) as? AudioManager ?: return
            @Suppress("DEPRECATION")
            runCatching {
                if (Build.VERSION.SDK_INT >= 31) am.clearCommunicationDevice() else am.isSpeakerphoneOn = false
            }
        }
    }

    private fun playLoop(s: Session) {
        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO)
        val pcm = FloatArray(CHUNK) // 10 ms mono: 1:2 with the 20 ms Opus packets
        try {
            s.track.play()
            while (s.run) {
                if (active) {
                    LanVidNative.nativeIntercomPullRx(pcm, CHUNK)
                    if (muted) pcm.fill(0f)
                } else {
                    pcm.fill(0f)
                }
                if (s.track.write(pcm, 0, CHUNK, AudioTrack.WRITE_BLOCKING) < 0) Thread.sleep(10)
            }
        } catch (_: Exception) {
        } finally {
            runCatching { s.track.stop() }
            runCatching { s.track.release() }
        }
    }

    companion object {
        private const val RATE = 48000
        private const val CHUNK = 480

        private fun hasExternalOutput(am: AudioManager): Boolean = am.getDevices(AudioManager.GET_DEVICES_OUTPUTS).any {
            it.type == AudioDeviceInfo.TYPE_WIRED_HEADSET ||
                it.type == AudioDeviceInfo.TYPE_WIRED_HEADPHONES ||
                it.type == AudioDeviceInfo.TYPE_USB_HEADSET ||
                it.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO ||
                it.type == AudioDeviceInfo.TYPE_BLUETOOTH_A2DP ||
                (Build.VERSION.SDK_INT >= 31 && it.type == AudioDeviceInfo.TYPE_BLE_HEADSET)
        }

        @Suppress("DEPRECATION")
        fun applyRoute(am: AudioManager, speakerOut: Boolean) {
            runCatching {
                val hasExternal = hasExternalOutput(am)
                if (Build.VERSION.SDK_INT >= 31) {
                    if (hasExternal) {
                        val pref = am.availableCommunicationDevices.firstOrNull {
                            it.type == AudioDeviceInfo.TYPE_WIRED_HEADSET ||
                                it.type == AudioDeviceInfo.TYPE_USB_HEADSET ||
                                it.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO ||
                                it.type == AudioDeviceInfo.TYPE_BLE_HEADSET
                        }
                        if (pref == null) am.clearCommunicationDevice()
                        else if (am.communicationDevice?.id != pref.id) am.setCommunicationDevice(pref)
                    } else {
                        val target = if (speakerOut) AudioDeviceInfo.TYPE_BUILTIN_SPEAKER
                        else AudioDeviceInfo.TYPE_BUILTIN_EARPIECE
                        val dev = am.availableCommunicationDevices.firstOrNull { it.type == target }
                        // Re-selecting the current device is not free on every HAL.
                        if (dev != null && am.communicationDevice?.id != dev.id) am.setCommunicationDevice(dev)
                    }
                } else {
                    val want = !hasExternal && speakerOut
                    if (am.isSpeakerphoneOn != want) am.isSpeakerphoneOn = want
                }
            }
        }
    }
}
