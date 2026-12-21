package com.lanvid.app.ui

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.lanvid.app.StabilizationLevel
import com.lanvid.app.UllcLiveState

/** Full-screen Pro Cine Tally state received from LanVid Studio (PacketType::kTallyState). */
enum class TallyStatus { STANDBY, PREVIEW, PROGRAM }

data class IsolatedIntercomGroup(
    val id: Int,
    val colorIdx: Int,
    val memberCount: Int,
    val speakingCount: Int,
    val name: String,
)

fun intercomGroupColor(colorIdx: Int): Color = when (Math.floorMod(colorIdx, 8)) {
    0 -> Color(0xFF6490E2) // Blue
    1 -> Color(0xFF68CE67) // Green
    2 -> Color(0xFFA46CF5) // Purple
    3 -> Color(0xFFE5A043) // Amber
    4 -> Color(0xFFF25F5C) // Red
    5 -> Color(0xFF2EC7C7) // Teal
    6 -> Color(0xFFEB6BAE) // Pink
    else -> Color(0xFF7A8FF5) // Indigo
}

data class ProCameraState(
    val tally: TallyStatus = TallyStatus.STANDBY,
    val cameraLabel: String = "CAM 1",
    val remoteRec: Boolean = false,
    val directorSpeaking: Boolean = false,
    val duckingGain: Float = 1.0f,
    // Manual Camera Deck & Touch Controls
    val lens: String = "1x",
    val zoomRatio: Float = 1.0f,
    val exposureEv: Float = 0.0f,
    val aeAfLocked: Boolean = false,
    val shutterAngleMode: Boolean = true,
    val shutterAngleDeg: Int = 180,
    val shutterSpeedDenom: Int = 50,
    val shutterLocked: Boolean = false,
    val iso: Int = 400,
    val isoLocked: Boolean = false,
    val wbKelvin: Int = 5600,
    val wbTint: Int = 0,
    val wbLocked: Boolean = false,
    val focusDist: Float = 0.5f,
    val focusLocked: Boolean = false,
    val focusPointA: Float = 0.25f,
    val focusPointB: Float = 0.78f,
    val rackFocusSec: Float = 1.5f,
    val stabilizationLevel: StabilizationLevel = StabilizationLevel.STANDARD,
    val activeStabilization: StabilizationLevel = StabilizationLevel.STANDARD,
    // Viewfinder Assist
    val focusPeaking: Boolean = false,
    val zebraPct: Int = 0,
    val showHistogram: Boolean = true,
    val guideOverlay: String = "16:9",
    // Encoder & Stream Drawer
    val resolution: String = "1080p",
    val fps: String = "60",
    val codec: String = "ULLC",
    val ullcAutoTally: Boolean = true,
    val tenBit: Boolean = false,
    val cbrMode: Boolean = true,
    val bitrateMbps: Float = 35f,
    val gopMode: String = "2.0s",
    val colorProfile: String = "Rec.709",
    val lutEnabled: Boolean = false,
    // Duplex Intercom V2 (independent of video streaming!)
    val intercomActive: Boolean = false,
    val intercomDeskConfirmed: Boolean = false,
    val pttHeld: Boolean = false,
    val latchTalk: Boolean = false,
    val chimeActive: Boolean = false,
    val ifbMuted: Boolean = false,
    val ifbGain: Float = 1.0f,
    val micGain: Float = 1.0f,
    val nrEnabled: Boolean = true,
    val nrIntensity: Float = 0.35f,
    val speechClarity: Boolean = true,
    val icBitrateKbps: Int = 16,
    val icFrameMs: Int = 20,
    val icInbandFec: Boolean = true,
    val icDtx: Boolean = false,
    val icWifiRedundancy: Boolean = true,
    val icSpeakerOut: Boolean = true,
    // Isolated Intercom Groups (synced from Director Desk)
    val assignedGroupId: Int = 0,
    val allowGroupSwitch: Boolean = true,
    val groupPartyline: Boolean = true,
    val intercomGroups: List<IsolatedIntercomGroup> = emptyList(),
    // Live Intercom V2 Telemetry
    val icTxKbps: Double = 0.0,
    val icRxKbps: Double = 0.0,
    val icFecRecovered: Long = 0L,
    val icPlcConcealed: Long = 0L,
    val icNrReductionDb: Float = 0.0f,
    val icTxPeakDbfs: Float = -120f,
    val icRxPeakDbfs: Float = -120f,
    // Studio Camera Number Badge & Bidirectional Config Sync
    val assignedCamNumber: Int = 0,
    val assignedCamTag: String = "",
    val configSynced: Boolean = false,
    val syncedDelayMs: Int = 33,
    val syncedFixedDelay: Boolean = true,
    val lastSyncRev: Long = 0L,
    val studioMatchRole: Int = 0, // 0=Off, 1=Master Reference (★ Еталон), 2=Auto-Matched Slave (🎨 Авто)
) {
    val badgeDisplayText: String
        get() = assignedCamTag.ifBlank {
            if (assignedCamNumber > 0) "CAM $assignedCamNumber" else cameraLabel.take(8).ifBlank { "CAM 1" }
        }

    val activeIntercomGroup: IsolatedIntercomGroup?
        get() = intercomGroups.firstOrNull { it.id == assignedGroupId }
}

