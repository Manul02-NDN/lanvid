# LanVid & CrossLink Studio Suite — Єдиний Zero-Config інсталятор (macOS / Windows / Linux)

Один кросплатформений інсталятор, який **автоматично встановлює всі програми, плагіни, драйвери та SDK екосистем LanVid і CrossLink, перевіряє й довстановлює системні залежності, налаштовує мережу/брандмауер/UDP-буфери ядра** та запускає фінальну перевірку **`lanvid-doctor`**, щоб усе працювало одразу після встановлення без зайвих ручних дій.

---

## Швидке встановлення в 1 команду (Online Zero-Config)

**macOS / Linux:**
```bash
curl -fsSL https://raw.githubusercontent.com/Manul02-NDN/lanvid/main/installer/install.sh | bash
```

**Windows (PowerShell):**
```powershell
irm https://raw.githubusercontent.com/Manul02-NDN/lanvid/main/installer/install.ps1 | iex
```

---

## Склад LanVid & CrossLink Studio Suite (9 компонентів — разом або вибірково)

| # | Компонент | Призначення | macOS | Windows | Linux |
|---|---|---|---|---|---|
| 1 | **LanVid Monitor** | Нативний студійний відеомонітор (3×3 9 камер + Virtual Camera) + CLI | `/Applications/LanVid Monitor.app` | `LanVidMonitor.exe` + `LanVidVirtualCam.dll` | `$PREFIX/bin/LanVidMonitor` |
| 2 | **LanVid Sender** | Захват до 9 фізичних камер (USB/HDMI/SDI) та передача по LanVid (ULLC-HE / LVSP) + CLI | `/Applications/LanVid Sender.app` | `LanVidSender.exe` | `$PREFIX/bin/LanVidSender` |
| 3 | **LanVid Intercom** | Повнодуплексний інтерком зі спектральним шумозаглушенням + CLI | `/Applications/LanVid Intercom.app` | `LanVidIntercom.exe` | `$PREFIX/bin/LanVidIntercom` |
| 4 | **OBS Studio Plugin (`obs-lanvid`)** | Multi-Cam Source, Control Center, Live Dock, Dedicated Filter, Tally/Intercom | `/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin` | `%ProgramData%\obs-studio\plugins\obs-lanvid\bin\64bit\obs-lanvid.dll` + `lanvid_obs_ui_preview.exe` | Native & Flatpak OBS `obs-lanvid.so` + Control Center |
| 5 | **CrossLink Controller** | 64-канальний AoIP (`CLAP v1`), MIDI 2.0, Personal Monitor Bus, Grid L2 256ch | `/Applications/CrossLink Controller.app` | `CrossLinkController.exe` | `$PREFIX/bin/CrossLinkController` |
| 6 | **CrossLink Virtual 64ch Driver** | Віртуальний 64 In / 64 Out аудіодрайвер для всіх DAW | `/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver` *(auto `coreaudiod` restart)* | `CrossLinkASIO.dll` *(auto `regsvr32` ASIO)* | `crosslink-audio-bridge` *(PipeWire/JACK + systemd user unit)* |
| 7 | **LanVid + CrossLink SDKs** | C/C++20, CMake (`LanVidSDK` + `CrossLinkSDK`), pkg-config, Python, XCFrameworks | `/usr/local/LanVidSDK` & `/usr/local/CrossLinkSDK` | `{app}\SDK` + `LANVID_SDK_DIR` / `CROSSLINK_SDK_DIR` | `$PREFIX/LanVidSDK` & `$PREFIX/CrossLinkSDK` |
| 8 | **LanVid Camera (Mobile)** | Android APK + посилання на iOS App Store | `~/Downloads/LanVid-Camera/*.apk` | `{app}\Mobile\*.apk` | `~/Downloads/LanVid-Camera/*.apk` |
| 9 | **Zero-Config OS + `lanvid-doctor`** | Залежності, Firewall, UDP 16 МБ `sysctl`, `PATH`, перевірка й авторемонт | `lanvid-doctor` + `com.lanvid.sysctl.plist` | `vc_redist.x64`, Firewall, `lanvid-doctor.ps1` | `apt/dnf/pacman`, `sysctl`, RT audio, `ufw/firewalld`, Avahi, `lanvid-doctor` |

