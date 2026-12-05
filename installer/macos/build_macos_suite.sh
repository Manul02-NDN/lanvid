#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite — Unified Zero-Config macOS Installer Builder (.pkg + .dmg)
#
# Packages ALL LanVid + CrossLink components into a single native macOS .pkg & .dmg with BOTH:
#   - Automatic (Standard Install): 1-click installs everything + zero-config OS setup & doctor
#   - Manual Selection (Customize / Terminal checklist): pick individual components
#
# Components (8):
#   1. LanVid Monitor           (/Applications/LanVid Monitor.app + lanvid-monitor-cli)
#   2. LanVid Intercom          (/Applications/LanVid Intercom.app + lanvid-intercom-cli)
#   3. obs-lanvid Plugin        (/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin)
#   4. CrossLink Controller     (/Applications/CrossLink Controller.app)
#   5. CrossLink 64ch Driver    (/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver, Universal)
#   6. LanVid + CrossLink SDKs  (/usr/local/LanVidSDK + /usr/local/CrossLinkSDK + XCFrameworks)
#   7. LanVid Camera APK        (/usr/local/share/lanvid + ~/Downloads/LanVid-Camera)
#   8. Zero-Config OS + Doctor  (16 MB UDP sysctl + LaunchDaemon, Firewall, PATH, lanvid-doctor)
#
# Usage:
#   ./installer/macos/build_macos_suite.sh \
#     [--monitor-dir DIR] [--intercom-dir DIR] [--obs-dir DIR] [--crosslink-dir DIR] \
#     [--obs-app /Applications/OBS.app] [--android-apk FILE] \
#     [--out-dir DIR] [--skip-xcframework] [--version 3.1.0]

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
INST_DIR="$ROOT/installer/macos"
COMMON_DIR="$ROOT/installer/common"
VERSION="$(sed -n 's/^project(lanvid VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -n 1)"
VERSION="${VERSION:-3.1.0}"

MONITOR_DIR="${LANVID_MONITOR_DIR:-$HOME/Downloads/LanVid Monitor}"
INTERCOM_DIR="${LANVID_INTERCOM_DIR:-$HOME/Documents/LanVid Intercom}"
OBS_DIR="${LANVID_OBS_DIR:-$HOME/Downloads/LanVid}"
CROSSLINK_DIR="${CROSSLINK_DIR:-$HOME/Downloads/CrossLink}"
OBS_APP="${OBS_APP_PATH:-/Applications/OBS.app}"
ANDROID_APK="${LANVID_ANDROID_APK:-}"
OUT_DIR="$ROOT/dist/suite"
SKIP_XCFRAMEWORK=0

while [ $# -gt 0 ]; do
  case "$1" in
    --monitor-dir) MONITOR_DIR="$2"; shift 2 ;;
    --intercom-dir) INTERCOM_DIR="$2"; shift 2 ;;
    --obs-dir) OBS_DIR="$2"; shift 2 ;;
    --crosslink-dir) CROSSLINK_DIR="$2"; shift 2 ;;
    --obs-app) OBS_APP="$2"; shift 2 ;;
    --android-apk) ANDROID_APK="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --version) VERSION="$2"; shift 2 ;;
    --skip-xcframework) SKIP_XCFRAMEWORK=1; shift ;;
    -h|--help)
      sed -n '2,26p' "$0"
      exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ "$(uname -s)" != "Darwin" ]; then
  echo "[ERROR] build_macos_suite.sh must be run on macOS." >&2
  exit 1
fi

for req in cmake lipo install_name_tool otool pkgbuild productbuild hdiutil codesign; do
  command -v "$req" >/dev/null 2>&1 || { echo "[ERROR] Missing macOS tool: $req" >&2; exit 1; }
done

[ -d "$MONITOR_DIR" ]   || { echo "[ERROR] LanVid Monitor repo not found: $MONITOR_DIR" >&2; exit 1; }
[ -d "$INTERCOM_DIR" ]  || { echo "[ERROR] LanVid Intercom repo not found: $INTERCOM_DIR" >&2; exit 1; }
[ -d "$OBS_DIR" ]       || { echo "[ERROR] obs-lanvid repo not found: $OBS_DIR" >&2; exit 1; }
[ -d "$CROSSLINK_DIR" ] || { echo "[ERROR] CrossLink repo not found: $CROSSLINK_DIR" >&2; exit 1; }
[ -d "$OBS_APP" ]       || { echo "[ERROR] OBS.app not found: $OBS_APP" >&2; exit 1; }