/**
 * Clean neutral LanVid Studio sub-bar (Tally pill + quick Camera / Quality drawer toggles).
 */
@Composable
fun ProSubTopBar(
    state: ProCameraState,
    showManualDeck: Boolean,
    showEncoderDrawer: Boolean,
    onToggleManual: () -> Unit,
    onToggleEncoder: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier
            .fillMaxWidth()
            .padding(horizontal = 10.dp, vertical = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        val dotColor = when (state.tally) {
            TallyStatus.PROGRAM -> Studio.red
            TallyStatus.PREVIEW -> Studio.green
            TallyStatus.STANDBY -> Studio.text3
        }
        val tallyText = when (state.tally) {
            TallyStatus.PROGRAM -> "PGM"
            TallyStatus.PREVIEW -> "PVW"
            TallyStatus.STANDBY -> "STBY"
        }
        StudioStatusPill(
            dotColor = dotColor,
            title = "${state.badgeDisplayText} · $tallyText",
            detail = "${state.stabilizationLevel.title} · ${"%.1f".format(state.zoomRatio)}×"
        )

        Spacer(Modifier.weight(1f))

        Row(
            Modifier.absorbHudTouches(),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (state.directorSpeaking) {
                Surface(color = Studio.accentSoft, shape = RoundedCornerShape(8.dp), border = BorderStroke(0.75.dp, Studio.accent)) {
                    Text(
                        "Режисер",
                        Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                        color = Studio.accent,
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 10.5.sp,
                        maxLines = 1,
                    )
                }
            } else if (state.intercomActive) {
                Surface(color = Studio.greenSoft, shape = RoundedCornerShape(8.dp), border = BorderStroke(0.75.dp, Studio.green)) {
                    Text(
                        "IFB",
                        Modifier.padding(horizontal = 7.dp, vertical = 4.dp),
                        color = Studio.green,
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 10.sp,
                        maxLines = 1,
                    )
                }
            }
            if (state.studioMatchRole == 1) {
                val gold = Color(0xFFE5A043)
                Surface(color = gold.copy(alpha = 0.18f), shape = RoundedCornerShape(8.dp), border = BorderStroke(0.75.dp, gold)) {
                    Text(
                        "★ Еталон",
                        Modifier.padding(horizontal = 7.dp, vertical = 4.dp),
                        color = gold,
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 10.sp,
                        maxLines = 1,
                    )
                }
            } else if (state.studioMatchRole == 2) {
                Surface(color = Studio.accentSoft, shape = RoundedCornerShape(8.dp), border = BorderStroke(0.75.dp, Studio.accent)) {
                    Text(
                        "🎨 Авто",
                        Modifier.padding(horizontal = 7.dp, vertical = 4.dp),
                        color = Studio.accent,
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 10.sp,
                        maxLines = 1,
                    )
                }
            }
            if (state.remoteRec) {
                Surface(color = Studio.red, shape = RoundedCornerShape(8.dp)) {
                    Text(
                        "● REC",
                        Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                        color = Color.White,
                        fontWeight = FontWeight.Bold,
                        fontSize = 10.sp,
                        maxLines = 1,
                    )
                }
            }
            StudioPill("Камера", showManualDeck, onToggleManual)
            StudioPill("Якість", showEncoderDrawer, onToggleEncoder)
        }
    }
}

/**
 * LanVid Studio Camera & Multi-Level Stabilization Drawer.
 */
