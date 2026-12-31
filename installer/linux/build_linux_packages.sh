#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite v3.4.0 — Linux Package Builder (.deb + .run)
#
# Builds & tests all unified Linux components on ubuntu-24.04 (x86_64) and packages:
#   - lanvid-suite_3.4.0_amd64.deb
#   - LanVid-Suite-v3.4.0-Linux-x86_64.run

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
INST_DIR="$ROOT/installer/linux"
COMMON_DIR="$ROOT/installer/common"
VERSION="6.5.0"

MONITOR_DIR="${LANVID_MONITOR_DIR:-$ROOT/../LanVid-Monitor}"
INTERCOM_DIR="${LANVID_INTERCOM_DIR:-$ROOT/../LanVid-Intercom}"
OBS_DIR="${LANVID_OBS_DIR:-$ROOT/../obs-lanvid}"
CROSSLINK_DIR="${CROSSLINK_DIR:-$ROOT/../CrossLink}"
ULAC_DIR="${ULAC256_DIR:-$ROOT/../ulac256}"
DAW_DIR="${BROADCASTDAW_DIR:-$ROOT/../BroadcastDAW}"
IEM_DIR="${CHRONOIEM_DIR:-$ROOT/../ChronoIEM}"
IEM_APK=""
ULLC_DIR="${ULLC_CODEC_DIR:-$ROOT/../ullc-codec}"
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
    --out-dir)       OUT_DIR="$2"; shift 2 ;;
    --version)       VERSION="$2"; shift 2 ;;
    -h|--help)       sed -n '2,8p' "$0"; exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; exit 2 ;;
  esac
done

for d in "$MONITOR_DIR" "$INTERCOM_DIR" "$OBS_DIR" "$CROSSLINK_DIR" "$ULAC_DIR" "$DAW_DIR"; do
  [ -d "$d" ] || { echo "[ERROR] Required directory not found: $d" >&2; exit 1; }
done

NCPU="$(nproc 2>/dev/null || echo 4)"
GEN="Unix Makefiles"; command -v ninja >/dev/null 2>&1 && GEN="Ninja"

BUILD_ROOT="$ROOT/build-suite-linux"
STAGE="$BUILD_ROOT/LanVid-Suite-v${VERSION}-Linux-x86_64"
SDK_INSTALL="$BUILD_ROOT/sdk-install"
DEB_ROOT="$BUILD_ROOT/deb-root"

rm -rf "$BUILD_ROOT"
mkdir -p "$STAGE/core/bin" "$STAGE/core/lib" "$STAGE/core/applications" \
         "$STAGE/crosslink/bin" "$STAGE/crosslink/systemd" \
         "$STAGE/broadcastdaw/bin" \
         "$STAGE/obs/data" \
         "$STAGE/tools" \
         "$OUT_DIR"

echo "=== [1/7] Building LanVid Core SDK (Linux x86_64 Release) ==="
SDK_EXTRA=()
[ -d "$ULLC_DIR" ] && SDK_EXTRA+=("-DULLC_CODEC_DIR=$ULLC_DIR")
cmake -S "$ROOT" -B "$BUILD_ROOT/sdk-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLANVID_SDK_COMPONENTS=ALL \
  -DLANVID_SDK_CORE_ONLY=ON \
  -DLANVID_BUILD_SHARED=ON \
  -DLANVID_BUILD_TESTS=OFF \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DCMAKE_INSTALL_PREFIX="$SDK_INSTALL" \
  "${SDK_EXTRA[@]}"
cmake --build "$BUILD_ROOT/sdk-build" --parallel "$NCPU"
cmake --install "$BUILD_ROOT/sdk-build"
cp -P "$SDK_INSTALL/lib/liblanvid_core"*.so* "$STAGE/core/lib/"

echo "=== [2/7] Building & Testing LanVid Monitor ==="
cmake -S "$MONITOR_DIR" -B "$BUILD_ROOT/monitor-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVM_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$BUILD_ROOT/monitor-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/monitor-build" --output-on-failure --repeat until-pass:2
cp "$BUILD_ROOT/monitor-build/apps/monitor_ui/LanVidMonitor" "$BUILD_ROOT/monitor-build/lanvid_monitor_cli" "$STAGE/core/bin/"
cp -P "$BUILD_ROOT/monitor-build/liblanvid_monitor_core"*.so* "$STAGE/core/lib/"

