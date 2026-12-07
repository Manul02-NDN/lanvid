package com.lanvid.app.ui

import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.lanvid.app.Camera2Streamer
import com.lanvid.app.LanVidNative
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File

private fun findHardwareEncoderComponent(mime: String): String {
    val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
    for (info in list.codecInfos) {
        if (!info.isEncoder) continue
        if (!info.supportedTypes.any { it.equals(mime, ignoreCase = true) }) continue
        val isHw = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            info.isHardwareAccelerated && !info.isSoftwareOnly
        } else {
            val low = info.name.lowercase()
            !low.startsWith("omx.google.") &&
                !low.startsWith("c2.google.") &&
                !low.startsWith("c2.android.") &&
                !low.contains(".sw.")
        }
        if (isHw) return info.name
    }
    return ""
}

@Composable
fun UllcLabMonitorSection(cameraStreamer: Camera2Streamer) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()

    val labDir = remember {
        (context.getExternalFilesDir("ullc_lab") ?: File(context.filesDir, "ullc_lab")).apply { mkdirs() }
    }
    val h264Hw = remember { findHardwareEncoderComponent("video/avc") }
    val hevcHw = remember { findHardwareEncoderComponent("video/hevc") }

    val scenes = remember {
        listOf(
            "static_tripod" to "1. Штатив",
            "pan_roll_imu" to "2. Пан+Крен",
            "person_track_10ms" to "3. Рух 1/100",
            "low_light" to "4. Low-Light"
        )
    }

    var selectedScene by remember { mutableStateOf("static_tripod") }
    var lockShutter10ms by remember { mutableStateOf(true) }
    var enableOis by remember { mutableStateOf(false) } // OFF for Scene 1 (tripod), ON for Scenes 2..4
    var includeHevc by remember { mutableStateOf(true) }
    var isCapturing by remember { mutableStateOf(false) }
    var capFrames by remember { mutableIntStateOf(0) }
    var capMax by remember { mutableIntStateOf(360) }
    var isReplaying by remember { mutableStateOf(false) }
    var liveMeanY by remember { mutableFloatStateOf(cameraStreamer.labPreviewMeanY) }
    var liveIso10ms by remember { mutableIntStateOf(cameraStreamer.labPredictedIso10ms) }
    var liveBoost by remember { mutableIntStateOf(cameraStreamer.labPreviewAeBoost) }
    var livePhysId by remember { mutableStateOf(cameraStreamer.labActivePhysicalId) }
    val effectiveTag = remember(selectedScene, enableOis) {
        if (selectedScene == "pan_roll_imu" && !enableOis) "pan_roll_imu_ois_off" else selectedScene
    }
    var statusLine by remember { mutableStateOf("Готово · папка: ${labDir.absolutePath}") }
    var lastY4mPath by remember(effectiveTag) {
        val f = File(labDir, "$effectiveTag.y4m")
        mutableStateOf(if (f.exists()) f.absolutePath else "")
    }
    val selectedSceneTitle = remember(selectedScene, enableOis) {
        val base = scenes.firstOrNull { it.first == selectedScene }?.second ?: selectedScene
        if (selectedScene == "pan_roll_imu" && !enableOis) "$base · OIS OFF" else base
    }

    LaunchedEffect(isCapturing, isReplaying) {
        while (!isCapturing && !isReplaying) {
            liveMeanY = cameraStreamer.labPreviewMeanY
            liveIso10ms = cameraStreamer.labPredictedIso10ms
            liveBoost = cameraStreamer.labPreviewAeBoost
            livePhysId = cameraStreamer.labActivePhysicalId
            delay(300L)
        }
    }

    LaunchedEffect(isReplaying) {
        while (isReplaying) {
            statusLine = withContext(Dispatchers.IO) { LanVidNative.nativeUllcLabGetStatus() }
            delay(250L)
        }
    }

    var showDevLab by remember { mutableStateOf(false) }

    HorizontalDivider(color = Studio.border)
    Row(
        Modifier
            .fillMaxWidth()
            .background(Studio.surface2, RoundedCornerShape(10.dp))
            .border(0.75.dp, Studio.border, RoundedCornerShape(10.dp))
            .clickableNoRipple { showDevLab = !showDevLab }
            .padding(horizontal = 10.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween
    ) {
        Text(
            "Для розробників (ULLC Lab .y4m)",
            style = Bm.sans(11.5.sp, FontWeight.Medium),
            color = Studio.text2
        )
        Text(
            if (showDevLab) "▲ Сховати" else "▼ Відкрити",
            style = Bm.mono(10.5.sp, FontWeight.SemiBold),
            color = Studio.accent
        )
    }
    if (!showDevLab) return

    Text(
        "ULLC Lab (Ворота M1 — 1080p60 Raw + 500 Гц IMU + ASIC Replay)",
        style = Bm.sans(11.5.sp, FontWeight.SemiBold),
        color = Studio.accent,
        modifier = Modifier.padding(top = 4.dp)
    )

    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        Chip("AVC: ${h264Hw.ifBlank { "не знайдено" }}", if (h264Hw.isNotBlank()) Studio.green else Studio.amber)
        if (hevcHw.isNotBlank()) {
            Chip("HEVC: $hevcHw", Studio.violet)
        }
        if (livePhysId.isNotBlank()) {
            Chip("Lens #$livePhysId", Studio.text2)
        }
    }

    // Live photometric meter so Scenes 1..3 hit Y_bar in [90, 145] & ISO_10ms <= 800
    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        val yOk = if (selectedScene == "low_light") liveMeanY >= 25f else (liveMeanY in 85f..150f)
        val isoOk = !lockShutter10ms || liveIso10ms <= 800
        Chip("Ȳ=%.0f (ціль 90..145)".format(liveMeanY), if (yOk) Studio.green else Studio.amber)
        if (lockShutter10ms) {
            Chip(
                "ISO@10мс=$liveIso10ms (буст %.2f×)".format(liveBoost / 100f),
                if (isoOk) Studio.green else Studio.amber
            )
        } else {
            Chip("Scene 4: AE Lock", Studio.violet)
        }
    }

    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        scenes.forEach { (id, label) ->
            StudioPill(label, selectedScene == id) {
                if (!isCapturing && !isReplaying) {
                    selectedScene = id
                    lockShutter10ms = (id != "low_light")
                    enableOis = (id != "static_tripod")
                }
            }
        }
    }

    SwitchRow("Ручна витримка 10 мс (1/100с, AE OFF)", lockShutter10ms, enabled = !isCapturing && !isReplaying) {
        lockShutter10ms = it
    }
    SwitchRow("Апаратний OIS (OFF=Штатив, ON=З рук)", enableOis, enabled = !isCapturing && !isReplaying) {
        enableOis = it
    }
    SwitchRow("Включити HEVC у матрицю реплею", includeHevc, enabled = !isCapturing && !isReplaying) {
        includeHevc = it
    }

    Row(
        Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        val capBg = if (isCapturing) Studio.red else Studio.accent
        Box(
            Modifier
                .weight(1f)
                .height(36.dp)
                .background(capBg, RoundedCornerShape(9.dp))
                .clickableNoRipple {
                    if (isReplaying) return@clickableNoRipple
                    if (isCapturing) {
                        cameraStreamer.stopUllcLabRawCapture()
                    } else {
                        capFrames = 0
                        val captureTag = effectiveTag
                        val started = cameraStreamer.startUllcLabRawCapture(
                            outDir = labDir.absolutePath,
                            sceneTag = captureTag,
                            maxFrames = 360, // 6.0 s @ 60 fps (~1.12 GB, safe on 8 GB S21)
                            lock10msShutter = lockShutter10ms,
                            enableHardwareOis = enableOis,
                            isoOverride = if (selectedScene == "low_light") 1200 else 400,
                            onProgress = { cur, tot ->
                                capFrames = cur
                                capMax = tot
                                statusLine = "Запис $captureTag: $cur / $tot кадрів..."
                            },
                            onFinished = { jsonStr ->
                                isCapturing = false
                                val o = runCatching { JSONObject(jsonStr) }.getOrNull()
                                val ok = o?.optBoolean("ok", false) == true
                                val y4m = o?.optString("y4m_path", "") ?: ""
                                if (ok && y4m.isNotBlank()) {
                                    lastY4mPath = y4m
                                    val meanY = o.optDouble("mean_y", 0.0)
                                    val imuHz = o.optDouble("imu_hz", 0.0)
                                    statusLine = "Збережено ${File(y4m).name} (${o.optInt("frames", 0)} к. · Ȳ=%.0f · IMU=%.0f Гц)".format(meanY, imuHz)
                                } else {
                                    statusLine = "Помилка запису: $jsonStr"
                                }
                            }
                        )
                        if (started) {
                            isCapturing = true
                            statusLine = "Виділено RAM · старт запису ($selectedSceneTitle)..."
                        } else {
                            statusLine = "Не вдалося стартувати запис (перевірте 1080p60 та вільну RAM)"
                        }
                    }
                },
            contentAlignment = Alignment.Center
        ) {
            Text(
                if (isCapturing) "Стоп ($capFrames/$capMax)" else "1. Запис [$selectedSceneTitle]",
                style = Bm.sans(11.sp, FontWeight.SemiBold),
                color = Color.White
            )
        }

        val canReplay = !isCapturing && !isReplaying && lastY4mPath.isNotBlank() && h264Hw.isNotBlank()
        Box(
            Modifier
                .weight(1f)
                .height(36.dp)
                .background(if (canReplay) Studio.surface3 else Studio.surface2, RoundedCornerShape(9.dp))
                .border(0.75.dp, if (canReplay) Studio.borderStrong else Studio.border, RoundedCornerShape(9.dp))
                .clickableNoRipple {
                    if (!canReplay) return@clickableNoRipple
                    isReplaying = true
                    val y4m = lastY4mPath
                    val tag = effectiveTag
                    scope.launch {
                        val resJson = withContext(Dispatchers.IO) {
                            LanVidNative.nativeUllcLabRunReplaySuite(
                                y4m,
                                labDir.absolutePath,
                                tag,
                                h264Hw,
                                hevcHw,
                                includeHevc && hevcHw.isNotBlank()
                            )
                        }
                        isReplaying = false
                        val ok = runCatching { JSONObject(resJson).optBoolean("ok", false) }.getOrDefault(false)
                        statusLine = if (ok) {
                            "Готово: ${tag}_replay_summary.json"
                        } else {
                            "Помилка реплею: $resJson"
                        }
                    }
                },
            contentAlignment = Alignment.Center
        ) {
            Text(
                if (isReplaying) "Прогін ASIC..." else "2. Прогін [$selectedSceneTitle]",
                style = Bm.sans(11.sp, FontWeight.SemiBold),
                color = if (canReplay) Studio.text else Studio.text3
            )
        }
    }

    Text(
        statusLine,
        style = Bm.mono(10.sp, FontWeight.Medium),
        color = Studio.text2
    )
}