CL_VERSION="$(sed -n 's/^project(CrossLinkController VERSION \([0-9.]*\).*/\1/p' "$CROSSLINK_DIR/CMakeLists.txt" | head -n 1)"
CL_VERSION="${CL_VERSION:-3.1.1}"

NCPU="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
GEN="Unix Makefiles"; command -v ninja >/dev/null 2>&1 && GEN="Ninja"

STAGE="$ROOT/build-suite-macos"
PKG_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-macOS-arm64.pkg"
DMG_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-macOS-arm64.dmg"

rm -rf "$STAGE"
mkdir -p "$STAGE" "$OUT_DIR"

echo "================================================================"
echo "  Building LanVid & CrossLink Studio Suite v${VERSION} (macOS)"
echo "  Monitor   : $MONITOR_DIR"
echo "  Intercom  : $INTERCOM_DIR"
echo "  OBS       : $OBS_DIR (OBS.app: $OBS_APP)"
echo "  CrossLink : $CROSSLINK_DIR (v${CL_VERSION})"
echo "  Output    : $OUT_DIR"
echo "================================================================"

# --- [1/8] Build Universal LanVid Video + CrossLink Audio SDKs (arm64 NEON + x86_64 AVX2) ---
echo "=== [1/8] Building Universal LanVid Video + CrossLink Audio SDKs ==="
build_sdk_slice() {
  local arch="$1" neon="$2" avx2="$3"
  cmake -S "$ROOT" -B "$STAGE/sdk-build-$arch" -G "$GEN" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES="$arch" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
    -DLANVID_SDK_COMPONENTS=ALL \
    -DLANVID_SDK_CORE_ONLY=ON \
    -DLANVID_BUILD_SHARED=ON \
    -DLANVID_BUILD_TESTS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DLANVID_ENABLE_NEON="$neon" \
    -DLANVID_ENABLE_AVX2="$avx2"
  cmake --build "$STAGE/sdk-build-$arch" \
    --target lanvid_core lanvid_core_shared crosslink_core crosslink_core_shared \
    --parallel "$NCPU"
  cmake --install "$STAGE/sdk-build-$arch" --prefix "$STAGE/sdk-install-$arch"
}

build_sdk_slice "arm64"  "ON"  "OFF"
build_sdk_slice "x86_64" "OFF" "ON"

mkdir -p "$STAGE/universal-lib"
make_universal() {
  local base="$1"
  lipo -create "$STAGE/sdk-install-arm64/lib/${base}.dylib" "$STAGE/sdk-install-x86_64/lib/${base}.dylib" \
    -output "$STAGE/universal-lib/${base}.dylib"
  lipo -create "$STAGE/sdk-install-arm64/lib/${base}.a" "$STAGE/sdk-install-x86_64/lib/${base}.a" \
    -output "$STAGE/universal-lib/${base}.a"
  install_name_tool -id "/usr/local/lib/${base}.dylib" "$STAGE/universal-lib/${base}.dylib"
  codesign --force --sign - "$STAGE/universal-lib/${base}.dylib"
}
make_universal "liblanvid_core"
make_universal "libcrosslink_core"

if [ -f "$STAGE/sdk-install-arm64/lib/libopus.a" ] && [ -f "$STAGE/sdk-install-x86_64/lib/libopus.a" ]; then
  lipo -create "$STAGE/sdk-install-arm64/lib/libopus.a" "$STAGE/sdk-install-x86_64/lib/libopus.a" \
    -output "$STAGE/universal-lib/libopus.a"
fi

if [ "$SKIP_XCFRAMEWORK" -eq 0 ]; then
  echo "=== Building Apple XCFrameworks (LanVidCore + CrossLinkCore) ==="
  bash "$ROOT/sdk/apple/build_xcframework.sh" --protocol all
fi

SDK_ARM64="$STAGE/sdk-install-arm64"
OPUS_CACHE="$STAGE/sdk-build-arm64/_deps/opus-src"

# --- [2/8] Build LanVid Monitor ---
echo "=== [2/8] Building & Testing LanVid Monitor ==="
cmake -S "$MONITOR_DIR" -B "$STAGE/monitor-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVM_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_ARM64"
cmake --build "$STAGE/monitor-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/monitor-build" --output-on-failure --repeat until-pass:2

