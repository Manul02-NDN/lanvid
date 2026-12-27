package com.lanvid.app

import android.view.Surface
import org.json.JSONArray
import org.json.JSONObject
import java.nio.ByteBuffer

data class LanPeer(
    val ip: String,
    val port: Int,
    val name: String,
    val os: String,
    val simd: String,
    val rttMs: Int,
    val role: String = "",
    val tallyPort: Int = 5022
) {
    val roleBadge: String
        get() = when (role.lowercase()) {
            "video" -> "[VIDEO]"
            "intercom" -> "[INTERCOM]"
            "audio" -> "[AUDIO]"
            else -> "[STUDIO]"
        }

    val isIntercomPeer: Boolean
        get() = role.equals("intercom", ignoreCase = true)

    val isVideoReceiver: Boolean
        get() {
            val r = role.lowercase()
            return r != "audio" && r != "intercom" && r != "camera" && r != "duo"
        }
}

data class SenderStats(
    val running: Boolean = false,
    val width: Int = 0,
    val height: Int = 0,
    val fps: Double = 0.0,
    val mbps: Double = 0.0,
    val encMs: Double = 0.0,
    val quality: Int = 80,
    val lossPct: Double = 0.0,
    val audioKbps: Double = 0.0,
    val framesSent: Long = 0
)

data class ReceiverStats(
    val running: Boolean = false,
    val width: Int = 0,
    val height: Int = 0,
    val fps: Double = 0.0,
    val mbps: Double = 0.0,
    val latP50: Double = 0.0,
    val latP99: Double = 0.0,
    val lossPct: Double = 0.0,
    val fecRecovered: Long = 0,
    val audioKbps: Double = 0.0,
    val audioBufMs: Double = 0.0
)

data class UllcLiveState(
    val running: Boolean = false,
    val remoteControlled: Boolean = false,
    val sessionRev: Long = 0L,
    val rxIp: String = "",
    val rxPort: Int = 51220,
    val audioPort: Int = 5006,
    val icPort: Int = 5022,
    val width: Int = 1920,
    val height: Int = 1080,
    val fps: Int = 60,
    val onAirKbps: Int = 35000,
    val previewKbps: Int = 12000,
    val autoTally: Boolean = true,
    val tallyOnAir: Int = 0,
    val instMbps: Double = 0.0,
    val avgMbps: Double = 0.0,
    val targetKbps: Int = 35000,
    val encMs: Double = 0.0,
    val gpuMs: Double = 0.0,
    val ransMs: Double = 0.0,
    val rttMs: Double = 0.0,
    val tHalP50Ms: Double = 0.0,
    val tHalP95Ms: Double = 0.0,
    val sensorFps: Double = 60.0,
    val gpuName: String = "",
    val gpuFreqMhz: Double = 0.0,
    val cleanSlots: Int = 5,
    val epochId: Int = 1,
    val thermalStatus: Int = 0,
    val warmStandby: Boolean = false,
    val framesEncoded: Long = 0L,
    val camCtrlRev: Long = 0L,
    val remLens: Int = 255,
    val remAfMode: Int = 0,
    val remAeLock: Int = 255,
    val remCtrlFlags: Int = 0,
    val remZoomX100: Int = 0,
    val remFocusPermil: Int = 500,
    val remEvX10: Int = -32768,
    val colorCtrlRev: Long = 0L,
    val remMatchRole: Int = 0,
    val remColorAeLock: Int = 255,
    val remColorWbMode: Int = 255,
    val remColorFlags: Int = 2,
    val remColorEvX100: Int = -32768,
    val remColorWbKelvin: Int = 0,
    val remColorWbTint: Int = -32768,
    val remColorCtrlSeq: Long = 0L
)

object LanVidNative {
    init {
        System.loadLibrary("lanvid_core")
        System.loadLibrary("lanvid_jni")
    }

