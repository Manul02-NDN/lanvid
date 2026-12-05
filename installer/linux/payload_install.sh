#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite — Zero-Config Linux Installer
# Features:
#   - Automatic Full Install OR Manual 8-component checklist
#   - Auto-detects distro (apt / dnf / pacman / zypper) & installs missing runtime deps
#   - Fixes SUDO_USER real-home paths (OBS native + Flatpak, desktop icons, APK, systemd user unit)
#   - Configures 16 MB UDP kernel buffers (/etc/sysctl.d/99-lanvid.conf), RT audio limits,
#     ufw/firewalld UDP rules, Avahi mDNS, ldconfig, PATH, self-contained uninstaller & lanvid-doctor.
#
# Usage:
#   ./install.sh                                           # Interactive menu
#   ./install.sh --auto [--prefix DIR] [--no-deps]         # Install ALL + zero-config
#   ./install.sh --manual [--prefix DIR]                   # Interactive checklist
#   ./install.sh --components=monitor,intercom,obs,crosslink,driver,sdk,android,sysconfig
#   ./install.sh --uninstall [--prefix DIR]

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VERSION="$(cat "$HERE/VERSION" 2>/dev/null || echo "3.1.0")"

MODE=""
PREFIX=""
COMPONENTS_CSV=""
INSTALL_DEPS=1
APPLY_SYSCONFIG=1

while [ $# -gt 0 ]; do
  case "$1" in
    --auto) MODE="auto"; shift ;;
    --manual|--custom) MODE="manual"; shift ;;
    --uninstall) MODE="uninstall"; shift ;;
    --no-deps) INSTALL_DEPS=0; shift ;;
    --no-sysconfig) APPLY_SYSCONFIG=0; shift ;;
    --prefix) PREFIX="${2:-}"; shift 2 ;;
    --prefix=*) PREFIX="${1#*=}"; shift ;;
    --components) MODE="components"; COMPONENTS_CSV="${2:-}"; shift 2 ;;
    --components=*) MODE="components"; COMPONENTS_CSV="${1#*=}"; shift ;;
    -h|--help)
      sed -n '2,15p' "$0"
      exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; exit 2 ;;
  esac
done

# Resolve real desktop user even when executed via sudo
REAL_USER="${SUDO_USER:-$(id -un)}"
REAL_HOME="$(getent passwd "$REAL_USER" 2>/dev/null | cut -d: -f6 || echo "$HOME")"
REAL_GROUP="$(id -gn "$REAL_USER" 2>/dev/null || echo "$REAL_USER")"

if [ -z "$PREFIX" ]; then
  if [ "$(id -u)" -eq 0 ]; then
    PREFIX="/usr/local"
  else
    PREFIX="$REAL_HOME/.local"
  fi
fi

run_priv() {
  if [ "$(id -u)" -eq 0 ]; then
    "$@"
  elif command -v sudo >/dev/null 2>&1; then
    sudo "$@"
  else
    echo "[WARN] No root/sudo privileges for: $*" >&2
    return 1
  fi
}

chown_real() {
  if [ "$(id -u)" -eq 0 ] && [ "$REAL_USER" != "root" ]; then
    chown -R "$REAL_USER:$REAL_GROUP" "$@" 2>/dev/null || true
  fi
}

