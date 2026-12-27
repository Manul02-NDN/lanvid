# LanVid Video SDK (`v3.1.0`) & CrossLink Audio SDK (`v1.0.0`)

[![CI Build & Test](https://github.com/Manul02-NDN/lanvid/actions/workflows/ci.yml/badge.svg)](https://github.com/Manul02-NDN/lanvid/actions/workflows/ci.yml)
[![Release Artifacts](https://github.com/Manul02-NDN/lanvid/actions/workflows/release.yml/badge.svg)](https://github.com/Manul02-NDN/lanvid/releases)
[![App Store — LanVid Camera](https://img.shields.io/badge/App%20Store-LanVid%20Camera-0D96F6?logo=apple&logoColor=white)](https://apps.apple.com/us/app/lanvid-camera/id6839672027)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

**Two cleanly separated, zero-cross-dependency ultra-low-latency LAN streaming protocols + `LanVid Camera` mobile app (iOS & Android):**

| Protocol / SDK | Version | Target Library / CMake Package | Capabilities |
|---|---:|---|---|
| **LanVid** *(Video Protocol)* | `v3.1.0` | `liblanvid_core` / `LanVidSDK::Video` | Ultra-low-latency LAN Video (`LVC DCT` AVX2/NEON, HW `H.264`/`H.265`, XOR FEC, AIMD/PLI), **2-channel stereo audio** (48 kHz PCM16/F32), Multi-Cam (16 slots), `VideoPlayoutBuffer`, ISO Recorder, Virtual Camera `VideoBus`, Tally & Duplex Intercom. Sender / Receiver / Discovery: `lv_*` C ABI, `lanvid::`, `LanVidKit`, `lanvid_sdk.py`, `com.lanvid.sdk`; Multi-Cam, ISO, VideoBus, Tally & Intercom: `lv_*` C ABI only |
| **CrossLink** *(Audio Protocol)* | `v1.0.0` | `libcrosslink_core` / `CrossLinkSDK::Audio` | 64-channel phase-coherent studio AoIP (48/96 kHz, `MasterClock`, XOR FEC + NACK, 1+1 Wi-Fi redundancy, Dual-NIC failover), Full-Duplex 64×64 DAW SHM Bus (`CrossLinkAudioBus_v1`), `ChannelPatchbay`, `MultiDeviceAudioMatrix`, MIDI 2.0 over IP, `ControlSync`, Personal Monitor Bus, Layer-2 Grid DSP (`cl_*` C ABI, `crosslink::`, `CrossLinkKit`, `crosslink_sdk.py`, `com.crosslink.sdk`) |

Both libraries use isolated internal namespaces (`lv_sys` vs `cl_sys`), hidden symbol visibility (only `lv_*` or `cl_*` exported), and separate OS frameworks (zero CoreAudio/CoreMIDI in `LanVid`; zero VideoToolbox/D3D11/FFmpeg in `CrossLink`), so you can install and link **either protocol standalone or both together in the same process** with zero symbol collisions.

---

## Unified Studio Suite Installers (`suite-v5.2.0`)

| Platform | Direct Download | Included Stack |
|---|---|---|
| **Windows (x64)** | **[`LanVid-Suite-v5.2.0-Windows-x64-Setup.exe`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/LanVid-Suite-v5.2.0-Windows-x64-Setup.exe)** | `BroadcastDAW v6.5.0` + `ChronoFX_Rack.exe` + **`ChronoFX.clap` (`50/50 .cfx` in `Common Files\CLAP` & `PlugIns_CFX`)** + **`chrono_fabric_agent.exe` (`CFAB2`)** + **`ChronoIEM Hub v2.3.0`**, `CrossLink v1.6.1` (`CrossLinkStudio.exe` + `crosslink_node.exe` + `CrossLinkAsioV2.dll` 256×256), `obs-lanvid.dll v2.5.0` (4-slot `.cfx` filter), Monitor 3×3 + VirtualCam 1..9, Sender, Intercom |
| **macOS (arm64)** | **[`LanVid-Suite-v5.2.0-macOS.pkg`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/LanVid-Suite-v5.2.0-macOS.pkg)** / **[`.dmg`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/LanVid-Suite-v5.2.0-macOS.dmg)** | Modular `.pkg` (`Standard` / `Customize`): `BroadcastDAW.app v6.5.0` + `chronofx_rack` + **`ChronoFX.clap` (`/Library/Audio/Plug-Ins/CLAP` & `PlugIns_CFX`, `50/50 .cfx`)** + **`chrono_fabric_agent` (`CFAB2`)** + **`ChronoIEM Hub v2.3.0`**, `CrossLink v1.6.1` + `CrossLinkAudio.driver` (256×256 CoreAudio HAL), `obs-lanvid.plugin v2.5.0`, Monitor & Intercom |
| **Linux (x86_64)** | **[`lanvid-suite_5.2.0_amd64.deb`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/lanvid-suite_5.2.0_amd64.deb)** / **[`.run`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/LanVid-Suite-v5.2.0-Linux-x86_64.run)** | `broadcastdaw_cli v6.5.0` + `chronofx_rack` + **`ChronoFX.clap` (`/usr/lib/clap` & `PlugIns_CFX`, `50/50 .cfx`)** + **`chrono_fabric_agent` (`CFAB2`)** + **`chrono_iemd v2.3.0`**, `CrossLink v1.6.1` (`crosslink_node` + `crosslink-virtual-sink` + `systemd`), `obs-lanvid.so v2.5.0`, Monitor & Intercom, RT limits & firewall |
| **Android & Checksums** | **[`ChronoIEM-Monitor-v2.3.0.apk`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/ChronoIEM-Monitor-v2.3.0.apk)** · **[`LanVid-Camera-v5.2.0-android.apk`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/LanVid-Camera-v5.2.0-android.apk)** · **[`suite_release.manifest`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/suite_release.manifest)** · **[`SHA256SUMS.txt`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v5.2.0/SHA256SUMS.txt)** | `< 5 ms` Wi-Fi Stage IEM Monitor (`CMON2`, 16 stereo buses) + Mobile Camera Sender + Ed25519-signed auto-update manifest (`LVSMNF01`) + unified SHA-256 |

### Open Real-Time Plugin Standard: `ChronoFX v1.1 (.cfx)` & `ChronoFX.clap` (50 / 50 Signed Catalog + Visual Studio UI)
`BroadcastDAW v6.5.0`, `ChronoFX Studio Rack v1.0`, `ChronoFX.clap` (CLAP v1.2 universal multi-plugin bridge), and `obs-lanvid v2.5.0` ship with the complete **50-plugin MIT-licensed `ChronoFX v1.1 (.cfx)`** suite and **50 / 50 specialized interactive visual plugin windows** (total `~1.72 MiB`, Ed25519-signed Merkle capsules, `0` RT heap allocations, `Split-Tandem` 0-sample Stage vs HQ Mastering profiles, microsecond watchdog, live on-screen playable instruments), paired with **`chrono_fabric_agent` (`CFAB2`)** LAN Audio Device Fabric and **`ChronoOS v2.3.0`**:
- **EQ, Console & Restoration (`#01..#14`):** `ChronoQ-24`, `FeedbackShield-Live`, `UnisonStrip-British73-SSL`, `PassiveTube-MasteringEQ`, `Sculptor-ResonanceGuard`, `APIVision-PunchStrip`, `AutoMatch-TonalRadarEQ`, `VoicePure-RXLive`, `RoomDry-DeReverb`, `StageGate-DeBleed`, `SplitEsser-BreathControl`, `HumMatrix-5060`, `Plosive-RustleGuard`, `DeClip-DeClickRescue`.
- **Dynamics, Broadcast & Vocal (`#15..#27`):** `CompStress-VCAPro`, `CompOpto-2ADual`, `CompFET-76RevSuite`, `VariMu-TubeMaster670`, `Multiband-OTTImpact6`, `BroadcastRider-AGC`, `Automix64-DuganPro`, `Transient-LowEndFocus`, `VocalMantra-StageMix`, `PitchLive-ZeroTune`, `Harmony-MicroShift8`, `AlterFormant-Throat`, `MatrixVocoder-TalkBox32`.
- **Spatial Acoustics, Analog & Guitar (`#28..#39`):** `VintageSpace-70s80sNow`, `CapitolChambers-TrueRoom`, `ConvIR-ZeroLat3D`, `SuperCloud-ShimmerWarp`, `EchoMaster30-Groove`, `CrystalGrain-PitchEcho`, `TapeMaster-OxideStuder`, `Decapitate5-CultureTube`, `SubHarmonic-BassForge`, `AmpForge-StageRigCapture`, `Dimension-Chorus2290`, `RhythmMod-Rack`.
- **Mastering, Audit & Virtual Instruments (`#40..#50`):** `TruePeak-MaximizerIRC5`, `MasterOzone-StabilizerSuite`, `StereoField-MonoSafe`, `SpatialSphere-AmbiX3D`, `R128-CodecTonalAudit`, `AutoAlign-MicPhase`, `ChronoDrums-Studio32`, `ChronoSampler-ECC`, `ChronoKeys-GrandEPB3`, `PolyWave-VASynth`, `ChronoEffectRack-Stinger`.

---

## Selectable SDK Installation (All / Video Only / Audio Only)

### Interactive Installer (macOS / Linux / Windows)
```bash
# macOS / Linux (interactive menu: 1=All, 2=LanVid Video only, 3=CrossLink Audio only)
./scripts/install_sdk.sh
# Or non-interactive CLI:
./scripts/install_sdk.sh --mode all   --prefix /usr/local
./scripts/install_sdk.sh --mode video --prefix /usr/local
./scripts/install_sdk.sh --mode audio --prefix /usr/local
```
```powershell
# Windows PowerShell (interactive menu or CLI)
.\scripts\install_sdk.ps1
.\scripts\install_sdk.ps1 -Mode video -Prefix C:\LanVidSDK
.\scripts\install_sdk.ps1 -Mode audio -Prefix C:\CrossLinkSDK
```

### CMake Component Flag (`LANVID_SDK_COMPONENTS`)
```bash
# Build & test BOTH protocols (default)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DLANVID_SDK_COMPONENTS=ALL
cmake --build build --parallel
./build/lanvid_tests
./build/crosslink_tests

# Build ONLY LanVid Video + 2ch Stereo SDK
cmake -S . -B build-video -G Ninja -DCMAKE_BUILD_TYPE=Release -DLANVID_SDK_COMPONENTS=VIDEO
cmake --build build-video --parallel && ./build-video/lanvid_tests

# Build ONLY CrossLink Audio / MIDI / Grid SDK
cmake -S . -B build-audio -G Ninja -DCMAKE_BUILD_TYPE=Release -DLANVID_SDK_COMPONENTS=AUDIO
cmake --build build-audio --parallel && ./build-audio/crosslink_tests
```

### Cross-Platform SDK Packager & External Client Verification
```bash
python3 sdk/build_sdk.py --protocol all   --verify-client
python3 sdk/build_sdk.py --protocol video --verify-client
python3 sdk/build_sdk.py --protocol audio --verify-client
```

### macOS Selectable Universal `.pkg` / `.dmg` Installer
```bash
./sdk/apple/build_macos_pkg.sh
# Produces dist/apple/LanVidCrossLinkSDK-v3.1.0-macOS.pkg & .dmg
# macOS Installer Customize screen lets users check LanVid Video, CrossLink Audio, or both!
```

---

## Repository Structure

```text
lanvid/
├── CMakeLists.txt           # Selectable build: ALL / VIDEO (LanVid v3.1.0) / AUDIO (CrossLink v1.0.0)
├── scripts/                 # Selectable interactive installers (install_sdk.sh, install_sdk.ps1)
├── src/
│   ├── common/              # Protocol-neutral primitives (clock, CRC32C, CPU SIMD, RT threads, UDP sockets, NICs)
│   ├── lanvid/              # Pure Video + 2ch Stereo Audio core (codec, net, audio, video, platform, sources, core)
│   └── crosslink/           # Pure 64ch AoIP + MIDI 2.0 + Monitor + Grid core (net, audio, midi, grid, core)
├── sdk/
│   ├── include/lanvid/      # LanVid Video C ABI headers (v3.1.0)
│   ├── include/crosslink/   # CrossLink Audio C ABI headers (v1.0.0)
│   ├── cpp/                 # Header-only C++17/20 RAII wrappers (lanvid.hpp, crosslink.hpp)
│   ├── python/              # Zero-dependency ctypes/NumPy wrappers (lanvid_sdk.py, crosslink_sdk.py)
│   ├── apple/               # SwiftPM (LanVidKit + CrossLinkKit), XCFramework & macOS .pkg builders
│   ├── android/             # Split Android Gradle AAR modules (:lanvid-sdk + :crosslink-sdk)
│   └── examples/            # cpp_video_client, cpp_audio_client, cpp_combined_client (shared + static)
├── tests/
│   ├── lanvid/              # lanvid_tests (DCT/AVX2/NEON, H.264/H.265, FEC, stereo audio, Multi-Cam, Tally/Intercom)
│   └── crosslink/           # crosslink_tests (64ch AoIP, MasterClock, SHM Bus, MIDI2, Monitor, L2 Grid, C ABI)
├── mobile/ios_camera/       # LanVid Camera for iOS (built with LANVID_SDK_COMPONENTS=VIDEO)
├── android/                 # LanVid Camera for Android (built with LANVID_SDK_COMPONENTS=VIDEO)
└── docs/                    # PROTOCOL_LANVID.md, PROTOCOL_CROSSLINK.md, App Store pages
```

---

## Documentation
- **SDK Integration Guide (C++, Swift, Kotlin, Python, Installers):** [sdk/README.md](sdk/README.md)
- **LanVid Video Wire Protocol (LVSP v1 & LVC):** [docs/PROTOCOL_LANVID.md](docs/PROTOCOL_LANVID.md)
- **CrossLink Audio Wire Protocol (CLAP v1):** [docs/PROTOCOL_CROSSLINK.md](docs/PROTOCOL_CROSSLINK.md)
- **LanVid Camera App Store setup:** [mobile/ios_camera/APPSTORE_SETUP.md](mobile/ios_camera/APPSTORE_SETUP.md)

## License
Licensed under the [MIT License](LICENSE). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