@Composable
fun ProManualDeckDrawer(
    state: ProCameraState,
    onStateChange: (ProCameraState) -> Unit,
    onStabilizationSelected: (StabilizationLevel) -> Unit,
    onExposureEvChange: (Float) -> Unit,
    onZoomRatioChange: (Float) -> Unit,
    onZoomChangeFinished: (Float) -> Unit = {},
    onResetAuto: () -> Unit = {},
    onClose: () -> Unit = {},
    modifier: Modifier = Modifier,
) {
    Surface(
        color = Studio.hudSurface,
        shape = RoundedCornerShape(17.dp),
        border = BorderStroke(0.85.dp, Studio.borderStrong),
        modifier = modifier
            .padding(horizontal = 10.dp, vertical = 6.dp)
            .widthIn(max = 350.dp)
            .heightIn(max = 390.dp)
            .absorbHudTouches(),
    ) {
        Column(
            Modifier.padding(14.dp).verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Text("Камера і стабілізація", color = Studio.text, fontWeight = FontWeight.SemiBold, fontSize = 13.5.sp)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
                    Chip("HW: ${state.activeStabilization.title}", if (state.activeStabilization == StabilizationLevel.OFF) Studio.text3 else Studio.green)
                    StudioPill("Авто все", false) { onResetAuto() }
                    StudioPill("✕", false) { onClose() }
                }
            }

            // 5-Level Image Stabilization Selector
            Column(verticalArrangement = Arrangement.spacedBy(5.dp)) {
                Text("Стабілізація зображення", color = Studio.text2, fontSize = 11.5.sp, fontWeight = FontWeight.Medium)
                Row(
                    Modifier.horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(5.dp)
                ) {
                    StabilizationLevel.entries.forEach { lvl ->
                        StudioPill(lvl.title, state.stabilizationLevel == lvl) {
                            onStabilizationSelected(lvl)
                        }
                    }
                }
                Text(state.stabilizationLevel.subtitle, color = Studio.text3, fontSize = 10.5.sp)
            }

            HorizontalDivider(color = Studio.border)

            // Lens + Continuous Zoom
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("Об'єктив і зум", color = Studio.text2, fontSize = 11.5.sp)
                Text("${"%.1f".format(state.zoomRatio)}×", style = Bm.mono(11.5.sp), color = Studio.accent)
            }
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf("0.5x" to 0.5f, "1x" to 1.0f, "2x" to 2.0f, "5x" to 5.0f).forEach { (lbl, z) ->
                    StudioPill(lbl, state.lens == lbl) {
                        onStateChange(state.copy(lens = lbl, zoomRatio = z))
                        onZoomRatioChange(z)
                        onZoomChangeFinished(z)
                    }
                }
                StudioPill("Фронт", state.lens == "Front") {
                    onStateChange(state.copy(lens = "Front", zoomRatio = 1.0f))
                }
            }
            val currentZoomRef by rememberUpdatedState(state.zoomRatio)
            Slider(
                value = state.zoomRatio.coerceIn(0.5f, 8f),
                onValueChange = {
                    val nextLens = when {
                        state.lens == "Front" -> "Front"
                        it < 0.85f -> "0.5x"
                        it >= 4.2f -> "5x"
                        it >= 1.85f -> "2x"
                        else -> "1x"
                    }
                    onStateChange(state.copy(zoomRatio = it, lens = nextLens))
                    onZoomRatioChange(it)
                },
                onValueChangeFinished = {
                    onZoomChangeFinished(currentZoomRef)
                },
                valueRange = 0.5f..8f,
                colors = SliderDefaults.colors(thumbColor = Color.White, activeTrackColor = Studio.accent, inactiveTrackColor = Studio.surface3),
            )

            HorizontalDivider(color = Studio.border)

            // EV Exposure Compensation
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("Експозиція (EV)", color = Studio.text2, fontSize = 11.5.sp)
                Text("%+.1f EV".format(state.exposureEv), style = Bm.mono(11.5.sp), color = Studio.yellow)
            }
            Slider(
                value = state.exposureEv,
                onValueChange = {
                    onStateChange(state.copy(exposureEv = it))
                    onExposureEvChange(it)
                },
                valueRange = -3f..3f,
                colors = SliderDefaults.colors(thumbColor = Color.White, activeTrackColor = Studio.accent, inactiveTrackColor = Studio.surface3),
            )

            // Shutter & ISO
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Text(
                    if (!state.shutterLocked && !state.isoLocked) "Затвор та ISO: Авто (AE)"
                    else if (state.shutterAngleMode) "Затвор: ${state.shutterAngleDeg}° · ISO ${state.iso}"
                    else "Затвор: 1/${state.shutterSpeedDenom}s · ISO ${state.iso}",
                    color = Studio.text2, fontSize = 11.5.sp,
                )
                StudioPill("Авто AE", !state.shutterLocked && !state.isoLocked) {
                    onStateChange(state.copy(shutterLocked = false, isoLocked = false, aeAfLocked = false))
                }
            }
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf(45, 90, 180, 360).forEach { ang ->
                    StudioPill("${ang}°", state.shutterAngleDeg == ang && state.shutterLocked) {
                        onStateChange(state.copy(shutterAngleMode = true, shutterAngleDeg = ang, shutterLocked = true, aeAfLocked = false))
                    }
                }
            }
            Slider(
                value = state.iso.toFloat(),
                onValueChange = { onStateChange(state.copy(iso = it.toInt(), isoLocked = true, aeAfLocked = false)) },
                valueRange = 50f..6400f,
                colors = SliderDefaults.colors(thumbColor = Color.White, activeTrackColor = Studio.accent, inactiveTrackColor = Studio.surface3),
            )
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Text(
                    if (state.wbLocked) "Баланс білого: ${state.wbKelvin}K" else "Баланс білого: Авто (AWB)",
                    style = Bm.mono(11.5.sp),
                    color = Studio.text2
                )
                StudioPill("Авто WB", !state.wbLocked) {
                    onStateChange(state.copy(wbLocked = false))
                }
            }
            Slider(
                value = state.wbKelvin.toFloat(),
                onValueChange = { onStateChange(state.copy(wbKelvin = it.toInt(), wbLocked = true)) },
                valueRange = 2500f..10000f,
                colors = SliderDefaults.colors(thumbColor = Color.White, activeTrackColor = Studio.amber, inactiveTrackColor = Studio.surface3),
            )

            // Manual Focus + Rack A <-> B
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Text(
                    if (state.focusLocked) "Фокус MF: ${(state.focusDist * 100).toInt()}% (Rack A↔B)"
                    else "Фокус: Безперервний Авто (AF)",
                    color = Studio.text2,
                    fontSize = 11.5.sp
                )
                StudioPill("Авто AF", !state.focusLocked) {
                    onStateChange(state.copy(focusLocked = false, aeAfLocked = false))
                }
            }
            Slider(
                value = state.focusDist,
                onValueChange = { onStateChange(state.copy(focusDist = it, focusLocked = true, aeAfLocked = false)) },
                valueRange = 0f..1f,
                colors = SliderDefaults.colors(thumbColor = Color.White, activeTrackColor = Studio.accent, inactiveTrackColor = Studio.surface3),
            )
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                StudioPill("Set A", false) { onStateChange(state.copy(focusPointA = state.focusDist)) }
                StudioPill("Set B", false) { onStateChange(state.copy(focusPointB = state.focusDist)) }
                StudioPill("A ↔ B", false) {
                    val target = if (kotlin.math.abs(state.focusDist - state.focusPointA) < 0.05f) state.focusPointB else state.focusPointA
                    onStateChange(state.copy(focusDist = target, focusLocked = true, aeAfLocked = false))
                }
            }
        }
    }
}