    @JvmStatic external fun nativeInit(): Int
    @JvmStatic external fun nativeGetVersion(): String
    @JvmStatic external fun nativeGetSimdInfo(): String
    @JvmStatic external fun nativeEnumerateDevices(): String
    @JvmStatic external fun nativeScanLan(timeoutMs: Int): String
    @JvmStatic external fun nativeScanLanPort(timeoutMs: Int, discoveryPort: Int): String
    @JvmStatic external fun nativeSenderAddDestination(ip: String, port: Int): Boolean
    @JvmStatic external fun nativeSenderRemoveDestination(ip: String, port: Int): Boolean
    @JvmStatic external fun nativeSenderClearExtraDestinations()

    @JvmStatic external fun nativeStartSender(
        destIp: String,
        destPort: Int,
        width: Int,
        height: Int,
        fps: Int,
        quality: Int,
        fecGroup: Int,
        adaptive: Boolean,
        codec: Int,
        bitrateKbps: Int
    ): Boolean

    @JvmStatic external fun nativeSetAudioLatencyMs(latencyMs: Int)

    @JvmStatic external fun nativeSetPipelineProfile(profile: Int)

    @JvmStatic external fun nativeStopSender()

    @JvmStatic external fun nativePushYuv420(
        yBuf: ByteBuffer,
        uBuf: ByteBuffer,
        vBuf: ByteBuffer,
        width: Int,
        height: Int,
        yStride: Int,
        uStride: Int,
        vStride: Int,
        uvPixelStride: Int,
        rotationDeg: Int,
        mirrorH: Boolean,
        timestampUs: Long = 0L
    ): Boolean

    @JvmStatic external fun nativePushRgba(
        rgbaBuf: ByteBuffer,
        width: Int,
        height: Int,
        stride: Int
    ): Boolean

    @JvmStatic external fun nativePushAudioPcm16(
        pcm: ShortArray,
        numFrames: Int,
        sampleRate: Int,
        channels: Int,
        timestampUs: Long = 0L
    ): Boolean

    // Gate M5.2 Production ULLC v12.2 LVSP Server & Live Transmitter
    @JvmStatic external fun nativeUllcStreamIdFromUuid(uuid: String): Int
    @JvmStatic external fun nativeUllcCamServerStart(
        uuid: String,
        name: String,
        codecsCsv: String,
        preferredPort: Int
    ): Int
    @JvmStatic external fun nativeUllcCamServerStop()

    @JvmStatic external fun nativeUllcTxStart(
        dstIp: String,
        dstPort: Int,
        streamId: Int,
        targetMbps: Int,
        lossInjectPct: Int,
        auditHash: Boolean
    ): Boolean

    @JvmStatic external fun nativeUllcTxStartEx(
        dstIp: String,
        dstPort: Int,
        streamId: Int,
        width: Int,
        height: Int,
        onAirKbps: Int,
        previewKbps: Int,
        autoTallyBitrate: Boolean,
        initialTallyOnAir: Boolean,
        enableWarmStandby: Boolean
    ): Boolean

    @JvmStatic external fun nativeUllcTxStop()

    @JvmStatic external fun nativeUllcTxReconfigure(
        onAirKbps: Int,
        previewKbps: Int,
        autoTallyBitrate: Boolean,
        width: Int,
        height: Int
    ): Int

    @JvmStatic external fun nativeUllcTxSetTargetFps(targetFps: Int)

    @JvmStatic external fun nativeUllcTxBumpEpoch(fxPx: Float, fyPx: Float): Int

    @JvmStatic external fun nativeUllcTxSetThermalStatus(thermalStatus: Int)

    @JvmStatic external fun nativeUllcTxSetBatteryStatus(batteryPct: Int, charging: Boolean)

    @JvmStatic external fun nativeUllcReportPhysColorState(
        physCaps: Int,
        limitFlags: Int,
        appliedEvX100: Int,
        appliedWbKelvin: Int,
        appliedWbTint: Int,
        minEvX100: Int,
        maxEvX100: Int,
        matchRole: Int,
        antibanding50Hz: Boolean,
        appliedCtrlSeq: Long,
        broadcastNow: Boolean
    )