# --- [3/8] Build LanVid Intercom ---
echo "=== [3/8] Building & Testing LanVid Intercom ==="
cmake -S "$INTERCOM_DIR" -B "$STAGE/intercom-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVI_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_ARM64"
cmake --build "$STAGE/intercom-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/intercom-build" --output-on-failure --repeat until-pass:2

# --- [4/8] Build obs-lanvid OBS Studio Plugin ---
echo "=== [4/8] Building & Testing obs-lanvid OBS Studio Plugin ==="
cmake -S "$OBS_DIR" -B "$STAGE/obs-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DOBS_APP_PATH="$OBS_APP" \
  -DOBS_LANVID_ENABLE_SDK=ON \
  -DOBS_LANVID_BUILD_PLUGIN=ON \
  -DOBS_LANVID_BUILD_PREVIEW=OFF \
  -DOBS_LANVID_BUILD_TESTS=ON \
  -DLANVID_SDK_DIR="$SDK_ARM64"
cmake --build "$STAGE/obs-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/obs-build" --output-on-failure --repeat until-pass:2

# --- [5/8] Build CrossLink Controller + Universal 64ch CoreAudio HAL Driver ---
echo "=== [5/8] Building & Testing CrossLink Controller + CrossLinkAudio.driver ==="
CL_CMAKE_EXTRA=()
[ -d "$OPUS_CACHE" ] && CL_CMAKE_EXTRA+=("-DFETCHCONTENT_SOURCE_DIR_OPUS=$OPUS_CACHE")
cmake -S "$CROSSLINK_DIR" -B "$STAGE/crosslink-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCROSSLINK_BUILD_DRIVERS=ON \
  -DCROSSLINK_SDK_SOURCE_DIR="$ROOT" \
  "${CL_CMAKE_EXTRA[@]}"
cmake --build "$STAGE/crosslink-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/crosslink-build" --output-on-failure --repeat until-pass:2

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
    cp -P "$SDK_ARM64/lib/liblanvid_core"*.dylib "$app_dir/Contents/Frameworks/"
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
  <key>NSLocalNetworkUsageDescription</key><string>${app_name} discovers and streams with LanVid and CrossLink studio devices on your local network.</string>
  ${icon_xml}
  ${extra_plist}
</dict></plist>
PLIST

  codesign --force --deep --sign - "$app_dir"
  echo "[OK] Bundled $app_dir"
}

# --- [6/8] Stage all 8 installer component roots ---
echo "=== [6/8] Staging 8 macOS installer component packages ==="

# 6.1 LanVid Monitor
ROOT_MON="$STAGE/pkgroot-monitor"
bundle_macos_app \
  "$ROOT_MON/Applications/LanVid Monitor.app" \
  "LanVid Monitor" \
  "com.lanvid.monitor" \
  "LanVidMonitor" \
  "$STAGE/monitor-build/apps/monitor_ui/LanVidMonitor" \
  "$STAGE/monitor-build/lanvid_monitor_cli" \
  "$STAGE/monitor-build/liblanvid_monitor_core*.dylib" \
  "<key>NSBonjourServices</key><array><string>_lanvid._udp</string></array>"

# 6.2 LanVid Intercom
ROOT_INT="$STAGE/pkgroot-intercom"
bundle_macos_app \
  "$ROOT_INT/Applications/LanVid Intercom.app" \
  "LanVid Intercom" \
  "com.lanvid.intercom" \
  "LanVidIntercom" \
  "$STAGE/intercom-build/apps/intercom_ui/LanVidIntercom" \
  "$STAGE/intercom-build/lanvid_intercom_cli" \
  "$STAGE/intercom-build/liblanvid_intercom_core*.dylib" \
  "<key>NSMicrophoneUsageDescription</key><string>LanVid Intercom requires microphone access for full-duplex studio intercom.</string><key>NSBonjourServices</key><array><string>_lanvid._udp</string></array>"

# 6.3 obs-lanvid OBS Studio Plugin
ROOT_OBS="$STAGE/pkgroot-obs"
mkdir -p "$ROOT_OBS/Library/Application Support/obs-studio/plugins"
cp -R "$STAGE/obs-build/obs-lanvid.plugin" "$ROOT_OBS/Library/Application Support/obs-studio/plugins/"
codesign --force --deep --sign - "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"

if otool -L "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin/Contents/MacOS/obs-lanvid" | tail -n +2 | grep -E "build-suite-macos|/tmp/|/opt/homebrew" >/dev/null; then
  echo "[ERROR] obs-lanvid.plugin links against temporary/homebrew build path!" >&2
  otool -L "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin/Contents/MacOS/obs-lanvid" >&2
  exit 1