- **iOS LanVid Camera:** [App Store](https://apps.apple.com/us/app/lanvid-camera/id6839672027) (`com.manul02.lanvid.camera`)

---

## Що інсталятор налаштовує автоматично (Zero-Config)

1. **Залежності ОС:**
   - **Windows:** автоматично перевіряє й тихо встановлює **Microsoft Visual C++ 2015–2022 x64 Redistributable** (за потреби), встановлює справжню **`obs-lanvid.dll`** у глобальний каталог OBS і видаляє старі дублікати.
   - **macOS:** знімає `com.apple.quarantine` з усіх програм/плагінів/драйверів, очищає дублікати `obs-lanvid.plugin`, активує **CrossLink Virtual 64ch** у `coreaudiod` без перезавантаження, а в інтерактивному лаунчері перевіряє наявність OBS.app та запущені додатки.
   - **Linux:** автоматично визначає дистрибутив (`apt` / `dnf` / `pacman` / `zypper`), довстановлює відсутні runtime-бібліотеки (Qt6, PipeWire/ALSA, Avahi, OpenGL), підтримує одночасно Native та Flatpak OBS і запускає `avahi-daemon`.
2. **Мережа та 4K без дропів:**
   - **macOS / Linux:** піднімає UDP-буфери ядра до **16 МБ** (`kern.ipc.maxsockbuf` / `net.inet.udp.recvspace` + `LaunchDaemon` на macOS; `/etc/sysctl.d/99-lanvid.conf` на Linux) і вмикає RT-пріоритети аудіо (`/etc/security/limits.d/99-lanvid-audio.conf`).
   - **Усі 3 ОС:** автоматично відкриває правила брандмауера (**macOS Application Firewall**, **Windows Defender Firewall**, **UFW / firewalld**) для всіх програм і UDP-портів `5000, 5004–5024, 5099, 5353`.
3. **Автоматична перевірка й авторемонт (`lanvid-doctor`):**
   - Одразу після встановлення перевіряє бібліотеки, OBS-плагін, 64ch аудіодрайвер, UDP-буфери, брандмауер, профіль мережі (Private vs Public), конфлікти портів і запускає **живий UDP loopback-тест відео + стереоаудіо + discovery + CrossLink SDK**.
   - У будь-який момент можна запустити:
     ```bash
     lanvid-doctor            # повна діагностика
     sudo lanvid-doctor --fix # автоматично полагодити попередження (на Windows: lanvid-doctor -Fix)
     ```

---

## Офлайн-встановлення

### macOS (`LanVid-Suite-v3.1.0-macOS-arm64.dmg` / `.pkg`)
- **Графічний `.pkg`:** відкрийте `.pkg` → **Install** (усе автоматично) або **Customize** (вибір компонентів).
- **Розумний лаунчер у DMG:** подвійний клік на `Install_LanVid_Suite.command` → автоперевірка OBS/процесів, режим 1 (все), 2 (чекліст), 3 (графічний `.pkg`), 4/5 (`lanvid-doctor`), 6 (видалення).
- **CLI:** `sudo installer -pkg LanVid-Suite-v3.1.0-macOS-arm64.pkg -target / && lanvid-doctor`
- **Видалення:** `sudo lanvid-suite-uninstall`

### Windows (`LanVid-Suite-v3.1.0-Windows-x64-Setup.exe`)
- **Графічний майстер:** вибір профілю (**Automatic Full Studio** / **Video Studio** / **Audio Studio** / **Manual Selection**), авто-установка VC++ Runtime, ASIO-драйвера, OBS-плагіна, правил Firewall та фінальний запуск **LanVid Doctor**.
- **Тихе CLI-встановлення:**
  ```powershell
  .\LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /TYPE=auto
  .\LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /COMPONENTS="monitor,intercom,obs,crosslink,crosslink_asio,sysconfig"
  ```

### Linux (`LanVid-Suite-v3.1.0-Linux-x86_64.run`)
```bash
chmod +x LanVid-Suite-v3.1.0-Linux-x86_64.run
./LanVid-Suite-v3.1.0-Linux-x86_64.run --auto
./LanVid-Suite-v3.1.0-Linux-x86_64.run --components=monitor,intercom,obs,crosslink,driver,sdk,sysconfig
./LanVid-Suite-v3.1.0-Linux-x86_64.run --uninstall
```
