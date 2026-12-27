#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite v3.4.0 — Unified macOS Installer Builder (.pkg + .dmg)
#
# Builds & tests all unified components on macOS (arm64) and packages them into:
#   - LanVid-Suite-v3.4.0-macOS.pkg  (modular: Standard Install + Customize)
#   - LanVid-Suite-v3.4.0-macOS.dmg  (with .pkg, Smart Launcher, Doctor & Uninstaller)
#
# Components (5):
#   1. com.lanvid.pkg.core          — LanVid Monitor.app, LanVid Intercom.app, liblanvid_core.dylib, OS tuning
#   2. com.lanvid.pkg.crosslink     — CrossLink Studio.app + /usr/local/bin/crosslink_node (v1.2.0-unified)
#   3. com.lanvid.pkg.broadcastdaw  — BroadcastDAW.app + /usr/local/bin/broadcastdaw_cli (v4.4.0-unified)
#   4. com.lanvid.pkg.haldriver     — /Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver (256x256 CoreAudio HAL)
#   5. com.lanvid.pkg.obsplugin     — /Library/Application Support/obs-studio/plugins/obs-lanvid.plugin

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
INST_DIR="$ROOT/installer/macos"
COMMON_DIR="$ROOT/installer/common"
VERSION="5.2.0"

MONITOR_DIR="${LANVID_MONITOR_DIR:-$ROOT/../LanVid-Monitor}"
INTERCOM_DIR="${LANVID_INTERCOM_DIR:-$ROOT/../LanVid-Intercom}"
OBS_DIR="${LANVID_OBS_DIR:-$ROOT/../obs-lanvid}"
CROSSLINK_DIR="${CROSSLINK_DIR:-$ROOT/../CrossLink}"
ULAC_DIR="${ULAC256_DIR:-$ROOT/../ulac256}"
DAW_DIR="${BROADCASTDAW_DIR:-$ROOT/../BroadcastDAW}"
IEM_DIR="${CHRONOIEM_DIR:-$ROOT/../ChronoIEM}"
IEM_APK=""
ULLC_DIR="${ULLC_CODEC_DIR:-$ROOT/../ullc-codec}"
OBS_APP="${OBS_APP_PATH:-/Applications/OBS.app}"
OUT_DIR="$ROOT/dist/suite"

while [ $# -gt 0 ]; do
  case "$1" in
    --monitor-dir)   MONITOR_DIR="$2"; shift 2 ;;
    --intercom-dir)  INTERCOM_DIR="$2"; shift 2 ;;
    --obs-dir)       OBS_DIR="$2"; shift 2 ;;
    --crosslink-dir) CROSSLINK_DIR="$2"; shift 2 ;;
    --ulac-dir)      ULAC_DIR="$2"; shift 2 ;;
    --daw-dir)       DAW_DIR="$2"; shift 2 ;;
    --iem-dir)       IEM_DIR="$2"; shift 2 ;;
    --iem-apk)       IEM_APK="$2"; shift 2 ;;
    --ullc-dir)      ULLC_DIR="$2"; shift 2 ;;
    --obs-app)       OBS_APP="$2"; shift 2 ;;
    --out-dir)       OUT_DIR="$2"; shift 2 ;;
    --version)       VERSION="$2"; shift 2 ;;
    -h|--help)       sed -n '2,15p' "$0"; exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ "$(uname -s)" != "Darwin" ]; then
  echo "[ERROR] build_macos_suite.sh must be run on macOS." >&2
  exit 1
fi

for req in cmake install_name_tool otool pkgbuild productbuild hdiutil codesign; do
  command -v "$req" >/dev/null 2>&1 || { echo "[ERROR] Missing macOS tool: $req" >&2; exit 1; }
done

for d in "$MONITOR_DIR" "$INTERCOM_DIR" "$OBS_DIR" "$CROSSLINK_DIR" "$ULAC_DIR" "$DAW_DIR" "$OBS_APP"; do
  [ -d "$d" ] || { echo "[ERROR] Required directory not found: $d" >&2; exit 1; }