/**
 * LanVid Studio Quality & Transmission Drawer (matches ref4 styling).
 */
@Composable
fun ProEncoderDrawer(
    state: ProCameraState,
    onStateChange: (ProCameraState) -> Unit,
    onClose: () -> Unit = {},
    modifier: Modifier = Modifier,
) {
    Surface(
        color = Studio.hudSurface,
        shape = RoundedCornerShape(17.dp),
        border = BorderStroke(0.85.dp, Studio.borderStrong),
        modifier = modifier
            .padding(horizontal = 10.dp, vertical = 6.dp)
            .widthIn(max = 340.dp)
            .heightIn(max = 370.dp)
            .absorbHudTouches(),
    ) {
        Column(
            Modifier.padding(14.dp).verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(9.dp),
        ) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Text("Якість і передача", color = Studio.text, fontWeight = FontWeight.SemiBold, fontSize = 13.5.sp)
                StudioPill("✕", false) { onClose() }
            }
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                val resOpts = if (state.codec == "ULLC") listOf("1080p", "720p") else listOf("720p", "1080p", "4K UHD")
                resOpts.forEach { r ->
                    StudioPill(r, state.resolution == r) {
                        onStateChange(state.copy(resolution = r))
                    }
                }
            }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Text("Частота кадрів", color = Studio.text2, fontSize = 11.5.sp)
                Text("${state.fps} fps", style = Bm.mono(11.5.sp), color = Studio.accent)
            }
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf("24", "25", "30", "50", "60").forEach { f ->
                    StudioPill("${f}p", state.fps == f) {
                        onStateChange(state.copy(fps = f))
                    }
                }
            }
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf("ULLC", "HEVC", "H.264", "DCT").forEach { c ->
                    StudioPill(c, state.codec == c) {
                        val safeRes = if (c == "ULLC" && state.resolution == "4K UHD") "1080p" else state.resolution
                        onStateChange(state.copy(codec = c, resolution = safeRes))
                    }
                }
            }
            HorizontalDivider(color = Studio.border)
            if (state.codec == "ULLC") {
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("Бітрейт ULLC", color = Studio.text2, fontSize = 12.sp)
                    Text(
                        if (state.ullcAutoTally) "Авто 40 / 12M" else "${state.bitrateMbps.toInt()} Мбіт/с",
                        style = Bm.mono(12.sp),
                        color = Studio.accent
                    )
                }
                Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioPill("Авто", state.ullcAutoTally) {
                        onStateChange(state.copy(ullcAutoTally = true, bitrateMbps = 40f))
                    }
                    listOf(6, 10, 15, 25, 40, 55, 65).forEach { mb ->
                        StudioPill("${mb}M", !state.ullcAutoTally && state.bitrateMbps.toInt() == mb) {
                            onStateChange(state.copy(ullcAutoTally = false, bitrateMbps = mb.toFloat()))
                        }
                    }
                }
            } else {
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("Бітрейт потоку", color = Studio.text2, fontSize = 12.sp)
                    Text("${state.bitrateMbps.toInt()} Мбіт/с", style = Bm.mono(12.sp), color = Studio.text)
                }
                Slider(
                    value = state.bitrateMbps,
                    onValueChange = { onStateChange(state.copy(bitrateMbps = it)) },
                    valueRange = 5f..150f,
                    colors = SliderDefaults.colors(thumbColor = Color.White, activeTrackColor = Studio.accent, inactiveTrackColor = Studio.surface3),
                )
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioPill("Wi-Fi 15M", state.bitrateMbps.toInt() == 15) { onStateChange(state.copy(bitrateMbps = 15f)) }
                    StudioPill("Студія 35M", state.bitrateMbps.toInt() == 35) { onStateChange(state.copy(bitrateMbps = 35f)) }
                    StudioPill("Майстер 80M", state.bitrateMbps.toInt() == 80) { onStateChange(state.copy(bitrateMbps = 80f)) }
                }
            }
            HorizontalDivider(color = Studio.border)
            if (state.codec == "ULLC") {
                Text(
                    "Буфер ULLC: Zero-Copy (< 2 кадрів, вирівнювання камер 0..4 к. налаштовується в OBS Studio).",
                    color = Studio.text3,
                    fontSize = 11.sp
                )
            } else {
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                    Text("Затримка буфера (Playout)", color = Studio.text2, fontSize = 12.sp)
                    Text("${state.syncedDelayMs} мс", style = Bm.mono(12.sp), color = Studio.accent)
                }
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioPill("Статична", state.syncedFixedDelay) {
                        onStateChange(state.copy(syncedFixedDelay = true))
                    }
                    StudioPill("Авто Wi-Fi", !state.syncedFixedDelay) {
                        onStateChange(state.copy(syncedFixedDelay = false))
                    }
                }
                Slider(
                    value = state.syncedDelayMs.toFloat().coerceIn(10f, 500f),
                    onValueChange = { raw ->
                        val snapped = ((raw / 5f).toInt() * 5).coerceIn(5, 500)
                        onStateChange(state.copy(syncedDelayMs = snapped, syncedFixedDelay = true))
                    },
                    valueRange = 10f..500f,
                    colors = SliderDefaults.colors(thumbColor = Color.White, activeTrackColor = Studio.accent, inactiveTrackColor = Studio.surface3),
                )
                Row(
                    Modifier.horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    listOf(16, 33, 50, 100, 150, 250).forEach { ms ->
                        StudioPill("${ms} мс", state.syncedDelayMs == ms && state.syncedFixedDelay) {
                            onStateChange(state.copy(syncedDelayMs = ms, syncedFixedDelay = true))
                        }
                    }
                }
            }
        }
    }
}

