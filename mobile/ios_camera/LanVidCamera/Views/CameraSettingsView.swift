import SwiftUI

struct CameraSettingsView: View {
    @EnvironmentObject var engine: CameraEngine
    @ObservedObject private var ullcLab = UllcLabController.shared
    @AppStorage("lanvid.devTools.expanded") private var devToolsExpanded = false
    @Environment(\.studio) private var s
    @Environment(\.dismiss) private var dismiss
    @State private var newExtraIp: String = ""
    @State private var newExtraPort: String = "5008"

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 18) {
                    // Section 1: Theme & Demo
                    sectionBlock(title: tr("Інтерфейс та демо", "Appearance & Demo")) {
                        VStack(spacing: 12) {
                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(tr("Тема оформлення", "Appearance"))
                                        .font(.system(size: 13.5, weight: .medium))
                                        .foregroundColor(s.text)
                                    Text(tr("Нейтральний стиль LanVid Studio", "Neutral LanVid Studio palette"))
                                        .font(.system(size: 11.5))
                                        .foregroundColor(s.text3)
                                }
                                Spacer()
                                StudioSegmentedControl(
                                    items: StudioThemeMode.allCases,
                                    selection: $engine.themeMode,
                                    title: { $0 == .dark ? tr("Темна", "Dark") : tr("Світла", "Light") },
                                    compact: true
                                )
                                .frame(maxWidth: 148)
                            }

                            Divider().overlay(s.border)

                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(tr("Demo Cine Studio", "Demo Cine Studio"))
                                        .font(.system(size: 13.5, weight: .medium))
                                        .foregroundColor(s.text)
                                    Text(tr("Інтерактивний видошукач, жести та телеметрія без ПК", "Interactive viewfinder, touch gestures & telemetry without PC"))
                                        .font(.system(size: 11.5))
                                        .foregroundColor(s.text3)
                                }
                                Spacer()
                                if engine.isDemoMode {
                                    Button(tr("Вийти", "Exit")) {
                                        engine.exitDemoMode()
                                        dismiss()
                                    }
                                    .font(.system(size: 12, weight: .semibold))
                                    .foregroundColor(.white)
                                    .padding(.horizontal, 12)
                                    .frame(height: 30)
                                    .background(RoundedRectangle(cornerRadius: StudioPalette.rSm).fill(s.red))
                                } else {
                                    Button(tr("Запустити", "Launch")) {
                                        engine.startDemoCineStudio(tally: .preview, mode: .singleHUD)
                                        dismiss()
                                    }
                                    .font(.system(size: 12, weight: .semibold))
                                    .foregroundColor(s.primaryFg)
                                    .padding(.horizontal, 12)
                                    .frame(height: 30)
                                    .background(RoundedRectangle(cornerRadius: StudioPalette.rSm).fill(s.primaryBg))
                                }
                            }
                        }
                    }

                    // Section 2: Multi-Level Stabilization
                    sectionBlock(title: tr("Стабілізація зображення", "Image Stabilization")) {
                        VStack(alignment: .leading, spacing: 10) {
                            StudioSegmentedControl(
                                items: StabilizationLevel.allCases,
                                selection: Binding(
                                    get: { engine.stabilizationLevel },
                                    set: { engine.setStabilizationLevel($0) }
                                ),
                                title: { $0.title },
                                compact: true
                            )
                            HStack {
                                Text(engine.stabilizationLevel.subtitle)
                                    .font(.system(size: 11.5))
                                    .foregroundColor(s.text2)
                                Spacer()
                                StudioBadge(
                                    text: tr("Апаратно: ", "HW: ") + engine.activeHardwareStabilization.title,
                                    tone: engine.activeHardwareStabilization == .off ? .neutral : .green
                                )
                            }
                            Toggle(isOn: $engine.gimbalMode) {
                                Text(tr("На стабілізаторі / штативі (без EIS-кропу)", "Gimbal / Tripod (No EIS Crop)"))
                                    .font(.system(size: 13, weight: .medium))
                                    .foregroundColor(s.text)
                            }
                            .tint(CineTheme.accent)
                        }
                    }

                    // Section 2b: Pipeline Profile (ARCH-03)
                    sectionBlock(title: tr("Режим конвеєра (ARCH-03)", "Pipeline Profile (ARCH-03)")) {
                        VStack(spacing: 8) {
                            ForEach(PipelineProfileMode.allCases) { prof in
                                let selected = (engine.pipelineProfile == prof)
                                Button {
                                    engine.pipelineProfile = prof
                                } label: {
                                    HStack {
                                        Text(prof.title)
                                            .font(.system(size: 13, weight: selected ? .semibold : .regular))
                                            .foregroundColor(selected ? s.text : s.text2)
                                        Spacer()
                                        if selected {
                                            Image(systemName: "checkmark.circle.fill")
                                                .foregroundColor(CineTheme.accent)
                                        }
                                    }
                                    .padding(.horizontal, 10)
                                    .padding(.vertical, 8)
                                    .background(
                                        RoundedRectangle(cornerRadius: 8)
                                            .fill(selected ? CineTheme.accent.opacity(0.16) : s.surface2)
                                    )
                                }
                                .buttonStyle(.plain)
                            }
                        }
                    }

                    // Section 3: Image Profile / Hardware ISP 3DNR
                    sectionBlock(title: tr("Профіль зображення / ISP 3DNR", "Image Profile / ISP 3DNR")) {
                        VStack(spacing: 8) {
                            ForEach(ImageProfileMode.allCases) { prof in
                                let selected = (engine.imageProfile == prof)
                                Button {
                                    engine.imageProfile = prof
                                } label: {
                                    HStack {
                                        Text(prof.title)
                                            .font(.system(size: 13, weight: selected ? .semibold : .regular))
                                            .foregroundColor(selected ? s.text : s.text2)
                                        Spacer()
                                        if selected {
                                            Image(systemName: "checkmark.circle.fill")
                                                .foregroundColor(CineTheme.accent)
                                        }
                                    }
                                    .padding(.horizontal, 10)
                                    .padding(.vertical, 8)
                                    .background(
                                        RoundedRectangle(cornerRadius: 8)
                                            .fill(selected ? CineTheme.accent.opacity(0.16) : s.surface2)
                                    )
                                }
                                .buttonStyle(.plain)
                            }
                        }
                    }

                    // Section 4: Touch Gestures Reference
                    sectionBlock(title: tr("Жести на екрані видошукача", "Viewfinder Touch Gestures")) {
                        VStack(spacing: 9) {
                            gestureHelpRow(badge: tr("Тап", "Tap"), desc: tr("Фокус і замір експозиції в точці дотику", "Focus & exposure metering at tapped point"))
                            Divider().overlay(s.border)
                            gestureHelpRow(badge: tr("Свайп ↑↓", "Drag ↑↓"), desc: tr("Плавна корекція експозиції (−3.0 … +3.0 EV)", "Smooth exposure compensation (−3.0 … +3.0 EV)"))
                            Divider().overlay(s.border)
                            gestureHelpRow(badge: tr("Свайп ←→", "Drag ←→"), desc: tr("Точний ручний фокус (Manual Focus Pull)", "Precision manual focus pull (0–100%)"))
                            Divider().overlay(s.border)
                            gestureHelpRow(badge: tr("Щипок", "Pinch"), desc: tr("Безшовний оптичний і цифровий зум (0.5×–10×)", "Seamless optical & digital zoom (0.5×–10×)"))
                            Divider().overlay(s.border)
                            gestureHelpRow(badge: tr("Утримання", "Hold"), desc: tr("Блокування AE / AF у вибраній точці", "Lock AE / AF at selected point"))
                            Divider().overlay(s.border)
                            gestureHelpRow(badge: tr("2× Тап", "2× Tap"), desc: tr("Миттєве скидання в автофокус, AE та 0.0 EV", "Reset to Auto Focus, Auto Exposure & 0.0 EV"))
                        }
                    }

                    // Section 4: Studio Connection
                    sectionBlock(title: tr("Підключення LanVid Studio", "LanVid Studio Connection")) {
                        VStack(spacing: 10) {
                            labeledField(tr("Назва камери", "Camera Label"), text: $engine.cameraLabel)
                            Divider().overlay(s.border)
                            labeledField(tr("IP-адреса", "Studio IP"), text: $engine.destIp, decimal: true)
                            Divider().overlay(s.border)
                            Stepper(value: $engine.videoPort, in: 1024...65535) {
                                HStack {
                                    Text(tr("Порт відео (UDP)", "Video Port (UDP)"))
                                        .font(.system(size: 13)).foregroundColor(s.text)
                                    Spacer()
                                    Text("\(engine.videoPort)")
                                        .font(.system(size: 13, weight: .semibold, design: .monospaced))
                                        .foregroundColor(s.text2)
                                }
                            }
                            Divider().overlay(s.border)
                            Stepper(value: $engine.tallyPort, in: 1024...65535) {
                                HStack {
                                    Text(tr("Порт Tally / Оптика", "Tally / Optics Port"))
                                        .font(.system(size: 13)).foregroundColor(s.text)
                                    Spacer()
                                    Text("\(engine.tallyPort)")
                                        .font(.system(size: 13, weight: .semibold, design: .monospaced))
                                        .foregroundColor(s.text2)
                                }
                            }
                            Divider().overlay(s.border)
                            // Multi-Target Extra Video Receivers (legacy LVSP only; ULLC is point-to-point unicast)
                            if engine.codec != .ullc {
                            VStack(alignment: .leading, spacing: 6) {
                                Text(tr("Додаткові приймачі відео (Fan-Out)", "Additional Video Receivers (Fan-Out)"))
                                    .font(.system(size: 12.5, weight: .medium))
                                    .foregroundColor(s.text)
                                ForEach(engine.extraVideoDestinations) { dst in
                                    HStack {
                                        Text("\(dst.name) (\(dst.host):\(dst.port))")
                                            .font(.system(size: 12, design: .monospaced))
                                            .foregroundColor(s.text2)
                                            .lineLimit(1)
                                        Spacer()
                                        Button {
                                            engine.removeExtraVideoDestination(dst)
                                        } label: {
                                            Image(systemName: "minus.circle.fill")
                                                .foregroundColor(s.red)
                                        }
                                        .buttonStyle(.plain)
                                    }
                                }
                                HStack(spacing: 6) {
                                    TextField("IP / Multicast", text: $newExtraIp)
                                        .font(.system(size: 12, design: .monospaced))
                                        .keyboardType(.decimalPad)
                                        .padding(.horizontal, 8)
                                        .frame(height: 30)
                                        .background(RoundedRectangle(cornerRadius: 6).fill(s.surface2))
                                    TextField("5008", text: $newExtraPort)
                                        .font(.system(size: 12, design: .monospaced))
                                        .keyboardType(.numberPad)
                                        .frame(width: 60, height: 30)
                                        .multilineTextAlignment(.center)
                                        .background(RoundedRectangle(cornerRadius: 6).fill(s.surface2))
                                    Button(tr("+ Дод.", "+ Add")) {
                                        engine.addExtraVideoDestination(
                                            host: newExtraIp,
                                            port: Int(newExtraPort) ?? 5008
                                        )
                                        newExtraIp = ""
                                    }
                                    .font(.system(size: 12, weight: .semibold))
                                    .foregroundColor(s.primaryFg)
                                    .padding(.horizontal, 10)
                                    .frame(height: 30)
                                    .background(RoundedRectangle(cornerRadius: 6).fill(s.primaryBg))
                                    .buttonStyle(.plain)
                                }
                            }
                            }
                            Divider().overlay(s.border)
                            // Independent Intercom Receiver
                            Toggle(isOn: $engine.useSeparateIntercom) {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(tr("Окремий приймач інтеркому", "Separate Intercom Receiver"))
                                        .font(.system(size: 13))
                                        .foregroundColor(s.text)
                                    Text(tr("Напр. LanVid Intercom (:5024) окремо від відео/OBS",
                                            "e.g. LanVid Intercom (:5024) separate from video/OBS"))
                                        .font(.system(size: 11))
                                        .foregroundColor(s.text3)
                                }
                            }
                            .tint(s.green)
                            if engine.useSeparateIntercom {
                                labeledField(tr("IP інтеркому", "Intercom IP"), text: $engine.intercomIp, decimal: true)
                                Stepper(value: $engine.intercomPort, in: 1024...65535) {
                                    HStack {
                                        Text(tr("Порт інтеркому (UDP)", "Intercom Port (UDP)"))
                                            .font(.system(size: 13)).foregroundColor(s.text)
                                        Spacer()
                                        Text("\(engine.intercomPort)")
                                            .font(.system(size: 13, weight: .semibold, design: .monospaced))
                                            .foregroundColor(s.text2)
                                    }
                                }
                            }
                            Divider().overlay(s.border)
                            Toggle(isOn: Binding(
                                get: { engine.isIntercomActive },
                                set: { wantOn in
                                    if wantOn {
                                        engine.startIntercom()
                                    } else {
                                        engine.stopIntercom()
                                    }
                                }
                            )) {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(tr("Інтерком (окремо від відео)", "Intercom (Independent of Video)"))
                                        .font(.system(size: 13))
                                        .foregroundColor(s.text)
                                    Text(tr("Двосторонній зв'язок без запуску відеопотоку", "Two-way voice link without streaming video"))
                                        .font(.system(size: 11))
                                        .foregroundColor(s.text3)
                                }
                            }
                            .tint(s.green)
                        }
                    }

                    // Section 4b: Intercom V2 Voice Profile & Spectral NR
                    sectionBlock(title: tr("Інтерком V2 — Профіль мови та Шумодав", "Intercom V2 — Voice Profile & Spectral NR")) {
                        VStack(alignment: .leading, spacing: 10) {
                            HStack(spacing: 8) {
                                Text(tr("Бітрейт Opus", "Opus Bitrate"))
                                    .font(.system(size: 13))
                                    .foregroundColor(s.text)
                                    .lineLimit(1)
                                    .minimumScaleFactor(0.85)
                                Spacer(minLength: 4)
                                Picker("", selection: $engine.intercomBitrateKbps) {
                                    Text("12k").tag(12)
                                    Text("16k").tag(16)
                                    Text("24k").tag(24)
                                }
                                .pickerStyle(.segmented)
                                .frame(maxWidth: 162)
                            }
                            Divider().overlay(s.border)
                            HStack(spacing: 8) {
                                Text(tr("Розмір кадру", "Frame Size"))
                                    .font(.system(size: 13))
                                    .foregroundColor(s.text)
                                    .lineLimit(1)
                                    .minimumScaleFactor(0.85)
                                Spacer(minLength: 4)
                                Picker("", selection: $engine.intercomFrameMs) {
                                    Text("20 ms (FEC)").tag(20)
                                    Text("10 ms").tag(10)
                                }
                                .pickerStyle(.segmented)
                                .frame(maxWidth: 162)
                            }
                            Divider().overlay(s.border)
                            Toggle(tr("Захист втрат (In-Band FEC / PLC)", "Packet Loss Recovery (In-Band FEC / PLC)"),
                                   isOn: $engine.intercomInbandFec)
                                .font(.system(size: 13)).foregroundColor(s.text).tint(s.accent)
                            Divider().overlay(s.border)
                            Toggle(tr("Тиша 0 кбіт/с у паузах (DTX)", "Zero-Bitrate Silence (DTX)"),
                                   isOn: $engine.intercomDtx)
                                .font(.system(size: 13)).foregroundColor(s.text).tint(s.accent)
                            Divider().overlay(s.border)
                            Toggle(tr("Підсилення розбірливості мови", "Speech Clarity Boost (160 Hz + 2.8 kHz)"),
                                   isOn: $engine.intercomSpeechClarity)
                                .font(.system(size: 13)).foregroundColor(s.text).tint(s.accent)
                            Divider().overlay(s.border)
                            Toggle(tr("Wi-Fi 1+1 захист дублюванням", "Wi-Fi 1+1 Duplicate Protection"),
                                   isOn: $engine.intercomWifiRedundancy)
                                .font(.system(size: 13)).foregroundColor(s.text).tint(s.accent)
                            Divider().overlay(s.border)
                            Toggle(tr("Гучномовець (без гарнітури)", "Loudspeaker Output (No Headset)"),
                                   isOn: $engine.intercomSpeakerOut)
                                .font(.system(size: 13)).foregroundColor(s.text).tint(s.accent)
                            Divider().overlay(s.border)
                            VStack(alignment: .leading, spacing: 6) {
                                HStack {
                                    Text(tr("Спектральний шумодав (STFT NR)", "Spectral Noise Suppressor (STFT NR)"))
                                        .font(.system(size: 13)).foregroundColor(s.text)
                                    Spacer()
                                    Text(engine.intercomNrEnabled ? "\(Int((engine.intercomNrIntensity * 100).rounded()))%" : tr("Вимк", "Off"))
                                        .font(.system(size: 12, weight: .semibold, design: .monospaced))
                                        .foregroundColor(engine.intercomNrEnabled ? s.violet : s.text3)
                                }
                                Slider(value: $engine.intercomNrIntensity, in: 0...1)
                                    .onChange(of: engine.intercomNrIntensity) { val in
                                        let want = val > 0.01
                                        if engine.intercomNrEnabled != want { engine.intercomNrEnabled = want }
                                    }
                                    .tint(s.violet)
                            }
                            if engine.isIntercomActive {
                                Divider().overlay(s.border)
                                VStack(alignment: .leading, spacing: 3) {
                                    Text(String(format: "TX %.1f / RX %.1f kbps", engine.intercomStats.txKbps, engine.intercomStats.rxKbps))
                                        .font(.system(size: 11, design: .monospaced))
                                        .foregroundColor(s.text2)
                                        .lineLimit(1)
                                        .minimumScaleFactor(0.80)
                                    Text("FEC \(engine.intercomStats.fecRecovered) · PLC \(engine.intercomStats.plcConcealed) · NR -\(String(format: "%.1f", engine.intercomStats.nrReductionDb)) dB")
                                        .font(.system(size: 10.5, design: .monospaced))
                                        .foregroundColor(s.text3)
                                        .lineLimit(1)
                                        .minimumScaleFactor(0.80)
                                }
                            }
                        }
                    }

                    // Section 5: Assistants
                    sectionBlock(title: tr("Асистенти кадру", "Viewfinder Assistants")) {
                        VStack(spacing: 8) {
                            Toggle(tr("Сітка кадрування та межі EIS", "Framing Guides & EIS Safe Frame"), isOn: $engine.showGuides).tint(s.accent)
                            Divider().overlay(s.border)
                            Toggle(tr("Фокус-пікінг", "Focus Peaking"), isOn: $engine.focusPeaking).tint(s.accent)
                            Divider().overlay(s.border)
                            Toggle(tr("Зебра пересвітів", "Exposure Zebra"), isOn: $engine.zebra).tint(s.accent)
                            Divider().overlay(s.border)
                            Toggle(tr("Мікшер інтеркому та VU-метри", "Intercom Mixer & VU Meters"), isOn: $engine.showHistogram).tint(s.accent)
                        }
                        .font(.system(size: 13))
                        .foregroundColor(s.text)
                    }

                    // Section 6: Transparent Local Technical Diagnostics (UA & EN)
                    sectionBlock(title: tr("Діагностичні дані (<= 8 МБ)", "Local Technical Diagnostics (<= 8 MB)")) {
                        DiagnosticsConsentBlock(s: s, tr: tr)
                    }

                    // Section 6: Privacy & Support
                    sectionBlock(title: tr("Про застосунок", "About & Support")) {
                        VStack(spacing: 10) {
                            Link(destination: AppLinks.privacyPolicy) {
                                HStack {
                                    Label(tr("Політика конфіденційності", "Privacy Policy"), systemImage: "hand.raised")
                                        .font(.system(size: 13)).foregroundColor(s.text)
                                    Spacer()
                                    Image(systemName: "arrow.up.right").font(.system(size: 11)).foregroundColor(s.text3)
                                }
                            }
                            Divider().overlay(s.border)
                            Link(destination: AppLinks.support) {
                                HStack {
                                    Label(tr("Підтримка та інструкція", "Support & Help"), systemImage: "questionmark.circle")
                                        .font(.system(size: 13)).foregroundColor(s.text)
                                    Spacer()
                                    Image(systemName: "arrow.up.right").font(.system(size: 11)).foregroundColor(s.text3)
                                }
                            }
                            Divider().overlay(s.border)
                            HStack {
                                Text(tr("Версія", "Version")).font(.system(size: 13)).foregroundColor(s.text)
                                Spacer()
                                Text(Self.appVersionLabel)
                                    .font(.system(size: 11.5, design: .monospaced))
                                    .foregroundColor(s.text3)
                            }
                        }
                    }

                    // Developer tools (lab capture / replay / selftests) stay collapsed by default.
                    Button {
                        withAnimation(.easeInOut(duration: 0.18)) { devToolsExpanded.toggle() }
                    } label: {
                        HStack(spacing: 8) {
                            Image(systemName: "hammer")
                                .font(.system(size: 12, weight: .semibold))
                            Text(tr("Інструменти розробника", "Developer Tools"))
                                .font(.system(size: 12.5, weight: .semibold))
                            Spacer()
                            Image(systemName: devToolsExpanded ? "chevron.up" : "chevron.down")
                                .font(.system(size: 11, weight: .semibold))
                        }
                        .foregroundColor(s.text3)
                        .padding(.horizontal, 14)
                        .padding(.vertical, 10)
                        .background(Capsule().fill(s.surface2.opacity(0.6)))
                    }
                    .buttonStyle(.plain)
                    if devToolsExpanded {
                        // Section 7: ULLC Lab (Gate M1 — 1080p60 420f Raw Capture & VideoToolbox Replay)
                        sectionBlock(title: tr("ULLC Lab (Ворота M1 — 1080p60 420f + ASIC Replay)",
                                               "ULLC Lab (Gate M1 — 1080p60 420f + ASIC Replay)")) {
                            VStack(alignment: .leading, spacing: 10) {
                                ScrollView(.horizontal, showsIndicators: false) {
                                    HStack(spacing: 6) {
                                        ForEach(ullcLab.scenes, id: \.id) { sc in
                                            let active = (ullcLab.selectedScene == sc.id)
                                            Button {
                                                ullcLab.selectScene(sc.id)
                                            } label: {
                                                Text(tr(sc.titleUk, sc.titleEn))
                                                    .font(.system(size: 11.5, weight: active ? .semibold : .medium))
                                                    .foregroundColor(active ? .white : s.text2)
                                                    .padding(.horizontal, 10)
                                                    .padding(.vertical, 6)
                                                    .background(
                                                        RoundedRectangle(cornerRadius: 8, style: .continuous)
                                                            .fill(active ? s.accent : s.surface2)
                                                    )
                                            }
                                            .disabled(ullcLab.isCapturing || ullcLab.isReplaying)
                                        }
                                    }
                                }
                                Divider().overlay(s.border)
                                // Live photometric & AE->10ms exposure invariant chips (prevents under-exposure / maxISO clipping!)
                                let yOk = (ullcLab.liveMeanY >= 92.0 && ullcLab.liveMeanY <= 132.0)
                                let isoOk = !ullcLab.lockShutter10ms || (ullcLab.liveIsoAt10ms <= ullcLab.liveMaxIso * 1.02)
                                ScrollView(.horizontal, showsIndicators: false) {
                                    HStack(spacing: 6) {
                                        Text(String(format: "Ȳ = %.1f [95..125]", ullcLab.liveMeanY))
                                            .font(.system(size: 10.5, weight: .semibold, design: .monospaced))
                                            .foregroundColor(yOk ? .green : .orange)
                                            .padding(.horizontal, 8)
                                            .padding(.vertical, 5)
                                            .background(RoundedRectangle(cornerRadius: 7, style: .continuous).fill(s.surface2))
                                        Text(String(format: "ISO@10%@ = %.0f / max %.0f%@",
                                                    tr("мс", "ms"),
                                                    ullcLab.liveIsoAt10ms,
                                                    ullcLab.liveMaxIso,
                                                    isoOk ? "" : " (!)" ))
                                            .font(.system(size: 10.5, weight: .semibold, design: .monospaced))
                                            .foregroundColor(isoOk ? .green : .orange)
                                            .padding(.horizontal, 8)
                                            .padding(.vertical, 5)
                                            .background(RoundedRectangle(cornerRadius: 7, style: .continuous).fill(s.surface2))
                                    }
                                }
                                Toggle(tr("Ручна витримка 10 мс (1/100с, AE Lock)", "10 ms Manual Shutter (1/100s)"),
                                       isOn: $ullcLab.lockShutter10ms)
                                    .font(.system(size: 13))
                                    .foregroundColor(s.text)
                                    .tint(s.accent)
                                    .disabled(ullcLab.isCapturing || ullcLab.isReplaying)
                                Toggle(tr("Включити HEVC у прогін VideoToolbox", "Include HEVC in VideoToolbox Suite"),
                                       isOn: $ullcLab.includeHevc)
                                    .font(.system(size: 13))
                                    .foregroundColor(s.text)
                                    .tint(s.accent)
                                    .disabled(ullcLab.isCapturing || ullcLab.isReplaying)

                                HStack(spacing: 8) {
                                    Button {
                                        if ullcLab.isCapturing {
                                            ullcLab.stopRawCapture(using: engine)
                                        } else {
                                            ullcLab.startRawCapture(using: engine)
                                        }
                                    } label: {
                                        Text(ullcLab.isCapturing
                                             ? tr("Стоп (\(ullcLab.capturedFrames)/\(ullcLab.maxFrames))",
                                                  "Stop (\(ullcLab.capturedFrames)/\(ullcLab.maxFrames))")
                                             : tr("1. Запис 6с 420f + IMU", "1. Record 6s 420f + IMU"))
                                            .font(.system(size: 12, weight: .semibold))
                                            .foregroundColor(.white)
                                            .frame(maxWidth: .infinity)
                                            .padding(.vertical, 9)
                                            .background(
                                                RoundedRectangle(cornerRadius: 9, style: .continuous)
                                                    .fill(ullcLab.isCapturing ? s.red : s.accent)
                                            )
                                    }
                                    .disabled(ullcLab.isReplaying)

                                    let canReplay = !ullcLab.isCapturing && !ullcLab.isReplaying && (ullcLab.lastY4mURL != nil)
                                    Button {
                                        ullcLab.runReplaySuite()
                                    } label: {
                                        Text(ullcLab.isReplaying
                                             ? tr("Прогін VT...", "Running VT...")
                                             : tr("2. Прогін 20..65M", "2. Replay 20..65M"))
                                            .font(.system(size: 12, weight: .semibold))
                                            .foregroundColor(canReplay ? s.text : s.text3)
                                            .frame(maxWidth: .infinity)
                                            .padding(.vertical, 9)
                                            .background(
                                                RoundedRectangle(cornerRadius: 9, style: .continuous)
                                                    .fill(s.surface2)
                                            )
                                    }
                                    .disabled(!canReplay)
                                }

                                Text(ullcLab.statusLine)
                                    .font(.system(size: 11, design: .monospaced))
                                    .foregroundColor(s.text2)
                            }
                        }
                    }
                }
                .padding(16)
            }
            .background(s.bg.ignoresSafeArea())
            .navigationTitle(tr("Налаштування", "Settings"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button(tr("Готово", "Done")) { dismiss() }
                        .foregroundColor(s.accent)
                        .disabled(ullcLab.isCapturing || ullcLab.isReplaying)
                }
            }
        }
        .interactiveDismissDisabled(ullcLab.isCapturing || ullcLab.isReplaying)
        .preferredColorScheme(engine.themeMode == .dark ? .dark : .light)
        .onDisappear {
            engine.reconnectIfEndpointChanged()
            engine.sendLocalConfigSyncToStudio()
        }
    }

    private static var appVersionLabel: String {
        let ver = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "3.1.0"
        let build = Bundle.main.object(forInfoDictionaryKey: "CFBundleVersion") as? String ?? ""
        return build.isEmpty ? "\(ver) · Local LAN Only" : "\(ver) (\(build)) · Local LAN Only"
    }

    private func sectionBlock<Content: View>(title: String, @ViewBuilder content: @escaping () -> Content) -> some View {
        VStack(alignment: .leading, spacing: 7) {
            Text(title)
                .font(.system(size: 12.5, weight: .semibold))
                .foregroundColor(s.text2)
                .padding(.leading, 4)
            StudioCard(padding: 14, content: content)
        }
    }

    private func gestureHelpRow(badge: String, desc: String) -> some View {
        HStack(spacing: 10) {
            Text(badge)
                .font(.system(size: 11, weight: .semibold))
                .foregroundColor(s.text)
                .frame(width: 78)
                .padding(.vertical, 4)
                .background(RoundedRectangle(cornerRadius: 6, style: .continuous).fill(s.surface2))
            Text(desc)
                .font(.system(size: 12.5))
                .foregroundColor(s.text2)
            Spacer(minLength: 0)
        }
    }

    private func labeledField(_ label: String, text: Binding<String>, decimal: Bool = false) -> some View {
        HStack {
            Text(label)
                .font(.system(size: 13))
                .foregroundColor(s.text)
            Spacer()
            TextField(label, text: text)
                .multilineTextAlignment(.trailing)
                .font(.system(size: 13, design: decimal ? .monospaced : .default))
                .foregroundColor(s.text)
                .keyboardType(decimal ? .decimalPad : .default)
        }
    }
}

