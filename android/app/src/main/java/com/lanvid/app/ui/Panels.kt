package com.lanvid.app.ui

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.lanvid.app.LanPeer
import com.lanvid.app.ReceiverStats
import com.lanvid.app.SenderStats
import com.lanvid.app.UllcLiveState
import kotlin.math.ln
import kotlin.math.pow

enum class BroadcastMode(val label: String) {
    SENDER("TX"),
    RECEIVER("RX")
}

enum class CaptureSource(val title: String, val shortLabel: String) {
    BACK_CAM("Основна", "BACK"),
    FRONT_CAM("Фронтальна", "FRONT"),
    SCREEN("Екран", "SCRN")
}

enum class VideoCodecOption(val id: Int, val title: String, val shortLabel: String) {
    ULLC(3, "ULLC v12.2 (Ultra-Low Latency)", "ULLC"),
    H265(2, "HEVC", "HEVC"),
    H264(1, "H.264", "H264"),
    DCT(0, "LanVid DCT", "DCT")
}

enum class PipelineProfileOption(val id: Int, val labelUa: String, val labelEn: String) {
    STAGE_ULL(0, "Сцена / Ультранизька (<= 20 мс)", "Stage / Ultra-Low (<= 20 ms)"),
    BROADCAST_HQ(1, "Ефір HQ / Макс. якість (<= 100 мс)", "Broadcast HQ / Max Quality (<= 100 ms)");

    fun displayLabel(): String {
        val lang = java.util.Locale.getDefault().language
        return if (lang.equals("uk", ignoreCase = true) || lang.equals("ua", ignoreCase = true)) labelUa else labelEn
    }
}

enum class ImageProfileOption(val id: Int, val labelUa: String, val labelEn: String) {
    LOW_LIGHT_CLEAN(0, "Чиста картинка / Слабке світло (Auto 3DNR)", "Low-Light Clean (Auto 3DNR)"),
    STUDIO_SHARP(1, "Студія / Макс. різкість", "Studio / Max Sharpness"),
    HARDWARE_HEVC(2, "Апаратний HEVC", "Hardware HEVC");

    fun displayLabel(): String {
        val lang = java.util.Locale.getDefault().language
        return if (lang.equals("uk", ignoreCase = true) || lang.equals("ua", ignoreCase = true)) labelUa else labelEn
    }
}

enum class UllcBitrateProfile(val title: String, val shortLabel: String, val onAirMbps: Int, val autoTally: Boolean) {
    AUTO_TALLY("Авто Tally (40 / 12 Мбіт/с)", "Авто", 40, true),
    MBPS_6("6 Мбіт/с (Економ Wi-Fi)", "6M", 6, false),
    MBPS_10("10 Мбіт/с (Легкий Wi-Fi)", "10M", 10, false),
    MBPS_15("15 Мбіт/с (Стандарт Wi-Fi)", "15M", 15, false),
    MBPS_25("25 Мбіт/с (Висока якість)", "25M", 25, false),
    MBPS_40("40 Мбіт/с (Студія HQ — реком.)", "40M", 40, false),
    MBPS_55("55 Мбіт/с (Студія Майстер)", "55M", 55, false),
    MBPS_65("65 Мбіт/с (Максимум)", "65M", 65, false);

    val onAirKbps: Int get() = onAirMbps * 1000
    val previewKbps: Int get() = if (autoTally) 12_000 else onAirKbps

    companion object {
        fun fromKbps(onAirKbps: Int, autoTally: Boolean): UllcBitrateProfile {
            if (autoTally) return AUTO_TALLY
            val mbps = (onAirKbps / 1000).coerceAtLeast(1)
            return entries.filter { !it.autoTally }.minByOrNull { kotlin.math.abs(it.onAirMbps - mbps) } ?: MBPS_40
        }
    }
}

enum class AudioSourceOption(val id: Int, val title: String) {
    OFF(0, "Вимк."),
    SYSTEM(1, "Системний"),
    MIC(2, "Мікрофон")
}

enum class ResolutionPreset(val width: Int, val height: Int, val label: String) {
    HD_720(1280, 720, "720p"),
    FHD_1080(1920, 1080, "1080p"),
    UHD_4K(3840, 2160, "4K")
}

enum class HudTool(val title: String) {
    SOURCE("Джерело"),
    CODEC("Якість"),
    NETWORK("Мережа"),
    AUDIO("Аудіо"),
    MONITOR("Монітор")
}

data class HudUiState(
    val mode: BroadcastMode = BroadcastMode.SENDER,
    val source: CaptureSource = CaptureSource.BACK_CAM,
    val resolution: ResolutionPreset = ResolutionPreset.FHD_1080,
    val audioSource: AudioSourceOption = AudioSourceOption.MIC,
    val codec: VideoCodecOption = VideoCodecOption.ULLC,
    val pipelineProfile: PipelineProfileOption = PipelineProfileOption.STAGE_ULL,
    val gimbalMode: Boolean = false,
    val imageProfile: ImageProfileOption = ImageProfileOption.LOW_LIGHT_CLEAN,
    val ullcProfile: UllcBitrateProfile = UllcBitrateProfile.MBPS_40,
    val bitrateMbps: Double = 40.0,
    val quality: Int = 80,
    val fecGroup: Int = 6,
    val adaptive: Boolean = true,
    val destIp: String = "",
    val destPort: Int = 5006,
    val destTallyPort: Int = 5022,
    val destName: String = "",
    val extraVideoDestinations: List<String> = emptyList(),
    val useSeparateIntercom: Boolean = false,
    val intercomIp: String = "",
    val intercomPort: Int = 5024,
    val intercomName: String = "",
    val listenPort: Int = 5006,
    val volume: Float = 1.0f,
    val audioLatencyMs: Int = 12,
    val frameGuides: Boolean = true,
    val previewCropToFill: Boolean = true,
    val showTimer: Boolean = true,
    val showTraffic: Boolean = true,
    val senderActive: Boolean = false,
    val receiverActive: Boolean = false,
    val statusMessage: String? = null
) {
    val isLive: Boolean get() = if (mode == BroadcastMode.SENDER) senderActive else receiverActive

    val effectiveIntercomIp: String
        get() = if (useSeparateIntercom && intercomIp.isNotBlank()) intercomIp.trim() else destIp.trim()

    val effectiveIntercomPort: Int
        get() = if (useSeparateIntercom && intercomIp.isNotBlank()) intercomPort else destTallyPort

    val isIntercomSplit: Boolean
        get() = useSeparateIntercom && intercomIp.isNotBlank() &&
            (intercomIp.trim() != destIp.trim() || intercomPort != destTallyPort)

    val activeVideoReceiverCount: Int
        get() {
            val primaryKey = "${destIp.trim()}:$destPort"
            val extras = extraVideoDestinations.count { it.isNotBlank() && it != primaryKey }
            return 1 + extras
        }

    fun toolSummary(tool: HudTool): String = when (tool) {
        HudTool.SOURCE -> if (mode == BroadcastMode.SENDER) source.shortLabel else "RX"
        HudTool.CODEC -> when (codec) {
            VideoCodecOption.ULLC -> "ULLC ${ullcProfile.shortLabel}"
            VideoCodecOption.DCT -> "Q$quality"
            else -> "${codec.shortLabel} ${bitrateMbps.toInt()}M"
        }
        HudTool.NETWORK -> if (mode == BroadcastMode.SENDER) {
            val cnt = activeVideoReceiverCount
            val base = if (destName.isNotBlank()) destName.take(7) else if (destIp.isNotBlank()) ":${destPort}" else "Пошук"
            if (cnt > 1) "$base+${cnt - 1}" else base
        } else ":${listenPort}"
        HudTool.AUDIO -> if (mode == BroadcastMode.SENDER) audioSource.title else "${audioLatencyMs} мс"
        HudTool.MONITOR -> if (frameGuides) "Сітка" else "Чисто"
    }
}

