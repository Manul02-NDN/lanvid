#!/usr/bin/env bash
# LanVid Suite — Unified Linux x86_64 Installer Builder (.run self-extractor + .tar.gz)
#
# Usage:
#   ./installer/linux/build_linux_suite.sh \
#     [--monitor-dir DIR] [--intercom-dir DIR] [--obs-dir DIR] \
#     [--android-apk FILE] [--out-dir DIR] [--version 3.1.0]

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
INST_DIR="$ROOT/installer/linux"
VERSION="$(sed -n 's/^project(lanvid VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -n 1)"
VERSION="${VERSION:-3.1.0}"

MONITOR_DIR="${LANVID_MONITOR_DIR:-$ROOT/../LanVid-Monitor}"
INTERCOM_DIR="${LANVID_INTERCOM_DIR:-$ROOT/../LanVid-Intercom}"
OBS_DIR="${LANVID_OBS_DIR:-$ROOT/../obs-lanvid}"
ANDROID_APK="${LANVID_ANDROID_APK:-}"
OUT_DIR="$ROOT/dist/suite"

while [ $# -gt 0 ]; do
  case "$1" in
    --monitor-dir) MONITOR_DIR="$2"; shift 2 ;;
    --intercom-dir) INTERCOM_DIR="$2"; shift 2 ;;
    --obs-dir) OBS_DIR="$2"; shift 2 ;;
    --android-apk) ANDROID_APK="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --version) VERSION="$2"; shift 2 ;;
    -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; exit 2 ;;
  esac
done

[ -d "$MONITOR_DIR" ]  || { echo "[ERROR] LanVid Monitor repo not found: $MONITOR_DIR" >&2; exit 1; }
[ -d "$INTERCOM_DIR" ] || { echo "[ERROR] LanVid Intercom repo not found: $INTERCOM_DIR" >&2; exit 1; }
[ -d "$OBS_DIR" ]      || { echo "[ERROR] obs-lanvid repo not found: $OBS_DIR" >&2; exit 1; }

NCPU="$(nproc 2>/dev/null || echo 4)"
GEN="Unix Makefiles"; command -v ninja >/dev/null 2>&1 && GEN="Ninja"

BUILD_ROOT="$ROOT/build-suite-linux"
STAGE="$BUILD_ROOT/LanVid-Suite-v${VERSION}-Linux-x86_64"
SDK_INSTALL="$BUILD_ROOT/sdk-install"
rm -rf "$BUILD_ROOT"
mkdir -p "$STAGE/monitor/bin" "$STAGE/monitor/lib" \
         "$STAGE/intercom/bin" "$STAGE/intercom/lib" \
         "$STAGE/obs" "$STAGE/sdk" "$STAGE/mobile" "$OUT_DIR"

echo "=== [1/5] Building LanVid Video SDK v${VERSION} ==="
cmake -S "$ROOT" -B "$BUILD_ROOT/sdk-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLANVID_SDK_COMPONENTS=VIDEO \
  -DLANVID_SDK_CORE_ONLY=ON \
  -DLANVID_BUILD_SHARED=ON \
  -DLANVID_BUILD_TESTS=OFF \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DCMAKE_INSTALL_PREFIX="$SDK_INSTALL"
cmake --build "$BUILD_ROOT/sdk-build" --parallel "$NCPU"
cmake --install "$BUILD_ROOT/sdk-build"

cp -R "$SDK_INSTALL/"* "$STAGE/sdk/"
mkdir -p "$STAGE/sdk/python" "$STAGE/sdk/cpp" "$STAGE/sdk/examples"
cp "$ROOT/sdk/python/lanvid_sdk.py" "$STAGE/sdk/python/"
cp "$ROOT/sdk/cpp/lanvid.hpp" "$STAGE/sdk/cpp/"
[ -d "$ROOT/sdk/examples/cpp_video_client" ] && cp -R "$ROOT/sdk/examples/cpp_video_client" "$STAGE/sdk/examples/"
cp "$ROOT/sdk/README.md" "$STAGE/sdk/"

echo "=== [2/5] Building & Testing LanVid Monitor ==="
cmake -S "$MONITOR_DIR" -B "$BUILD_ROOT/monitor-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVM_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$BUILD_ROOT/monitor-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/monitor-build" --output-on-failure

cp "$BUILD_ROOT/monitor-build/apps/monitor_ui/LanVidMonitor" "$BUILD_ROOT/monitor-build/lanvid_monitor_cli" "$STAGE/monitor/bin/"
cp -P "$BUILD_ROOT/monitor-build/liblanvid_monitor_core"*.so* "$STAGE/monitor/lib/"
cp -P "$SDK_INSTALL/lib/liblanvid_core"*.so* "$STAGE/monitor/lib/" 2>/dev/null || true

echo "=== [3/5] Building & Testing LanVid Intercom ==="
cmake -S "$INTERCOM_DIR" -B "$BUILD_ROOT/intercom-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVI_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$BUILD_ROOT/intercom-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/intercom-build" --output-on-failure