private struct DiagnosticsConsentBlock: View {
    let s: StudioPalette
    let tr: (String, String) -> String
    @AppStorage("lanvid_diag_enabled") private var diagEnabled: Bool = true
    @AppStorage("lanvid_diag_consent_shown") private var consentShown: Bool = false
    @State private var exportNote: String = ""

    private func writePolicy(_ enabled: Bool) {
        diagEnabled = enabled
        consentShown = true
        if let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first {
            let lvDir = dir.appendingPathComponent("LanVid", isDirectory: true)
            try? FileManager.default.createDirectory(at: lvDir, withIntermediateDirectories: true)
            let policy = "[diagnostics]\nenabled=\(enabled ? 1 : 0)\nconsent_shown=1\nquota_mb=8\n"
            try? policy.write(to: lvDir.appendingPathComponent("diagnostics_policy.ini"), atomically: true, encoding: .utf8)
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            if !consentShown {
                Text(tr(
                    "Локальний запис параметрів CPU/GPU/аудіо, затримок, помилок та Crash BlackBox (до 8 МБ). 0% аудіо/відео контенту, 0 зовнішніх серверів.",
                    "Local-only technical metrics (CPU/GPU/audio, latency, errors, Crash BlackBox, <= 8 MB). Zero A/V content, zero external servers."
                ))
                .font(.system(size: 11.5))
                .foregroundColor(s.text2)
                HStack(spacing: 8) {
                    Button(tr("Увімкнути", "Enable")) { writePolicy(true) }
                        .buttonStyle(.borderedProminent)
                    Button(tr("Вимкнути", "Disable")) { writePolicy(false) }
                        .buttonStyle(.bordered)
                }
            }
            Toggle(tr("Збирати локальну діагностику (<= 8 МБ)", "Collect local diagnostics (<= 8 MB)"),
                   isOn: Binding(get: { diagEnabled }, set: { writePolicy($0) }))
                .font(.system(size: 13))
                .foregroundColor(s.text)
                .tint(s.accent)
            Divider().overlay(s.border)
            HStack {
                Text(tr("Експорт звіту (.lvdiag)", "Export Report (.lvdiag)"))
                    .font(.system(size: 12.5))
                    .foregroundColor(s.text2)
                Spacer()
                Button(tr("Зберегти", "Export")) {
                    if let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first {
                        let fname = "lanvid_ios_\(Int(Date().timeIntervalSince1970)).lvdiag"
                        let payload = "{\"app\":\"LanVidCamera-iOS\",\"diagnostics_enabled\":\(diagEnabled ? "true" : "false")}\n"
                        if (try? payload.write(to: docs.appendingPathComponent(fname), atomically: true, encoding: .utf8)) != nil {
                            exportNote = fname
                        }
                    }
                }
                .font(.system(size: 12, weight: .semibold))
            }
            if !exportNote.isEmpty {
                Text(exportNote)
                    .font(.system(size: 10.5, design: .monospaced))
                    .foregroundColor(s.green)
            }
        }
    }
}