/**
 * LanVid Studio bottom dock: segmented tab bar + crisp high-contrast white/red primary GO LIVE action.
 */
@Composable
fun BottomBar(
    ui: HudUiState,
    selectedTool: HudTool?,
    onSelectTool: (HudTool) -> Unit,
    onToggleLive: () -> Unit,
    modifier: Modifier = Modifier
) {
    Surface(
        color = Studio.hudBar,
        shape = RoundedCornerShape(14.dp),
        border = BorderStroke(0.75.dp, Studio.borderStrong),
        modifier = modifier
            .fillMaxWidth()
            .padding(horizontal = 8.dp, vertical = 6.dp)
            .absorbHudTouches()
    ) {
        Row(
            Modifier.padding(horizontal = 6.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Row(
                Modifier
                    .weight(1f)
                    .background(Studio.surface2, RoundedCornerShape(10.dp))
                    .border(0.75.dp, Studio.border, RoundedCornerShape(10.dp))
                    .padding(3.dp),
                horizontalArrangement = Arrangement.spacedBy(2.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                HudTool.entries.forEach { t ->
                    val sel = selectedTool == t
                    Column(
                        Modifier
                            .weight(1f)
                            .heightIn(min = 42.dp)
                            .clip(RoundedCornerShape(8.dp))
                            .background(
                                if (sel) Studio.segActive else Color.Transparent,
                                RoundedCornerShape(8.dp)
                            )
                            .clickableNoRipple { onSelectTool(t) }
                            .padding(horizontal = 3.dp, vertical = 7.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.Center
                    ) {
                        Text(
                            t.title,
                            style = Bm.sans(9.5.sp, if (sel) FontWeight.SemiBold else FontWeight.Medium),
                            color = if (sel) Studio.text else Studio.text2,
                            maxLines = 1,
                            softWrap = false,
                            overflow = TextOverflow.Ellipsis
                        )
                        Text(
                            ui.toolSummary(t),
                            style = Bm.mono(9.sp, FontWeight.Medium),
                            color = if (sel) Studio.accent else Studio.text3,
                            maxLines = 1,
                            softWrap = false,
                            overflow = TextOverflow.Ellipsis
                        )
                    }
                }
            }

            Spacer(Modifier.width(7.dp))

            val liveBg = when {
                ui.isLive -> Studio.red
                else -> Studio.primaryBg
            }
            val liveFg = if (ui.isLive) Color.White else Studio.primaryFg
            val liveLabel = when {
                ui.isLive -> "Стоп"
                ui.mode == BroadcastMode.RECEIVER -> "Прийом"
                else -> "В ефір"
            }
            Box(
                Modifier
                    .size(width = 78.dp, height = 44.dp)
                    .clip(RoundedCornerShape(10.dp))
                    .background(liveBg, RoundedCornerShape(10.dp))
                    .clickableNoRipple(onToggleLive),
                contentAlignment = Alignment.Center
            ) {
                Text(
                    liveLabel,
                    style = Bm.sans(12.sp, FontWeight.SemiBold),
                    color = liveFg,
                    maxLines = 1,
                    softWrap = false
                )
            }
        }
    }
}

@Composable
fun ValueSlider(
    value: Double,
    range: ClosedFloatingPointRange<Double>,
    log: Boolean = false,
    onChange: (Double) -> Unit
) {
    val lo = range.start
    val hi = range.endInclusive.coerceAtLeast(lo + 1e-9)
    fun toT(v: Double) = v.coerceIn(lo, hi).let {
        if (log && lo > 0) ln(it / lo) / ln(hi / lo) else (it - lo) / (hi - lo)
    }
    fun fromT(t: Double) = if (log && lo > 0) lo * (hi / lo).pow(t) else lo + t * (hi - lo)
    Slider(
        value = toT(value).toFloat(),
        onValueChange = { onChange(fromT(it.toDouble())) },
        colors = SliderDefaults.colors(
            thumbColor = Color.White,
            activeTrackColor = Studio.accent,
            inactiveTrackColor = Studio.surface3
        )
    )
}

@Composable
private fun Row2(title: String, value: String, trailing: @Composable RowScope.() -> Unit = {}) =
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(title, style = Bm.sans(12.sp, FontWeight.Medium), color = Studio.text2)
        Spacer(Modifier.width(8.dp))
        Text(value, style = Bm.mono(12.sp, FontWeight.SemiBold), color = Studio.text)
        Spacer(Modifier.weight(1f))
        trailing()
    }

@Composable
private fun SectionHeader(title: String) =
    Text(title, style = Bm.sans(11.5.sp, FontWeight.SemiBold), color = Studio.text2, modifier = Modifier.padding(top = 4.dp))

@Composable
private fun <T> Segments(
    options: List<T>,
    selected: T,
    label: (T) -> String,
    onSelect: (T) -> Unit
) = Row(
    Modifier
        .horizontalScroll(rememberScrollState())
        .background(Studio.surface2, RoundedCornerShape(9.dp))
        .border(0.75.dp, Studio.border, RoundedCornerShape(9.dp))
        .padding(3.dp),
    horizontalArrangement = Arrangement.spacedBy(2.dp)
) {
    options.forEach { o ->
        val sel = o == selected
        Box(
            Modifier
                .heightIn(min = 34.dp)
                .clip(RoundedCornerShape(7.dp))
                .background(if (sel) Studio.segActive else Color.Transparent, RoundedCornerShape(7.dp))
                .clickableNoRipple { onSelect(o) }
                .padding(horizontal = 11.dp, vertical = 7.dp),
            contentAlignment = Alignment.Center
        ) {
            Text(
                label(o),
                style = Bm.sans(11.5.sp, if (sel) FontWeight.SemiBold else FontWeight.Medium),
                color = if (sel) Studio.text else Studio.text2,
                maxLines = 1
            )
        }
    }
}

@Composable
private fun <T> PresetRow(
    options: List<T>,
    current: T,
    label: (T) -> String,
    onSelect: (T) -> Unit
) = Row(
    Modifier.horizontalScroll(rememberScrollState()),
    horizontalArrangement = Arrangement.spacedBy(6.dp)
) {
    options.forEach { v ->
        StudioPill(label(v), v == current) { onSelect(v) }
    }
}

@Composable
fun SwitchRow(
    label: String,
    checked: Boolean,
    enabled: Boolean = true,
    onChange: (Boolean) -> Unit
) = Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
    Text(
        label,
        style = Bm.sans(12.5.sp, FontWeight.Medium),
        color = if (enabled) Studio.text else Studio.text3,
        modifier = Modifier.weight(1f)
    )
    Switch(
        checked = checked,
        onCheckedChange = onChange,
        enabled = enabled,
        colors = SwitchDefaults.colors(
            checkedThumbColor = Color.White,
            checkedTrackColor = Studio.accent,
            uncheckedTrackColor = Studio.surface3
        )
    )
}

@Composable
private fun TextSetting(
    label: String,
    value: String,
    numeric: Boolean = false,
    onCommit: (String) -> Unit
) {
    var text by remember(value) { mutableStateOf(value) }
    Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        Text(label, style = Bm.sans(11.sp, FontWeight.Medium), color = Studio.text2, modifier = Modifier.width(96.dp))
        OutlinedTextField(
            value = text,
            onValueChange = { text = it },
            singleLine = true,
            textStyle = Bm.mono(12.sp),
            modifier = Modifier.weight(1f),
            keyboardOptions = KeyboardOptions(
                keyboardType = if (numeric) KeyboardType.Number else KeyboardType.Text,
                imeAction = ImeAction.Done
            ),
            keyboardActions = KeyboardActions(onDone = { onCommit(text.trim()) })
        )
        StudioPill("OK", text.trim() != value) { onCommit(text.trim()) }
    }
}