    @JvmStatic external fun nativeUllcTxPushYuv420(
        yBuf: ByteBuffer,
        uBuf: ByteBuffer,
        vBuf: ByteBuffer,
        yStride: Int,
        uvRowStride: Int,
        uvPixelStride: Int,
        width: Int,
        height: Int,
        tsNs: Long,
        expNs: Long,
        tHalNs: Long,
        onAvailMonoNs: Long
    ): Boolean

    @JvmStatic external fun nativeUllcTxPushOis(tsNs: Long, dxPx: Float, dyPx: Float)

    @JvmStatic external fun nativeUllcAhbSupported(): Boolean

    @JvmStatic external fun nativeUllcAhbCreateReader(
        width: Int,
        height: Int,
        maxImages: Int,
        highSpeedVideo: Boolean,
        decimateStep: Int,
        tsIsRealtime: Boolean
    ): Surface?

    @JvmStatic external fun nativeUllcAhbUpdateExposureNs(expNs: Long)

    @JvmStatic external fun nativeUllcAhbDestroyReader()

    @JvmStatic external fun nativeUllcAhbRxCount(): Long

    @JvmStatic external fun nativeUllcTxGetSummary(): String

    @JvmStatic external fun nativeUllcTxGetLiveJson(): String

    @JvmStatic external fun nativeBindHardwareBufferOes(hardwareBuffer: Any?, oesTexId: Int): Boolean

    @JvmStatic external fun nativeGetSenderStatsJson(): String

    @JvmStatic external fun nativeStartReceiver(
        port: Int,
        audioTargetMs: Double,
        deviceName: String
    ): Boolean

    @JvmStatic external fun nativeStopReceiver()
    @JvmStatic external fun nativeSetReceiverSurface(surface: Surface?)
    @JvmStatic external fun nativeSetVolume(vol: Float)
    @JvmStatic external fun nativeGetReceiverStatsJson(): String

    // Tally (Standby / Preview / Program) & Full-Duplex Intercom (Director <-> Camera)
    @JvmStatic external fun nativeTallyConnect(studioIp: String, studioPort: Int, cameraId: Int, label: String): Boolean
    @JvmStatic external fun nativeTallyDisconnect()
    @JvmStatic external fun nativeIntercomConnect(intercomIp: String, intercomPort: Int, cameraId: Int, label: String): Boolean
    @JvmStatic external fun nativeIntercomDisconnect()
    @JvmStatic external fun nativeTallyPollJson(batteryPct: Int, tempC: Int): String
    @JvmStatic external fun nativeForceKeyframe()
    @JvmStatic external fun nativeSetSenderBitrateKbps(bitrateKbps: Int)
    @JvmStatic external fun nativeSetSenderCodec(codec: Int)
    @JvmStatic external fun nativeSetSenderFps(fps: Int)
    @JvmStatic external fun nativeSetCaptureTelemetry(
        imageProfile: Int,
        colorRange: Int,
        sensorIso: Int,
        actualFps: Double
    )
    @JvmStatic external fun nativeGetSenderTallyState(): Int
    @JvmStatic external fun nativeSetSenderFecGroup(fecGroup: Int)
    @JvmStatic external fun nativeSetSenderAdaptive(enabled: Boolean)
    @JvmStatic external fun nativeSendVideoConfigSync(
        camNum: Int,
        camTag: String,
        resPreset: Int,
        fps: Int,
        codec: Int,
        bitrateKbps: Int,
        delayMs: Int,
        fixedDelay: Boolean,
        lens: Int
    ): Boolean
    @JvmStatic external fun nativeIntercomSetState(talk: Boolean, listenMuted: Boolean, rxGain: Float, sidetone: Float)
    @JvmStatic external fun nativeIntercomSetVoiceConfig(
        micGain: Float,
        nrEnabled: Boolean,
        nrIntensity: Float,
        speechClarity: Boolean,
        bitrateKbps: Int,
        frameMs: Int,
        inbandFec: Boolean,
        dtx: Boolean,
        wifiRedundancy: Boolean
    )
    @JvmStatic external fun nativeIntercomRequestGroupJoin(groupId: Int)
    @JvmStatic external fun nativeIntercomTriggerCallChime()
    @JvmStatic external fun nativeIntercomPushMic(samples: FloatArray, frames: Int)
    @JvmStatic external fun nativeIntercomPullRx(outSamples: FloatArray, frames: Int): Int

