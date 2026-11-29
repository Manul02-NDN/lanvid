#!/usr/bin/env bash
# LanVid Suite v3.1.0 — Unified macOS Installer Builder (.pkg + .dmg)
#
# Packages ALL LanVid components into a single native macOS .pkg & .dmg with BOTH:
#   - Automatic (Standard Install): 1-click installs the complete LanVid Suite
#   - Manual Selection (Customize / Terminal checklist): pick individual components
#
# Components:
#   1. LanVid Monitor      (/Applications/LanVid Monitor.app + lanvid-monitor-cli)
#   2. LanVid Intercom     (/Applications/LanVid Intercom.app + lanvid-intercom-cli)
#   3. obs-lanvid Plugin   (/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin)
#   4. LanVid Video SDK    (/usr/local/LanVidSDK + CMake/pkg-config/Python/XCFramework)
#   5. LanVid Camera APK   (/usr/local/share/lanvid + ~/Downloads/LanVid-Camera)
#
# Usage:
#   ./installer/macos/build_macos_suite.sh \
#     [--monitor-dir DIR] [--intercom-dir DIR] [--obs-dir DIR] \
#     [--obs-app /Applications/OBS.app] [--android-apk FILE] \
#     [--out-dir DIR] [--skip-xcframework] [--version 3.1.0]

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
INST_DIR="$ROOT/installer/macos"
VERSION="$(sed -n 's/^project(lanvid VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -n 1)"
VERSION="${VERSION:-3.1.0}"

MONITOR_DIR="${LANVID_MONITOR_DIR:-$HOME/Downloads/LanVid Monitor}"
INTERCOM_DIR="${LANVID_INTERCOM_DIR:-$HOME/Documents/LanVid Intercom}"
OBS_DIR="${LANVID_OBS_DIR:-$HOME/Downloads/LanVid}"
OBS_APP="${OBS_APP_PATH:-/Applications/OBS.app}"
ANDROID_APK="${LANVID_ANDROID_APK:-}"
OUT_DIR="$ROOT/dist/suite"
SKIP_XCFRAMEWORK=0

while [ $# -gt 0 ]; do
  case "$1" in
    --monitor-dir) MONITOR_DIR="$2"; shift 2 ;;
    --intercom-dir) INTERCOM_DIR="$2"; shift 2 ;;
    --obs-dir) OBS_DIR="$2"; shift 2 ;;
    --obs-app) OBS_APP="$2"; shift 2 ;;
    --android-apk) ANDROID_APK="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --version) VERSION="$2"; shift 2 ;;
    --skip-xcframework) SKIP_XCFRAMEWORK=1; shift ;;
    -h|--help)
      sed -n '2,25p' "$0"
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

[ -d "$MONITOR_DIR" ]  || { echo "[ERROR] LanVid Monitor repo not found: $MONITOR_DIR" >&2; exit 1; }
[ -d "$INTERCOM_DIR" ] || { echo "[ERROR] LanVid Intercom repo not found: $INTERCOM_DIR" >&2; exit 1; }
[ -d "$OBS_DIR" ]      || { echo "[ERROR] obs-lanvid repo not found: $OBS_DIR" >&2; exit 1; }
[ -d "$OBS_APP" ]      || { echo "[ERROR] OBS.app not found: $OBS_APP" >&2; exit 1; }

NCPU="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
GEN="Unix Makefiles"; command -v ninja >/dev/null 2>&1 && GEN="Ninja"

STAGE="$ROOT/build-suite-macos"
PKG_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-macOS-arm64.pkg"
DMG_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-macOS-arm64.dmg"

rm -rf "$STAGE"
mkdir -p "$STAGE" "$OUT_DIR"

echo "================================================================"
echo "  Building LanVid Suite v${VERSION} Unified macOS Installer"
echo "  Monitor  : $MONITOR_DIR"
echo "  Intercom : $INTERCOM_DIR"
echo "  OBS      : $OBS_DIR (OBS.app: $OBS_APP)"
echo "  Output   : $OUT_DIR"
echo "================================================================"