fi

# 6.4 CrossLink Controller.app
ROOT_CL="$STAGE/pkgroot-crosslink"
bundle_macos_app \
  "$ROOT_CL/Applications/CrossLink Controller.app" \
  "CrossLink Controller" \
  "com.crosslink.controller" \
  "CrossLinkController" \
  "$STAGE/crosslink-build/CrossLinkController" \
  "" \
  "" \
  "<key>NSMicrophoneUsageDescription</key><string>CrossLink Controller requires audio access for 64-channel AoIP routing and monitoring.</string><key>NSBonjourServices</key><array><string>_crosslink._udp</string></array>" \
  "$CL_VERSION"

# 6.5 CrossLink Virtual 64ch CoreAudio HAL Driver (Universal arm64 + x86_64)
ROOT_DRV="$STAGE/pkgroot-crosslink-driver"
mkdir -p "$ROOT_DRV/Library/Audio/Plug-Ins/HAL"
cp -R "$STAGE/crosslink-build/CrossLinkAudio.driver" "$ROOT_DRV/Library/Audio/Plug-Ins/HAL/"
codesign --force --deep --sign - "$ROOT_DRV/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver"

# 6.6 LanVid Video SDK + CrossLink Audio SDK
ROOT_SDK="$STAGE/pkgroot-sdk"
LV_STAGE="$ROOT_SDK/usr/local/LanVidSDK"
CL_STAGE="$ROOT_SDK/usr/local/CrossLinkSDK"
mkdir -p "$LV_STAGE/include/lanvid" "$LV_STAGE/lib/cmake/LanVidSDK" "$LV_STAGE/lib/pkgconfig" \
         "$LV_STAGE/apple" "$LV_STAGE/python" "$LV_STAGE/examples" \
         "$CL_STAGE/include/crosslink" "$CL_STAGE/lib/cmake/CrossLinkSDK" "$CL_STAGE/lib/pkgconfig" \
         "$CL_STAGE/apple" "$CL_STAGE/python" "$CL_STAGE/examples" \
         "$ROOT_SDK/usr/local/lib" "$ROOT_SDK/usr/local/bin"

# LanVid Video SDK
cp "$SDK_ARM64/include/lanvid/"* "$LV_STAGE/include/lanvid/"
cp "$STAGE/universal-lib/liblanvid_core.dylib" "$LV_STAGE/lib/"
cp "$STAGE/universal-lib/liblanvid_core.dylib" "$ROOT_SDK/usr/local/lib/liblanvid_core.dylib"
cp "$STAGE/universal-lib/liblanvid_core.a"     "$LV_STAGE/lib/"
[ -f "$STAGE/universal-lib/libopus.a" ] && cp "$STAGE/universal-lib/libopus.a" "$LV_STAGE/lib/"
cp "$SDK_ARM64/lib/cmake/LanVidSDK/"* "$LV_STAGE/lib/cmake/LanVidSDK/"
sed "s|^prefix=.*|prefix=/usr/local/LanVidSDK|" \
  "$SDK_ARM64/lib/pkgconfig/lanvid-sdk.pc" > "$LV_STAGE/lib/pkgconfig/lanvid-sdk.pc"
[ -d "$ROOT/dist/apple/LanVidCore.xcframework" ] && cp -R "$ROOT/dist/apple/LanVidCore.xcframework" "$LV_STAGE/apple/"
cp -R "$ROOT/sdk/apple/LanVidKit" "$LV_STAGE/apple/"
cp "$ROOT/sdk/python/lanvid_sdk.py" "$LV_STAGE/python/"
[ -d "$ROOT/sdk/examples/cpp_video_client" ] && cp -R "$ROOT/sdk/examples/cpp_video_client" "$LV_STAGE/examples/"
cp "$ROOT/sdk/README.md" "$LV_STAGE/README.md"