do_uninstall() {
  echo "=== Removing LanVid & CrossLink Studio Suite from $PREFIX ==="
  rm -f "$PREFIX/bin/LanVidMonitor" \
        "$PREFIX/bin/lanvid_monitor_cli" \
        "$PREFIX/bin/lanvid-monitor-cli" \
        "$PREFIX/bin/LanVidIntercom" \
        "$PREFIX/bin/lanvid_intercom_cli" \
        "$PREFIX/bin/lanvid-intercom-cli" \
        "$PREFIX/bin/CrossLinkController" \
        "$PREFIX/bin/crosslink-audio-bridge" \
        "$PREFIX/bin/lanvid_obs_ui_preview" \
        "$PREFIX/bin/lanvid-sdk-info" \
        "$PREFIX/bin/lanvid-doctor" \
        "$PREFIX/bin/lanvid-suite-uninstall"
  rm -f "$PREFIX/lib/liblanvid_core"*.so* \
        "$PREFIX/lib/liblanvid_core.a" \
        "$PREFIX/lib/libcrosslink_core"*.so* \
        "$PREFIX/lib/libcrosslink_core.a" \
        "$PREFIX/lib/liblanvid_monitor_core"*.so* \
        "$PREFIX/lib/liblanvid_intercom_core"*.so* \
        "$PREFIX/lib/pkgconfig/lanvid-sdk.pc" \
        "$PREFIX/lib/pkgconfig/crosslink-sdk.pc"
  rm -rf "$PREFIX/LanVidSDK" \
         "$PREFIX/CrossLinkSDK" \
         "$PREFIX/include/lanvid" \
         "$PREFIX/include/crosslink" \
         "$PREFIX/lib/cmake/LanVidSDK" \
         "$PREFIX/lib/cmake/CrossLinkSDK" \
         "$PREFIX/share/lanvid" \
         "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid" \
         "$REAL_HOME/.var/app/com.obsproject.Studio/config/obs-studio/plugins/obs-lanvid"
  rm -f "$REAL_HOME/.local/share/applications/lanvid-monitor.desktop" \
        "$REAL_HOME/.local/share/applications/lanvid-intercom.desktop" \
        "$REAL_HOME/.local/share/applications/crosslink-controller.desktop" \
        "$REAL_HOME/.config/systemd/user/crosslink-audio-bridge.service" \
        "/usr/share/applications/lanvid-monitor.desktop" \
        "/usr/share/applications/lanvid-intercom.desktop" \
        "/usr/share/applications/crosslink-controller.desktop"
  if [ "$(id -u)" -eq 0 ] || command -v sudo >/dev/null 2>&1; then
    run_priv rm -f /etc/sysctl.d/99-lanvid.conf /etc/security/limits.d/99-lanvid-audio.conf /etc/profile.d/lanvid-suite.sh 2>/dev/null || true
    run_priv ldconfig 2>/dev/null || true
  fi
  echo "[OK] LanVid & CrossLink Studio Suite removed cleanly."
}

if [ "$MODE" = "uninstall" ]; then
  do_uninstall
  exit 0
fi

# 8 Component flags
SEL_MONITOR=1
SEL_INTERCOM=1
SEL_OBS=1
SEL_CROSSLINK=1
SEL_DRIVER=1
SEL_SDK=1
SEL_ANDROID=1
SEL_SYSCONFIG=$APPLY_SYSCONFIG

if [ -z "$MODE" ]; then
  echo "================================================================"
  echo "  LanVid & CrossLink Studio Suite v${VERSION} — Zero-Config Linux"
  echo "  Шлях встановлення: $PREFIX (користувач: $REAL_USER)"
  echo "================================================================"
  echo "  1) Автоматичне встановлення (УСІ 8 компонентів + залежності + тюнінг)"
  echo "  2) Ручний вибір компонентів (чекліст [x]/[ ])"
  echo "  3) Видалити LanVid & CrossLink Suite (Uninstall)"
  echo "  0) Вихід"
  echo "----------------------------------------------------------------"
  read -r -p "Оберіть режим [1-3] (за замовчуванням 1): " choice
  case "${choice:-1}" in
    0) exit 0 ;;
    1) MODE="auto" ;;
    2) MODE="manual" ;;
    3) do_uninstall; exit 0 ;;
    *) echo "[ERROR] Невірний вибір: $choice" >&2; exit 2 ;;
  esac
fi

if [ "$MODE" = "components" ]; then
  SEL_MONITOR=0; SEL_INTERCOM=0; SEL_OBS=0; SEL_CROSSLINK=0; SEL_DRIVER=0; SEL_SDK=0; SEL_ANDROID=0; SEL_SYSCONFIG=0
  IFS=',' read -ra PARTS <<< "$COMPONENTS_CSV"
  for p in "${PARTS[@]}"; do
    case "$(echo "$p" | tr '[:upper:]' '[:lower:]' | xargs)" in
      all) SEL_MONITOR=1; SEL_INTERCOM=1; SEL_OBS=1; SEL_CROSSLINK=1; SEL_DRIVER=1; SEL_SDK=1; SEL_ANDROID=1; SEL_SYSCONFIG=1 ;;
      monitor) SEL_MONITOR=1 ;;
      intercom) SEL_INTERCOM=1 ;;
      obs|obs-lanvid) SEL_OBS=1 ;;
      crosslink) SEL_CROSSLINK=1 ;;
      driver|audio-bridge) SEL_DRIVER=1 ;;
      sdk) SEL_SDK=1 ;;
      android|apk|camera) SEL_ANDROID=1 ;;
      sysconfig|system|doctor) SEL_SYSCONFIG=1 ;;
      *) echo "[WARN] Unknown component ignored: $p" >&2 ;;
    esac
  done