    // ULLC Lab (Gate M1) raw 1080p60 capture & paced ASIC replay suite
    @JvmStatic external fun nativeUllcLabStartCapture(
        width: Int,
        height: Int,
        maxFrames: Int,
        gyroHz: Int
    ): Int

    @JvmStatic external fun nativeUllcLabPushYuv420(
        yBuf: ByteBuffer,
        uBuf: ByteBuffer,
        vBuf: ByteBuffer,
        yStride: Int,
        uvRowStride: Int,
        uvPixelStride: Int,
        sensorTsNs: Long,
        rawSensorTsNs: Long,
        exposureNs: Long,
        iso: Float,
        lensFocus: Float,
        focalMm: Float,
        fx: Float,
        fy: Float,
        cx: Float,
        cy: Float
    ): Int

    @JvmStatic external fun nativeUllcLabPushOis(
        tsNs: Long,
        xShift: Float,
        yShift: Float,
        rawXShift: Float,
        rawYShift: Float
    )

    @JvmStatic external fun nativeUllcLabFinishCapture(
        outDir: String,
        sceneTag: String,
        deviceModel: String,
        osVersion: String,
        tsClockSource: String,
        physicalCameraId: String,
        cropScaleS: Float,
        oisEnabled: Boolean,
        aeLocked: Boolean,
        fixedExposureNs: Long
    ): String

    @JvmStatic external fun nativeUllcLabRunReplaySuite(
        y4mPath: String,
        outDir: String,
        tagPrefix: String,
        h264HwName: String,
        hevcHwName: String,
        includeHevc: Boolean
    ): String

    @JvmStatic external fun nativeUllcLabGetStatus(): String

    fun scanLanPeers(timeoutMs: Int = 450): List<LanPeer> = parsePeersJson(nativeScanLan(timeoutMs), "")

    fun scanLanPeersOnPort(timeoutMs: Int = 350, discoveryPort: Int = 5025, defaultRole: String = ""): List<LanPeer> =
        parsePeersJson(nativeScanLanPort(timeoutMs, discoveryPort), defaultRole)

    private fun parsePeersJson(raw: String, defaultRole: String): List<LanPeer> {
        val arr = JSONArray(raw)
        return List(arr.length()) { i ->
            val o = arr.getJSONObject(i)
            val parsedRole = o.optString("role", "").ifBlank { defaultRole }
            LanPeer(
                ip = o.optString("ip"),
                port = o.optInt("port", 5006),
                name = o.optString("name", if (parsedRole == "intercom") "LanVid Intercom" else "Receiver"),
                os = o.optString("os", "?"),
                simd = o.optString("simd", "scalar"),
                rttMs = o.optInt("rtt_ms", 0),
                role = parsedRole,
                tallyPort = o.optInt("tport", 5022)
            )
        }
    }

    fun senderStats(): SenderStats {
        val o = JSONObject(nativeGetSenderStatsJson())
        return SenderStats(
            running = o.optInt("running", 0) != 0,
            width = o.optInt("width", 0),
            height = o.optInt("height", 0),
            fps = o.optDouble("fps", 0.0),
            mbps = o.optDouble("mbps", 0.0),
            encMs = o.optDouble("enc_ms", 0.0),
            quality = o.optInt("q", 80),
            lossPct = o.optDouble("loss", 0.0),
            audioKbps = o.optDouble("audio_kbps", 0.0),
            framesSent = o.optLong("frames", 0L)
        )
    }