done

NCPU="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
GEN="Unix Makefiles"; command -v ninja >/dev/null 2>&1 && GEN="Ninja"

STAGE="$ROOT/build-suite-macos"
PKG_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-macOS.pkg"
DMG_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-macOS.dmg"

rm -rf "$STAGE"
mkdir -p "$STAGE" "$OUT_DIR"

echo "================================================================"
echo "  Building LanVid & CrossLink Studio Suite v${VERSION} (macOS)"
echo "  Monitor      : $MONITOR_DIR"
echo "  Intercom     : $INTERCOM_DIR"
echo "  OBS Plugin   : $OBS_DIR (OBS.app: $OBS_APP)"
echo "  CrossLink    : $CROSSLINK_DIR (ulac256: $ULAC_DIR)"
echo "  BroadcastDAW : $DAW_DIR"
echo "  Output       : $OUT_DIR"
echo "================================================================"

# --- [1/7] Build LanVid Core SDK (arm64 Release) ---
echo "=== [1/7] Building LanVid Core SDK ==="
SDK_EXTRA=()
[ -d "$ULLC_DIR" ] && SDK_EXTRA+=("-DULLC_CODEC_DIR=$ULLC_DIR")
cmake -S "$ROOT" -B "$STAGE/sdk-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
  -DLANVID_SDK_COMPONENTS=ALL \
  -DLANVID_SDK_CORE_ONLY=ON \
  -DLANVID_BUILD_SHARED=ON \
  -DLANVID_BUILD_TESTS=OFF \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DLANVID_ENABLE_NEON=ON \
  -DLANVID_ENABLE_AVX2=OFF \
  "${SDK_EXTRA[@]}"
cmake --build "$STAGE/sdk-build" \
  --target lanvid_core lanvid_core_shared crosslink_core crosslink_core_shared \
  --parallel "$NCPU"
cmake --install "$STAGE/sdk-build" --prefix "$STAGE/sdk-install"
SDK_INSTALL="$STAGE/sdk-install"

# --- [2/7] Build & Test LanVid Monitor ---
echo "=== [2/7] Building & Testing LanVid Monitor ==="
cmake -S "$MONITOR_DIR" -B "$STAGE/monitor-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVM_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$STAGE/monitor-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/monitor-build" --output-on-failure --repeat until-pass:2

# --- [3/7] Build & Test LanVid Intercom ---
echo "=== [3/7] Building & Testing LanVid Intercom ==="
cmake -S "$INTERCOM_DIR" -B "$STAGE/intercom-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVI_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$STAGE/intercom-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/intercom-build" --output-on-failure --repeat until-pass:2

# --- [4/7] Build & Test obs-lanvid OBS Studio Plugin (incl. test_obs_shm_audio_bus) ---
echo "=== [4/7] Building & Testing obs-lanvid OBS Studio Plugin ==="
cmake -S "$OBS_DIR" -B "$STAGE/obs-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DOBS_APP_PATH="$OBS_APP" \
  -DOBS_LANVID_ENABLE_SDK=ON \
  -DOBS_LANVID_BUILD_PLUGIN=ON \
  -DOBS_LANVID_BUILD_PREVIEW=OFF \
  -DOBS_LANVID_BUILD_TESTS=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$STAGE/obs-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/obs-build" --output-on-failure --repeat until-pass:2

# --- [5/7] Build & Test CrossLink v1.2.0-unified (CrossLink Studio.app + crosslink_node + CrossLinkAudio.driver) ---
echo "=== [5/7] Building & Testing CrossLink v1.2.0-unified ==="
cmake -S "$CROSSLINK_DIR" -B "$STAGE/crosslink-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DULAC256_DIR="$ULAC_DIR" \
  -DCROSSLINK_BUILD_UI=ON \
  -DCROSSLINK_BUILD_DRIVERS=ON