elif [ "$MODE" = "manual" ]; then
  while true; do
    m1=" "; [ "$SEL_MONITOR" -eq 1 ] && m1="x"
    m2=" "; [ "$SEL_INTERCOM" -eq 1 ] && m2="x"
    m3=" "; [ "$SEL_OBS" -eq 1 ] && m3="x"
    m4=" "; [ "$SEL_CROSSLINK" -eq 1 ] && m4="x"
    m5=" "; [ "$SEL_DRIVER" -eq 1 ] && m5="x"
    m6=" "; [ "$SEL_SDK" -eq 1 ] && m6="x"
    m7=" "; [ "$SEL_ANDROID" -eq 1 ] && m7="x"
    m8=" "; [ "$SEL_SYSCONFIG" -eq 1 ] && m8="x"
    echo ""
    echo "=== Ручний вибір компонентів (Manual Selection) ==="
    echo "  1) [$m1] LanVid Monitor v${VERSION} (Desktop Video Monitor + CLI)"
    echo "  2) [$m2] LanVid Intercom v${VERSION} (Full-Duplex Intercom + CLI)"
    echo "  3) [$m3] OBS Studio Plugin (obs-lanvid.so Native + Flatpak + Control Center)"
    echo "  4) [$m4] CrossLink Controller (64ch AoIP + MIDI 2.0 + Grid L2)"
    echo "  5) [$m5] CrossLink 64ch Audio Bridge (PipeWire / JACK DAW + systemd service)"
    echo "  6) [$m6] LanVid Video SDK + CrossLink Audio SDK (C/C++20, CMake, Python)"
    echo "  7) [$m7] LanVid Camera Android APK (~/Downloads/LanVid-Camera)"
    echo "  8) [$m8] Zero-Config OS Tuning (UDP 16MB sysctl, RT audio, Firewall, Avahi, Doctor)"
    echo "---------------------------------------------------"
    read -r -p "Номер (1-8) перемкнути, [a] все, [n] нічого, [i] встановити, [q] вийти: " ans
    case "$ans" in
      1) SEL_MONITOR=$((1 - SEL_MONITOR)) ;;
      2) SEL_INTERCOM=$((1 - SEL_INTERCOM)) ;;
      3) SEL_OBS=$((1 - SEL_OBS)) ;;
      4) SEL_CROSSLINK=$((1 - SEL_CROSSLINK)) ;;
      5) SEL_DRIVER=$((1 - SEL_DRIVER)) ;;
      6) SEL_SDK=$((1 - SEL_SDK)) ;;
      7) SEL_ANDROID=$((1 - SEL_ANDROID)) ;;
      8) SEL_SYSCONFIG=$((1 - SEL_SYSCONFIG)) ;;
      a|A) SEL_MONITOR=1; SEL_INTERCOM=1; SEL_OBS=1; SEL_CROSSLINK=1; SEL_DRIVER=1; SEL_SDK=1; SEL_ANDROID=1; SEL_SYSCONFIG=1 ;;
      n|N) SEL_MONITOR=0; SEL_INTERCOM=0; SEL_OBS=0; SEL_CROSSLINK=0; SEL_DRIVER=0; SEL_SDK=0; SEL_ANDROID=0; SEL_SYSCONFIG=0 ;;
      q|Q) exit 0 ;;
      i|I)
        if [ $((SEL_MONITOR + SEL_INTERCOM + SEL_OBS + SEL_CROSSLINK + SEL_DRIVER + SEL_SDK + SEL_ANDROID + SEL_SYSCONFIG)) -eq 0 ]; then
          echo "[WARN] Оберіть хоча б один компонент."
          continue
        fi
        break ;;
    esac
  done
fi