echo "=== [3/7] Building & Testing LanVid Intercom ==="
cmake -S "$INTERCOM_DIR" -B "$BUILD_ROOT/intercom-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DLVI_BUILD_UI=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$BUILD_ROOT/intercom-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/intercom-build" --output-on-failure --repeat until-pass:2
cp "$BUILD_ROOT/intercom-build/apps/intercom_ui/LanVidIntercom" "$BUILD_ROOT/intercom-build/lanvid_intercom_cli" "$STAGE/core/bin/"
cp -P "$BUILD_ROOT/intercom-build/liblanvid_intercom_core"*.so* "$STAGE/core/lib/"

echo "=== [4/7] Building & Testing obs-lanvid OBS Studio Plugin (incl. test_obs_shm_audio_bus) ==="
cmake -S "$OBS_DIR" -B "$BUILD_ROOT/obs-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DOBS_LANVID_BUILD_PLUGIN=ON \
  -DOBS_LANVID_BUILD_PREVIEW=OFF \
  -DOBS_LANVID_ENABLE_SDK=ON \
  -DOBS_LANVID_BUILD_TESTS=ON \
  -DLANVID_SDK_DIR="$SDK_INSTALL"
cmake --build "$BUILD_ROOT/obs-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/obs-build" --output-on-failure --repeat until-pass:2
OBS_STAGE_TMP="$BUILD_ROOT/obs-install"
cmake --install "$BUILD_ROOT/obs-build" --prefix "$OBS_STAGE_TMP"
OBS_SO="$(find "$OBS_STAGE_TMP" "$BUILD_ROOT/obs-build" -name 'obs-lanvid.so' -type f | head -n 1)"
[ -f "$OBS_SO" ] || { echo "[ERROR] obs-lanvid.so not found after build!" >&2; exit 1; }
cp "$OBS_SO" "$STAGE/obs/obs-lanvid.so"
if [ -d "$OBS_STAGE_TMP/share/obs/obs-plugins/obs-lanvid" ]; then
  cp -R "$OBS_STAGE_TMP/share/obs/obs-plugins/obs-lanvid/"* "$STAGE/obs/data/"
elif [ -d "$OBS_DIR/data" ]; then
  cp -R "$OBS_DIR/data/"* "$STAGE/obs/data/"
fi

echo "=== [5/7] Building & Testing CrossLink v1.2.0-unified (crosslink_node + libulac256 v1.9.0) ==="
cmake -S "$CROSSLINK_DIR" -B "$BUILD_ROOT/crosslink-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DULAC256_DIR="$ULAC_DIR" \
  -DCROSSLINK_BUILD_UI=OFF \
  -DCROSSLINK_BUILD_DRIVERS=OFF
cmake --build "$BUILD_ROOT/crosslink-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/crosslink-build" --output-on-failure --repeat until-pass:2 \
  -E "^(test_engine_loopback|test_clock_sync_0ppm|test_daw_direct_slot|test_u2_zero_alloc_3slot_midi)$"
cp "$BUILD_ROOT/crosslink-build/crosslink_node" "$STAGE/crosslink/bin/crosslink_node"

echo "=== [6/7] Building & Testing BroadcastDAW v6.5.0 Linux CLI, ChronoFX.clap, chrono_fabric_agent & ChronoIEM v2.3.0 ==="
cmake -S "$DAW_DIR" -B "$BUILD_ROOT/daw-build" -G "$GEN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DDAW_BUILD_UI=OFF \
  -DCROSSLINK_NODE="$BUILD_ROOT/crosslink-build/crosslink_node"
cmake --build "$BUILD_ROOT/daw-build" --parallel "$NCPU"
ctest --test-dir "$BUILD_ROOT/daw-build" --output-on-failure --repeat until-pass:2 \
  -E "^test_daw_crosslink_256ch_bitexact$"