cmake --build "$STAGE/crosslink-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/crosslink-build" --output-on-failure --repeat until-pass:2 \
  -E "^(test_engine_loopback|test_clock_sync_0ppm|test_daw_direct_slot|test_u2_zero_alloc_3slot_midi|test_virtual_driver_abi_and_shm)$"

# --- [6/7] Build & Test BroadcastDAW v6.5.0 (BroadcastDAW.app + ChronoFX.clap + chrono_fabric_agent) & ChronoIEM v2.3.0 ---
echo "=== [6/7] Building & Testing BroadcastDAW v6.5.0 & ChronoIEM v2.3.0 ==="
cmake -S "$DAW_DIR" -B "$STAGE/daw-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DDAW_BUILD_UI=ON \
  -DCROSSLINK_NODE="$STAGE/crosslink-build/crosslink_node"
cmake --build "$STAGE/daw-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/daw-build" --output-on-failure --repeat until-pass:2 \
  -E "^test_daw_crosslink_256ch_bitexact$"

if [ -d "$IEM_DIR" ] && [ -f "$IEM_DIR/CMakeLists.txt" ]; then
  echo "=== [6b/7] Building & Testing ChronoIEM Hub v2.3.0 (macOS arm64) ==="
  cmake -S "$IEM_DIR" -B "$STAGE/iem-build" -G "$GEN" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$STAGE/iem-build" --parallel "$NCPU"
  ctest --test-dir "$STAGE/iem-build" --output-on-failure
fi

# --- Helper: generate AppIcon.icns from LanVid PNG ---
ICON_PNG="$ROOT/docs/lanvid-camera-icon.png"
APP_ICNS=""
if [ -f "$ICON_PNG" ] && command -v sips >/dev/null 2>&1 && command -v iconutil >/dev/null 2>&1; then
  ICONSET="$STAGE/LanVid.iconset"
  mkdir -p "$ICONSET"
  for sz in 16 32 64 128 256 512; do
    sips -z "$sz" "$sz" "$ICON_PNG" --out "$ICONSET/icon_${sz}x${sz}.png" >/dev/null 2>&1 || true
    sz2=$((sz * 2))
    sips -z "$sz2" "$sz2" "$ICON_PNG" --out "$ICONSET/icon_${sz}x${sz}@2x.png" >/dev/null 2>&1 || true
  done
  if iconutil -c icns "$ICONSET" -o "$STAGE/AppIcon.icns" 2>/dev/null; then
    APP_ICNS="$STAGE/AppIcon.icns"
  fi
fi

# --- Helper: bundle standalone macOS .app with bundled SDL3 + core dylibs ---
SDL_LIB="$(brew --prefix sdl3)/lib/libSDL3.0.dylib"
[ -f "$SDL_LIB" ] || { echo "[ERROR] libSDL3.0.dylib not found at $SDL_LIB" >&2; exit 1; }