cat > "$LV_STAGE/apple/Package.swift" <<'EOF'
// swift-tools-version: 5.9
import PackageDescription
let package = Package(
    name: "LanVidKit",
    platforms: [.iOS(.v15), .macOS(.v12)],
    products: [.library(name: "LanVidKit", targets: ["LanVidKit"])],
    targets: [
        .binaryTarget(name: "LanVidCore", path: "LanVidCore.xcframework"),
        .target(name: "LanVidKit", dependencies: ["LanVidCore"], path: "LanVidKit/Sources/LanVidKit",
                linkerSettings: [
                    .linkedFramework("CoreVideo"), .linkedFramework("CoreMedia"),
                    .linkedFramework("VideoToolbox"), .linkedFramework("AVFoundation"),
                    .linkedFramework("Metal"), .linkedFramework("MetalKit"),
                    .linkedFramework("SystemConfiguration", .when(platforms: [.macOS])),
                    .linkedLibrary("c++")
                ])
    ]
)
EOF

# CrossLink Audio SDK
cp "$SDK_ARM64/include/crosslink/"* "$CL_STAGE/include/crosslink/"
cp "$STAGE/universal-lib/libcrosslink_core.dylib" "$CL_STAGE/lib/"
cp "$STAGE/universal-lib/libcrosslink_core.dylib" "$ROOT_SDK/usr/local/lib/libcrosslink_core.dylib"
cp "$STAGE/universal-lib/libcrosslink_core.a"     "$CL_STAGE/lib/"
[ -f "$STAGE/universal-lib/libopus.a" ] && cp "$STAGE/universal-lib/libopus.a" "$CL_STAGE/lib/"
cp "$SDK_ARM64/lib/cmake/CrossLinkSDK/"* "$CL_STAGE/lib/cmake/CrossLinkSDK/"
sed "s|^prefix=.*|prefix=/usr/local/CrossLinkSDK|" \
  "$SDK_ARM64/lib/pkgconfig/crosslink-sdk.pc" > "$CL_STAGE/lib/pkgconfig/crosslink-sdk.pc"
[ -d "$ROOT/dist/apple/CrossLinkCore.xcframework" ] && cp -R "$ROOT/dist/apple/CrossLinkCore.xcframework" "$CL_STAGE/apple/"
[ -d "$ROOT/sdk/apple/CrossLinkKit" ] && cp -R "$ROOT/sdk/apple/CrossLinkKit" "$CL_STAGE/apple/"
cp "$ROOT/sdk/python/crosslink_sdk.py" "$CL_STAGE/python/"
[ -d "$ROOT/sdk/examples/cpp_audio_client" ] && cp -R "$ROOT/sdk/examples/cpp_audio_client" "$CL_STAGE/examples/"
cp "$ROOT/sdk/README.md" "$CL_STAGE/README.md"

# 6.7 LanVid Camera Android APK
ROOT_APK="$STAGE/pkgroot-android"
mkdir -p "$ROOT_APK/usr/local/share/lanvid"
if [ -n "$ANDROID_APK" ] && [ -f "$ANDROID_APK" ]; then
  cp "$ANDROID_APK" "$ROOT_APK/usr/local/share/lanvid/LanVid-Camera-v${VERSION}-android.apk"
else
  echo "[INFO] Fetching LanVid-Camera-v${VERSION}-android.apk from GitHub Releases..."
  APK_DST="$ROOT_APK/usr/local/share/lanvid/LanVid-Camera-v${VERSION}-android.apk"
  if command -v gh >/dev/null 2>&1 && gh release download "v${VERSION}" -R Manul02-NDN/lanvid -p "LanVid-Camera-v${VERSION}-android.apk" -O "$APK_DST" 2>/dev/null; then
    echo "[OK] Downloaded Android APK via gh release download"
  elif curl -fsSL "https://github.com/Manul02-NDN/lanvid/releases/download/v${VERSION}/LanVid-Camera-v${VERSION}-android.apk" -o "$APK_DST" 2>/dev/null; then
    echo "[OK] Downloaded Android APK via curl"
  else
    echo "[WARN] Could not fetch Android APK; writing placeholder README instead." >&2
    cat > "$ROOT_APK/usr/local/share/lanvid/README_ANDROID_IOS.txt" <<'MEOF'
LanVid Camera Mobile Apps:
- Android APK: https://github.com/Manul02-NDN/lanvid/releases/latest
- iOS App Store: https://apps.apple.com/us/app/lanvid-camera/id6839672027
MEOF
  fi
fi