cp "$BUILD_ROOT/intercom-build/apps/intercom_ui/LanVidIntercom" "$BUILD_ROOT/intercom-build/lanvid_intercom_cli" "$STAGE/intercom/bin/"
cp -P "$BUILD_ROOT/intercom-build/liblanvid_intercom_core"*.so* "$STAGE/intercom/lib/"
cp -P "$SDK_INSTALL/lib/liblanvid_core"*.so* "$STAGE/intercom/lib/" 2>/dev/null || true

echo "=== [4/5] Building & Testing obs-lanvid OBS Studio Plugin ==="
cmake -S "$OBS_DIR" -B "$BUILD_ROOT/obs-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DOBS_LANVID_BUILD_PLUGIN=ON \
  -DOBS_LANVID_BUILD_PREVIEW=ON \
  -DOBS_LANVID_ENABLE_SDK=ON \
  -DOBS_LANVID_BUILD_TESTS=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$BUILD_ROOT/obs-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/obs-build" --output-on-failure

cmake --install "$BUILD_ROOT/obs-build" --prefix "$STAGE/obs"
[ -f "$BUILD_ROOT/obs-build/lanvid_obs_ui_preview" ] && cp "$BUILD_ROOT/obs-build/lanvid_obs_ui_preview" "$STAGE/obs/"

echo "=== [5/5] Packaging .tar.gz & self-extracting .run installer ==="
if [ -n "$ANDROID_APK" ] && [ -f "$ANDROID_APK" ]; then
  cp "$ANDROID_APK" "$STAGE/mobile/LanVid-Camera-v${VERSION}-android.apk"
fi
cat > "$STAGE/mobile/README_MOBILE.txt" <<EOF
LanVid Camera Mobile Apps (v${VERSION})
- Android APK: LanVid-Camera-v${VERSION}-android.apk
- iOS App Store: https://apps.apple.com/us/app/lanvid-camera/id6839672027
EOF

printf '%s\n' "$VERSION" > "$STAGE/VERSION"
cp "$INST_DIR/payload_install.sh" "$STAGE/install.sh"
chmod 0755 "$STAGE/install.sh"
cp "$ROOT/installer/README.md" "$STAGE/README.md"

TAR_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-Linux-x86_64.tar.gz"
RUN_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-Linux-x86_64.run"

tar -czf "$TAR_OUT" -C "$BUILD_ROOT" "LanVid-Suite-v${VERSION}-Linux-x86_64"

cat > "$RUN_OUT" <<'STUBEOF'
#!/usr/bin/env bash
# LanVid Suite — Self-Extracting Linux Installer (.run)
# Supports: --auto, --manual, --components=monitor,intercom,obs,sdk,android, --prefix=DIR, --uninstall, --extract-only=DIR
set -euo pipefail

EXTRACT_ONLY=""
PASS_ARGS=()
for arg in "$@"; do
  case "$arg" in
    --extract-only=*) EXTRACT_ONLY="${arg#*=}" ;;
    --help|-h)
      echo "LanVid Suite Self-Extracting Linux Installer"
      echo "  ./LanVid-Suite-*.run                       Interactive Auto vs Manual menu"
      echo "  ./LanVid-Suite-*.run --auto                Install ALL components automatically"
      echo "  ./LanVid-Suite-*.run --manual              Interactive manual component checklist"
      echo "  ./LanVid-Suite-*.run --components=LIST     Comma-separated: monitor,intercom,obs,sdk,android"
      echo "  ./LanVid-Suite-*.run --prefix=DIR          Target install prefix (default: ~/.local or /usr/local)"
      echo "  ./LanVid-Suite-*.run --uninstall           Remove LanVid Suite"
      echo "  ./LanVid-Suite-*.run --extract-only=DIR    Extract payload to DIR without installing"
      exit 0 ;;
    *) PASS_ARGS+=("$arg") ;;
  esac
done

MARKER_LINE="$(awk '/^__LANVID_PAYLOAD_BELOW__$/ {print NR + 1; exit 0;}' "$0")"
if [ -n "$EXTRACT_ONLY" ]; then
  mkdir -p "$EXTRACT_ONLY"
  tail -n +"$MARKER_LINE" "$0" | tar -xz -C "$EXTRACT_ONLY"
  echo "[OK] Extracted LanVid Suite payload into $EXTRACT_ONLY"
  exit 0
fi

TMPDIR_WORK="$(mktemp -d /tmp/lanvid-suite.XXXXXX)"
trap 'rm -rf "$TMPDIR_WORK"' EXIT
tail -n +"$MARKER_LINE" "$0" | tar -xz -C "$TMPDIR_WORK"
SUITE_DIR="$(find "$TMPDIR_WORK" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
exec bash "$SUITE_DIR/install.sh" "${PASS_ARGS[@]}"
exit 0
__LANVID_PAYLOAD_BELOW__
STUBEOF

cat "$TAR_OUT" >> "$RUN_OUT"
chmod 0755 "$RUN_OUT"
echo "[OK] Created Linux Suite Installers:"
echo "  RUN: $RUN_OUT ($(du -h "$RUN_OUT" | awk '{print $1}'))"
echo "  TGZ: $TAR_OUT ($(du -h "$TAR_OUT" | awk '{print $1}'))"