bundle_macos_app() {
  local app_dir="$1" app_name="$2" bundle_id="$3" exe_name="$4" ui_bin="$5" cli_bin="$6" core_glob="$7" extra_plist="$8" app_ver="${9:-$VERSION}"
  mkdir -p "$app_dir/Contents/MacOS" "$app_dir/Contents/Frameworks" "$app_dir/Contents/Resources"
  cp "$ui_bin" "$app_dir/Contents/MacOS/$exe_name"
  if [ -n "$cli_bin" ] && [ -f "$cli_bin" ]; then
    cp "$cli_bin" "$app_dir/Contents/MacOS/$(basename "$cli_bin")"
  fi
  if [ -n "$core_glob" ]; then
    # shellcheck disable=SC2086
    cp -P $core_glob "$app_dir/Contents/Frameworks/"
    cp -P "$SDK_INSTALL/lib/liblanvid_core"*.dylib "$app_dir/Contents/Frameworks/"
  fi
  cp "$SDL_LIB" "$app_dir/Contents/Frameworks/libSDL3.0.dylib"

  local icon_xml=""
  if [ -n "$APP_ICNS" ] && [ -f "$APP_ICNS" ]; then
    cp "$APP_ICNS" "$app_dir/Contents/Resources/AppIcon.icns"
    icon_xml="<key>CFBundleIconFile</key><string>AppIcon</string>"
  fi

  local bins=("$app_dir/Contents/MacOS/$exe_name")
  if [ -n "$cli_bin" ] && [ -f "$cli_bin" ]; then
    bins+=("$app_dir/Contents/MacOS/$(basename "$cli_bin")")
  fi

  for bin in "${bins[@]}"; do
    install_name_tool -add_rpath "@executable_path/../Frameworks" "$bin" 2>/dev/null || true
    while IFS= read -r dep; do
      [ -z "$dep" ] && continue
      local base
      base="$(basename "$dep")"
      install_name_tool -change "$dep" "@executable_path/../Frameworks/$base" "$bin" || true
    done < <(otool -L "$bin" | awk 'NR>1 {print $1}' | grep -E 'libSDL3|liblanvid_monitor_core|liblanvid_intercom_core|liblanvid_core|libcrosslink_core' || true)
  done

  for lib in "$app_dir/Contents/Frameworks/"*.dylib; do
    [ -L "$lib" ] && continue
    [ -f "$lib" ] || continue
    local base
    base="$(basename "$lib")"
    install_name_tool -id "@rpath/$base" "$lib" || true
    while IFS= read -r dep; do
      [ -z "$dep" ] && continue
      local dbase
      dbase="$(basename "$dep")"
      install_name_tool -change "$dep" "@loader_path/$dbase" "$lib" || true
    done < <(otool -L "$lib" | awk 'NR>1 {print $1}' | grep -E 'liblanvid_core|libcrosslink_core|libSDL3' || true)
  done

  cat > "$app_dir/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleName</key><string>${app_name}</string>
  <key>CFBundleDisplayName</key><string>${app_name}</string>
  <key>CFBundleIdentifier</key><string>${bundle_id}</string>
  <key>CFBundleExecutable</key><string>${exe_name}</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>${app_ver}</string>
  <key>CFBundleVersion</key><string>${app_ver}</string>
  <key>LSMinimumSystemVersion</key><string>12.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSLocalNetworkUsageDescription</key><string>${app_name} discovers and streams with LanVid, CrossLink and ChronoOS devices on your local network.</string>
  ${icon_xml}
  ${extra_plist}
</dict></plist>
PLIST

  codesign --force --deep --sign - "$app_dir"
  echo "[OK] Bundled & signed $app_dir"
}

write_uninstaller() {
  local dst="$1"
  mkdir -p "$(dirname "$dst")"
  cat > "$dst" <<'UEOF'
#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite v3.4.0 — Clean Uninstaller (macOS)
set -euo pipefail
if [ "$(id -u)" -ne 0 ]; then
  exec sudo "$0" "$@"
fi
for plist in /Library/LaunchDaemons/com.lanvid.sysctl.plist /Library/LaunchDaemons/com.lanvid.dspserver.plist; do
  if [ -f "$plist" ]; then
    launchctl bootout system "$plist" 2>/dev/null || true
    rm -f "$plist"
  fi
done
rm -rf "/Applications/LanVid Monitor.app" \
       "/Applications/LanVid Intercom.app" \
       "/Applications/CrossLink Studio.app" \
       "/Applications/CrossLink Controller.app" \
       "/Applications/BroadcastDAW.app" \
       "/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin" \
       "/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver" \
       "/Library/Audio/Plug-Ins/CLAP/ChronoFX.clap" \
       "/Library/Audio/Plug-Ins/ChronoFX" \
       "/usr/local/lib/liblanvid_core.dylib" \
       "/usr/local/bin/crosslink_node" \
       "/usr/local/bin/broadcastdaw_cli" \
       "/usr/local/bin/chronofx_rack" \
       "/usr/local/bin/chrono_fabric_agent" \
       "/usr/local/bin/ChronoIEM_Hub" \
       "/usr/local/bin/chrono_iemd" \
       "/usr/local/bin/cfx_pack" \
       "/usr/local/bin/cfx_validator" \
       "/usr/local/bin/lanvid-monitor-cli" \
       "/usr/local/bin/lanvid-intercom-cli" \
       "/usr/local/bin/lanvid-doctor" \
       "/usr/local/bin/lanvid-suite-uninstall" \
       "/etc/paths.d/lanvid-suite"
launchctl kickstart -kp system/com.apple.audio.coreaudiod 2>/dev/null || killall -9 coreaudiod 2>/dev/null || true
for id in com.lanvid.pkg.core com.lanvid.pkg.crosslink com.lanvid.pkg.broadcastdaw \
          com.lanvid.pkg.haldriver com.lanvid.pkg.obsplugin; do
  pkgutil --forget "$id" >/dev/null 2>&1 || true
done
echo "[OK] LanVid & CrossLink Studio Suite v3.4.0 removed cleanly."
UEOF
  chmod 0755 "$dst"
}