@Composable
fun ToolPanel(
    tool: HudTool,
    ui: HudUiState,
    proState: ProCameraState = ProCameraState(),
    appVersion: String,
    simdInfo: String,
    txStats: SenderStats,
    rxStats: ReceiverStats,
    ullcLiveState: UllcLiveState = UllcLiveState(),
    videoPeers: List<LanPeer>,
    intercomPeers: List<LanPeer>,
    scanning: Boolean,
    onScanLan: () -> Unit,
    onClose: () -> Unit = {},
    onSelectPeerAndGoLive: ((LanPeer) -> Unit)? = null,
    onToggleExtraVideoDest: (String) -> Unit = {},
    onSelectIntercomPeer: (LanPeer?) -> Unit = {},
    onProStateChange: (ProCameraState) -> Unit = {},
    onUpdate: (HudUiState) -> Unit,
    onSwitchMode: (BroadcastMode) -> Unit,
    onVolumeChange: (Float) -> Unit,
    onAudioLatencyChange: (Int) -> Unit,
    ullcLabSlot: (@Composable ColumnScope.() -> Unit)? = null,
    modifier: Modifier = Modifier
) {
    Surface(
        color = Studio.hudSurface,
        shape = RoundedCornerShape(17.dp),
        border = BorderStroke(0.85.dp, Studio.borderStrong),
        modifier = modifier
            .widthIn(max = 560.dp)
            .heightIn(max = 370.dp)
            .absorbHudTouches()
    ) {
        Column(
            Modifier
                .padding(14.dp)
                .verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            Row(
                Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Text(tool.title, style = Bm.sans(13.5.sp, FontWeight.SemiBold), color = Studio.text)
                StudioPill("✕", false) { onClose() }
            }
            HorizontalDivider(color = Studio.border)
            when (tool) {
                HudTool.SOURCE -> {
                    SectionHeader("Режим")
                    Segments(BroadcastMode.entries, ui.mode, { if (it == BroadcastMode.SENDER) "Передача (TX)" else "Прийом (RX)" }) {
                        onSwitchMode(it)
                    }
                    if (ui.mode == BroadcastMode.SENDER) {
                        SectionHeader("Камера / Джерело")
                        val srcOptions = if (ui.codec == VideoCodecOption.ULLC) {
                            listOf(CaptureSource.BACK_CAM, CaptureSource.FRONT_CAM)
                        } else {
                            CaptureSource.entries
                        }
                        Segments(srcOptions, if (ui.source in srcOptions) ui.source else CaptureSource.BACK_CAM, { it.title }) { nextSrc ->
                            val safeAudio = if (nextSrc != CaptureSource.SCREEN && ui.audioSource == AudioSourceOption.SYSTEM) {
                                AudioSourceOption.MIC
                            } else ui.audioSource
                            onUpdate(ui.copy(source = nextSrc, audioSource = safeAudio))
                        }
                        SectionHeader("Роздільна здатність")
                        val resOptions = if (ui.codec == VideoCodecOption.ULLC) {
                            listOf(ResolutionPreset.FHD_1080, ResolutionPreset.HD_720)
                        } else {
                            ResolutionPreset.entries
                        }
                        Segments(
                            resOptions,
                            if (ui.resolution in resOptions) ui.resolution else ResolutionPreset.FHD_1080,
                            { "${it.label} (${it.width}×${it.height})" }
                        ) {
                            onUpdate(ui.copy(resolution = it))
                        }
                        SectionHeader("Аудіовхід")
                        val audOptions = if (ui.source == CaptureSource.SCREEN) {
                            AudioSourceOption.entries
                        } else {
                            listOf(AudioSourceOption.MIC, AudioSourceOption.OFF)
                        }
                        Segments(
                            audOptions,
                            if (ui.audioSource in audOptions) ui.audioSource else AudioSourceOption.MIC,
                            { it.title }
                        ) {
                            onUpdate(ui.copy(audioSource = it))
                        }
                    } else {
                        Text(
                            "Режим прийому слухає UDP :${ui.listenPort} з AAudio низької затримки.",
                            style = Bm.sans(11.5.sp),
                            color = Studio.text3
                        )
                    }
                }

                HudTool.CODEC -> {
                    SectionHeader("Протокол і відеокодек")
                    Segments(
                        listOf(
                            VideoCodecOption.ULLC,
                            VideoCodecOption.H265,
                            VideoCodecOption.H264,
                            VideoCodecOption.DCT
                        ),
                        ui.codec,
                        { it.shortLabel }
                    ) { chosen ->
                        val nextRes = if (chosen == VideoCodecOption.ULLC && ui.resolution == ResolutionPreset.UHD_4K) {
                            ResolutionPreset.FHD_1080
                        } else ui.resolution
                        val nextSrc = if (chosen == VideoCodecOption.ULLC && ui.source == CaptureSource.SCREEN) {
                            CaptureSource.BACK_CAM
                        } else ui.source
                        val nextAud = if (nextSrc != CaptureSource.SCREEN && ui.audioSource == AudioSourceOption.SYSTEM) {
                            AudioSourceOption.MIC
                        } else ui.audioSource
                        onUpdate(ui.copy(codec = chosen, resolution = nextRes, source = nextSrc, audioSource = nextAud))
                    }
                    val isUa = java.util.Locale.getDefault().language.let {
                        it.equals("uk", ignoreCase = true) || it.equals("ua", ignoreCase = true)
                    }
                    SectionHeader(if (isUa) "Режим конвеєра (ARCH-03)" else "Pipeline Profile (ARCH-03)")
                    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        PipelineProfileOption.entries.forEach { pp ->
                            val sel = ui.pipelineProfile == pp
                            Row(
                                Modifier
                                    .fillMaxWidth()
                                    .background(if (sel) Studio.accentSoft else Studio.surface2, RoundedCornerShape(11.dp))
                                    .border(0.75.dp, if (sel) Studio.accent else Studio.border, RoundedCornerShape(11.dp))
                                    .clickableNoRipple {
                                        onUpdate(ui.copy(pipelineProfile = pp))
                                    }
                                    .padding(horizontal = 12.dp, vertical = 8.dp),
                                horizontalArrangement = Arrangement.SpaceBetween,
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                Text(
                                    pp.displayLabel(),
                                    style = Bm.sans(11.5.sp),
                                    color = if (sel) Studio.text else Studio.text2
                                )
                            }
                        }
                    }
                    Row(
                        Modifier
                            .fillMaxWidth()
                            .background(if (ui.gimbalMode) Studio.accentSoft else Studio.surface2, RoundedCornerShape(11.dp))
                            .border(0.75.dp, if (ui.gimbalMode) Studio.accent else Studio.border, RoundedCornerShape(11.dp))
                            .clickableNoRipple {
                                onUpdate(ui.copy(gimbalMode = !ui.gimbalMode))
                            }
                            .padding(horizontal = 12.dp, vertical = 9.dp),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text(
                            if (isUa) "На стабілізаторі / штативі (без EIS-кропу)"
                            else "Gimbal / Tripod (No EIS Crop)",
                            style = Bm.sans(11.5.sp),
                            color = if (ui.gimbalMode) Studio.text else Studio.text2
                        )
                        Text(
                            if (ui.gimbalMode) (if (isUa) "УВІМК" else "ON") else (if (isUa) "ВИМК" else "OFF"),
                            style = Bm.sans(10.5.sp),
                            color = if (ui.gimbalMode) Studio.accent else Studio.text2
                        )
                    }
                    SectionHeader(
                        if (isUa) {
                            "Профіль зображення / ISP 3DNR"
                        } else {
                            "Image Profile / ISP 3DNR"
                        }
                    )
                    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        ImageProfileOption.entries.forEach { prof ->
                            val sel = ui.imageProfile == prof
                            Row(
                                Modifier
                                    .fillMaxWidth()
                                    .background(if (sel) Studio.accentSoft else Studio.surface2, RoundedCornerShape(11.dp))
                                    .border(0.75.dp, if (sel) Studio.accent else Studio.border, RoundedCornerShape(11.dp))
                                    .clickableNoRipple {
                                        val nextCodec = if (prof == ImageProfileOption.HARDWARE_HEVC) {
                                            VideoCodecOption.H265
                                        } else ui.codec
                                        onUpdate(ui.copy(imageProfile = prof, codec = nextCodec))
                                    }
                                    .padding(horizontal = 12.dp, vertical = 8.dp),
                                horizontalArrangement = Arrangement.SpaceBetween,
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                Text(
                                    prof.displayLabel(),
                                    style = Bm.sans(11.5.sp),
                                    color = if (sel) Studio.text else Studio.text2
                                )
                            }
                        }
                    }
                    if (ui.codec == VideoCodecOption.ULLC) {
                        SectionHeader("Роздільність та частота кадрів ULLC")
                        Segments(
                            listOf(ResolutionPreset.FHD_1080, ResolutionPreset.HD_720),
                            if (ui.resolution == ResolutionPreset.HD_720) ResolutionPreset.HD_720 else ResolutionPreset.FHD_1080,
                            { if (it == ResolutionPreset.FHD_1080) "1080p (1920×1080)" else "720p (1280×720)" }
                        ) { res ->
                            onUpdate(ui.copy(resolution = res))
                        }
                        Segments(
                            listOf("24", "25", "30", "50", "60"),
                            proState.fps.takeIf { it in listOf("24", "25", "30", "50", "60") } ?: "60",
                            { "$it fps" }
                        ) { chosenFps ->
                            onProStateChange(proState.copy(fps = chosenFps))
                        }
                        SectionHeader("Профіль бітрейту ULLC")
                        Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                            UllcBitrateProfile.entries.forEach { prof ->
                                val sel = ui.ullcProfile == prof
                                Row(
                                    Modifier
                                        .fillMaxWidth()
                                        .background(if (sel) Studio.accentSoft else Studio.surface2, RoundedCornerShape(11.dp))
                                        .border(0.75.dp, if (sel) Studio.accent else Studio.border, RoundedCornerShape(11.dp))
                                        .clickableNoRipple {
                                            onUpdate(ui.copy(ullcProfile = prof, bitrateMbps = prof.onAirMbps.toDouble()))
                                        }
                                        .padding(horizontal = 12.dp, vertical = 8.dp),
                                    horizontalArrangement = Arrangement.SpaceBetween,
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Text(
                                        prof.title,
                                        style = Bm.sans(12.sp, if (sel) FontWeight.SemiBold else FontWeight.Medium),
                                        color = if (sel) Studio.text else Studio.text2
                                    )
                                    Text(
                                        if (prof.autoTally) "ON AIR ${prof.onAirMbps}M · PVW 12M" else "${prof.onAirMbps} Мбіт/с",
                                        style = Bm.mono(10.5.sp, FontWeight.SemiBold),
                                        color = if (sel) Studio.accent else Studio.text3
                                    )
                                }
                            }
                        }
                    } else {
                        SectionHeader("Частота кадрів")
                        Segments(
                            listOf("24", "25", "30", "50", "60"),
                            proState.fps.takeIf { it in listOf("24", "25", "30", "50", "60") } ?: "60",
                            { "$it fps" }
                        ) { chosenFps ->
                            onProStateChange(proState.copy(fps = chosenFps))
                        }
                        if (ui.codec != VideoCodecOption.DCT) {
                            Row2("Бітрейт ${ui.codec.shortLabel}", "${ui.bitrateMbps.toInt()} Мбіт/с")
                            ValueSlider(ui.bitrateMbps, 1.0..150.0, log = true) {
                                onUpdate(ui.copy(bitrateMbps = Math.round(it).toDouble().coerceIn(1.0, 150.0)))
                            }
                            PresetRow(listOf(15, 35, 50, 80, 100), ui.bitrateMbps.toInt(), { "$it M" }) {
                                onUpdate(ui.copy(bitrateMbps = it.toDouble()))
                            }
                        }
                        Row2(
                            if (ui.codec == VideoCodecOption.DCT) "Якість DCT" else "Цільова якість AIMD",
                            "Q${ui.quality}"
                        )
                        ValueSlider(ui.quality.toDouble(), 30.0..95.0) {
                            onUpdate(ui.copy(quality = Math.round(it).toInt().coerceIn(30, 95)))
                        }
                        Row2("Корекція помилок (XOR FEC)", if (ui.fecGroup == 0) "Вимк." else "${ui.fecGroup} пак.")
                        PresetRow(listOf(0, 4, 6, 8), ui.fecGroup, { if (it == 0) "Вимк." else "FEC $it" }) {
                            onUpdate(ui.copy(fecGroup = it))
                        }
                        SwitchRow("Адаптивна якість (AIMD)", ui.adaptive) {
                            onUpdate(ui.copy(adaptive = it))
                        }
                    }
                }

                HudTool.NETWORK -> {
                    Row(
                        Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text("Пристрої у мережі", style = Bm.sans(13.5.sp, FontWeight.SemiBold), color = Studio.text)
                        Spacer(Modifier.weight(1f))
                        Chip("v$appVersion · ${simdInfo.uppercase()}", Studio.text2)
                        StudioPill(if (scanning) "Пошук…" else "Оновити", scanning) { onScanLan() }
                    }

                    if (ui.mode == BroadcastMode.SENDER) {
                        val isUllc = (ui.codec == VideoCodecOption.ULLC)
                        Row(
                            Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            SectionHeader(
                                if (isUllc) "Студійний ПК (LVSP :5029 + ULLC Zero-Copy)"
                                else "Приймачі відео (1..8 одночасно)"
                            )
                            Spacer(Modifier.weight(1f))
                            if (!isUllc && ui.activeVideoReceiverCount > 1) {
                                Chip("${ui.activeVideoReceiverCount} акт.", Studio.green)
                            }
                        }

                        if (videoPeers.isNotEmpty()) {
                            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                videoPeers.forEach { p ->
                                    val key = "${p.ip}:${p.port}"
                                    val sel = if (isUllc) ui.destIp == p.ip else (ui.destIp == p.ip && ui.destPort == p.port)
                                    val isExtra = !isUllc && !sel && ui.extraVideoDestinations.contains(key)
                                    Row(
                                        Modifier
                                            .fillMaxWidth()
                                            .background(
                                                if (sel) Studio.accentSoft else Studio.surface2,
                                                RoundedCornerShape(11.dp)
                                            )
                                            .border(0.75.dp, if (sel) Studio.accent else if (isExtra) Studio.green else Studio.border, RoundedCornerShape(11.dp))
                                            .clickableNoRipple {
                                                onUpdate(
                                                    ui.copy(
                                                        destIp = p.ip,
                                                        destPort = p.port,
                                                        destTallyPort = if (p.tallyPort > 0) p.tallyPort else 5022,
                                                        destName = p.name,
                                                        extraVideoDestinations = ui.extraVideoDestinations.filter { it != key }
                                                    )
                                                )
                                            }
                                            .padding(horizontal = 10.dp, vertical = 8.dp),
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                                    ) {
                                        Chip(p.roleBadge, if (sel) Studio.accent else Studio.green)
                                        Column(Modifier.weight(1f)) {
                                            Text(p.name, style = Bm.sans(12.5.sp, FontWeight.SemiBold), color = Studio.text, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                            Text("${p.ip}:${p.port} · Tally :${p.tallyPort} · ${p.rttMs} мс", style = Bm.mono(10.sp), color = Studio.text3)
                                        }
                                        if (sel) {
                                            if (onSelectPeerAndGoLive != null && !ui.senderActive) {
                                                Box(
                                                    Modifier
                                                        .background(Studio.primaryBg, RoundedCornerShape(8.dp))
                                                        .clickableNoRipple { onSelectPeerAndGoLive(p) }
                                                        .padding(horizontal = 9.dp, vertical = 5.dp)
                                                ) {
                                                    Text("В ефір", style = Bm.sans(11.sp, FontWeight.SemiBold), color = Studio.primaryFg)
                                                }
                                            } else {
                                                Text("Осн.", style = Bm.sans(11.sp, FontWeight.SemiBold), color = Studio.accent)
                                            }
                                        } else if (!isUllc) {
                                            Box(
                                                Modifier
                                                    .background(if (isExtra) Studio.green else Studio.surface3, RoundedCornerShape(8.dp))
                                                    .clickableNoRipple { onToggleExtraVideoDest(key) }
                                                    .padding(horizontal = 8.dp, vertical = 5.dp)
                                            ) {
                                                Text(
                                                    if (isExtra) "✓ +Відео" else "+ Відео",
                                                    style = Bm.sans(10.5.sp, FontWeight.SemiBold),
                                                    color = if (isExtra) Color.White else Studio.text
                                                )
                                            }
                                        }
                                    }
                                }
                            }
                        } else {
                            Text(
                                if (isUllc) "Камера анонсує себе по mDNS / LVSP :5029. Відкрийте OBS або LanVid Monitor на ПК — підключення відбудеться автоматично."
                                else "Автопошук відео-приймачів активний (mDNS + LAN :5023). Відкрийте OBS або LanVid Studio на ПК.",
                                style = Bm.sans(11.5.sp),
                                color = Studio.text3
                            )
                        }

                        HorizontalDivider(color = Studio.border)
                        TextSetting("IP студії", ui.destIp) { onUpdate(ui.copy(destIp = it, destName = "")) }
                        if (isUllc) {
                            Text(
                                "Порти ULLC (UDP 51220–51235) узгоджуються автоматично; OBS та LanVid Monitor читають спільне D3D11 Zero-Copy кільце без дублювання Wi-Fi трафіку.",
                                style = Bm.sans(11.sp),
                                color = Studio.text3
                            )
                        } else {
                            TextSetting("UDP порт", ui.destPort.toString(), numeric = true) { v ->
                                v.toIntOrNull()?.let { p ->
                                    val port = p.coerceIn(1024, 65535)
                                    val name = videoPeers.firstOrNull { it.ip == ui.destIp && it.port == port }?.name ?: ""
                                    onUpdate(ui.copy(destPort = port, destName = if (port == ui.destPort) ui.destName else name))
                                }
                            }
                            TextSetting(
                                "Дод. відео",
                                ui.extraVideoDestinations.joinToString(", ")
                            ) { csv ->
                                val parsed = csv.split(',', ';')
                                    .map { it.trim() }
                                    .filter { it.contains(':') && it != "${ui.destIp.trim()}:${ui.destPort}" }
                                    .distinct()
                                    .take(7)
                                onUpdate(ui.copy(extraVideoDestinations = parsed))
                            }
                        }

                        HorizontalDivider(color = Studio.border)
                        Row(
                            Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            SectionHeader("Приймач інтеркому (голос)")
                            Spacer(Modifier.weight(1f))
                            Text(
                                "${ui.effectiveIntercomIp.ifBlank { "—" }}:${ui.effectiveIntercomPort}",
                                style = Bm.mono(10.sp, FontWeight.SemiBold),
                                color = if (ui.isIntercomSplit) Studio.green else Studio.text3
                            )
                        }

                        Column(verticalArrangement = Arrangement.spacedBy(5.dp)) {
                            val sameSelected = !ui.isIntercomSplit
                            Row(
                                Modifier
                                    .fillMaxWidth()
                                    .background(if (sameSelected) Studio.accentSoft else Studio.surface2, RoundedCornerShape(10.dp))
                                    .border(0.75.dp, if (sameSelected) Studio.accent else Studio.border, RoundedCornerShape(10.dp))
                                    .clickableNoRipple { onSelectIntercomPeer(null) }
                                    .padding(horizontal = 10.dp, vertical = 7.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(8.dp)
                            ) {
                                Chip("[AUTO]", if (sameSelected) Studio.accent else Studio.text2)
                                Column(Modifier.weight(1f)) {
                                    Text("Як у відео-студії", style = Bm.sans(12.sp, FontWeight.SemiBold), color = Studio.text)
                                    Text("${ui.destIp.ifBlank { "—" }}:${ui.destTallyPort}", style = Bm.mono(10.sp), color = Studio.text3)
                                }
                                if (sameSelected) {
                                    Text("Обрано", style = Bm.sans(11.sp, FontWeight.SemiBold), color = Studio.accent)
                                }
                            }

                            intercomPeers.forEach { ic ->
                                val icSel = ui.isIntercomSplit && ui.intercomIp == ic.ip && ui.intercomPort == ic.port
                                Row(
                                    Modifier
                                        .fillMaxWidth()
                                        .background(if (icSel) Studio.greenSoft else Studio.surface2, RoundedCornerShape(10.dp))
                                        .border(0.75.dp, if (icSel) Studio.green else Studio.border, RoundedCornerShape(10.dp))
                                        .clickableNoRipple { onSelectIntercomPeer(ic) }
                                        .padding(horizontal = 10.dp, vertical = 7.dp),
                                    verticalAlignment = Alignment.CenterVertically,
                                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                                ) {
                                    Chip(ic.roleBadge, if (ic.isIntercomPeer) Studio.green else Studio.accent)
                                    Column(Modifier.weight(1f)) {
                                        Text(ic.name, style = Bm.sans(12.sp, FontWeight.SemiBold), color = Studio.text, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                        Text("${ic.ip}:${ic.port}", style = Bm.mono(10.sp), color = Studio.text3)
                                    }
                                    if (icSel) {
                                        Text("Активно", style = Bm.sans(11.sp, FontWeight.SemiBold), color = Studio.green)
                                    }
                                }
                            }
                        }

                        SwitchRow("Окремий інтерком (ручний IP:порт)", ui.useSeparateIntercom) { on ->
                            onUpdate(ui.copy(useSeparateIntercom = on))
                        }
                        if (ui.useSeparateIntercom) {
                            TextSetting("IP інтеркому", ui.intercomIp) { onUpdate(ui.copy(intercomIp = it, intercomName = "")) }
                            TextSetting("Порт інтер.", ui.intercomPort.toString(), numeric = true) { v ->
                                v.toIntOrNull()?.let { p -> onUpdate(ui.copy(intercomPort = p.coerceIn(1024, 65535))) }
                            }
                        }
                    } else {
                        TextSetting("Порт прийому", ui.listenPort.toString(), numeric = true) { v ->
                            v.toIntOrNull()?.let { p -> onUpdate(ui.copy(listenPort = p.coerceIn(1024, 65535))) }
                        }
                    }
                }

                HudTool.AUDIO -> {
                    if (ui.mode == BroadcastMode.SENDER) {
                        SectionHeader("Мікрофон камери (ефірний звук)")
                        val audOpts = if (ui.source == CaptureSource.SCREEN) {
                            AudioSourceOption.entries
                        } else {
                            listOf(AudioSourceOption.MIC, AudioSourceOption.OFF)
                        }
                        Segments(
                            audOpts,
                            if (ui.audioSource in audOpts) ui.audioSource else AudioSourceOption.MIC,
                            { it.title }
                        ) {
                            onUpdate(ui.copy(audioSource = it))
                        }
                        HorizontalDivider(color = Studio.border)
                        SectionHeader("Інтерком V2 — Шумодав і профіль мови")
                        Row2(
                            "Спектральний шумодав (STFT NR)",
                            if (proState.nrEnabled) "${(proState.nrIntensity * 100).toInt()}%" +
                                (if (proState.icNrReductionDb > 0.2f) " · -%.1f dB".format(proState.icNrReductionDb) else "")
                            else "Вимк."
                        ) {
                            StudioPill(if (proState.nrEnabled) "Увімк" else "Вимк", proState.nrEnabled) {
                                val nextEn = !proState.nrEnabled
                                val nextInt = if (nextEn && proState.nrIntensity < 0.05f) 0.35f else proState.nrIntensity
                                onProStateChange(proState.copy(nrEnabled = nextEn, nrIntensity = nextInt))
                            }
                        }
                        ValueSlider(proState.nrIntensity.toDouble(), 0.0..1.0) { v ->
                            val f = v.toFloat().coerceIn(0f, 1f)
                            onProStateChange(proState.copy(nrIntensity = f, nrEnabled = f > 0.01f))
                        }
                        PresetRow(listOf(0, 30, 55, 85), if (proState.nrEnabled) (proState.nrIntensity * 100).toInt() else 0, {
                            when (it) {
                                0 -> "Вимк"
                                30 -> "М'який 30%"
                                55 -> "Студія 55%"
                                else -> "Сильний 85%"
                            }
                        }) { pct ->
                            onProStateChange(proState.copy(nrEnabled = pct > 0, nrIntensity = pct / 100f))
                        }
                        Row2("Підсилення мікрофона інтеркому", "${(proState.micGain * 100).toInt()}%") {
                            StudioPill("100%", false) { onProStateChange(proState.copy(micGain = 1.0f)) }
                        }
                        ValueSlider(proState.micGain.toDouble(), 0.0..2.0) {
                            onProStateChange(proState.copy(micGain = it.toFloat().coerceIn(0f, 2f)))
                        }
                        Row2("Гучність режисера (IFB)", "${(proState.ifbGain * 100).toInt()}%") {
                            StudioPill("100%", false) { onProStateChange(proState.copy(ifbGain = 1.0f)) }
                        }
                        ValueSlider(proState.ifbGain.toDouble(), 0.0..2.0) {
                            onProStateChange(proState.copy(ifbGain = it.toFloat().coerceIn(0f, 2f)))
                        }
                        Row2("Голосовий кодек / Кадр", "${proState.icBitrateKbps}k · ${proState.icFrameMs} мс")
                        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            listOf(12, 16, 24).forEach { br ->
                                StudioPill("${br}k", proState.icBitrateKbps == br) {
                                    onProStateChange(proState.copy(icBitrateKbps = br))
                                }
                            }
                            Spacer(Modifier.width(4.dp))
                            listOf(20, 10).forEach { fm ->
                                StudioPill(if (fm == 20) "20 мс FEC" else "10 мс", proState.icFrameMs == fm) {
                                    onProStateChange(proState.copy(icFrameMs = fm))
                                }
                            }
                        }
                        SwitchRow("Підсилення чіткості (160 Гц + 2.8 кГц)", proState.speechClarity) {
                            onProStateChange(proState.copy(speechClarity = it))
                        }
                        SwitchRow("Захист втрат (In-Band FEC / PLC)", proState.icInbandFec) {
                            onProStateChange(proState.copy(icInbandFec = it))
                        }
                        SwitchRow("Тиша 0 кбіт/с у паузах (DTX)", proState.icDtx) {
                            onProStateChange(proState.copy(icDtx = it))
                        }
                        SwitchRow("Wi-Fi 1+1 захист дублюванням", proState.icWifiRedundancy) {
                            onProStateChange(proState.copy(icWifiRedundancy = it))
                        }
                        SwitchRow("Гучномовець (без гарнітури)", proState.icSpeakerOut) {
                            onProStateChange(proState.copy(icSpeakerOut = it))
                        }
                        if (proState.intercomActive) {
                            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                Chip("↑%.0f ↓%.0f кбіт/с".format(proState.icTxKbps, proState.icRxKbps), Studio.accent)
                                Chip("FEC ${proState.icFecRecovered} · PLC ${proState.icPlcConcealed}", Studio.green)
                                if (proState.nrEnabled) {
                                    Chip("NR -%.1f dB".format(proState.icNrReductionDb), Studio.violet)
                                }
                            }
                        }
                    } else {
                        SectionHeader("Програмне аудіо та буфер (Приймач RX)")
                        Row2("Гучність моніторингу", "${(ui.volume * 100).toInt()}%") {
                            StudioPill("100%", false) { onVolumeChange(1.0f) }
                        }
                        ValueSlider(ui.volume.toDouble(), 0.0..1.5) {
                            onVolumeChange(it.toFloat().coerceIn(0f, 1.5f))
                        }
                        Row2("Затримка буфера", "${ui.audioLatencyMs} мс")
                        ValueSlider(ui.audioLatencyMs.toDouble(), 2.0..2000.0, log = true) {
                            onAudioLatencyChange(Math.round(it).toInt().coerceIn(2, 2000))
                        }
                        PresetRow(listOf(4, 12, 28, 50, 200), ui.audioLatencyMs, { "$it мс" }) {
                            onAudioLatencyChange(it)
                        }
                    }
                }

                HudTool.MONITOR -> {
                    SectionHeader("Моніторинг та асистенти")
                    SwitchRow("Сітка кадрування", ui.frameGuides) { onUpdate(ui.copy(frameGuides = it)) }
                    SwitchRow("Заповнювати екран (Crop)", ui.previewCropToFill) { onUpdate(ui.copy(previewCropToFill = it)) }
                    SwitchRow("Таймер ефіру", ui.showTimer) { onUpdate(ui.copy(showTimer = it)) }
                    SwitchRow("Телеметрія трафіку", ui.showTraffic) { onUpdate(ui.copy(showTraffic = it)) }
                    HorizontalDivider(color = Studio.border)
                    SectionHeader("Жива телеметрія")
                    if (ui.mode == BroadcastMode.SENDER && ui.codec == VideoCodecOption.ULLC) {
                        val dispW = if (ullcLiveState.running && ullcLiveState.width > 0) ullcLiveState.width else if (ui.resolution == ResolutionPreset.HD_720) 1280 else 1920
                        val dispH = if (ullcLiveState.running && ullcLiveState.height > 0) ullcLiveState.height else if (ui.resolution == ResolutionPreset.HD_720) 720 else 1080
                        val dispFps = if (ullcLiveState.running && ullcLiveState.fps > 0) ullcLiveState.fps.toDouble() else (proState.fps.toDoubleOrNull() ?: 60.0)
                        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            Chip("${dispW}×${dispH}", Studio.text)
                            Chip("%.0f fps".format(dispFps), if (ullcLiveState.running) Studio.green else Studio.text2)
                            Chip(
                                if (ullcLiveState.running) "GPU %.1f мс".format(ullcLiveState.encMs) else "Standby :5029",
                                Studio.violet
                            )
                            if (ullcLiveState.running && ullcLiveState.rttMs > 0.05) {
                                Chip("RTT %.1f мс".format(ullcLiveState.rttMs), Studio.accent)
                            }
                            Chip("Слоти ${ullcLiveState.cleanSlots}/5", if (ullcLiveState.cleanSlots >= 3) Studio.green else Studio.text2)
                        }
                    } else if (ui.mode == BroadcastMode.SENDER) {
                        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            Chip("${txStats.width}×${txStats.height}", Studio.text)
                            Chip("%.1f fps".format(txStats.fps), Studio.green)
                            Chip("Кодер %.1f мс".format(txStats.encMs), Studio.violet)
                            Chip("Q${txStats.quality}", Studio.accent)
                            Chip("Аудіо %.0f кбіт/с".format(txStats.audioKbps), Studio.text2)
                        }
                    } else {
                        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            Chip("${rxStats.width}×${rxStats.height}", Studio.text)
                            Chip("%.1f fps".format(rxStats.fps), Studio.green)
                            Chip("E2E %.1f/%.1f мс".format(rxStats.latP50, rxStats.latP99), Studio.violet)
                            Chip("FEC ${rxStats.fecRecovered}", Studio.green)
                            Chip("Втрати %.2f%%".format(rxStats.lossPct), if (rxStats.lossPct > 0.5) Studio.amber else Studio.text)
                        }
                    }
                    if (ullcLabSlot != null) {
                        // Developer tools (lab capture, y4m dumps, selftests) stay collapsed by default.
                        var devToolsOpen by rememberSaveable { mutableStateOf(false) }
                        HorizontalDivider(color = Studio.border)
                        Row2("Інструменти розробника", if (devToolsOpen) "відкрито" else "приховано") {
                            StudioPill(if (devToolsOpen) "Сховати" else "Показати", devToolsOpen) { devToolsOpen = !devToolsOpen }
                        }
                        if (devToolsOpen) ullcLabSlot.invoke(this)
                    }
                    HorizontalDivider(color = Studio.border)
                    run {
                        val ctx = androidx.compose.ui.platform.LocalContext.current
                        val prefs = remember { ctx.getSharedPreferences("lanvid_diagnostics", android.content.Context.MODE_PRIVATE) }
                        var diagEnabled by remember { mutableStateOf(prefs.getBoolean("enabled", true)) }
                        var consentShown by remember { mutableStateOf(prefs.getBoolean("consent_shown", false)) }
                        var exportStatus by remember { mutableStateOf("") }
                        val writePolicy: (Boolean) -> Unit = { en ->
                            diagEnabled = en
                            consentShown = true
                            prefs.edit().putBoolean("enabled", en).putBoolean("consent_shown", true).apply()
                            runCatching {
                                val f = java.io.File(ctx.filesDir, "diagnostics_policy.ini")
                                f.writeText("[diagnostics]\nenabled=${if (en) 1 else 0}\nconsent_shown=1\nquota_mb=8\n")
                            }
                        }
                        SectionHeader("Діагностичні дані (до 8 МБ) / Local Diagnostics")
                        if (!consentShown) {
                            Text(
                                "Локальний технічний буфер (CPU/GPU/аудіо, затримки, помилки). 0% аудіо/відео контенту, 0 зовнішніх серверів.",
                                color = Studio.text2,
                                style = MaterialTheme.typography.bodySmall
                            )
                            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                StudioPill("Увімкнути / Enable", true) { writePolicy(true) }
                                StudioPill("Вимкнути / Disable", false) { writePolicy(false) }
                            }
                        }
                        SwitchRow("Локальна діагностика (<= 8 МБ, без впливу на RT)", diagEnabled) { writePolicy(it) }
                        Row2("Звіт (.lvdiag)", exportStatus.ifEmpty { "локально" }) {
                            StudioPill("Експорт .lvdiag", false) {
                                runCatching {
                                    val out = java.io.File(ctx.filesDir, "lanvid_mobile_${System.currentTimeMillis()}.lvdiag")
                                    out.writeText("{\"app\":\"LanVidCamera-Android\",\"diagnostics_enabled\":$diagEnabled,\"ts_ms\":${System.currentTimeMillis()}}\n")
                                    exportStatus = out.name
                                }.onFailure { exportStatus = "Помилка" }
                            }
                        }
                    }
                }
            }
        }
    }
}