/**
 * Gate M5.2 Minimalist Rounded ULLC Viewfinder Status Pill (tap to expand diagnostics card).
 */
@Composable
fun UllcMinimalStatusPill(
    ullc: UllcLiveState,
    tally: TallyStatus,
    resolutionLabel: String,
    fpsLabel: String = "60",
    configuredMbps: Int,
    tempC: Int,
    onSwitchToHevc: () -> Unit,
    expanded: Boolean = false,
    onExpandedChange: (Boolean) -> Unit = {},
    modifier: Modifier = Modifier
) {

    val (pillBg, pillFg, pillBorder, tallyWord) = when {
        !ullc.running -> Quad(Studio.surface2, Studio.text2, Studio.borderStrong, "READY")
        tally == TallyStatus.PROGRAM || ullc.tallyOnAir != 0 -> Quad(Studio.red, Color.White, Studio.red, "ON AIR")
        else -> Quad(Studio.greenSoft, Studio.green, Studio.green, "PREVIEW")
    }
    val dispFps = if (ullc.running && ullc.fps in 15..60) ullc.fps.toString() else fpsLabel.ifBlank { "60" }
    val resShort = if (ullc.running) {
        if (ullc.height <= 720) "720p$dispFps" else "1080p$dispFps"
    } else {
        if (resolutionLabel.contains("720")) "720p$dispFps" else "1080p$dispFps"
    }
    val mbpsNum = if (ullc.running && ullc.instMbps > 0.4) {
        Math.round(ullc.instMbps).toInt()
    } else if (ullc.running) {
        (ullc.targetKbps / 1000).coerceAtLeast(1)
    } else {
        configuredMbps
    }
    val txStr  = if (ullc.running && ullc.encMs > 0.05) "%.1f мс".format(ullc.encMs) else "—"
    val rttStr = if (ullc.running && ullc.rttMs > 0.05) "%.1f мс".format(ullc.rttMs) else "—"
    val severe = ullc.thermalStatus >= 3

    Column(
        modifier = modifier.absorbHudTouches(),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(5.dp)
    ) {
        Surface(
            onClick = { onExpandedChange(!expanded) },
            color = Studio.hudBar,
            shape = RoundedCornerShape(999.dp),
            border = BorderStroke(0.85.dp, if (severe) Studio.amber else Studio.borderStrong),
            modifier = Modifier.heightIn(min = 34.dp)
        ) {
            Row(
                Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Surface(
                    color = pillBg,
                    shape = RoundedCornerShape(999.dp),
                    border = BorderStroke(0.75.dp, pillBorder)
                ) {
                    Text(
                        tallyWord,
                        style = Bm.mono(10.sp, FontWeight.Bold),
                        color = pillFg,
                        modifier = Modifier.padding(horizontal = 8.dp, vertical = 2.5.dp)
                    )
                }
                val summaryLine = if (ullc.warmStandby) {
                    "ULLC $resShort • Warm Standby (очікування ПК)"
                } else {
                    "ULLC $resShort • ${mbpsNum}M • TX $txStr • RTT $rttStr"
                }
                Text(
                    summaryLine,
                    style = Bm.mono(10.5.sp, FontWeight.Medium),
                    color = Studio.text,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
                if (severe) {
                    Text("🔥", fontSize = 11.sp)
                }
            }
        }

        if (expanded) {
            Surface(
                color = Studio.hudSurface,
                shape = RoundedCornerShape(15.dp),
                border = BorderStroke(0.85.dp, Studio.borderStrong),
                modifier = Modifier.widthIn(max = 360.dp)
            ) {
                Column(
                    Modifier.padding(horizontal = 13.dp, vertical = 10.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                        Text("t_hal сенсор→ISP", style = Bm.sans(11.sp), color = Studio.text2)
                        Text(
                            if (ullc.tHalP50Ms > 0.1) "%.1f / %.1f мс".format(ullc.tHalP50Ms, ullc.tHalP95Ms) else "очікування",
                            style = Bm.mono(11.sp, FontWeight.SemiBold),
                            color = Studio.text
                        )
                    }
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                        Text("GPU та частота f̂", style = Bm.sans(11.sp), color = Studio.text2)
                        Text(
                            "${ullc.gpuName.ifBlank { "Vulkan" }.take(16)} • %.0f МГц".format(ullc.gpuFreqMhz),
                            style = Bm.mono(11.sp, FontWeight.SemiBold),
                            color = Studio.accent
                        )
                    }
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                        Text("Чисті слоти • Епоха • Темп.", style = Bm.sans(11.sp), color = Studio.text2)
                        Text(
                            "${ullc.cleanSlots}/5 • ep=${ullc.epochId} • ${tempC}°C",
                            style = Bm.mono(11.sp, FontWeight.SemiBold),
                            color = if (ullc.cleanSlots >= 4) Studio.green else Studio.text
                        )
                    }
                    if (severe) {
                        HorizontalDivider(color = Studio.border)
                        Text(
                            "🔥 Перегрів (SEVERE): зонд 1/8 (510 WG), бітрейт знижено на 30%",
                            style = Bm.sans(10.5.sp, FontWeight.Medium),
                            color = Studio.amber
                        )
                        StudioPill("Перемкнути на апаратний HEVC", true, onSwitchToHevc)
                    }
                }
            }
        }
    }
}