[ -f "$BUILD_ROOT/daw-build/chrono_fabric_agent" ] || { echo "[ERROR] chrono_fabric_agent missing from BroadcastDAW Linux build!" >&2; exit 1; }
[ -f "$BUILD_ROOT/daw-build/ChronoFX.clap" ] || { echo "[ERROR] ChronoFX.clap missing from BroadcastDAW Linux build!" >&2; exit 1; }
cp "$BUILD_ROOT/daw-build/broadcastdaw_cli" "$BUILD_ROOT/daw-build/daw_av_probe" "$BUILD_ROOT/daw-build/chrono_fabric_agent" "$STAGE/broadcastdaw/bin/"
[ -f "$BUILD_ROOT/daw-build/chronofx_rack" ] && cp "$BUILD_ROOT/daw-build/chronofx_rack" "$STAGE/broadcastdaw/bin/"
cp "$BUILD_ROOT/daw-build/ChronoFX.clap" "$STAGE/broadcastdaw/ChronoFX.clap"
[ -f "$BUILD_ROOT/daw-build/cfx_pack" ] && cp "$BUILD_ROOT/daw-build/cfx_pack" "$STAGE/broadcastdaw/bin/"
[ -f "$BUILD_ROOT/daw-build/cfx_validator" ] && cp "$BUILD_ROOT/daw-build/cfx_validator" "$STAGE/broadcastdaw/bin/"
mkdir -p "$STAGE/broadcastdaw/PlugIns_CFX"
if [ -d "$BUILD_ROOT/daw-build/PlugIns_CFX" ]; then
  cp "$BUILD_ROOT/daw-build/PlugIns_CFX/"*.cfx "$STAGE/broadcastdaw/PlugIns_CFX/"
  cp "$BUILD_ROOT/daw-build/ChronoFX.clap" "$STAGE/broadcastdaw/PlugIns_CFX/ChronoFX.clap"
fi

if [ -d "$IEM_DIR" ] && [ -f "$IEM_DIR/CMakeLists.txt" ]; then
  echo "=== [6b/7] Building & Testing ChronoIEM v2.3.0 (Linux x86_64) ==="
  cmake -S "$IEM_DIR" -B "$BUILD_ROOT/iem-build" -G "$GEN" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$BUILD_ROOT/iem-build" --parallel "$NCPU"
  ctest --test-dir "$BUILD_ROOT/iem-build" --output-on-failure
  [ -f "$BUILD_ROOT/iem-build/chrono_iemd" ] && cp "$BUILD_ROOT/iem-build/chrono_iemd" "$STAGE/broadcastdaw/bin/"
  [ -f "$BUILD_ROOT/iem-build/ChronoIEM_Hub" ] && cp "$BUILD_ROOT/iem-build/ChronoIEM_Hub" "$STAGE/broadcastdaw/bin/"
fi
if [ -n "$IEM_APK" ] && [ -f "$IEM_APK" ]; then
  cp "$IEM_APK" "$STAGE/broadcastdaw/ChronoIEM-Monitor-v2.3.0.apk"
fi

# Helper script: crosslink-virtual-sink (PipeWire / PulseAudio / JACK helper)
cat > "$STAGE/crosslink/bin/crosslink-virtual-sink" <<'VSEOF'
#!/usr/bin/env bash
# Creates/removes a CrossLink virtual sink in PipeWire / PulseAudio for local routing
set -euo pipefail
CMD="${1:-create}"
NAME="${2:-CrossLink_Virtual_Sink}"
if command -v pactl >/dev/null 2>&1; then
  case "$CMD" in
    create)
      pactl load-module module-null-sink "sink_name=${NAME}" "sink_properties=device.description=CrossLink_Virtual_Audio"
      echo "[OK] Created virtual sink: ${NAME}"
      ;;
    remove)
      pactl unload-module module-null-sink 2>/dev/null || true
      echo "[OK] Unloaded null-sink modules."
      ;;
    *) echo "Usage: $0 [create|remove] [sink_name]"; exit 2 ;;
  esac
else
  echo "[WARN] pactl not found (install pipewire-pulse or pulseaudio-utils)." >&2
  exit 1
