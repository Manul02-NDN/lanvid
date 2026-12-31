#pragma once
// ChronoControl — Canonical 50/50 ChronoFX (.cfx) Stage Capsule Catalog
// 100% Synced 1-to-1 with BroadcastDAW/src/cfx/cfx_param_catalog.hpp & CrossLinkOS/include/cfx/cfx_stage_runner.hpp
// Sovereign MIT C++20, Zero Third-Party Dependencies.

#include <array>
#include <cstdint>

namespace chrono_control {

enum class CfxCategory : uint8_t {
    EqSpectrum   = 1,
    AnalogSat    = 2,
    Dynamics     = 3,
    RxVocalMod   = 4,
    SpaceDelay   = 5,
    Instruments  = 6,
};

struct CfxCapsuleDesc {
    uint16_t                   id;           // 1..50
    const char*                name;         // Canonical ID (e.g. "ChronoQ-24")
    CfxCategory                category;
    std::array<const char*, 4> param_labels_ua;
    std::array<float, 4>       defaults_norm;
};

constexpr size_t kCfxCapsuleCount = 50;

inline const char* cfx_category_label_ua(CfxCategory cat, bool uk = true) noexcept {
    switch (cat) {
        case CfxCategory::EqSpectrum:  return uk ? "EQ і Спектр" : "EQ & Spectrum";
        case CfxCategory::AnalogSat:   return uk ? "Аналог і Сатурація" : "Analog & Saturation";
        case CfxCategory::Dynamics:    return uk ? "Динаміка і Мастер" : "Dynamics & Mastering";
        case CfxCategory::RxVocalMod:  return uk ? "Чистка, Вокал і Мод." : "RX, Vocals & Mod";
        case CfxCategory::SpaceDelay:  return uk ? "Простір і Ділей" : "Space & Delays";
        case CfxCategory::Instruments: return uk ? "Інструменти і Стінгери" : "Instruments & Stingers";
    }
    return uk ? "Інше" : "Other";
}

inline const char* cfx_preset_label_ua(int preset_idx, bool uk = true) noexcept {
    switch (preset_idx & 3) {
        case 0: return uk ? "1. Чистий Еталон" : "1. Clean Default";
        case 1: return uk ? "2. Вокал / Повітря" : "2. Vocal Presence";
        case 2: return uk ? "3. Ефірний Панч" : "3. Broadcast Punch";
        default: return uk ? "4. Теплий Аналог" : "4. Warm Stage";
    }
}

inline const std::array<CfxCapsuleDesc, kCfxCapsuleCount>& cfx_catalog() noexcept {
    static const std::array<CfxCapsuleDesc, kCfxCapsuleCount> kCat = {{
        // 1..7: EQ & Spectrum
        { 1, "ChronoQ-24",                  CfxCategory::EqSpectrum,  {"Вихід", "Нахил / Air", "Частота", "Мікс"}, {0.50f,0.50f,0.55f,1.00f}},
        { 2, "FeedbackShield-Live",         CfxCategory::EqSpectrum,  {"Вихід", "Чутливість", "Добротність", "Мікс"}, {0.50f,0.80f,0.55f,1.00f}},
        { 3, "PassiveTube-MasteringEQ",     CfxCategory::EqSpectrum,  {"Вихід", "НЧ Підйом", "ВЧ Повітря", "Мікс"}, {0.50f,0.50f,0.60f,1.00f}},
        { 4, "Sculptor-ResonanceGuard",     CfxCategory::EqSpectrum,  {"Вихід", "Глибина", "Фокус Гц", "Мікс"}, {0.50f,0.65f,0.55f,1.00f}},
        { 5, "AutoMatch-TonalRadarEQ",      CfxCategory::EqSpectrum,  {"Вихід", "Сила Match", "Згладж.", "Мікс"}, {0.50f,0.50f,0.50f,1.00f}},
        { 6, "MasterOzone-StabilizerSuite", CfxCategory::EqSpectrum,  {"Стеля", "Стабіліз.", "Ексайтер", "Мікс"}, {0.50f,0.75f,0.20f,1.00f}},
        { 7, "HumMatrix-5060",              CfxCategory::EqSpectrum,  {"Вихід", "Гармоніки", "Добротн. Q", "Мікс"}, {0.50f,0.60f,0.55f,1.00f}},

        // 8..12: Analog & Saturation
        { 8, "UnisonStrip-British73-SSL",   CfxCategory::AnalogSat,   {"Рівень", "Драйв 73", "Тон EQ", "Мікс"}, {0.50f,0.25f,0.50f,1.00f}},
        { 9, "APIVision-PunchStrip",        CfxCategory::AnalogSat,   {"Рівень", "Драйв 2520", "Панч EQ", "Мікс"}, {0.50f,0.25f,0.55f,1.00f}},
        {10, "TapeMaster-OxideStuder",      CfxCategory::AnalogSat,   {"Вихід", "Насич. Стрічки", "Підмагн.", "Мікс"}, {0.50f,0.30f,0.50f,1.00f}},
        {11, "Decapitate5-CultureTube",     CfxCategory::AnalogSat,   {"Вихід", "Ламп. Драйв", "Тембр", "Мікс"}, {0.50f,0.40f,0.50f,1.00f}},
        {12, "SubHarmonic-BassForge",       CfxCategory::AnalogSat,   {"Вихід", "Саб -1 Окт", "Удар НЧ", "Мікс"}, {0.50f,0.55f,0.50f,1.00f}},

        // 13..25: Dynamics & Mastering
        {13, "StageGate-DeBleed",           CfxCategory::Dynamics,    {"Вихід", "Поріг Гейта", "Утримання", "Мікс"}, {0.50f,0.35f,0.40f,1.00f}},
        {14, "SplitEsser-BreathControl",    CfxCategory::Dynamics,    {"Вихід", "Чутливість", "Частота С/Ш", "Мікс"}, {0.50f,0.55f,0.60f,1.00f}},
        {15, "CompStress-VCAPro",           CfxCategory::Dynamics,    {"Компенс.", "Поріг VCA", "Реліз", "Мікс"}, {0.50f,0.35f,0.40f,1.00f}},
        {16, "CompOpto-2ADual",             CfxCategory::Dynamics,    {"Підсил.", "Компресія 2A", "ВЧ Акцент", "Мікс"}, {0.50f,0.45f,0.35f,1.00f}},
        {17, "CompFET-76RevSuite",          CfxCategory::Dynamics,    {"Вихід", "Вхід FET", "Реліз", "Мікс"}, {0.50f,0.40f,0.35f,1.00f}},
        {18, "VariMu-TubeMaster670",        CfxCategory::Dynamics,    {"Вихід", "Поріг AC", "Час 670", "Мікс"}, {0.50f,0.40f,0.45f,1.00f}},
        {19, "Multiband-OTTImpact6",        CfxCategory::Dynamics,    {"Вихід", "Глибина OTT", "Імпакт", "Мікс"}, {0.50f,0.50f,0.40f,1.00f}},
        {20, "BroadcastRider-AGC",          CfxCategory::Dynamics,    {"Ціль дБ", "Діапазон", "Швидкість", "Мікс"}, {0.50f,0.45f,0.40f,1.00f}},
        {21, "Automix64-DuganPro",          CfxCategory::Dynamics,    {"Вага", "Чутливість", "Швидкість", "Мікс"}, {0.50f,0.40f,0.50f,1.00f}},
        {22, "Transient-LowEndFocus",       CfxCategory::Dynamics,    {"Вихід", "Атака / Панч", "Розділ Гц", "Мікс"}, {0.50f,0.55f,0.45f,1.00f}},
        {23, "TruePeak-MaximizerIRC5",      CfxCategory::Dynamics,    {"Стеля", "Драйв LUFS", "Режим IRC", "Мікс"}, {0.50f,0.30f,0.50f,1.00f}},
        {24, "R128-CodecTonalAudit",        CfxCategory::Dynamics,    {"Ціль R128", "True-Peak", "Вікно", "Мікс"}, {0.50f,0.35f,0.50f,1.00f}},
        {25, "AutoAlign-MicPhase",          CfxCategory::Dynamics,    {"Вихід", "Фаза °", "Затримка", "Мікс"}, {0.50f,0.00f,0.50f,1.00f}},

        // 26..37: RX Restoration, Vocals & Modulation
        {26, "VoicePure-RXLive",            CfxCategory::RxVocalMod,  {"Вихід", "Шумодав RX", "ВЧ Відновл.", "Мікс"}, {0.50f,0.55f,0.50f,1.00f}},
        {27, "RoomDry-DeReverb",            CfxCategory::RxVocalMod,  {"Вихід", "Сухість", "Хвіст Кімнати", "Мікс"}, {0.50f,0.55f,0.45f,1.00f}},
        {28, "Plosive-RustleGuard",         CfxCategory::RxVocalMod,  {"Вихід", "Плозиви", "Шелест Петл.", "Мікс"}, {0.50f,0.65f,0.50f,1.00f}},
        {29, "DeClip-DeClickRescue",        CfxCategory::RxVocalMod,  {"Вихід", "Де-Кліп", "Де-Клік", "Мікс"}, {0.50f,0.60f,0.55f,1.00f}},
        {30, "VocalMantra-StageMix",        CfxCategory::RxVocalMod,  {"Вихід", "Компресія", "Повітря Air", "Мікс"}, {0.50f,0.45f,0.60f,1.00f}},
        {31, "PitchLive-ZeroTune",          CfxCategory::RxVocalMod,  {"Вихід", "Швидк. Tune", "Живість", "Мікс"}, {0.50f,0.50f,0.35f,1.00f}},
        {32, "Harmony-MicroShift8",         CfxCategory::RxVocalMod,  {"Вихід", "Мікрозсув", "Ширина", "Мікс"}, {0.50f,0.45f,0.55f,0.45f}},
        {33, "AlterFormant-Throat",         CfxCategory::RxVocalMod,  {"Вихід", "Тон", "Форманта", "Мікс"}, {0.50f,0.50f,0.50f,1.00f}},
        {34, "MatrixVocoder-TalkBox32",     CfxCategory::RxVocalMod,  {"Підсил.", "Форманта", "Сибілянти", "Мікс"}, {0.50f,0.50f,0.35f,1.00f}},
        {35, "AmpForge-StageRigCapture",    CfxCategory::RxVocalMod,  {"Вихід", "Гейн Підсил.", "Кабінет", "Мікс"}, {0.50f,0.55f,0.50f,1.00f}},
        {36, "Dimension-Chorus2290",        CfxCategory::RxVocalMod,  {"Вихід", "Глибина", "Швидкість", "Мікс"}, {0.50f,0.55f,0.45f,0.50f}},
        {37, "RhythmMod-Rack",              CfxCategory::RxVocalMod,  {"Вихід", "Глибина Мод.", "Резонанс", "Мікс"}, {0.50f,0.60f,0.45f,0.60f}},

        // 38..45: Space, Delays & Stereo 3D
        {38, "VintageSpace-70s80sNow",      CfxCategory::SpaceDelay,  {"Хвіст", "Демпфер ВЧ", "Затримка", "Мікс"}, {0.45f,0.60f,0.20f,0.25f}},
        {39, "CapitolChambers-TrueRoom",    CfxCategory::SpaceDelay,  {"Хвіст", "Стіни / Тон", "Дистанція", "Мікс"}, {0.45f,0.55f,0.30f,0.25f}},
        {40, "ConvIR-ZeroLat3D",            CfxCategory::SpaceDelay,  {"Розмір IR", "Тон Гц", "Кросфід", "Мікс"}, {0.45f,0.60f,0.30f,0.25f}},
        {41, "SuperCloud-ShimmerWarp",      CfxCategory::SpaceDelay,  {"Хвіст", "Шиммер", "Зворот. Зв.", "Мікс"}, {0.55f,0.60f,0.45f,0.30f}},
        {42, "EchoMaster30-Groove",         CfxCategory::SpaceDelay,  {"Час Ехо", "Повтори", "Сатурація", "Мікс"}, {0.45f,0.45f,0.25f,0.25f}},
        {43, "CrystalGrain-PitchEcho",      CfxCategory::SpaceDelay,  {"Зерно мс", "Тон +12", "Рецикл", "Мікс"}, {0.45f,0.60f,0.35f,0.25f}},
        {44, "StereoField-MonoSafe",        CfxCategory::SpaceDelay,  {"Ширина", "Стереоїз.", "Центр", "Мікс"}, {0.50f,0.55f,0.50f,1.00f}},
        {45, "SpatialSphere-AmbiX3D",       CfxCategory::SpaceDelay,  {"Азимут", "Висота", "Дистанція", "Мікс"}, {0.50f,0.50f,0.35f,1.00f}},

        // 46..50: Playable Instruments & Stinger Rack
        {46, "ChronoDrums-Studio32",        CfxCategory::Instruments, {"Прямий", "Панч", "Кімната", "Мікс"}, {0.50f,0.35f,0.30f,1.00f}},
        {47, "ChronoSampler-ECC",           CfxCategory::Instruments, {"Рівень", "Резонанс", "Фільтр Гц", "Мікс"}, {0.50f,0.25f,0.75f,1.00f}},
        {48, "ChronoKeys-GrandEPB3",        CfxCategory::Instruments, {"Рівень", "Характер", "Тремоло", "Мікс"}, {0.50f,0.45f,0.25f,1.00f}},
        {49, "PolyWave-VASynth",            CfxCategory::Instruments, {"Рівень", "Розстрій", "Фільтр Гц", "Мікс"}, {0.50f,0.30f,0.70f,1.00f}},
        {50, "ChronoEffectRack-Stinger",    CfxCategory::Instruments, {"Рівень", "Макро 1", "Стінгер", "Мікс"}, {0.50f,0.40f,0.50f,1.00f}}
    }};
    return kCat;
}

inline const CfxCapsuleDesc* find_cfx_capsule(uint16_t id) noexcept {
    if (id < 1 || id > kCfxCapsuleCount) return nullptr;
    return &cfx_catalog()[id - 1];
}

}  // namespace chrono_control