# --- [1/7] Build Universal LanVid Video SDK (arm64 NEON + x86_64 AVX2) ---
echo "=== [1/7] Building Universal LanVid Video SDK v${VERSION} ==="
build_sdk_slice() {
  local arch="$1" neon="$2" avx2="$3"
  cmake -S "$ROOT" -B "$STAGE/sdk-build-$arch" -G "$GEN" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES="$arch" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
    -DLANVID_SDK_COMPONENTS=VIDEO \
    -DLANVID_SDK_CORE_ONLY=ON \
    -DLANVID_BUILD_SHARED=ON \
    -DLANVID_BUILD_TESTS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DLANVID_ENABLE_NEON="$neon" \
    -DLANVID_ENABLE_AVX2="$avx2"
  cmake --build "$STAGE/sdk-build-$arch" --target lanvid_core lanvid_core_shared --parallel "$NCPU"
  cmake --install "$STAGE/sdk-build-$arch" --prefix "$STAGE/sdk-install-$arch"
}

build_sdk_slice "arm64"  "ON"  "OFF"
build_sdk_slice "x86_64" "OFF" "ON"

mkdir -p "$STAGE/universal-lib"
lipo -create "$STAGE/sdk-install-arm64/lib/liblanvid_core.dylib" "$STAGE/sdk-install-x86_64/lib/liblanvid_core.dylib" \
  -output "$STAGE/universal-lib/liblanvid_core.dylib"
lipo -create "$STAGE/sdk-install-arm64/lib/liblanvid_core.a" "$STAGE/sdk-install-x86_64/lib/liblanvid_core.a" \
  -output "$STAGE/universal-lib/liblanvid_core.a"
if [ -f "$STAGE/sdk-install-arm64/lib/libopus.a" ] && [ -f "$STAGE/sdk-install-x86_64/lib/libopus.a" ]; then
  lipo -create "$STAGE/sdk-install-arm64/lib/libopus.a" "$STAGE/sdk-install-x86_64/lib/libopus.a" \
    -output "$STAGE/universal-lib/libopus.a"
fi
install_name_tool -id "/usr/local/lib/liblanvid_core.dylib" "$STAGE/universal-lib/liblanvid_core.dylib"
codesign --force --sign - "$STAGE/universal-lib/liblanvid_core.dylib"

if [ "$SKIP_XCFRAMEWORK" -eq 0 ]; then
  echo "=== Building LanVidCore.xcframework (macOS + iOS + Simulator) ==="
  bash "$ROOT/sdk/apple/build_xcframework.sh" --protocol video
fi

# Prefix for downstream arm64 apps
SDK_ARM64="$STAGE/sdk-install-arm64"

# --- [2/7] Build LanVid Monitor.app ---
echo "=== [2/7] Building LanVid Monitor ==="
cmake -S "$MONITOR_DIR" -B "$STAGE/monitor-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVM_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_ARM64"
cmake --build "$STAGE/monitor-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/monitor-build" --output-on-failure

# --- [3/7] Build LanVid Intercom.app ---
echo "=== [3/7] Building LanVid Intercom ==="
cmake -S "$INTERCOM_DIR" -B "$STAGE/intercom-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVI_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_ARM64"
cmake --build "$STAGE/intercom-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/intercom-build" --output-on-failure

# --- [4/7] Build obs-lanvid.plugin ---
echo "=== [4/7] Building obs-lanvid OBS Studio Plugin ==="
cmake -S "$OBS_DIR" -B "$STAGE/obs-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DOBS_APP_PATH="$OBS_APP" \
  -DOBS_LANVID_ENABLE_SDK=ON \
  -DOBS_LANVID_BUILD_PLUGIN=ON \
  -DOBS_LANVID_BUILD_PREVIEW=OFF \
  -DOBS_LANVID_BUILD_TESTS=ON \
  -DLANVID_SDK_DIR="$SDK_ARM64"