# --- Step 0: Check & Auto-Install Missing Linux Runtime Dependencies ---
install_runtime_deps() {
  [ "$INSTALL_DEPS" -eq 1 ] || return 0
  echo "=== [PRE-FLIGHT] Перевірка системних runtime-залежностей ==="
  if command -v apt-get >/dev/null 2>&1; then
    local pkgs=(avahi-daemon libavahi-client3 libasound2t64 libpulse0 libxkbcommon0 libgl1)
    # Ubuntu 22.04 uses libasound2 instead of libasound2t64
    apt-cache show libasound2t64 >/dev/null 2>&1 || pkgs=(avahi-daemon libavahi-client3 libasound2 libpulse0 libxkbcommon0 libgl1)
    [ "$SEL_OBS" -eq 1 ] && pkgs+=(libqt6widgets6)
    local missing=()
    for pkg in "${pkgs[@]}"; do
      dpkg -s "$pkg" >/dev/null 2>&1 || missing+=("$pkg")
    done
    if [ "${#missing[@]}" -gt 0 ]; then
      echo "[DEPS] Встановлення відсутніх пакетів (apt): ${missing[*]}"
      run_priv apt-get update -qq && run_priv apt-get install -y -qq "${missing[@]}" || echo "[WARN] Не вдалося довстановити частину пакетів apt (продовжую)."
    else
      echo "[OK] Усі системні runtime-залежності (apt) вже встановлені."
    fi
  elif command -v dnf >/dev/null 2>&1; then
    local pkgs=(avahi avahi-libs alsa-lib pulseaudio-libs libxkbcommon mesa-libGL)
    [ "$SEL_OBS" -eq 1 ] && pkgs+=(qt6-qtbase-gui)
    echo "[DEPS] Перевірка пакетів (dnf)..."
    run_priv dnf install -y -q "${pkgs[@]}" 2>/dev/null || true
  elif command -v pacman >/dev/null 2>&1; then
    local pkgs=(avahi alsa-lib libpulse libxkbcommon libglvnd)
    [ "$SEL_OBS" -eq 1 ] && pkgs+=(qt6-base)
    echo "[DEPS] Перевірка пакетів (pacman)..."
    run_priv pacman -Sy --needed --noconfirm "${pkgs[@]}" 2>/dev/null || true
  elif command -v zypper >/dev/null 2>&1; then
    local pkgs=(avahi libasound2 libpulse0 libxkbcommon0 Mesa-libGL1)
    [ "$SEL_OBS" -eq 1 ] && pkgs+=(libQt6Widgets6)
    run_priv zypper --non-interactive install -y "${pkgs[@]}" 2>/dev/null || true
  fi
}

install_runtime_deps

mkdir -p "$PREFIX/bin" "$PREFIX/lib" "$PREFIX/share/lanvid"
APPS_DIR="$REAL_HOME/.local/share/applications"
[ "$(id -u)" -eq 0 ] && [ "$PREFIX" = "/usr/local" ] && APPS_DIR="/usr/share/applications"
mkdir -p "$APPS_DIR"

# 1. LanVid Monitor
if [ "$SEL_MONITOR" -eq 1 ] && [ -d "$HERE/monitor" ]; then
  echo "[INSTALL] LanVid Monitor -> $PREFIX"
  cp "$HERE/monitor/bin/"* "$PREFIX/bin/"
  cp -P "$HERE/monitor/lib/"* "$PREFIX/lib/"
  ln -sfn "$PREFIX/bin/lanvid_monitor_cli" "$PREFIX/bin/lanvid-monitor-cli"
  cat > "$APPS_DIR/lanvid-monitor.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=LanVid Monitor
Comment=Ultra-low latency LanVid Studio Video Monitor
Exec=env LD_LIBRARY_PATH=$PREFIX/lib:\$LD_LIBRARY_PATH $PREFIX/bin/LanVidMonitor
Categories=AudioVideo;Video;
Terminal=false
EOF
fi

# 2. LanVid Intercom
if [ "$SEL_INTERCOM" -eq 1 ] && [ -d "$HERE/intercom" ]; then
  echo "[INSTALL] LanVid Intercom -> $PREFIX"
  cp "$HERE/intercom/bin/"* "$PREFIX/bin/"
  cp -P "$HERE/intercom/lib/"* "$PREFIX/lib/"
  ln -sfn "$PREFIX/bin/lanvid_intercom_cli" "$PREFIX/bin/lanvid-intercom-cli"
  cat > "$APPS_DIR/lanvid-intercom.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=LanVid Intercom