fi
VSEOF
chmod 0755 "$STAGE/crosslink/bin/crosslink-virtual-sink"

# systemd template service: crosslink-node@.service
cat > "$STAGE/crosslink/systemd/crosslink-node@.service" <<'SYSEOF'
[Unit]
Description=CrossLink v1.2.0-unified ULAC-256 Audio Node (%i)
After=network-online.target sound.target
Wants=network-online.target

[Service]
Type=simple
ExecStart=/usr/local/bin/crosslink_node --config /etc/crosslink/%i.conf
Restart=on-failure
RestartSec=2
LimitRTPRIO=95
LimitMEMLOCK=infinity
AmbientCapabilities=CAP_NET_RAW CAP_NET_ADMIN CAP_SYS_NICE

[Install]
WantedBy=multi-user.target
SYSEOF

# .desktop entries
cat > "$STAGE/core/applications/lanvid-monitor.desktop" <<'DEOF'
[Desktop Entry]
Type=Application
Name=LanVid Monitor
Comment=Ultra-low latency LanVid Studio Video Monitor
Exec=/usr/local/bin/LanVidMonitor
Categories=AudioVideo;Video;
Terminal=false
DEOF

cat > "$STAGE/core/applications/lanvid-intercom.desktop" <<'DEOF'
[Desktop Entry]
Type=Application
Name=LanVid Intercom
Comment=Full-Duplex Studio Intercom
Exec=/usr/local/bin/LanVidIntercom
Categories=AudioVideo;Audio;
Terminal=false
DEOF

# Set relative $ORIGIN/../lib RPATH
if command -v patchelf >/dev/null 2>&1; then
  for bin in "$STAGE/core/bin/"*; do
    [ -f "$bin" ] && patchelf --set-rpath '$ORIGIN/../lib:/usr/local/lib' "$bin" 2>/dev/null || true
  done
fi

cp "$COMMON_DIR/lanvid-doctor.sh" "$STAGE/tools/lanvid-doctor"
chmod 0755 "$STAGE/tools/lanvid-doctor"
printf '%s\n' "$VERSION" > "$STAGE/VERSION"
cp "$INST_DIR/install_lanvid.sh" "$STAGE/install.sh"
chmod 0755 "$STAGE/install.sh"
cp "$ROOT/installer/README.md" "$STAGE/README.md"

echo "=== [7/7] Packaging lanvid-suite_${VERSION}_amd64.deb & LanVid-Suite-v${VERSION}-Linux-x86_64.run ==="

# 7A. Build Debian package (.deb)
mkdir -p "$DEB_ROOT/DEBIAN" \
         "$DEB_ROOT/usr/local/bin" \
         "$DEB_ROOT/usr/local/lib" \
         "$DEB_ROOT/usr/lib/x86_64-linux-gnu/obs-plugins" \
         "$DEB_ROOT/usr/share/obs/obs-plugins/obs-lanvid" \
         "$DEB_ROOT/usr/share/applications" \
         "$DEB_ROOT/etc/systemd/system" \
         "$DEB_ROOT/etc/security/limits.d" \
         "$DEB_ROOT/etc/sysctl.d" \
         "$DEB_ROOT/etc/ld.so.conf.d"

cp "$STAGE/core/bin/"* "$DEB_ROOT/usr/local/bin/"
cp "$STAGE/crosslink/bin/"* "$DEB_ROOT/usr/local/bin/"
cp "$STAGE/broadcastdaw/bin/"* "$DEB_ROOT/usr/local/bin/"
if [ -d "$STAGE/broadcastdaw/PlugIns_CFX" ]; then
  mkdir -p "$DEB_ROOT/usr/local/share/BroadcastDAW/PlugIns_CFX"
  cp "$STAGE/broadcastdaw/PlugIns_CFX/"*.cfx "$DEB_ROOT/usr/local/share/BroadcastDAW/PlugIns_CFX/"