cmake --build "$STAGE/obs-build" --parallel "$NCPU"
ctest --test-dir "$STAGE/obs-build" --output-on-failure

# --- Helper: generate AppIcon.icns from LanVid PNG if sips/iconutil available ---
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
  local app_dir="$1" app_name="$2" bundle_id="$3" exe_name="$4" ui_bin="$5" cli_bin="$6" core_glob="$7" extra_plist="$8"
  mkdir -p "$app_dir/Contents/MacOS" "$app_dir/Contents/Frameworks" "$app_dir/Contents/Resources"
  cp "$ui_bin" "$app_dir/Contents/MacOS/$exe_name"
  cp "$cli_bin" "$app_dir/Contents/MacOS/$(basename "$cli_bin")"
  # shellcheck disable=SC2086
  cp -P $core_glob "$app_dir/Contents/Frameworks/"
  cp -P "$SDK_ARM64/lib/liblanvid_core"*.dylib "$app_dir/Contents/Frameworks/"
  cp "$SDL_LIB" "$app_dir/Contents/Frameworks/libSDL3.0.dylib"

  local icon_xml=""
  if [ -n "$APP_ICNS" ] && [ -f "$APP_ICNS" ]; then
    cp "$APP_ICNS" "$app_dir/Contents/Resources/AppIcon.icns"
    icon_xml="<key>CFBundleIconFile</key><string>AppIcon</string>"
  fi

  for bin in "$app_dir/Contents/MacOS/$exe_name" "$app_dir/Contents/MacOS/$(basename "$cli_bin")"; do
    install_name_tool -add_rpath "@executable_path/../Frameworks" "$bin" 2>/dev/null || true
    while IFS= read -r dep; do
      [ -z "$dep" ] && continue
      local base
      base="$(basename "$dep")"
      install_name_tool -change "$dep" "@executable_path/../Frameworks/$base" "$bin" || true
    done < <(otool -L "$bin" | awk 'NR>1 {print $1}' | grep -E 'libSDL3|liblanvid_monitor_core|liblanvid_intercom_core|liblanvid_core' || true)
  done

  for lib in "$app_dir/Contents/Frameworks/"*.dylib; do
    [ -L "$lib" ] && continue
    local base
    base="$(basename "$lib")"
    install_name_tool -id "@rpath/$base" "$lib" || true
    while IFS= read -r dep; do
      [ -z "$dep" ] && continue
      local dbase
      dbase="$(basename "$dep")"
      install_name_tool -change "$dep" "@loader_path/$dbase" "$lib" || true
    done < <(otool -L "$lib" | awk 'NR>1 {print $1}' | grep -E 'liblanvid_core|libSDL3' || true)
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
  <key>CFBundleShortVersionString</key><string>${VERSION}</string>
  <key>CFBundleVersion</key><string>${VERSION}</string>
  <key>LSMinimumSystemVersion</key><string>12.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSLocalNetworkUsageDescription</key><string>${app_name} discovers and streams with LanVid devices on your local network.</string>
  ${icon_xml}
  ${extra_plist}
</dict></plist>
PLIST

  codesign --force --deep --sign - "$app_dir"
  echo "[OK] Bundled $app_dir"
}

# --- [5/7] Stage all 5 installer component roots ---
echo "=== [5/7] Staging 5 macOS installer component packages ==="

# 5.1 LanVid Monitor
ROOT_MON="$STAGE/pkgroot-monitor"
bundle_macos_app \
  "$ROOT_MON/Applications/LanVid Monitor.app" \
  "LanVid Monitor" \
  "com.lanvid.monitor" \
  "LanVidMonitor" \
  "$STAGE/monitor-build/apps/monitor_ui/LanVidMonitor" \
  "$STAGE/monitor-build/lanvid_monitor_cli" \
  "$STAGE/monitor-build/liblanvid_monitor_core*.dylib" \
  ""