    fun ullcLiveState(): UllcLiveState = runCatching {
        val o = JSONObject(nativeUllcTxGetLiveJson())
        UllcLiveState(
            running = o.optBoolean("running", false),
            remoteControlled = o.optBoolean("remote", false),
            sessionRev = o.optLong("rev", 0L),
            rxIp = o.optString("rxIp", ""),
            rxPort = o.optInt("rxPort", 51220),
            audioPort = o.optInt("audioPort", 5006),
            icPort = o.optInt("icPort", 5022),
            width = o.optInt("width", 1920),
            height = o.optInt("height", 1080),
            fps = o.optInt("fps", 60).coerceIn(15, 60),
            onAirKbps = o.optInt("onAirKbps", 35000),
            previewKbps = o.optInt("previewKbps", 12000),
            autoTally = o.optBoolean("autoTally", true),
            tallyOnAir = o.optInt("tallyOnAir", 0),
            instMbps = o.optDouble("instMbps", 0.0),
            avgMbps = o.optDouble("avgMbps", 0.0),
            targetKbps = o.optInt("targetKbps", 35000),
            encMs = o.optDouble("encMs", 0.0),
            gpuMs = o.optDouble("gpuMs", 0.0),
            ransMs = o.optDouble("ransMs", 0.0),
            rttMs = o.optDouble("rttMs", 0.0),
            tHalP50Ms = o.optDouble("tHalP50Ms", 0.0),
            tHalP95Ms = o.optDouble("tHalP95Ms", 0.0),
            sensorFps = o.optDouble("sensorFps", 60.0),
            gpuName = o.optString("gpuName", ""),
            gpuFreqMhz = o.optDouble("gpuFreqMhz", 0.0),
            cleanSlots = o.optInt("cleanSlots", 0),
            epochId = o.optInt("epochId", 1),
            thermalStatus = o.optInt("thermalStatus", 0),
            warmStandby = o.optBoolean("warmStandby", false),
            framesEncoded = o.optLong("framesEncoded", 0L),
            camCtrlRev = o.optLong("camCtrlRev", 0L),
            remLens = o.optInt("remLens", 255),
            remAfMode = o.optInt("remAfMode", 0),
            remAeLock = o.optInt("remAeLock", 255),
            remCtrlFlags = o.optInt("remCtrlFlags", 0),
            remZoomX100 = o.optInt("remZoomX100", 0),
            remFocusPermil = o.optInt("remFocusPermil", 500),
            remEvX10 = o.optInt("remEvX10", -32768),
            colorCtrlRev = o.optLong("colorCtrlRev", 0L),
            remMatchRole = o.optInt("remMatchRole", 0),
            remColorAeLock = o.optInt("remColorAeLock", 255),
            remColorWbMode = o.optInt("remColorWbMode", 255),
            remColorFlags = o.optInt("remColorFlags", 2),
            remColorEvX100 = o.optInt("remColorEvX100", -32768),
            remColorWbKelvin = o.optInt("remColorWbKelvin", 0),
            remColorWbTint = o.optInt("remColorWbTint", -32768),
            remColorCtrlSeq = o.optLong("remColorCtrlSeq", 0L)
        )
    }.getOrDefault(UllcLiveState())

    fun receiverStats(): ReceiverStats {
        val o = JSONObject(nativeGetReceiverStatsJson())
        return ReceiverStats(
            running = o.optInt("running", 0) != 0,
            width = o.optInt("width", 0),
            height = o.optInt("height", 0),
            fps = o.optDouble("fps", 0.0),
            mbps = o.optDouble("mbps", 0.0),
            latP50 = o.optDouble("lat_p50", 0.0),
            latP99 = o.optDouble("lat_p99", 0.0),
            lossPct = o.optDouble("loss", 0.0),
            fecRecovered = o.optLong("fec", 0L),
            audioKbps = o.optDouble("audio_kbps", 0.0),
            audioBufMs = o.optDouble("audio_buf", 0.0)
        )
    }
}