private data class Quad<A, B, C, D>(val first: A, val second: B, val third: C, val fourth: D)

/**
 * Compact LanVid Studio Duplex Intercom V2 Strip (Independent ON/OFF, Isolated Groups, PTT, LATCH,
 * Call Chime, IFB, Speaker/Earpiece & Spectral NR status).
 */
@Composable
fun ProIntercomStrip(
    state: ProCameraState,
    onToggleIntercom: () -> Unit,
    onEnsureIntercomActive: () -> Boolean,
    onStateChange: (ProCameraState) -> Unit,
    onIntercomChanged: (talk: Boolean, listenMuted: Boolean, rxGain: Float) -> Unit,
    onJoinGroup: (Int) -> Unit = {},
    onTriggerChime: () -> Unit = {},
    onToggleSpeaker: () -> Unit = {},
    onToggleNr: () -> Unit = {},
    modifier: Modifier = Modifier,
) {
    val currentState by rememberUpdatedState(state)
    val currentEnsureActive by rememberUpdatedState(onEnsureIntercomActive)
    val currentOnStateChange by rememberUpdatedState(onStateChange)
    val currentOnIntercomChanged by rememberUpdatedState(onIntercomChanged)

    Column(
        modifier.fillMaxWidth(),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(4.dp)
    ) {
        // Isolated Groups quick-switch pill bar when Intercom is active and Director Desk synced groups
        if (state.intercomActive && state.intercomGroups.isNotEmpty()) {
            Surface(
                color = Studio.hudBar,
                shape = RoundedCornerShape(999.dp),
                border = BorderStroke(0.75.dp, Studio.borderStrong),
            ) {
                Row(
                    Modifier
                        .horizontalScroll(rememberScrollState())
                        .padding(horizontal = 8.dp, vertical = 4.dp),
                    horizontalArrangement = Arrangement.spacedBy(5.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    val noGrpSel = state.assignedGroupId == 0
                    Surface(
                        onClick = { onJoinGroup(0) },
                        color = if (noGrpSel) Studio.surface3 else Studio.surface2,
                        shape = RoundedCornerShape(999.dp),
                        border = BorderStroke(0.75.dp, if (noGrpSel) Studio.text2 else Studio.border),
                    ) {
                        Text(
                            "Режисер",
                            Modifier.padding(horizontal = 8.dp, vertical = 3.dp),
                            color = if (noGrpSel) Studio.text else Studio.text3,
                            fontWeight = if (noGrpSel) FontWeight.SemiBold else FontWeight.Medium,
                            fontSize = 10.sp,
                            maxLines = 1,
                        )
                    }
                    state.intercomGroups.forEach { grp ->
                        val sel = state.assignedGroupId == grp.id
                        val accent = intercomGroupColor(grp.colorIdx)
                        Surface(
                            onClick = { onJoinGroup(grp.id) },
                            color = if (sel) accent else accent.copy(alpha = 0.16f),
                            shape = RoundedCornerShape(999.dp),
                            border = BorderStroke(0.8.dp, accent.copy(alpha = if (sel) 1f else 0.55f)),
                        ) {
                            Row(
                                Modifier.padding(horizontal = 8.dp, vertical = 3.dp),
                                horizontalArrangement = Arrangement.spacedBy(4.dp),
                                verticalAlignment = Alignment.CenterVertically,
                            ) {
                                Box(
                                    Modifier
                                        .size(5.dp)
                                        .clip(CircleShape)
                                        .background(if (sel) Color.White else if (grp.speakingCount > 0) Studio.amber else accent)
                                )
                                Text(
                                    "${grp.name} (${grp.memberCount})",
                                    color = if (sel) Color.White else accent,
                                    fontWeight = FontWeight.SemiBold,
                                    fontSize = 10.sp,
                                    maxLines = 1,
                                )
                            }
                        }
                    }
                }
            }
        }

        // Narrow screens or a large system font (e.g. Galaxy S21 defaults) clipped "IFB Вимк" off the
        // right edge. Compact mode keeps every control visible: state is shown by the dot/colour.
        val cfg = LocalConfiguration.current
        val compact = cfg.screenWidthDp / LocalDensity.current.fontScale < 400f
        val gap = if (compact) 4.dp else 6.dp
        Surface(
            color = Studio.hudBar,
            shape = RoundedCornerShape(999.dp),
            border = BorderStroke(
                0.75.dp,
                if (state.intercomActive) {
                    if (state.intercomDeskConfirmed) Studio.green.copy(alpha = 0.65f) else Studio.amber.copy(alpha = 0.65f)
                } else Studio.borderStrong
            ),
        ) {
            Row(
                Modifier
                    .horizontalScroll(rememberScrollState())
                    .padding(horizontal = if (compact) 6.dp else 8.dp, vertical = 5.dp),
                horizontalArrangement = Arrangement.spacedBy(gap),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                // Dedicated independent Intercom power toggle
                val dotCol = when {
                    !state.intercomActive -> Studio.text3
                    state.intercomDeskConfirmed -> Studio.green
                    else -> Studio.amber
                }
                Surface(
                    onClick = onToggleIntercom,
                    color = if (state.intercomActive) Studio.greenSoft else Studio.surface2,
                    shape = RoundedCornerShape(999.dp),
                    border = BorderStroke(0.75.dp, if (state.intercomActive) dotCol else Studio.border),
                ) {
                    Row(
                        Modifier.padding(horizontal = if (compact) 8.dp else 10.dp, vertical = 5.dp),
                        horizontalArrangement = Arrangement.spacedBy(5.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Box(
                            Modifier
                                .size(6.dp)
                                .clip(CircleShape)
                                .background(dotCol)
                        )
                        Text(
                            if (state.intercomActive || compact) "Інтерком" else "Інтерком Вимк",
                            color = if (state.intercomActive) Studio.green else Studio.text2,
                            fontWeight = FontWeight.SemiBold,
                            fontSize = 11.sp,
                            maxLines = 1,
                        )
                    }
                }

                val talking = state.intercomActive && (state.pttHeld || state.latchTalk)
                Box(
                    Modifier
                        .clip(RoundedCornerShape(999.dp))
                        .background(if (talking) Studio.red else Studio.surface2)
                        .pointerInput(Unit) {
                            detectTapGestures(
                                onPress = {
                                    val st = currentState
                                    if (st.intercomActive || currentEnsureActive()) {
                                        val active = currentState
                                        currentOnStateChange(active.copy(intercomActive = true, pttHeld = true))
                                        currentOnIntercomChanged(true, active.ifbMuted, active.ifbGain)
                                        tryAwaitRelease()
                                        val after = currentState
                                        currentOnStateChange(after.copy(pttHeld = false))
                                        if (after.intercomActive) {
                                            currentOnIntercomChanged(after.latchTalk, after.ifbMuted, after.ifbGain)
                                        }
                                    }
                                }
                            )
                        }
                        .padding(horizontal = if (compact) 9.dp else 12.dp, vertical = 5.dp)
                ) {
                    Text(
                        if (talking) (if (compact) "● PTT" else "Мікрофон ●") else "PTT",
                        color = if (talking) Color.White else if (state.intercomActive) Studio.text else Studio.text2,
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 11.sp,
                        maxLines = 1,
                    )
                }

                StudioPill("Latch", state.intercomActive && state.latchTalk) {
                    if (!state.intercomActive) {
                        if (onEnsureIntercomActive()) {
                            onStateChange(state.copy(intercomActive = true, latchTalk = true))
                            onIntercomChanged(true, state.ifbMuted, state.ifbGain)
                        }
                    } else {
                        val nxt = !state.latchTalk
                        onStateChange(state.copy(latchTalk = nxt))
                        onIntercomChanged(nxt || state.pttHeld, state.ifbMuted, state.ifbGain)
                    }
                }

                // Broadcast 2-Tone Call Alert Chime
                Surface(
                    onClick = onTriggerChime,
                    color = if (state.chimeActive) Studio.amber else Studio.surface2,
                    shape = RoundedCornerShape(999.dp),
                    border = BorderStroke(0.75.dp, if (state.chimeActive) Studio.amber else Studio.borderStrong),
                ) {
                    Text(
                        "🔔",
                        Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                        fontSize = 11.sp,
                        maxLines = 1,
                    )
                }

                val ifbListening = state.intercomActive && !state.ifbMuted
                StudioPill(if (ifbListening || compact) "IFB" else "IFB Вимк", ifbListening) {
                    if (!state.intercomActive) {
                        if (onEnsureIntercomActive()) {
                            onStateChange(state.copy(intercomActive = true, ifbMuted = false))
                            onIntercomChanged(state.latchTalk || state.pttHeld, false, state.ifbGain)
                        }
                    } else {
                        val nxtMuted = !state.ifbMuted
                        onStateChange(state.copy(ifbMuted = nxtMuted))
                        onIntercomChanged(state.latchTalk || state.pttHeld, nxtMuted, state.ifbGain)
                    }
                }

                if (state.intercomActive) {
                    // Quick STFT Spectral NR toggle pill
                    val nrLbl = if (state.nrEnabled) "NR ${(state.nrIntensity * 100).toInt()}%" else "NR Вимк"
                    Surface(
                        onClick = onToggleNr,
                        color = if (state.nrEnabled) Studio.violet.copy(alpha = 0.18f) else Studio.surface2,
                        shape = RoundedCornerShape(999.dp),
                        border = BorderStroke(0.75.dp, if (state.nrEnabled) Studio.violet else Studio.border),
                    ) {
                        Text(
                            nrLbl,
                            Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                            color = if (state.nrEnabled) Studio.violet else Studio.text3,
                            fontWeight = FontWeight.SemiBold,
                            fontSize = 10.sp,
                            maxLines = 1,
                        )
                    }

                    // Speaker / Earpiece toggle pill
                    StudioPill(if (state.icSpeakerOut) "Динамік" else "Слухавка", state.icSpeakerOut) {
                        onToggleSpeaker()
                    }
                }
            }
        }
    }
}

/**
 * Compact neutral LanVid Studio camera badge with Tally dot and Studio sync tooltip.
 */
@Composable
fun CameraNumberBadge(
    state: ProCameraState,
    onOpenNetwork: () -> Unit,
    showTooltip: Boolean = false,
    onTooltipChange: (Boolean) -> Unit = {},
    modifier: Modifier = Modifier,
) {
    val dotColor = when (state.tally) {
        TallyStatus.PROGRAM -> Studio.red
        TallyStatus.PREVIEW -> Studio.green
        TallyStatus.STANDBY -> Studio.accent
    }
    Column(modifier = modifier.absorbHudTouches(), horizontalAlignment = Alignment.End, verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Surface(
            onClick = { onTooltipChange(!showTooltip) },
            color = Studio.hudBar,
            shape = RoundedCornerShape(10.dp),
            border = BorderStroke(1.dp, if (state.tally == TallyStatus.STANDBY) Studio.borderStrong else dotColor),
            modifier = Modifier.heightIn(min = 32.dp),
        ) {
            Row(
                Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                Box(Modifier.size(7.dp).clip(CircleShape).background(dotColor))
                Text(
                    state.badgeDisplayText,
                    color = Studio.text,
                    fontWeight = FontWeight.SemiBold,
                    fontSize = 11.5.sp,
                    maxLines = 1,
                )
            }
        }
        if (showTooltip) {
            Surface(
                color = Studio.hudSurface,
                shape = RoundedCornerShape(11.dp),
                border = BorderStroke(0.85.dp, Studio.borderStrong),
            ) {
                Row(
                    Modifier.padding(horizontal = 10.dp, vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    val modeTxt = if (state.syncedFixedDelay) "${state.syncedDelayMs} мс" else "Авто"
                    val msg = if (state.configSynced) {
                        "Студія: ${state.badgeDisplayText} · $modeTxt"
                    } else {
                        "Камера: ${state.badgeDisplayText} · Очікування"
                    }
                    Text(msg, color = Studio.text2, fontSize = 10.5.sp, fontWeight = FontWeight.Medium)
                    StudioPill("Мережа", false) {
                        onTooltipChange(false)
                        onOpenNetwork()
                    }
                }
            }
        }
    }
}

@Composable
fun StudioPill(label: String, active: Boolean, onClick: () -> Unit) {
    Surface(
        onClick = onClick,
        color = if (active) Studio.accentSoft else Studio.surface2,
        shape = RoundedCornerShape(999.dp),
        border = BorderStroke(0.9.dp, if (active) Studio.accent else Studio.borderStrong),
        modifier = Modifier.heightIn(min = 34.dp),
    ) {
        Box(
            Modifier.padding(horizontal = 11.dp, vertical = 6.dp),
            contentAlignment = Alignment.Center
        ) {
            Text(
                label,
                color = if (active) Studio.accent else Studio.text2,
                fontWeight = if (active) FontWeight.SemiBold else FontWeight.Medium,
                fontSize = 11.sp,
                maxLines = 1,
            )
        }
    }
}