# 5.2 LanVid Intercom
ROOT_INT="$STAGE/pkgroot-intercom"
bundle_macos_app \
  "$ROOT_INT/Applications/LanVid Intercom.app" \
  "LanVid Intercom" \
  "com.lanvid.intercom" \
  "LanVidIntercom" \
  "$STAGE/intercom-build/apps/intercom_ui/LanVidIntercom" \
  "$STAGE/intercom-build/lanvid_intercom_cli" \
  "$STAGE/intercom-build/liblanvid_intercom_core*.dylib" \
  "<key>NSMicrophoneUsageDescription</key><string>LanVid Intercom requires microphone access for full-duplex studio intercom.</string>"

# 5.3 obs-lanvid OBS Studio Plugin
ROOT_OBS="$STAGE/pkgroot-obs"
mkdir -p "$ROOT_OBS/Library/Application Support/obs-studio/plugins"
cp -R "$STAGE/obs-build/obs-lanvid.plugin" "$ROOT_OBS/Library/Application Support/obs-studio/plugins/"
codesign --force --deep --sign - "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"

# Verify obs-lanvid does not link to temp/build paths (skip header line 1)
if otool -L "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin/Contents/MacOS/obs-lanvid" | tail -n +2 | grep -E "build-suite-macos|/tmp/|/opt/homebrew" >/dev/null; then
  echo "[ERROR] obs-lanvid.plugin links against temporary/homebrew build path!" >&2
  otool -L "$ROOT_OBS/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin/Contents/MacOS/obs-lanvid" >&2
  exit 1
fi

# 5.4 LanVid Video SDK + Uninstaller
ROOT_SDK="$STAGE/pkgroot-sdk"
LV_STAGE="$ROOT_SDK/usr/local/LanVidSDK"
mkdir -p "$LV_STAGE/include/lanvid" "$LV_STAGE/lib/cmake/LanVidSDK" "$LV_STAGE/lib/pkgconfig" \
         "$LV_STAGE/apple" "$LV_STAGE/python" "$LV_STAGE/examples" \
         "$ROOT_SDK/usr/local/lib" "$ROOT_SDK/usr/local/bin"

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

# Uninstaller installed into /usr/local/bin/lanvid-suite-uninstall (also bundled in Monitor pkg so always available)
write_uninstaller() {
  local dst="$1"
  mkdir -p "$(dirname "$dst")"
  cat > "$dst" <<'UEOF'
#!/usr/bin/env bash
# LanVid Suite — Clean Uninstaller (macOS)
set -euo pipefail
echo "========================================================"
echo "  LanVid Suite — Видалення компонентів (Uninstaller)"
echo "========================================================"
if [ "$(id -u)" -ne 0 ]; then
  echo "[INFO] Потрібні права адміністратора (sudo)..."
  exec sudo "$0" "$@"
fi
rm -rf "/Applications/LanVid Monitor.app" \
       "/Applications/LanVid Intercom.app" \
       "/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin" \
       "/usr/local/LanVidSDK" \
       "/usr/local/include/lanvid" \
       "/usr/local/lib/liblanvid_core.dylib" \
       "/usr/local/lib/liblanvid_core.a" \
       "/usr/local/lib/cmake/LanVidSDK" \
       "/usr/local/lib/pkgconfig/lanvid-sdk.pc" \
       "/opt/homebrew/lib/cmake/LanVidSDK" \
       "/opt/homebrew/lib/pkgconfig/lanvid-sdk.pc" \
       "/usr/local/bin/lanvid-sdk-info" \
       "/usr/local/bin/lanvid-monitor-cli" \
       "/usr/local/bin/lanvid-intercom-cli" \
       "/usr/local/share/lanvid"
for id in com.lanvid.suite.monitor com.lanvid.suite.intercom com.lanvid.suite.obs com.lanvid.suite.sdk com.lanvid.suite.android-apk; do
  pkgutil --forget "$id" >/dev/null 2>&1 || true
done
echo "[OK] Усі компоненти LanVid Suite видалено."
UEOF
  chmod 0755 "$dst"
}
write_uninstaller "$ROOT_MON/usr/local/bin/lanvid-suite-uninstall"

