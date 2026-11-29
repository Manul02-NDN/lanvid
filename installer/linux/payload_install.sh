#!/usr/bin/env bash
# LanVid Suite — Unified Linux Installer (Automatic & Manual Component Selection)
#
# Usage:
#   ./install.sh                                      # Interactive menu (Automatic vs Manual)
#   ./install.sh --auto [--prefix DIR]                # Automatic: install ALL components
#   ./install.sh --manual [--prefix DIR]              # Manual interactive component checklist
#   ./install.sh --components=monitor,intercom,obs,sdk,android [--prefix DIR]
#   ./install.sh --uninstall [--prefix DIR]           # Cleanly remove LanVid Suite

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VERSION="$(cat "$HERE/VERSION" 2>/dev/null || echo "3.1.0")"

MODE=""
PREFIX=""
COMPONENTS_CSV=""

while [ $# -gt 0 ]; do
  case "$1" in
    --auto) MODE="auto"; shift ;;
    --manual|--custom) MODE="manual"; shift ;;
    --uninstall) MODE="uninstall"; shift ;;
    --prefix) PREFIX="${2:-}"; shift 2 ;;
    --prefix=*) PREFIX="${1#*=}"; shift ;;
    --components) MODE="components"; COMPONENTS_CSV="${2:-}"; shift 2 ;;
    --components=*) MODE="components"; COMPONENTS_CSV="${1#*=}"; shift ;;
    -h|--help)
      sed -n '2,10p' "$0"
      exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ -z "$PREFIX" ]; then
  if [ "$(id -u)" -eq 0 ]; then
    PREFIX="/usr/local"
  else
    PREFIX="$HOME/.local"
  fi
fi

do_uninstall() {
  echo "=== Removing LanVid Suite from $PREFIX ==="
  rm -f "$PREFIX/bin/LanVidMonitor" \
        "$PREFIX/bin/lanvid_monitor_cli" \
        "$PREFIX/bin/LanVidIntercom" \
        "$PREFIX/bin/lanvid_intercom_cli" \
        "$PREFIX/bin/lanvid_obs_ui_preview" \
        "$PREFIX/bin/lanvid-sdk-info" \
        "$PREFIX/bin/lanvid-suite-uninstall"
  rm -f "$PREFIX/lib/liblanvid_core"*.so* \
        "$PREFIX/lib/liblanvid_core.a" \
        "$PREFIX/lib/liblanvid_monitor_core"*.so* \
        "$PREFIX/lib/liblanvid_intercom_core"*.so* \
        "$PREFIX/lib/pkgconfig/lanvid-sdk.pc"
  rm -rf "$PREFIX/LanVidSDK" \
         "$PREFIX/include/lanvid" \
         "$PREFIX/lib/cmake/LanVidSDK" \
         "$PREFIX/share/lanvid" \
         "$HOME/.config/obs-studio/plugins/obs-lanvid"
  rm -f "$HOME/.local/share/applications/lanvid-monitor.desktop" \
        "$HOME/.local/share/applications/lanvid-intercom.desktop" \
        "/usr/share/applications/lanvid-monitor.desktop" \
        "/usr/share/applications/lanvid-intercom.desktop"
  echo "[OK] LanVid Suite removed cleanly."
}

if [ "$MODE" = "uninstall" ]; then
  do_uninstall
  exit 0
fi

# Component flags: monitor, intercom, obs, sdk, android
SEL_MONITOR=1
SEL_INTERCOM=1
SEL_OBS=1
SEL_SDK=1
SEL_ANDROID=1