Comment=Full-Duplex Studio Intercom for LanVid Protocol
Exec=env LD_LIBRARY_PATH=$PREFIX/lib:\$LD_LIBRARY_PATH $PREFIX/bin/LanVidIntercom
Categories=AudioVideo;Audio;
Terminal=false
EOF
fi

# 3. OBS Studio Plugin (Native + Flatpak auto-detection)
if [ "$SEL_OBS" -eq 1 ] && [ -d "$HERE/obs" ]; then
  install_obs_into() {
    local dst="$1"
    mkdir -p "$dst/bin/64bit" "$dst/data"
    find "$HERE/obs" -name "obs-lanvid.so" -exec cp {} "$dst/bin/64bit/" \;
    if [ -d "$HERE/obs/share/obs/obs-plugins/obs-lanvid" ]; then
      cp -R "$HERE/obs/share/obs/obs-plugins/obs-lanvid/"* "$dst/data/"
    fi
    chown_real "$dst"
    echo "[INSTALL] obs-lanvid.so -> $dst"
  }
  install_obs_into "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid"
  if [ -d "$REAL_HOME/.var/app/com.obsproject.Studio" ]; then
    install_obs_into "$REAL_HOME/.var/app/com.obsproject.Studio/config/obs-studio/plugins/obs-lanvid"
  fi
  [ -f "$HERE/obs/lanvid_obs_ui_preview" ] && cp "$HERE/obs/lanvid_obs_ui_preview" "$PREFIX/bin/"
fi

# 4. CrossLink Controller
if [ "$SEL_CROSSLINK" -eq 1 ] && [ -f "$HERE/crosslink/bin/CrossLinkController" ]; then
  echo "[INSTALL] CrossLink Controller -> $PREFIX"
  cp "$HERE/crosslink/bin/CrossLinkController" "$PREFIX/bin/"
  cat > "$APPS_DIR/crosslink-controller.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=CrossLink Controller
Comment=64ch AoIP, MIDI 2.0 & Grid L2 Audio Routing Studio
Exec=$PREFIX/bin/CrossLinkController
Categories=AudioVideo;Audio;
Terminal=false
EOF
fi

# 5. CrossLink 64ch Virtual Audio Bridge (PipeWire / JACK + systemd user unit)
if [ "$SEL_DRIVER" -eq 1 ] && [ -f "$HERE/crosslink/bin/crosslink-audio-bridge" ]; then
  echo "[INSTALL] CrossLink 64ch Audio Bridge -> $PREFIX/bin/crosslink-audio-bridge"
  cp "$HERE/crosslink/bin/crosslink-audio-bridge" "$PREFIX/bin/"
  UNIT_DIR="$REAL_HOME/.config/systemd/user"
  mkdir -p "$UNIT_DIR"
  EXEC_CMD="$PREFIX/bin/crosslink-audio-bridge"
  command -v pw-jack >/dev/null 2>&1 && EXEC_CMD="pw-jack $PREFIX/bin/crosslink-audio-bridge"
  cat > "$UNIT_DIR/crosslink-audio-bridge.service" <<EOF
[Unit]
Description=CrossLink Virtual 64ch Audio Bridge (PipeWire/JACK)
After=pipewire.service pipewire-pulse.service jackd.service

[Service]
Type=simple
ExecStart=${EXEC_CMD}
Restart=on-failure
RestartSec=2

[Install]
WantedBy=default.target
EOF
  chown_real "$UNIT_DIR/crosslink-audio-bridge.service"
fi