# 5.5 LanVid Camera Android APK
ROOT_APK="$STAGE/pkgroot-android"
mkdir -p "$ROOT_APK/usr/local/share/lanvid"
if [ -n "$ANDROID_APK" ] && [ -f "$ANDROID_APK" ]; then
  cp "$ANDROID_APK" "$ROOT_APK/usr/local/share/lanvid/LanVid-Camera-v${VERSION}-android.apk"
else
  # Auto-fetch latest published APK from GitHub Release if gh/curl is available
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

# --- [6/7] Build 5 component .pkgs & unified productbuild .pkg ---
echo "=== [6/7] Building unified selectable macOS .pkg ==="
COMP_DIR="$STAGE/components"
mkdir -p "$COMP_DIR"

build_comp_pkg() {
  local name="$1" root_dir="$2" ident="$3" script_sub="$4"
  local sdir="$STAGE/scripts-$name"
  mkdir -p "$sdir"
  cp "$INST_DIR/scripts/$script_sub/postinstall" "$sdir/postinstall"
  chmod 0755 "$sdir/postinstall"
  pkgbuild \
    --root "$root_dir" \
    --identifier "$ident" \
    --version "$VERSION" \
    --scripts "$sdir" \
    --install-location "/" \
    "$COMP_DIR/${name}.pkg"
}

build_comp_pkg "lanvid-monitor"     "$ROOT_MON" "com.lanvid.suite.monitor"     "monitor"
build_comp_pkg "lanvid-intercom"    "$ROOT_INT" "com.lanvid.suite.intercom"    "intercom"
build_comp_pkg "obs-lanvid"         "$ROOT_OBS" "com.lanvid.suite.obs"         "obs"
build_comp_pkg "lanvid-sdk"         "$ROOT_SDK" "com.lanvid.suite.sdk"         "sdk"
build_comp_pkg "lanvid-android-apk" "$ROOT_APK" "com.lanvid.suite.android-apk" "android_apk"

# Substitute version into distribution.xml copy
DIST_XML="$STAGE/distribution.xml"
sed "s/3\.1\.0/${VERSION}/g" "$INST_DIR/distribution.xml" > "$DIST_XML"