if [ -z "$MODE" ]; then
  echo "================================================================"
  echo "  LanVid Suite v${VERSION} — Єдиний інсталятор (Linux x86_64)"
  echo "  Шлях встановлення: $PREFIX"
  echo "================================================================"
  echo "  1) Автоматичне встановлення (УСІ компоненти LanVid одразу)"
  echo "  2) Ручний вибір компонентів (чекліст [x]/[ ])"
  echo "  3) Видалити LanVid Suite (Uninstall)"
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
  SEL_MONITOR=0; SEL_INTERCOM=0; SEL_OBS=0; SEL_SDK=0; SEL_ANDROID=0
  IFS=',' read -ra PARTS <<< "$COMPONENTS_CSV"
  for p in "${PARTS[@]}"; do
    case "$(echo "$p" | tr '[:upper:]' '[:lower:]' | xargs)" in
      all) SEL_MONITOR=1; SEL_INTERCOM=1; SEL_OBS=1; SEL_SDK=1; SEL_ANDROID=1 ;;
      monitor) SEL_MONITOR=1 ;;
      intercom) SEL_INTERCOM=1 ;;
      obs|obs-lanvid) SEL_OBS=1 ;;
      sdk) SEL_SDK=1 ;;
      android|apk|camera) SEL_ANDROID=1 ;;
      *) echo "[WARN] Unknown component ignored: $p" >&2 ;;
    esac
  done
elif [ "$MODE" = "manual" ]; then
  while true; do
    m1=" "; [ "$SEL_MONITOR" -eq 1 ] && m1="x"
    m2=" "; [ "$SEL_INTERCOM" -eq 1 ] && m2="x"
    m3=" "; [ "$SEL_OBS" -eq 1 ] && m3="x"
    m4=" "; [ "$SEL_SDK" -eq 1 ] && m4="x"
    m5=" "; [ "$SEL_ANDROID" -eq 1 ] && m5="x"
    echo ""
    echo "=== Ручний вибір компонентів (Manual Selection) ==="
    echo "  1) [$m1] LanVid Monitor v${VERSION} (Desktop Video Monitor + CLI)"
    echo "  2) [$m2] LanVid Intercom v${VERSION} (Full-Duplex Intercom + Noise Suppressor + CLI)"
    echo "  3) [$m3] OBS Studio Plugin (obs-lanvid.so + Control Center preview)"
    echo "  4) [$m4] LanVid Video SDK v${VERSION} (C/C++20, CMake, pkg-config, Python)"
    echo "  5) [$m5] LanVid Camera Android APK (v${VERSION} -> ~/Downloads/LanVid-Camera)"
    echo "---------------------------------------------------"
    read -r -p "Номер (1-5) перемкнути, [a] все, [n] нічого, [i] встановити, [q] вийти: " ans
    case "$ans" in
      1) SEL_MONITOR=$((1 - SEL_MONITOR)) ;;
      2) SEL_INTERCOM=$((1 - SEL_INTERCOM)) ;;
      3) SEL_OBS=$((1 - SEL_OBS)) ;;
      4) SEL_SDK=$((1 - SEL_SDK)) ;;
      5) SEL_ANDROID=$((1 - SEL_ANDROID)) ;;
      a|A) SEL_MONITOR=1; SEL_INTERCOM=1; SEL_OBS=1; SEL_SDK=1; SEL_ANDROID=1 ;;
      n|N) SEL_MONITOR=0; SEL_INTERCOM=0; SEL_OBS=0; SEL_SDK=0; SEL_ANDROID=0 ;;
      q|Q) exit 0 ;;
      i|I)
        if [ $((SEL_MONITOR + SEL_INTERCOM + SEL_OBS + SEL_SDK + SEL_ANDROID)) -eq 0 ]; then
          echo "[WARN] Оберіть хоча б один компонент."
          continue
        fi
        break ;;
    esac
  done
fi

mkdir -p "$PREFIX/bin" "$PREFIX/lib" "$PREFIX/share/lanvid"
APPS_DIR="$HOME/.local/share/applications"
[ "$(id -u)" -eq 0 ] && APPS_DIR="/usr/share/applications"
mkdir -p "$APPS_DIR"

# 1. LanVid Monitor
if [ "$SEL_MONITOR" -eq 1 ] && [ -d "$HERE/monitor" ]; then
  echo "[INSTALL] LanVid Monitor -> $PREFIX"
  cp "$HERE/monitor/bin/"* "$PREFIX/bin/"
  cp -P "$HERE/monitor/lib/"* "$PREFIX/lib/"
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

