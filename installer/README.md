# LanVid Suite — Єдиний кросплатформний інсталятор (macOS / Windows / Linux)

Один інсталятор, який об'єднує всі застосунки, плагіни та SDK екосистеми **LanVid** з підтримкою **автоматичного** (все разом в 1 клік) і **ручного** (вибір окремих компонентів) встановлення.

## Склад LanVid Suite

| Компонент | Призначення | macOS | Windows | Linux |
|---|---|---|---|---|
| **LanVid Monitor** | Нативний студійний відеомонітор + CLI | `/Applications/LanVid Monitor.app` | `LanVidMonitor.exe` | `$PREFIX/bin/LanVidMonitor` |
| **LanVid Intercom** | Повнодуплексний інтерком зі спектральним шумозаглушенням + CLI | `/Applications/LanVid Intercom.app` | `LanVidIntercom.exe` | `$PREFIX/bin/LanVidIntercom` |
| **OBS Plugin (`obs-lanvid`)** | Джерело, Control Center, Live Dock і Tally/Intercom | `/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin` | `lanvid_obs_ui_preview.exe` | `~/.config/obs-studio/plugins/obs-lanvid` |
| **LanVid Video SDK** | C/C++20, CMake (`LanVidSDK`), pkg-config, Python `lanvid_sdk`, XCFramework (macOS) | `/usr/local/LanVidSDK` | `{app}\SDK` + `LANVID_SDK_DIR` | `$PREFIX/LanVidSDK` |
| **LanVid Camera (Mobile)** | Android APK (опційно) + посилання на iOS App Store | `~/Downloads/LanVid-Camera/*.apk` | `{app}\Mobile\*.apk` | `~/Downloads/LanVid-Camera/*.apk` |

- **iOS LanVid Camera:** [App Store](https://apps.apple.com/us/app/lanvid-camera/id6839672027) / TestFlight (`com.manul02.lanvid.camera`)

---

## Як встановити

### macOS (`LanVid-Suite-v3.1.0-macOS-arm64.dmg` / `.pkg`)
- **Графічний режим (.pkg):** відкрийте `.pkg` → **Install** (автоматично встановить усе) або **Customize / Налаштувати** (ручний вибір галочками).
- **Інтерактивний лаунчер у DMG:** подвійний клік на `Install_LanVid_Suite.command` → оберіть `1` (автоматично все), `2` (ручний чекліст у Терміналі), `3` (графічний `.pkg`) або `4` (видалити).
- **Автоматично з CLI:**
  ```bash
  sudo installer -pkg LanVid-Suite-v3.1.0-macOS-arm64.pkg -target /
  ```
- **Видалення:** `sudo /usr/local/bin/lanvid-suite-uninstall` або `Uninstall_LanVid_Suite.command`.

### Windows (`LanVid-Suite-v3.1.0-Windows-x64-Setup.exe`)
- **Графічний майстер:** запустіть `.exe` → оберіть тип встановлення:
  - **Automatic Full Install** — усі 5 компонентів одразу;
  - **Studio Desktop** — Monitor + Intercom + OBS Control Center;
  - **Manual Component Selection** — ручні галочки для кожного компонента.
- **Тихе CLI-встановлення:**
  ```powershell
  .\LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /TYPE=auto
  .\LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /COMPONENTS="monitor,intercom,obs"
  ```

### Linux (`LanVid-Suite-v3.1.0-Linux-x86_64.run`)
```bash
chmod +x LanVid-Suite-v3.1.0-Linux-x86_64.run

# Інтерактивне меню (Автоматично / Ручний вибір / Видалити):
./LanVid-Suite-v3.1.0-Linux-x86_64.run

# Автоматично все:
./LanVid-Suite-v3.1.0-Linux-x86_64.run --auto

# Ручний вибір через CLI:
./LanVid-Suite-v3.1.0-Linux-x86_64.run --components=monitor,intercom,obs,sdk

# Видалення:
./LanVid-Suite-v3.1.0-Linux-x86_64.run --uninstall
```