# Uninstaller helper (cleanly removes all 8 components + LaunchDaemon + HAL driver + CrossLinkSDK)
write_uninstaller() {
  local dst="$1"
  mkdir -p "$(dirname "$dst")"
  cat > "$dst" <<'UEOF'
#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite — Clean Uninstaller (macOS)
set -euo pipefail
echo "========================================================"
echo "  LanVid & CrossLink Studio Suite — Видалення (macOS)"
echo "========================================================"
if [ "$(id -u)" -ne 0 ]; then
  echo "[INFO] Потрібні права адміністратора (sudo)..."
  exec sudo "$0" "$@"
fi
if [ -f "/Library/LaunchDaemons/com.lanvid.sysctl.plist" ]; then
  launchctl bootout system /Library/LaunchDaemons/com.lanvid.sysctl.plist 2>/dev/null || true
  rm -f /Library/LaunchDaemons/com.lanvid.sysctl.plist
fi
rm -rf "/Applications/LanVid Monitor.app" \
       "/Applications/LanVid Intercom.app" \
       "/Applications/CrossLink Controller.app" \
       "/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin" \
       "/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver" \
       "/usr/local/LanVidSDK" \
       "/usr/local/CrossLinkSDK" \
       "/usr/local/include/lanvid" \
       "/usr/local/include/crosslink" \
       "/usr/local/lib/liblanvid_core.dylib" \
       "/usr/local/lib/liblanvid_core.a" \
       "/usr/local/lib/libcrosslink_core.dylib" \
       "/usr/local/lib/libcrosslink_core.a" \
       "/usr/local/lib/cmake/LanVidSDK" \
       "/usr/local/lib/cmake/CrossLinkSDK" \
       "/usr/local/lib/pkgconfig/lanvid-sdk.pc" \
       "/usr/local/lib/pkgconfig/crosslink-sdk.pc" \
       "/opt/homebrew/lib/cmake/LanVidSDK" \
       "/opt/homebrew/lib/cmake/CrossLinkSDK" \
       "/opt/homebrew/lib/pkgconfig/lanvid-sdk.pc" \
       "/opt/homebrew/lib/pkgconfig/crosslink-sdk.pc" \
       "/usr/local/bin/lanvid-sdk-info" \
       "/usr/local/bin/lanvid-monitor-cli" \
       "/usr/local/bin/lanvid-intercom-cli" \
       "/usr/local/bin/lanvid-doctor" \
       "/usr/local/bin/lanvid-suite-uninstall" \
       "/usr/local/share/lanvid" \
       "/etc/paths.d/lanvid-suite"
launchctl kickstart -kp system/com.apple.audio.coreaudiod 2>/dev/null || killall -9 coreaudiod 2>/dev/null || true
for id in com.lanvid.suite.monitor com.lanvid.suite.intercom com.lanvid.suite.obs \
          com.lanvid.suite.crosslink com.lanvid.suite.crosslink-driver \
          com.lanvid.suite.sdk com.lanvid.suite.android-apk com.lanvid.suite.system; do
  pkgutil --forget "$id" >/dev/null 2>&1 || true
done
echo "[OK] Усі компоненти LanVid & CrossLink Studio Suite видалено."
UEOF
  chmod 0755 "$dst"
}

# 6.8 Zero-Config OS Setup + lanvid-doctor + uninstaller
ROOT_SYS="$STAGE/pkgroot-system"
mkdir -p "$ROOT_SYS/usr/local/bin"
cp "$COMMON_DIR/lanvid-doctor.sh" "$ROOT_SYS/usr/local/bin/lanvid-doctor"
chmod 0755 "$ROOT_SYS/usr/local/bin/lanvid-doctor"
write_uninstaller "$ROOT_SYS/usr/local/bin/lanvid-suite-uninstall"

# --- [7/8] Build 8 component .pkgs & unified productbuild .pkg ---
echo "=== [7/8] Building unified selectable macOS .pkg ==="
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

build_comp_pkg "lanvid-monitor"       "$ROOT_MON" "com.lanvid.suite.monitor"          "monitor"
build_comp_pkg "lanvid-intercom"      "$ROOT_INT" "com.lanvid.suite.intercom"         "intercom"
build_comp_pkg "obs-lanvid"           "$ROOT_OBS" "com.lanvid.suite.obs"              "obs"
build_comp_pkg "crosslink-controller" "$ROOT_CL"  "com.lanvid.suite.crosslink"        "crosslink"        "$CL_VERSION"
build_comp_pkg "crosslink-driver"     "$ROOT_DRV" "com.lanvid.suite.crosslink-driver" "crosslink_driver" "$CL_VERSION"
build_comp_pkg "lanvid-sdk"           "$ROOT_SDK" "com.lanvid.suite.sdk"              "sdk"
build_comp_pkg "lanvid-android-apk"   "$ROOT_APK" "com.lanvid.suite.android-apk"      "android_apk"
build_comp_pkg "lanvid-system"        "$ROOT_SYS" "com.lanvid.suite.system"           "system"