# 3. OBS Studio Plugin (obs-lanvid)
if [ "$SEL_OBS" -eq 1 ] && [ -d "$HERE/obs" ]; then
  OBS_DST="$HOME/.config/obs-studio/plugins/obs-lanvid"
  echo "[INSTALL] obs-lanvid OBS Studio Plugin -> $OBS_DST"
  mkdir -p "$OBS_DST/bin/64bit" "$OBS_DST/data"
  find "$HERE/obs" -name "obs-lanvid.so" -exec cp {} "$OBS_DST/bin/64bit/" \;
  if [ -d "$HERE/obs/share/obs/obs-plugins/obs-lanvid" ]; then
    cp -R "$HERE/obs/share/obs/obs-plugins/obs-lanvid/"* "$OBS_DST/data/"
  fi
  [ -f "$HERE/obs/lanvid_obs_ui_preview" ] && cp "$HERE/obs/lanvid_obs_ui_preview" "$PREFIX/bin/"
fi

# 4. LanVid Video SDK
if [ "$SEL_SDK" -eq 1 ] && [ -d "$HERE/sdk" ]; then
  SDK_DST="$PREFIX/LanVidSDK"
  echo "[INSTALL] LanVid Video SDK v${VERSION} -> $SDK_DST"
  rm -rf "$SDK_DST"
  mkdir -p "$SDK_DST" "$PREFIX/include" "$PREFIX/lib/cmake" "$PREFIX/lib/pkgconfig"
  cp -R "$HERE/sdk/"* "$SDK_DST/"
  rm -rf "$PREFIX/include/lanvid" "$PREFIX/lib/cmake/LanVidSDK"
  ln -sfn "$SDK_DST/include/lanvid" "$PREFIX/include/lanvid"
  for l in "$SDK_DST/lib/liblanvid_core"*; do
    [ -e "$l" ] && ln -sfn "$l" "$PREFIX/lib/$(basename "$l")"
  done
  [ -d "$SDK_DST/lib/cmake/LanVidSDK" ] && ln -sfn "$SDK_DST/lib/cmake/LanVidSDK" "$PREFIX/lib/cmake/LanVidSDK"
  if [ -f "$SDK_DST/lib/pkgconfig/lanvid-sdk.pc" ]; then
    sed "s|^prefix=.*|prefix=$SDK_DST|" "$SDK_DST/lib/pkgconfig/lanvid-sdk.pc" > "$PREFIX/lib/pkgconfig/lanvid-sdk.pc"
  fi
  cat > "$PREFIX/bin/lanvid-sdk-info" <<EOF
#!/usr/bin/env bash
echo "LanVid Video SDK v${VERSION} @ $SDK_DST"
echo "Headers : $PREFIX/include/lanvid"
echo "Library : $PREFIX/lib/liblanvid_core.so"
echo "CMake   : $PREFIX/lib/cmake/LanVidSDK"
EOF
  chmod 0755 "$PREFIX/bin/lanvid-sdk-info"
fi

# 5. LanVid Camera Android APK
if [ "$SEL_ANDROID" -eq 1 ] && [ -d "$HERE/mobile" ]; then
  echo "[INSTALL] LanVid Camera Android APK -> $PREFIX/share/lanvid & ~/Downloads/LanVid-Camera"
  cp -R "$HERE/mobile/"* "$PREFIX/share/lanvid/"
  mkdir -p "$HOME/Downloads/LanVid-Camera"
  cp "$HERE/mobile/"*.apk "$HOME/Downloads/LanVid-Camera/" 2>/dev/null || true
fi

# Install helper uninstaller
cat > "$PREFIX/bin/lanvid-suite-uninstall" <<EOF
#!/usr/bin/env bash
exec "$0" --uninstall --prefix="$PREFIX"
EOF
chmod 0755 "$PREFIX/bin/lanvid-suite-uninstall"

echo ""
echo "================================================================"
echo "  [OK] LanVid Suite v${VERSION} встановлено у $PREFIX"
echo "  Видалення: $PREFIX/bin/lanvid-suite-uninstall"
echo "================================================================"