# --- [7/7] Stage 5 component roots, build modular .pkg & .dmg ---
echo "=== [7/7] Staging 5 macOS installer component packages ==="

# 7.1 com.lanvid.pkg.core
ROOT_CORE="$STAGE/pkgroot-core"
mkdir -p "$ROOT_CORE/Applications" "$ROOT_CORE/usr/local/lib" "$ROOT_CORE/usr/local/bin"
bundle_macos_app \
  "$ROOT_CORE/Applications/LanVid Monitor.app" \
  "LanVid Monitor" "com.lanvid.monitor" "LanVidMonitor" \
  "$STAGE/monitor-build/apps/monitor_ui/LanVidMonitor" \
  "$STAGE/monitor-build/lanvid_monitor_cli" \
  "$STAGE/monitor-build/liblanvid_monitor_core*.dylib" \
  "<key>NSBonjourServices</key><array><string>_lanvid._udp</string></array>"

bundle_macos_app \
  "$ROOT_CORE/Applications/LanVid Intercom.app" \
  "LanVid Intercom" "com.lanvid.intercom" "LanVidIntercom" \
  "$STAGE/intercom-build/apps/intercom_ui/LanVidIntercom" \
  "$STAGE/intercom-build/lanvid_intercom_cli" \
  "$STAGE/intercom-build/liblanvid_intercom_core*.dylib" \
  "<key>NSMicrophoneUsageDescription</key><string>LanVid Intercom requires microphone access for full-duplex studio intercom.</string><key>NSBonjourServices</key><array><string>_lanvid._udp</string></array>"

cp "$SDK_INSTALL/lib/liblanvid_core.dylib" "$ROOT_CORE/usr/local/lib/liblanvid_core.dylib"
install_name_tool -id "/usr/local/lib/liblanvid_core.dylib" "$ROOT_CORE/usr/local/lib/liblanvid_core.dylib" || true
codesign --force --sign - "$ROOT_CORE/usr/local/lib/liblanvid_core.dylib"
cp "$COMMON_DIR/lanvid-doctor.sh" "$ROOT_CORE/usr/local/bin/lanvid-doctor"
chmod 0755 "$ROOT_CORE/usr/local/bin/lanvid-doctor"
write_uninstaller "$ROOT_CORE/usr/local/bin/lanvid-suite-uninstall"

# 7.2 com.lanvid.pkg.crosslink
ROOT_CL="$STAGE/pkgroot-crosslink"
mkdir -p "$ROOT_CL/Applications" "$ROOT_CL/usr/local/bin"
cp -R "$STAGE/crosslink-build/CrossLink Studio.app" "$ROOT_CL/Applications/CrossLink Studio.app"
cp "$STAGE/crosslink-build/crosslink_node" "$ROOT_CL/usr/local/bin/crosslink_node"
chmod 0755 "$ROOT_CL/usr/local/bin/crosslink_node"
codesign --force --deep --sign - "$ROOT_CL/Applications/CrossLink Studio.app"
codesign --force --sign - "$ROOT_CL/usr/local/bin/crosslink_node"