# 6. LanVid Video SDK + CrossLink Audio SDK
if [ "$SEL_SDK" -eq 1 ] && [ -d "$HERE/sdk" ]; then
  mkdir -p "$PREFIX/include" "$PREFIX/lib/cmake" "$PREFIX/lib/pkgconfig"

  if [ -d "$HERE/sdk/LanVidSDK" ]; then
    LV_DST="$PREFIX/LanVidSDK"
    echo "[INSTALL] LanVid Video SDK -> $LV_DST"
    rm -rf "$LV_DST" "$PREFIX/include/lanvid" "$PREFIX/lib/cmake/LanVidSDK"
    mkdir -p "$LV_DST"
    cp -R "$HERE/sdk/LanVidSDK/"* "$LV_DST/"
    ln -sfn "$LV_DST/include/lanvid" "$PREFIX/include/lanvid"
    for l in "$LV_DST/lib/liblanvid_core"*; do [ -e "$l" ] && ln -sfn "$l" "$PREFIX/lib/$(basename "$l")"; done
    [ -d "$LV_DST/lib/cmake/LanVidSDK" ] && ln -sfn "$LV_DST/lib/cmake/LanVidSDK" "$PREFIX/lib/cmake/LanVidSDK"
    if [ -f "$LV_DST/lib/pkgconfig/lanvid-sdk.pc" ]; then
      sed "s|^prefix=.*|prefix=$LV_DST|" "$LV_DST/lib/pkgconfig/lanvid-sdk.pc" > "$PREFIX/lib/pkgconfig/lanvid-sdk.pc"
    fi
  fi

  if [ -d "$HERE/sdk/CrossLinkSDK" ]; then
    CL_DST="$PREFIX/CrossLinkSDK"
    echo "[INSTALL] CrossLink Audio SDK -> $CL_DST"
    rm -rf "$CL_DST" "$PREFIX/include/crosslink" "$PREFIX/lib/cmake/CrossLinkSDK"
    mkdir -p "$CL_DST"
    cp -R "$HERE/sdk/CrossLinkSDK/"* "$CL_DST/"
    ln -sfn "$CL_DST/include/crosslink" "$PREFIX/include/crosslink"
    for l in "$CL_DST/lib/libcrosslink_core"*; do [ -e "$l" ] && ln -sfn "$l" "$PREFIX/lib/$(basename "$l")"; done
    [ -d "$CL_DST/lib/cmake/CrossLinkSDK" ] && ln -sfn "$CL_DST/lib/cmake/CrossLinkSDK" "$PREFIX/lib/cmake/CrossLinkSDK"
    if [ -f "$CL_DST/lib/pkgconfig/crosslink-sdk.pc" ]; then
      sed "s|^prefix=.*|prefix=$CL_DST|" "$CL_DST/lib/pkgconfig/crosslink-sdk.pc" > "$PREFIX/lib/pkgconfig/crosslink-sdk.pc"
    fi
  fi

  # Register Python .pth for console user
  if command -v python3 >/dev/null 2>&1; then
    USER_SITE="$(python3 -c 'import site; print(site.getusersitepackages())' 2>/dev/null || true)"
    if [ -n "$USER_SITE" ]; then
      mkdir -p "$USER_SITE" 2>/dev/null || true
      [ -d "$PREFIX/LanVidSDK/python" ] && printf '%s\n' "$PREFIX/LanVidSDK/python" > "$USER_SITE/lanvid_sdk.pth"
      [ -d "$PREFIX/CrossLinkSDK/python" ] && printf '%s\n' "$PREFIX/CrossLinkSDK/python" > "$USER_SITE/crosslink_sdk.pth"
      chown_real "$USER_SITE"
    fi
  fi

  cat > "$PREFIX/bin/lanvid-sdk-info" <<EOF
#!/usr/bin/env bash
echo "LanVid Video SDK    : $PREFIX/LanVidSDK"
echo "CrossLink Audio SDK : $PREFIX/CrossLinkSDK"
[ -x "$PREFIX/bin/lanvid-doctor" ] && exec "$PREFIX/bin/lanvid-doctor" --prefix="$PREFIX"
EOF
  chmod 0755 "$PREFIX/bin/lanvid-sdk-info"
fi

# 7. LanVid Camera Android APK
if [ "$SEL_ANDROID" -eq 1 ] && [ -d "$HERE/mobile" ]; then
  echo "[INSTALL] LanVid Camera Android APK -> $PREFIX/share/lanvid & $REAL_HOME/Downloads/LanVid-Camera"
  cp -R "$HERE/mobile/"* "$PREFIX/share/lanvid/"
  mkdir -p "$REAL_HOME/Downloads/LanVid-Camera"
  cp "$HERE/mobile/"*.apk "$REAL_HOME/Downloads/LanVid-Camera/" 2>/dev/null || true
  chown_real "$REAL_HOME/Downloads/LanVid-Camera"