DIST_XML="$STAGE/distribution.xml"
sed -e "s/3\.1\.0/${VERSION}/g" -e "s/3\.1\.1/${CL_VERSION}/g" "$INST_DIR/distribution.xml" > "$DIST_XML"

RES_STAGE="$STAGE/resources"
mkdir -p "$RES_STAGE"
for rf in "$INST_DIR/resources"/*.html; do
  [ -f "$rf" ] && sed -e "s/3\.1\.0/${VERSION}/g" "$rf" > "$RES_STAGE/$(basename "$rf")"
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

# --- [8/8] Create Finder .dmg with Zero-Config Smart Launcher, Doctor & Uninstaller ---
echo "=== [8/8] Creating macOS Finder DMG: $DMG_OUT ==="
DMG_STAGE="$STAGE/dmg-stage"
mkdir -p "$DMG_STAGE"
cp "$PKG_OUT" "$DMG_STAGE/"
cp "$ROOT/installer/README.md" "$DMG_STAGE/README.md"
cp "$COMMON_DIR/lanvid-doctor.sh" "$DMG_STAGE/LanVid_Doctor.command"
chmod 0755 "$DMG_STAGE/LanVid_Doctor.command"
write_uninstaller "$DMG_STAGE/Uninstall_LanVid_Suite.command"

cat > "$DMG_STAGE/Install_LanVid_Suite.command" <<'CEOF'
#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite — Zero-Config Smart Installer Launcher (macOS)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
PKG="$(find "$HERE" -maxdepth 1 -name 'LanVid-Suite-*.pkg' | head -n 1)"
if [ -z "$PKG" ] || [ ! -f "$PKG" ]; then
  echo "[ERROR] LanVid-Suite .pkg not found beside this script." >&2
  exit 1
fi

preflight_check() {
  echo "--- Перевірка системи (Pre-Flight) ---"
  echo "  macOS : $(sw_vers -productVersion 2>/dev/null || echo unknown) ($(uname -m))"
  # Check running studio apps
  local running=()
  for proc in "OBS" "LanVidMonitor" "LanVidIntercom" "CrossLinkController"; do
    pgrep -x "$proc" >/dev/null 2>&1 && running+=("$proc")
  done
  if [ "${#running[@]}" -gt 0 ]; then
    echo "  [WARN] Зараз запущені програми: ${running[*]}"
    read -r -p "  Закрити їх автоматично перед оновленням? [Y/n]: " qans
    if [[ ! "${qans:-Y}" =~ ^[Nn]$ ]]; then
      for proc in "${running[@]}"; do
        osascript -e "tell application \"$proc\" to quit" >/dev/null 2>&1 || killall "$proc" >/dev/null 2>&1 || true
      done
      sleep 1
    fi
  fi
  # Check OBS Studio presence
  if [ -d "/Applications/OBS.app" ]; then
    echo "  [OK]   OBS Studio встановлено (/Applications/OBS.app)"
  else
    echo "  [WARN] OBS Studio не знайдено у /Applications/OBS.app"
    if command -v brew >/dev/null 2>&1; then
      read -r -p "  Встановити OBS Studio автоматично через Homebrew зараз? [y/N]: " oans
      if [[ "${oans:-N}" =~ ^[Yy]$ ]]; then
        brew install --cask obs || true
      fi
    fi
  fi
  echo ""
}

clear || true
echo "================================================================"
echo "   LanVid & CrossLink Studio Suite — Єдиний Zero-Config Інсталятор"
echo "================================================================"
echo "  1) Автоматичне встановлення (УСІ 8 компонентів + автотюнінг + перевірка)"
echo "  2) Ручний вибір компонентів (чекліст у Терміналі)"
echo "  3) Відкрити графічний інсталятор macOS (.pkg — Standard / Customize)"
echo "  4) Запустити діагностику (lanvid-doctor)"
echo "  5) Автоматично виправити проблеми (sudo lanvid-doctor --fix)"
echo "  6) Видалити LanVid & CrossLink Suite (Uninstall)"
echo "  0) Вихід"
echo "----------------------------------------------------------------"
read -r -p "Оберіть режим [1-6] (за замовчуванням 1): " mode
mode="${mode:-1}"

case "$mode" in
  0) exit 0 ;;
  3)
    open "$PKG"
    exit 0
    ;;
  4)
    bash "$HERE/LanVid_Doctor.command" || true
    read -r -p "Натисніть Enter для закриття..."
    exit 0
    ;;
  5)
    sudo bash "$HERE/LanVid_Doctor.command" --fix || true
    read -r -p "Натисніть Enter для закриття..."
    exit 0
    ;;
  6)
    exec "$HERE/Uninstall_LanVid_Suite.command"
    ;;
  1)
    echo ""
    preflight_check
    echo "[INFO] Автоматичне встановлення всіх компонентів LanVid & CrossLink Suite..."
    sudo installer -pkg "$PKG" -target /
    echo ""
    echo "[INFO] Запускаю автоматичну перевірку системи (lanvid-doctor)..."
    /usr/local/bin/lanvid-doctor || true
    echo ""
    read -r -p "Готово! Натисніть Enter для закриття..."
    exit 0
    ;;
  2)
    SEL=(1 1 1 1 1 1 1 1)
    IDS=(
      "choice_monitor"
      "choice_intercom"
      "choice_obs"
      "choice_crosslink"
      "choice_crosslink_driver"
      "choice_sdk"
      "choice_android_apk"
      "choice_system"
    )
    NAMES=(
      "LanVid Monitor (/Applications/LanVid Monitor.app + CLI)"
      "LanVid Intercom (/Applications/LanVid Intercom.app + CLI)"
      "OBS Studio Plugin (obs-lanvid.plugin)"
      "CrossLink Controller (/Applications/CrossLink Controller.app)"
      "CrossLink Virtual 64ch Audio Driver (CoreAudio HAL для DAW)"
      "LanVid Video SDK + CrossLink Audio SDK (C/C++/Python/XCFrameworks)"
      "LanVid Camera Android APK (~/Downloads/LanVid-Camera)"
      "Zero-Config автоналаштування ОС (UDP 16MB, Firewall, PATH, lanvid-doctor)"
    )
    while true; do
      echo ""
      echo "=== Ручний вибір компонентів ==="
      for i in 0 1 2 3 4 5 6 7; do
        mark=" "; [ "${SEL[$i]}" -eq 1 ] && mark="x"
        printf "  %d) [%s] %s\n" $((i+1)) "$mark" "${NAMES[$i]}"
      done
      echo "--------------------------------"
      echo "  Введіть номер (1-8) перемкнути, [a] все, [n] нічого, [i] встановити, [q] скасувати:"
      read -r -p "> " ans
      case "$ans" in
        1|2|3|4|5|6|7|8)
          idx=$((ans-1))
          SEL[$idx]=$((1 - SEL[$idx]))
          ;;
        a|A) SEL=(1 1 1 1 1 1 1 1) ;;
        n|N) SEL=(0 0 0 0 0 0 0 0) ;;
        q|Q) exit 0 ;;
        i|I)
          total=0
          for v in "${SEL[@]}"; do total=$((total + v)); done
          if [ "$total" -eq 0 ]; then
            echo "[WARN] Оберіть хоча б один компонент."
            continue
          fi
          break
          ;;
      esac
    done

    preflight_check
    XML="$(mktemp /tmp/lanvid_choices.XXXXXX.plist)"
    trap 'rm -f "$XML"' EXIT
    {
      echo '<?xml version="1.0" encoding="UTF-8"?>'
      echo '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">'
      echo '<plist version="1.0"><array>'
      for i in 0 1 2 3 4 5 6 7; do
        echo '  <dict>'
        echo "    <key>choiceIdentifier</key><string>${IDS[$i]}</string>"
        echo '    <key>choiceAttribute</key><string>selected</string>'
        echo "    <key>attributeSetting</key><integer>${SEL[$i]}</integer>"
        echo '  </dict>'
      done
      echo '</array></plist>'
    } > "$XML"

    echo ""
    echo "[INFO] Встановлення обраних компонентів..."
    sudo installer -pkg "$PKG" -applyChoiceChangesXML "$XML" -target /
    echo ""
    if [ -x /usr/local/bin/lanvid-doctor ]; then
      /usr/local/bin/lanvid-doctor || true
    fi
    read -r -p "Готово! Натисніть Enter для закриття..."
    ;;
  *)
    echo "[ERROR] Невірний вибір: $mode" >&2
    exit 2
    ;;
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