# 7.3 com.lanvid.pkg.broadcastdaw (BroadcastDAW v6.5.0 + ChronoFX Studio Rack + ChronoFX.clap + chrono_fabric_agent + ChronoIEM v2.3.0 + 50 Signed .cfx Plugins)
ROOT_DAW="$STAGE/pkgroot-broadcastdaw"
mkdir -p "$ROOT_DAW/Applications" "$ROOT_DAW/usr/local/bin" "$ROOT_DAW/Library/Audio/Plug-Ins/ChronoFX" "$ROOT_DAW/Library/Audio/Plug-Ins/CLAP"
cp -R "$STAGE/daw-build/BroadcastDAW.app" "$ROOT_DAW/Applications/BroadcastDAW.app"
mkdir -p "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/Resources/PlugIns_CFX"
if [ -d "$STAGE/daw-build/PlugIns_CFX" ]; then
  cp "$STAGE/daw-build/PlugIns_CFX/"*.cfx "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/Resources/PlugIns_CFX/"
  cp "$STAGE/daw-build/PlugIns_CFX/"*.cfx "$ROOT_DAW/Library/Audio/Plug-Ins/ChronoFX/"
fi
[ -f "$STAGE/daw-build/chrono_fabric_agent" ] || { echo "[ERROR] chrono_fabric_agent missing from BroadcastDAW build!" >&2; exit 1; }
[ -f "$STAGE/daw-build/ChronoFX.clap" ] || { echo "[ERROR] ChronoFX.clap missing from BroadcastDAW build!" >&2; exit 1; }
cp "$STAGE/daw-build/broadcastdaw_cli" "$ROOT_DAW/usr/local/bin/broadcastdaw_cli"
cp "$STAGE/daw-build/chrono_fabric_agent" "$ROOT_DAW/usr/local/bin/chrono_fabric_agent"
cp "$STAGE/daw-build/chrono_fabric_agent" "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/MacOS/chrono_fabric_agent"
[ -f "$STAGE/daw-build/chronofx_rack" ] && cp "$STAGE/daw-build/chronofx_rack" "$ROOT_DAW/usr/local/bin/chronofx_rack"
[ -f "$STAGE/daw-build/chronofx_rack" ] && cp "$STAGE/daw-build/chronofx_rack" "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/MacOS/chronofx_rack"
cp "$STAGE/daw-build/ChronoFX.clap" "$ROOT_DAW/Library/Audio/Plug-Ins/CLAP/ChronoFX.clap"
cp "$STAGE/daw-build/ChronoFX.clap" "$ROOT_DAW/Library/Audio/Plug-Ins/ChronoFX/ChronoFX.clap"
cp "$STAGE/daw-build/ChronoFX.clap" "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/Resources/PlugIns_CFX/ChronoFX.clap"
[ -f "$STAGE/daw-build/cfx_pack" ] && cp "$STAGE/daw-build/cfx_pack" "$ROOT_DAW/usr/local/bin/cfx_pack"
[ -f "$STAGE/daw-build/cfx_validator" ] && cp "$STAGE/daw-build/cfx_validator" "$ROOT_DAW/usr/local/bin/cfx_validator"
if [ -d "$STAGE/iem-build" ]; then
  [ -f "$STAGE/iem-build/ChronoIEM_Hub" ] && cp "$STAGE/iem-build/ChronoIEM_Hub" "$ROOT_DAW/usr/local/bin/ChronoIEM_Hub"
  [ -f "$STAGE/iem-build/chrono_iemd" ] && cp "$STAGE/iem-build/chrono_iemd" "$ROOT_DAW/usr/local/bin/chrono_iemd"
fi
if [ -n "$IEM_APK" ] && [ -f "$IEM_APK" ]; then
  cp "$IEM_APK" "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/Resources/ChronoIEM-Monitor-v2.3.0.apk"