fi

# 8. Zero-Config System Tuning (UDP 16MB sysctl, RT Audio, Firewall, Avahi, PATH, Doctor)
if [ -f "$HERE/tools/lanvid-doctor" ]; then
  cp "$HERE/tools/lanvid-doctor" "$PREFIX/bin/lanvid-doctor"
  chmod 0755 "$PREFIX/bin/lanvid-doctor"
fi

if [ "$SEL_SYSCONFIG" -eq 1 ]; then
  echo "=== [ZERO-CONFIG] Автоналаштування ОС (UDP 16MB, RT Audio, Firewall, mDNS, PATH) ==="
  # UDP 16MB buffers
  if run_priv sh -c 'cat > /etc/sysctl.d/99-lanvid.conf <<EOF
# LanVid & CrossLink Studio Suite — high-throughput UDP buffers for 4K video & 64ch AoIP
net.core.rmem_max = 16777216
net.core.wmem_max = 16777216
net.core.rmem_default = 2097152
net.core.wmem_default = 2097152
EOF
sysctl --system >/dev/null 2>&1 || true'; then
    echo "[OK] UDP буфери ядра підвищено до 16 MB (/etc/sysctl.d/99-lanvid.conf)"
  fi

  # Real-Time audio scheduling limits
  if run_priv sh -c 'cat > /etc/security/limits.d/99-lanvid-audio.conf <<EOF
@audio   -  rtprio     95
@audio   -  memlock    unlimited
EOF'; then
    run_priv usermod -aG audio "$REAL_USER" 2>/dev/null || true
    echo "[OK] Real-Time аудіопріоритети налаштовано (/etc/security/limits.d/99-lanvid-audio.conf)"
  fi

  # Firewall rules (ufw or firewalld)
  if command -v ufw >/dev/null 2>&1 && run_priv ufw status 2>/dev/null | grep -q "Status: active"; then
    run_priv ufw allow 5000/udp comment 'LanVid Direct Video' >/dev/null 2>&1 || true
    run_priv ufw allow 5004:5024/udp comment 'LanVid & CrossLink Suite' >/dev/null 2>&1 || true
    run_priv ufw allow 5099/udp comment 'LanVid Legacy Discovery' >/dev/null 2>&1 || true
    run_priv ufw allow 5353/udp comment 'mDNS Discovery' >/dev/null 2>&1 || true
    echo "[OK] UFW Firewall: відкрито UDP порти LanVid & CrossLink"
  elif command -v firewall-cmd >/dev/null 2>&1 && firewall-cmd --state >/dev/null 2>&1; then
    for spec in 5000/udp 5004-5024/udp 5099/udp 5353/udp; do
      run_priv firewall-cmd --permanent --add-port="$spec" >/dev/null 2>&1 || true
    done
    run_priv firewall-cmd --reload >/dev/null 2>&1 || true
    echo "[OK] firewalld: відкрито UDP порти LanVid & CrossLink"
  fi

  # Enable Avahi mDNS daemon if present
  if command -v systemctl >/dev/null 2>&1 && systemctl list-unit-files avahi-daemon.service >/dev/null 2>&1; then
    run_priv systemctl enable --now avahi-daemon >/dev/null 2>&1 || true
  fi

  # Refresh shared library cache
  if [ "$PREFIX" = "/usr/local" ]; then
    run_priv sh -c 'echo "/usr/local/lib" > /etc/ld.so.conf.d/lanvid-suite.conf && ldconfig' 2>/dev/null || true
  fi

  # Ensure PREFIX/bin is in PATH
  if ! echo ":$PATH:" | grep -q ":$PREFIX/bin:"; then
    if [ "$(id -u)" -eq 0 ] && [ "$PREFIX" = "/usr/local" ]; then
      printf 'export PATH="%s/bin:$PATH"\n' "$PREFIX" > /etc/profile.d/lanvid-suite.sh
    else
      for rc in "$REAL_HOME/.bashrc" "$REAL_HOME/.zshrc"; do
        if [ -f "$rc" ] && ! grep -q "$PREFIX/bin" "$rc"; then
          printf '\n# LanVid & CrossLink Studio Suite\nexport PATH="%s/bin:$PATH"\n' "$PREFIX" >> "$rc"
        fi
      done
    fi
  fi