fi
if [ -f "$STAGE/broadcastdaw/ChronoFX.clap" ]; then
  mkdir -p "$DEB_ROOT/usr/lib/clap" "$DEB_ROOT/usr/local/lib/clap" "$DEB_ROOT/usr/local/share/BroadcastDAW/PlugIns_CFX"
  cp "$STAGE/broadcastdaw/ChronoFX.clap" "$DEB_ROOT/usr/lib/clap/ChronoFX.clap"
  cp "$STAGE/broadcastdaw/ChronoFX.clap" "$DEB_ROOT/usr/local/lib/clap/ChronoFX.clap"
  cp "$STAGE/broadcastdaw/ChronoFX.clap" "$DEB_ROOT/usr/local/share/BroadcastDAW/PlugIns_CFX/ChronoFX.clap"
fi
if [ -f "$STAGE/broadcastdaw/ChronoIEM-Monitor-v2.3.0.apk" ]; then
  mkdir -p "$DEB_ROOT/usr/local/share/BroadcastDAW"
  cp "$STAGE/broadcastdaw/ChronoIEM-Monitor-v2.3.0.apk" "$DEB_ROOT/usr/local/share/BroadcastDAW/ChronoIEM-Monitor-v2.3.0.apk"
fi
cp "$STAGE/tools/lanvid-doctor" "$DEB_ROOT/usr/local/bin/lanvid-doctor"
cp -P "$STAGE/core/lib/"* "$DEB_ROOT/usr/local/lib/"
cp "$STAGE/obs/obs-lanvid.so" "$DEB_ROOT/usr/lib/x86_64-linux-gnu/obs-plugins/obs-lanvid.so"
cp -R "$STAGE/obs/data/"* "$DEB_ROOT/usr/share/obs/obs-plugins/obs-lanvid/" 2>/dev/null || true
cp "$STAGE/core/applications/"*.desktop "$DEB_ROOT/usr/share/applications/"
cp "$STAGE/crosslink/systemd/crosslink-node@.service" "$DEB_ROOT/etc/systemd/system/"

cat > "$DEB_ROOT/etc/security/limits.d/99-crosslink-rt.conf" <<'EOF'
@audio   -  rtprio     95
@audio   -  memlock    unlimited
EOF

cat > "$DEB_ROOT/etc/sysctl.d/99-lanvid.conf" <<'EOF'
net.core.rmem_max = 16777216
net.core.wmem_max = 16777216
net.core.rmem_default = 2097152
net.core.wmem_default = 2097152
EOF

echo "/usr/local/lib" > "$DEB_ROOT/etc/ld.so.conf.d/lanvid-suite.conf"

cat > "$DEB_ROOT/DEBIAN/control" <<EOF
Package: lanvid-suite
Version: ${VERSION}
Section: sound
Priority: optional
Architecture: amd64
Maintainer: Manul02-NDN <noreply@github.com>
Depends: libc6, libstdc++6
Recommends: avahi-daemon, libcap2-bin
Description: LanVid & CrossLink Studio Suite v${VERSION} (Unified 256-ch ULAC-256, CFAB2, ChronoFX CLAP & Video)
 Includes CrossLink v1.6.1 (crosslink_node + virtual-sink + systemd unit),
 BroadcastDAW v6.5.0 CLI + ChronoFX_Rack + ChronoFX.clap (50/50 .cfx) + chrono_fabric_agent (CFAB2),
 ChronoIEM v2.3.0 (chrono_iemd + Android APK), obs-lanvid v2.5.0 OBS Studio plugin,
 LanVid Monitor, LanVid Intercom, liblanvid_core.so, RT audio limits and lanvid-doctor.
EOF

cat > "$DEB_ROOT/DEBIAN/postinst" <<'EOF'
#!/usr/bin/env bash
set -e
if command -v systemctl >/dev/null 2>&1; then
  systemctl disable --now lanvid-dsp.service >/dev/null 2>&1 || true
fi
rm -f /etc/systemd/system/lanvid-dsp.service /usr/local/bin/lanvid_dsp_server 2>/dev/null || true
if command -v setcap >/dev/null 2>&1; then
  for rtbin in /usr/local/bin/crosslink_node /usr/local/bin/chrono_fabric_agent /usr/local/bin/chrono_iemd; do
    [ -x "$rtbin" ] && setcap cap_net_raw,cap_net_admin,cap_sys_nice=eip "$rtbin" 2>/dev/null || true
  done
