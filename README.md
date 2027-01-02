# LanVid & CrossLink Studio Suite `v6.5.1` + ChronoOS `v2.4.1`

[![Suite Release](https://img.shields.io/badge/Suite_Release-v6.5.1-0A84FF?style=flat-square&logo=github)](https://github.com/Manul02-NDN/lanvid/releases/latest)
[![ChronoOS Server](https://img.shields.io/badge/ChronoOS-v2.4.1_PREEMPT__RT-2EA043?style=flat-square&logo=linux)](https://github.com/Manul02-NDN/ChronoOS/releases/latest)
[![App Store — LanVid Camera](https://img.shields.io/badge/App_Store-LanVid_Camera-0D96F6?style=flat-square&logo=apple&logoColor=white)](https://apps.apple.com/us/app/lanvid-camera/id6839672027)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](LICENSE)

> **English Summary:** **LanVid & CrossLink Studio Suite v6.5.1** (paired with **ChronoOS v2.4.1**) is an open-source (`MIT`) broadcast video, 256-channel `0-FP` lossless AoIP (`ULAC-256` + `CFAB2`), live DAW/DSP (`BroadcastDAW` + 50 `.cfx` plugins & `ChronoFX.clap`), `< 5 ms` Wi-Fi Stage IEM (`ChronoIEM`), and Hard-RT server stagebox ecosystem (`Linux 6.12 PREEMPT_RT`, `< 15 µs` max jitter, static `musl` daemons, Dual-Slot A/B `Ed25519` OTA). Features a **3-Step 8..256-Channel Live On-Air workflow** (`1. Швидкий Ефір` on `ChronoOS` -> `⚡ Простий Ефір` in `CrossLink Studio` -> `BroadcastDAW` or any ASIO DAW / `Fairlight Live` with Multi-Host `SPMC` & `PI-PLL` clock sync). Runs natively across Windows x64 (**from `SSE4.2` CPUs without `AVX2`** up to modern `AVX2` workstations), macOS (`arm64`), Linux (`x86_64`), Android, and iOS.

**LanVid & CrossLink Studio Suite `v6.5.1`** у зв'язці з виділеною серверною ОС **`ChronoOS v2.4.1`** — це єдиний суверенний (`100% MIT`, без `GPL/LGPL`, `JUCE`, `Steinberg SDK` чи `FFmpeg` у нативних рушіях) програмно-апаратний комплекс для телевізійного й концертного виробництва: передача відео наднизької затримки (`ULLC v12.2` / `LVSP v1`), побітово точний 256-канальний мережевий звук (`ULAC-256` + `CFAB2`), ефірна цифрова аудіостанція `BroadcastDAW` із 50 плагінами `.cfx` (`ChronoFX.clap`), персональний сценічний Wi-Fi моніторинг `ChronoIEM` (`< 5 мс`), повнодуплексний інтерком, 3-становий арбітраж `Tally` та серверний Hard-RT стейджбокс `ChronoOS` із десктопним пультом `ChronoControl`.

---

## Завантаження готових інсталяторів (`Suite v6.5.1` & `ChronoOS v2.4.1`)

| Платформа | Пряме завантаження (`Latest CDN`) | Склад пакета |
| :--- | :--- | :--- |
| **Windows x64** (`SSE4.2+` / `AVX2`) | **[`LanVid-Suite-Windows-x64-Setup.exe`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-Windows-x64-Setup.exe)** | Єдиний Zero-Config інсталятор: `BroadcastDAW v6.5.1` + `ChronoFX_Rack` + **`ChronoFX.clap` (`50/50 .cfx`)** + `chrono_fabric_agent` (`CFAB2`), `CrossLink Studio` + `crosslink_node` + драйвер `CrossLinkAsioV2.dll` (`256×256` Multi-Host `SPMC`), **`ChronoControl v2.4.1`**, `ChronoIEM Hub`, `LanVid Monitor` (`3×3` + `LanVid Cam 1..9`), `LanVid Sender`, `LanVid Intercom`, плагін `obs-lanvid.dll` для OBS Studio, правила QoS/Firewall та `lanvid-doctor` |
| **macOS** (`Apple Silicon arm64`) | **[`LanVid-Suite-macOS.pkg`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-macOS.pkg)** · **[`LanVid-Suite-macOS.dmg`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-macOS.dmg)** | Модульний інсталятор macOS: `BroadcastDAW.app` + `chronofx_rack` + **`ChronoFX.clap` (`50/50 .cfx`)** + `chrono_fabric_agent`, `CrossLink Studio.app` + системний CoreAudio HAL драйвер `CrossLinkAudio.driver` (`256×256`), `ChronoIEM Hub`, `obs-lanvid.plugin`, `LanVid Monitor` та `LanVid Intercom` |
| **Linux x86_64** (`Ubuntu / Debian / Generic`) | **[`lanvid-suite_amd64.deb`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/lanvid-suite_amd64.deb)** · **[`LanVid-Suite-Linux-x86_64.run`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-Linux-x86_64.run)** | `broadcastdaw_cli`, `chronofx_rack`, `ChronoFX.clap` (`50/50 .cfx`), `chrono_fabric_agent`, `crosslink_node` + `systemd` сервіс, `chrono_iemd`, `obs-lanvid.so`, `LanVidMonitor`, `LanVidIntercom`, RT-ліміти та правила мережі |
| **Android (Мобільні клієнти)** | **[`LanVid-Camera-latest.apk`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Camera-latest.apk)** · **[`ChronoIEM-Monitor-latest.apk`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/ChronoIEM-Monitor-latest.apk)** | Мобільна ефірна камера `LanVid Camera` (`Tally` + `Intercom` + дистанційна оптика) та персональний сценічний монітор музиканта `ChronoIEM Monitor` (`AAudio EXCLUSIVE MMAP`, `< 5 мс`) |
| **ChronoOS Server `v2.4.1`** (`Bootable Live-ISO & A/B OTA`) | **[`chrono_os_installer.iso`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_os_installer.iso)** · **[`chrono_os.ota`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_os.ota)** · **[`musl-daemons.tar.gz`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/ChronoOS-latest-linux-x86_64-musl-daemons.tar.gz)** | Завантажувальний гібридний UEFI/BIOS Live-ISO виділеного аудіосервера `ChronoOS v2.4.1` (`Linux 6.12 PREEMPT_RT`), підписана `Ed25519` капсула A/B-оновлення та набір статичних `musl`-демонів (`NEEDED == 0`) |
| **Криптографічні паспорти (`Ed25519` + `SHA-256`)** | **[`suite_release.manifest`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/suite_release.manifest)** · **[`SHA256SUMS.txt`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/SHA256SUMS.txt)** · **[`SHA256SUMS.txt.ed25519`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/SHA256SUMS.txt.ed25519)** | Підписаний `Ed25519` маніфест автооновлення `LVSMNF01` та контрольні суми всіх артефактів релізу |

---

## Швидкий запуск ефіру у 3 кроки (`8 / 16 / 32 / 64 / 128 / 256` каналів)

1. **`1. Швидкий Ефір` на сервері `ChronoOS v2.4.1` (`:8080` або `ChronoControl v2.4.1`):** оберіть джерело (фізичні сценічні входи, папку WAV-мультитреку або 64-канальний тест-генератор) і масштаб потоку (`8..256` каналів) та натисніть **«Увімкнути роздачу зі сцени»** (`C1`-безшовний кросфейд циклів, `CSPL2` імена каналів).
2. **`⚡ Простий Ефір` у `CrossLink Studio`:** одним кліком підключіться до автовиявленого сервера `ChronoOS`, оберіть фізичну звукову карту виходу ПК (наприклад, `RME Fireface UCX`, `Audient`, `WASAPI`) і стереопару повернення майстра (наприклад, `Ch 15–16`). Рушій автоматично замикає годинник по **`PI-PLL` (`±300 ppm`)** на фізичний ЦАП без дрейфу й розсипань.
3. **Зведення в `BroadcastDAW v6.5.1` або сторонній ASIO DAW (`Blackmagic Fairlight Live`, REAPER, Cubase):** у `BroadcastDAW` оберіть у верхній панелі `CrossLink (256×256)` і натисніть **`+ Доріжки з ефіру CrossLink`** (усі активні канали з назвами стемів і безпечним балансом створюються миттєво), або підключіть будь-яку кількість ASIO-хостів одночасно до `CrossLinkAsioV2.dll` (безкурсорний **Multi-Host `SPMC`** без конкуренції між DAW та матрицями маршрутизації).

---

## Архітектура екосистеми (`v6.5.1 / ChronoOS v2.4.1`)

### 1. `BroadcastDAW` + `ChronoFX Studio` (`50 / 50` плагінів `.cfx` та `ChronoFX.clap`)
- **Нативна ефірна DAW та NLE-монтаж:** прямий Win32 + Direct2D + DirectWrite (Windows) та Cocoa + CoreGraphics (macOS) інтерфейс із власним MIT-драйвером `ISovereignAsio`, роздільним вибором пристроїв входу й виходу (`Split-Duplex WASAPI / ASIO / CoreAudio`), поканальною маршрутизацією входів/виходів, динамічними інсертами й шинами, офлайн-баунсом BWF/RF64 та вимірювачем гучності `ITU-R BS.1770-4 LUFS`.
- **Hard-RT дисципліна:** `rt_alloc == 0`, нуль м'ютексів і системних викликів в аудіоколбеку, чесна цифрова тиша `-inf dB` при відсутності сигналу, повна підтримка кириличних `UTF-16` шляхів і збереження проєктів `.bdshow`.
- **Відкритий стандарт `ChronoFX (.cfx)` та міст `ChronoFX.clap` (CLAP v1.2):** 50 підписаних `Ed25519` DSP-капсул з індивідуальними інтерактивними вікнами (еквалайзери `ChronoQ-24`, `FeedbackShield-Live`, консольні лінійки `UnisonStrip`, `PassiveTube`, реставрація мовлення `VoicePure`, `RoomDry`, компресори `CompStress`, `CompOpto-2ADual`, `CompFET-76`, автомікшер `Automix64-DuganPro`, просторові ревербератори, мастеринг `TruePeak-MaximizerIRC5`, `R128-CodecTonalAudit` та сценічні інструменти `ChronoDrums`, `ChronoSampler-ECC`, `ChronoKeys`, `PolyWave`). Автоматично працюють у `BroadcastDAW`, автономному реку `ChronoFX_Rack`, **OBS Studio** (`obs-lanvid`), **REAPER / Bitwig / Studio One** (`ChronoFX.clap`) та на сервері **`ChronoOS`** (`0` семплів затримки).

### 2. `CrossLink Studio` (`ULAC-256` + `CFAB2`)
- **Побітово точний `0-FP` 256×256 AoIP-маршрутизатор:** базується на детермінованому цілочисельному кодеку [`ulac256`](https://github.com/Manul02-NDN/ulac256) (`15/15` об'єктів із `0` інструкцій рухомої коми, `48 / 96 кГц`, `RAID-6 / Cauchy FEC` без втрати пакетів, `Q24 Polyphase ASRC` `110+ dB THD+N`).
- **Системні віртуальні драйвери та розподілена LAN-фабрика `CFAB2`:** 256-канальний віртуальний ASIO-драйвер `CrossLinkAsioV2.dll` (Windows) і CoreAudio HAL `CrossLinkAudio.driver` (macOS), автовиявлення аудіовузлів у мережі (`chrono_fabric_agent`), матриця комутації `256×256` із захистом від зворотних петель (`LoopGuard`), синхронізація сценічних преампів і назв доріжок `CSPL2` (`HMAC-SHA256-64`) та мережевий міст `LAN MIDI2 (:50215)`.

### 3. Виділений аудіосервер `ChronoOS v2.4.1` та десктопний пульт `ChronoControl`
- **Immutable Diskless RAM-OS (`Linux 6.12 LTS PREEMPT_RT`):** 6 повністю статичних `musl`-демонів (`NEEDED == 0`), ізоляція аудіоядер `CPU 4–9` із підтвердженим піковим джитером пробудження **`< 15.0 мкс`** (`3.4–8.7 мкс` під повним 256-канальним навантаженням), апаратний захист `FTZ + DAZ` (`MXCSR`) від субнормальних просідань IIR-фільтрів та утримання `/dev/cpu_dma_latency = 0`.
- **Сценічний DSP та запис:** 64-канальний сценічний рек на 50 плагінів `.cfx` (`0` семплів затримки), матриця `512×512`, 16 стереошин `ChronoIEM`, 260-канальний чорний ящик `RF64 Poly-WAV` із `Pre-Roll` у RAM та `Virtual Soundcheck` із `C1`-неперервним кросфейдом циклів.
- **Подвійне керування та Dual-Slot A/B OTA:** вбудована українська вебконсоль `:8080` (`0` зовнішніх CDN, `WebAssembly` PFL-прослуховування, RBAC-ролі, `ON AIR` блокування) + нативний Win32/Direct2D десктопний пульт **`ChronoControl.exe`**, а також атомарні A/B NVMe оновлення `chrono_os_v2.4.1.ota` з перевіркою підпису `Ed25519`.

### 4. Персональний моніторинг музикантів `ChronoIEM` (`CMON2`)
- **Наднизька затримка `< 5 мс` по стандартному Wi-Fi 6:** `0.50 мс` аудіофрейми (`24` семпли @ `48 кГц`) із вбудованим `Twin-Tail` відновленням втрачених пакетів, `Quasi-TDMA` рознесенням для 16 музикантів одночасно та серверним `0-smp` DSP на кожній шині (EQ, компресор, реверберація кімнати, стереоширина, лімітер захисту слуху).
- **Миттєве підключення по QR / PIN:** десктопний хаб [`ChronoIEM_Hub`](https://github.com/Manul02-NDN/ChronoIEM), серверний демон `chrono_iemd` та мобільний пульт `ChronoIEM Monitor` (Android / iOS).

### 5. Відеотракт `ULLC v12.2` (`0-FP` нормативне ядро) та `LVSP v1`
- **Детерміноване відеоядро [`ullc-codec`](https://github.com/Manul02-NDN/ullc-codec) (`v12.2`):** `7/7` нормативних об'єктів із `0 FP` (побітова ідентичність `x86_64 == ARM64`), `rANS` + `GF(256) EW-RLC` FEC та Zero-Copy `D3D11 / Vulkan / Metal` конвеєр.
- **Повний набір відеопрограм:** 9-камерний передавач [`LanVid Sender`](https://github.com/Manul02-NDN/LanVid-Sender) (фізичні UVC/HDMI карти захоплення та екран), 9-камерний мультив'юер [`LanVid Monitor`](https://github.com/Manul02-NDN/LanVid-Monitor) із віртуальними DirectShow-камерами `LanVid Cam 1..9`, повнодуплексний [`LanVid Intercom`](https://github.com/Manul02-NDN/LanVid-Intercom) (`Пульт режисера` + `Белтпак`), плагін [`obs-lanvid`](https://github.com/Manul02-NDN/obs-lanvid) для OBS Studio (відеоджерела, 256-ch аудіоміст, 4-слотовий візуальний редактор `.cfx`, `ChronoAV Lip-Sync`, арбітраж 3-станового `Tally`) та мобільна камера **`LanVid Camera`** (Android / iOS).

---

## Апаратна сумісність та збірка з вихідного коду

Усі бінарні компоненти комплексу на `x86_64` зібрані з базовим профілем **`SSE4.2`** та динамічним runtime-диспетчером **`CPUID + XGETBV`** для `AVX2`-ядер — комплекс однаково стабільно працює як на бюджетних ефірних ноутбуках без `AVX2` (наприклад, `Intel Pentium / Celeron Haswell+`), так і на багатоядерних студійних робочих станціях `AMD Ryzen / Intel Core / Xeon` та `Apple Silicon (M1–M4)`.

```powershell
# Збірка SDK, тестів та нативного пульта ChronoControl (Windows x64 / MSVC + Ninja)
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DLANVID_SDK_COMPONENTS=ALL
cmake --build build-win64 --config Release --parallel
ctest --test-dir build-win64 --output-on-failure

# Атомарне пакування єдиного інсталятора LanVid-Suite-v6.5.1-Windows-x64-Setup.exe
powershell -NoProfile -ExecutionPolicy Bypass -File installer\windows\stage_and_build_suite.ps1 -AppVersion 6.5.1
```

```bash
# Збірка на macOS (arm64) або Linux (x86_64)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DLANVID_SDK_COMPONENTS=ALL
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

## Пов'язані репозиторії екосистеми
- **[`Manul02-NDN/ChronoOS`](https://github.com/Manul02-NDN/ChronoOS)** — серверна Hard-RT ОС `ChronoOS v2.4.1` (`Linux 6.12 PREEMPT_RT`, Live-ISO та A/B `Ed25519` OTA).
- **[`Manul02-NDN/BroadcastDAW`](https://github.com/Manul02-NDN/BroadcastDAW)** — ефірна DAW, `ChronoFX_Rack`, `ChronoFX.clap` (`50/50 .cfx`) та `chrono_fabric_agent` (`CFAB2`).
- **[`Manul02-NDN/CrossLink`](https://github.com/Manul02-NDN/CrossLink)** — студійний 256×256 AoIP-маршрутизатор та віртуальні драйвери ASIO / CoreAudio HAL.
- **[`Manul02-NDN/ulac256`](https://github.com/Manul02-NDN/ulac256)** — нормативний `0-FP` 256-канальний аудіокодек `ULAC-256`, `RAID-6 FEC` та `Q24 Polyphase ASRC`.
- **[`Manul02-NDN/ChronoIEM`](https://github.com/Manul02-NDN/ChronoIEM)** — персональний сценічний Wi-Fi моніторинг музикантів `< 5 мс` (`CMON2`).
- **[`Manul02-NDN/ullc-codec`](https://github.com/Manul02-NDN/ullc-codec)** — нормативний `0-FP` відеокодек наднизької затримки `ULLC v12.2`.
- **[`Manul02-NDN/obs-lanvid`](https://github.com/Manul02-NDN/obs-lanvid)** · **[`LanVid-Sender`](https://github.com/Manul02-NDN/LanVid-Sender)** · **[`LanVid-Monitor`](https://github.com/Manul02-NDN/LanVid-Monitor)** · **[`LanVid-Intercom`](https://github.com/Manul02-NDN/LanVid-Intercom)** — інтеграція з OBS Studio, багатокамерний передавач, 9-камерний мультив'юер і студійний інтерком.

## Ліцензія
Вихідний код поширюється за відкритою ліцензією **[MIT License](LICENSE)**.