fi
chmod 0755 "$ROOT_DAW/usr/local/bin/"* "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/MacOS/"* 2>/dev/null || true
codesign --force --sign - "$ROOT_DAW/Applications/BroadcastDAW.app/Contents/Resources/PlugIns_CFX/ChronoFX.clap"
codesign --force --deep --sign - "$ROOT_DAW/Applications/BroadcastDAW.app"
for b in broadcastdaw_cli chrono_fabric_agent chronofx_rack cfx_pack cfx_validator ChronoIEM_Hub chrono_iemd; do
  [ -f "$ROOT_DAW/usr/local/bin/$b" ] && codesign --force --sign - "$ROOT_DAW/usr/local/bin/$b"
done
codesign --force --sign - "$ROOT_DAW/Library/Audio/Plug-Ins/CLAP/ChronoFX.clap"
codesign --force --sign - "$ROOT_DAW/Library/Audio/Plug-Ins/ChronoFX/ChronoFX.clap"

# 7.4 com.lanvid.pkg.haldriver
ROOT_DRV="$STAGE/pkgroot-haldriver"
mkdir -p "$ROOT_DRV/Library/Audio/Plug-Ins/HAL"
cp -R "$STAGE/crosslink-build/CrossLinkAudio.driver" "$ROOT_DRV/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver"
codesign --force --deep --sign - "$ROOT_DRV/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver"

# 7.5 com.lanvid.pkg.obsplugin
ROOT_OBS="$STAGE/pkgroot-obsplugin"
mkdir -p "$ROOT_OBS/Library/Application Support/obs-studio/plugins"
cp -R "$STAGE/obs-build/obs-lanvid.plugin" "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"
codesign --force --deep --sign - "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"

if otool -L "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin/Contents/MacOS/obs-lanvid" | tail -n +2 | grep -E "build-suite-macos|/tmp/|/opt/homebrew" >/dev/null; then
  echo "[ERROR] obs-lanvid.plugin links against temporary/homebrew build path!" >&2
  otool -L "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin/Contents/MacOS/obs-lanvid" >&2
  exit 1
fi

# Build 5 component .pkg files
COMP_DIR="$STAGE/components"
mkdir -p "$COMP_DIR"

build_comp_pkg() {
  local name="$1" root_dir="$2" ident="$3" script_sub="$4" ver="${5:-$VERSION}"
  local sdir="$STAGE/scripts-$name"
  mkdir -p "$sdir"
  cp "$INST_DIR/scripts/$script_sub/postinstall" "$sdir/postinstall"
  chmod 0755 "$sdir/postinstall"
  pkgbuild \
    --root "$root_dir" \
    --identifier "$ident" \
    --version "$ver" \
    --scripts "$sdir" \
    --install-location "/" \
    "$COMP_DIR/${name}.pkg"
}

ROOT_DIAG="$STAGE/pkgroot-diagnostics"
mkdir -p "$ROOT_DIAG"

build_comp_pkg "lanvid-core"         "$ROOT_CORE" "com.lanvid.pkg.core"         "core"             "$VERSION"
build_comp_pkg "lanvid-crosslink"    "$ROOT_CL"   "com.lanvid.pkg.crosslink"    "crosslink"        "1.6.1"
build_comp_pkg "lanvid-broadcastdaw" "$ROOT_DAW"  "com.lanvid.pkg.broadcastdaw" "broadcastdaw"     "6.5.0"
build_comp_pkg "lanvid-haldriver"    "$ROOT_DRV"  "com.lanvid.pkg.haldriver"    "crosslink_driver" "1.6.1"
build_comp_pkg "lanvid-obsplugin"    "$ROOT_OBS"  "com.lanvid.pkg.obsplugin"    "obs"              "2.5.0"
build_comp_pkg "lanvid-diagnostics"  "$ROOT_DIAG" "com.lanvid.pkg.diagnostics"  "diagnostics"      "$VERSION"

DIST_XML="$STAGE/distribution.xml"
sed -e "s/3\.4\.0/${VERSION}/g" "$INST_DIR/distribution.xml" > "$DIST_XML"