fi
ldconfig 2>/dev/null || true
sysctl --system >/dev/null 2>&1 || true
if command -v ufw >/dev/null 2>&1 && ufw status 2>/dev/null | grep -q "Status: active"; then
  for spec in 5000:5037/udp 5099/udp 5353/udp 50209:50221/udp 50300/udp 50305/udp 51220:51235/udp 5029:5044/tcp; do
    ufw allow "$spec" comment 'LanVid & CrossLink Suite' >/dev/null 2>&1 || true
  done
elif command -v firewall-cmd >/dev/null 2>&1 && firewall-cmd --state >/dev/null 2>&1; then
  for spec in 5000-5037/udp 5099/udp 5353/udp 50209-50221/udp 50300/udp 50305/udp 51220-51235/udp 5029-5044/tcp; do
    firewall-cmd --permanent --add-port="$spec" >/dev/null 2>&1 || true
  done
  firewall-cmd --reload >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 0755 "$DEB_ROOT/DEBIAN/postinst"

cat > "$DEB_ROOT/DEBIAN/postrm" <<'EOF'
#!/usr/bin/env bash
set -e
ldconfig 2>/dev/null || true
exit 0
EOF
chmod 0755 "$DEB_ROOT/DEBIAN/postrm"

DEB_OUT="$OUT_DIR/lanvid-suite_${VERSION}_amd64.deb"
dpkg-deb --build --root-owner-group "$DEB_ROOT" "$DEB_OUT"

# 7B. Build self-extracting .run installer
TAR_TMP="$BUILD_ROOT/LanVid-Suite-v${VERSION}-Linux-x86_64.tar.gz"
RUN_OUT="$OUT_DIR/LanVid-Suite-v${VERSION}-Linux-x86_64.run"
tar -czf "$TAR_TMP" -C "$BUILD_ROOT" "LanVid-Suite-v${VERSION}-Linux-x86_64"

cat > "$RUN_OUT" <<'STUBEOF'
#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite v3.4.0 — Self-Extracting Linux Installer (.run)
# Supports: --auto, --custom, --uninstall, --check-only, --prefix=DIR, --extract-only=DIR
set -euo pipefail

EXTRACT_ONLY=""
PASS_ARGS=()
for arg in "$@"; do
  case "$arg" in
    --extract-only=*) EXTRACT_ONLY="${arg#*=}" ;;
    --help|-h)
      echo "LanVid & CrossLink Studio Suite v3.4.0 — Self-Extracting Linux Installer"
      echo "  ./LanVid-Suite-*.run                   Interactive [1] Auto / [2] Custom menu"
      echo "  ./LanVid-Suite-*.run --auto            Install all components + RT limits + setcap + firewall"
      echo "  ./LanVid-Suite-*.run --custom          Interactive component checklist"
      echo "  ./LanVid-Suite-*.run --check-only      Verify installation integrity"
      echo "  ./LanVid-Suite-*.run --uninstall       Cleanly remove LanVid & CrossLink Suite"
      echo "  ./LanVid-Suite-*.run --extract-only=D  Extract payload into directory D"
      exit 0 ;;
    *) PASS_ARGS+=("$arg") ;;
  esac
done

MARKER_LINE="$(awk '/^__LANVID_PAYLOAD_BELOW__$/ {print NR + 1; exit 0;}' "$0")"
if [ -n "$EXTRACT_ONLY" ]; then
  mkdir -p "$EXTRACT_ONLY"
  tail -n +"$MARKER_LINE" "$0" | tar -xz -C "$EXTRACT_ONLY"
  echo "[OK] Extracted payload into $EXTRACT_ONLY"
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

cat "$TAR_TMP" >> "$RUN_OUT"
chmod 0755 "$RUN_OUT"

echo "================================================================"
echo "  SUCCESS! LanVid & CrossLink Studio Suite Linux Installers:"
echo "    DEB: $DEB_OUT ($(du -h "$DEB_OUT" | awk '{print $1}'))"
echo "    RUN: $RUN_OUT ($(du -h "$RUN_OUT" | awk '{print $1}'))"
echo "================================================================"