SIGN_ID="${LANVID_INSTALLER_SIGN_ID:-}"
if [ -z "$SIGN_ID" ] && command -v security >/dev/null 2>&1; then
  SIGN_ID="$(security find-identity -v -p basic 2>/dev/null | grep 'Developer ID Installer:' | head -n 1 | sed -E 's/.*"([^"]+)".*/\1/' || true)"
fi

PROD_ARGS=(
  --distribution "$DIST_XML"
  --resources "$INST_DIR/resources"
  --package-path "$COMP_DIR"
  --version "$VERSION"
)
[ -n "$SIGN_ID" ] && PROD_ARGS+=(--sign "$SIGN_ID")

productbuild "${PROD_ARGS[@]}" "$PKG_OUT"
echo "[OK] Unified macOS .pkg created: $PKG_OUT ($(du -h "$PKG_OUT" | awk '{print $1}'))"

# --- [7/7] Create Finder .dmg with Interactive Auto/Manual Launcher & Uninstaller ---
echo "=== [7/7] Creating macOS Finder DMG: $DMG_OUT ==="
DMG_STAGE="$STAGE/dmg-stage"
mkdir -p "$DMG_STAGE"
cp "$PKG_OUT" "$DMG_STAGE/"
cp "$ROOT/installer/README.md" "$DMG_STAGE/README.md"
write_uninstaller "$DMG_STAGE/Uninstall_LanVid_Suite.command"

cat > "$DMG_STAGE/Install_LanVid_Suite.command" <<'CEOF'
#!/usr/bin/env bash
# LanVid Suite — Interactive Installer Launcher (Automatic vs Manual Selection)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
PKG="$(find "$HERE" -maxdepth 1 -name 'LanVid-Suite-*.pkg' | head -n 1)"
if [ -z "$PKG" ] || [ ! -f "$PKG" ]; then
  echo "[ERROR] LanVid-Suite .pkg not found beside this script." >&2
  exit 1
fi

clear || true
echo "================================================================"
echo "   LanVid Suite — Єдиний інсталятор (macOS)"
echo "================================================================"
echo "  1) Автоматичне встановлення (УСІ компоненти LanVid одразу)"
echo "  2) Ручний вибір компонентів (чекліст у Терміналі)"
echo "  3) Відкрити графічний інсталятор macOS (.pkg — Standard / Customize)"
echo "  4) Видалити LanVid Suite (Uninstall)"
echo "  0) Вихід"
echo "----------------------------------------------------------------"
read -r -p "Оберіть режим [1-4] (за замовчуванням 1): " mode
mode="${mode:-1}"

case "$mode" in
  0) exit 0 ;;
  3)
    open "$PKG"
    exit 0
    ;;
  4)
    exec "$HERE/Uninstall_LanVid_Suite.command"
    ;;
  1)
    echo ""
    echo "[INFO] Автоматичне встановлення всіх компонентів LanVid Suite..."
    sudo installer -pkg "$PKG" -target /
    echo ""
    echo "[OK] Готово! Усі компоненти LanVid Suite встановлено."
    read -r -p "Натисніть Enter для закриття..."
    exit 0
    ;;
  2)
    SEL=(1 1 1 1 1)
    IDS=(
      "choice_monitor"
      "choice_intercom"
      "choice_obs"
      "choice_sdk"
      "choice_android_apk"
    )
    NAMES=(
      "LanVid Monitor (/Applications/LanVid Monitor.app + CLI)"
      "LanVid Intercom (/Applications/LanVid Intercom.app + CLI)"
      "OBS Studio Plugin (obs-lanvid.plugin)"
      "LanVid Video SDK (/usr/local/LanVidSDK + CMake/Python/XCFramework)"
      "LanVid Camera Android APK (~/Downloads/LanVid-Camera)"
    )
    while true; do
      echo ""
      echo "=== Ручний вибір компонентів ==="
      for i in 0 1 2 3 4; do
        mark=" "; [ "${SEL[$i]}" -eq 1 ] && mark="x"
        printf "  %d) [%s] %s\n" $((i+1)) "$mark" "${NAMES[$i]}"
      done
      echo "--------------------------------"
      echo "  Введіть номер (1-5) щоб увімкнути/вимкнути, [a] все, [n] нічого, [i] встановити, [q] скасувати:"
      read -r -p "> " ans
      case "$ans" in
        1|2|3|4|5)
          idx=$((ans-1))
          if [ "${SEL[$idx]}" -eq 1 ]; then SEL[$idx]=0; else SEL[$idx]=1; fi
          ;;
        a|A) SEL=(1 1 1 1 1) ;;
        n|N) SEL=(0 0 0 0 0) ;;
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

    XML="$(mktemp /tmp/lanvid_choices.XXXXXX.plist)"
    trap 'rm -f "$XML"' EXIT
    {
      echo '<?xml version="1.0" encoding="UTF-8"?>'
      echo '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">'
      echo '<plist version="1.0"><array>'
      for i in 0 1 2 3 4; do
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
    echo "[OK] Обрані компоненти LanVid Suite успішно встановлено!"
    read -r -p "Натисніть Enter для закриття..."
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
      -volname "LanVid Suite v${VERSION}" \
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
echo "  SUCCESS! LanVid Suite macOS Unified Installers:"
echo "    PKG: $PKG_OUT ($(du -h "$PKG_OUT" | awk '{print $1}'))"
echo "    DMG: $DMG_OUT ($(du -h "$DMG_OUT" | awk '{print $1}'))"
echo "================================================================"