fi

# Write SELF-CONTAINED uninstaller (does NOT depend on deleted /tmp extractor directory!)
cat > "$PREFIX/bin/lanvid-suite-uninstall" <<UEOF
#!/usr/bin/env bash
set -euo pipefail
PREFIX="${PREFIX}"
REAL_HOME="${REAL_HOME}"
echo "=== Removing LanVid & CrossLink Studio Suite from \$PREFIX ==="
rm -f "\$PREFIX/bin/LanVidMonitor" "\$PREFIX/bin/lanvid_monitor_cli" "\$PREFIX/bin/lanvid-monitor-cli" \
      "\$PREFIX/bin/LanVidIntercom" "\$PREFIX/bin/lanvid_intercom_cli" "\$PREFIX/bin/lanvid-intercom-cli" \
      "\$PREFIX/bin/CrossLinkController" "\$PREFIX/bin/crosslink-audio-bridge" \
      "\$PREFIX/bin/lanvid_obs_ui_preview" "\$PREFIX/bin/lanvid-sdk-info" \
      "\$PREFIX/bin/lanvid-doctor" "\$PREFIX/bin/lanvid-suite-uninstall"
rm -f "\$PREFIX/lib/liblanvid_core"*.so* "\$PREFIX/lib/liblanvid_core.a" \
      "\$PREFIX/lib/libcrosslink_core"*.so* "\$PREFIX/lib/libcrosslink_core.a" \
      "\$PREFIX/lib/liblanvid_monitor_core"*.so* "\$PREFIX/lib/liblanvid_intercom_core"*.so* \
      "\$PREFIX/lib/pkgconfig/lanvid-sdk.pc" "\$PREFIX/lib/pkgconfig/crosslink-sdk.pc"
rm -rf "\$PREFIX/LanVidSDK" "\$PREFIX/CrossLinkSDK" "\$PREFIX/include/lanvid" "\$PREFIX/include/crosslink" \
       "\$PREFIX/lib/cmake/LanVidSDK" "\$PREFIX/lib/cmake/CrossLinkSDK" "\$PREFIX/share/lanvid" \
       "\$REAL_HOME/.config/obs-studio/plugins/obs-lanvid" \
       "\$REAL_HOME/.var/app/com.obsproject.Studio/config/obs-studio/plugins/obs-lanvid"
rm -f "\$REAL_HOME/.local/share/applications/lanvid-monitor.desktop" \
      "\$REAL_HOME/.local/share/applications/lanvid-intercom.desktop" \
      "\$REAL_HOME/.local/share/applications/crosslink-controller.desktop" \
      "\$REAL_HOME/.config/systemd/user/crosslink-audio-bridge.service" \
      "/usr/share/applications/lanvid-monitor.desktop" \
      "/usr/share/applications/lanvid-intercom.desktop" \
      "/usr/share/applications/crosslink-controller.desktop"
if command -v sudo >/dev/null 2>&1; then
  sudo rm -f /etc/sysctl.d/99-lanvid.conf /etc/security/limits.d/99-lanvid-audio.conf /etc/ld.so.conf.d/lanvid-suite.conf /etc/profile.d/lanvid-suite.sh 2>/dev/null || true
  sudo ldconfig 2>/dev/null || true
fi
echo "[OK] LanVid & CrossLink Studio Suite removed cleanly."
UEOF
chmod 0755 "$PREFIX/bin/lanvid-suite-uninstall"

if command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database "$APPS_DIR" 2>/dev/null || true
fi

# Run post-install Doctor automatically
if [ -x "$PREFIX/bin/lanvid-doctor" ]; then
  echo ""
  "$PREFIX/bin/lanvid-doctor" --prefix="$PREFIX" || true
fi

echo ""
echo "================================================================"
echo "  [OK] LanVid & CrossLink Studio Suite v${VERSION} встановлено у $PREFIX"
echo "  Діагностика : $PREFIX/bin/lanvid-doctor"
echo "  Видалення   : $PREFIX/bin/lanvid-suite-uninstall"
echo "================================================================"