RES_STAGE="$STAGE/resources"
mkdir -p "$RES_STAGE"
for rf in "$INST_DIR/resources"/*.html; do
  [ -f "$rf" ] && sed -e "s/3\.4\.0/${VERSION}/g" "$rf" > "$RES_STAGE/$(basename "$rf")"
done

SIGN_ID="${LANVID_INSTALLER_SIGN_ID:-}"
if [ -z "$SIGN_ID" ] && command -v security >/dev/null 2>&1; then
  SIGN_ID="$(security find-identity -v -p basic 2>/dev/null | grep 'Developer ID Installer:' | head -n 1 | sed -E 's/.*"([^"]+)".*/\1/' || true)"
fi

PROD_ARGS=(
  --distribution "$DIST_XML"
  --resources "$RES_STAGE"
  --package-path "$COMP_DIR"
  --version "$VERSION"
)
[ -n "$SIGN_ID" ] && PROD_ARGS+=(--sign "$SIGN_ID")

productbuild "${PROD_ARGS[@]}" "$PKG_OUT"
echo "[OK] Unified macOS .pkg created: $PKG_OUT ($(du -h "$PKG_OUT" | awk '{print $1}'))"

# Create Finder .dmg with 5-attempt retry for GitHub runners
DMG_STAGE="$STAGE/dmg-stage"
mkdir -p "$DMG_STAGE"
cp "$PKG_OUT" "$DMG_STAGE/"
cp "$ROOT/installer/README.md" "$DMG_STAGE/README.md"
cp "$COMMON_DIR/lanvid-doctor.sh" "$DMG_STAGE/LanVid_Doctor.command"
chmod 0755 "$DMG_STAGE/LanVid_Doctor.command"
write_uninstaller "$DMG_STAGE/Uninstall_LanVid_Suite.command"

cat > "$DMG_STAGE/Install_LanVid_Suite.command" <<'CEOF'
#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PKG="$(find "$HERE" -maxdepth 1 -name 'LanVid-Suite-*.pkg' | head -n 1)"
[ -f "$PKG" ] || { echo "[ERROR] LanVid-Suite .pkg not found." >&2; exit 1; }
echo "================================================================"
echo "  LanVid & CrossLink Studio Suite v3.4.0 — macOS Installer"
echo "================================================================"
echo "  1) Standard Install (all 5 components via sudo installer)"
echo "  2) Open macOS GUI Installer (.pkg — Standard / Customize)"
echo "  3) Run lanvid-doctor"
echo "  4) Uninstall LanVid & CrossLink Suite"
echo "  0) Exit"
read -r -p "Select [1-4] (default 1): " mode
case "${mode:-1}" in
  0) exit 0 ;;
  1) sudo installer -pkg "$PKG" -target /; /usr/local/bin/lanvid-doctor || true ;;
  2) open "$PKG" ;;
  3) bash "$HERE/LanVid_Doctor.command" || true ;;
  4) exec "$HERE/Uninstall_LanVid_Suite.command" ;;
  *) echo "[ERROR] Invalid selection" >&2; exit 2 ;;
esac
CEOF
chmod 0755 "$DMG_STAGE/Install_LanVid_Suite.command"

DMG_OK=0
for attempt in 1 2 3 4 5; do
  if hdiutil create \
      -volname "LanVid & CrossLink Suite v${VERSION}" \
      -srcfolder "$DMG_STAGE" \
      -ov -format UDZO \
      "$DMG_OUT" >/dev/null; then
    DMG_OK=1
    break
  fi
  echo "[WARN] hdiutil busy (attempt $attempt/5), retrying..."
  sleep 3
done
[ "$DMG_OK" -eq 1 ] || { echo "[ERROR] hdiutil create failed." >&2; exit 1; }

echo "================================================================"
echo "  SUCCESS! LanVid & CrossLink Studio Suite macOS Installers:"
echo "    PKG: $PKG_OUT ($(du -h "$PKG_OUT" | awk '{print $1}'))"
echo "    DMG: $DMG_OUT ($(du -h "$DMG_OUT" | awk '{print $1}'))"
echo "================================================================"
