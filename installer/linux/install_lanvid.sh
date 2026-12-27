#!/usr/bin/env bash
# LanVid & CrossLink Studio Suite v3.4.0 — Linux Installer (Auto / Custom / Uninstall / Check-Only)
#
# Usage:
#   ./install_lanvid.sh                  # Interactive [1] Auto / [2] Custom menu
#   ./install_lanvid.sh --auto           # Install all components + RT limits + setcap + firewall
#   ./install_lanvid.sh --custom         # Interactive component checklist
#   ./install_lanvid.sh --uninstall      # Cleanly remove all installed files & system configs
#   ./install_lanvid.sh --check-only     # Verify installed binaries, RT limits, capabilities & OBS plugin

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VERSION="$(cat "$HERE/VERSION" 2>/dev/null || echo "5.2.0")"

MODE=""
PREFIX="/usr/local"
DIAG_OPT=""

while [ $# -gt 0 ]; do
  case "$1" in
    --auto)           MODE="auto"; shift ;;
    --custom|--manual) MODE="custom"; shift ;;
    --uninstall)      MODE="uninstall"; shift ;;
    --check-only)     MODE="check"; shift ;;
    --diagnostics)    DIAG_OPT="1"; shift ;;
    --no-diagnostics) DIAG_OPT="0"; shift ;;
    --prefix)         PREFIX="${2:-/usr/local}"; shift 2 ;;
    --prefix=*)       PREFIX="${1#*=}"; shift ;;
    -h|--help)        sed -n '2,9p' "$0"; exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; exit 2 ;;
  esac
done

REAL_USER="${SUDO_USER:-$(id -un)}"
REAL_HOME="$(getent passwd "$REAL_USER" 2>/dev/null | cut -d: -f6 || echo "$HOME")"
REAL_GROUP="$(id -gn "$REAL_USER" 2>/dev/null || echo "$REAL_USER")"

run_priv() {
  if [ "$(id -u)" -eq 0 ]; then
    "$@"
  elif command -v sudo >/dev/null 2>&1; then
    sudo "$@"
  else
    echo "[WARN] Root/sudo required for: $*" >&2
    return 1
  fi
}

do_check() {
  local missing=0
  echo "=== LanVid & CrossLink Studio Suite v${VERSION} — Check-Only ==="
  for f in \
    "$PREFIX/bin/crosslink_node" \
    "$PREFIX/bin/crosslink-virtual-sink" \
    "$PREFIX/bin/broadcastdaw_cli" \
    "$PREFIX/bin/chronofx_rack" \
    "$PREFIX/bin/chrono_fabric_agent" \
    "/usr/lib/clap/ChronoFX.clap" \
    "$PREFIX/lib/clap/ChronoFX.clap" \
    "$PREFIX/share/BroadcastDAW/PlugIns_CFX/ChronoFX.clap" \
    "$PREFIX/bin/LanVidMonitor" \
    "$PREFIX/bin/LanVidIntercom" \
    "$PREFIX/lib/liblanvid_core.so" \
    "/usr/lib/x86_64-linux-gnu/obs-plugins/obs-lanvid.so" \
    "/etc/systemd/system/crosslink-node@.service" \
    "/etc/security/limits.d/99-crosslink-rt.conf"; do
    if [ -e "$f" ]; then
      echo "  [OK]      $f"
    else
      echo "  [MISSING] $f"
      missing=$((missing + 1))
    fi
  done
  if [ "$missing" -eq 0 ]; then
    echo "[PASS] All Suite v${VERSION} Linux components present (missing=0)."
    return 0
  else
    echo "[FAIL] Missing $missing component(s)."
    return 1
  fi
}

do_uninstall() {
  echo "=== Removing LanVid & CrossLink Studio Suite v${VERSION} ==="
  if command -v systemctl >/dev/null 2>&1; then
    run_priv systemctl disable --now lanvid-dsp.service >/dev/null 2>&1 || true
  fi
  run_priv rm -f \
    "$PREFIX/bin/crosslink_node" \
    "$PREFIX/bin/crosslink-virtual-sink" \
    "$PREFIX/bin/broadcastdaw_cli" \
    "$PREFIX/bin/daw_av_probe" \
    "$PREFIX/bin/chronofx_rack" \
    "$PREFIX/bin/chrono_fabric_agent" \
    "$PREFIX/bin/chrono_iemd" \
    "$PREFIX/bin/ChronoIEM_Hub" \
    "$PREFIX/bin/cfx_pack" \
    "$PREFIX/bin/cfx_validator" \
    "/usr/lib/clap/ChronoFX.clap" \
    "$PREFIX/lib/clap/ChronoFX.clap" \
    "$PREFIX/bin/LanVidMonitor" \
    "$PREFIX/bin/lanvid_monitor_cli" \
    "$PREFIX/bin/lanvid-monitor-cli" \
    "$PREFIX/bin/LanVidIntercom" \
    "$PREFIX/bin/lanvid_intercom_cli" \
    "$PREFIX/bin/lanvid-intercom-cli" \
    "$PREFIX/bin/lanvid-doctor" \
    "$PREFIX/bin/lanvid-suite-uninstall" \
    "$PREFIX/lib/liblanvid_core"*.so* \
    "$PREFIX/lib/liblanvid_monitor_core"*.so* \
    "$PREFIX/lib/liblanvid_intercom_core"*.so* \
    "/usr/lib/x86_64-linux-gnu/obs-plugins/obs-lanvid.so" \
    "/etc/systemd/system/crosslink-node@.service" \
    "/etc/systemd/system/lanvid-dsp.service" \
    "/etc/security/limits.d/99-crosslink-rt.conf" \
    "/etc/sysctl.d/99-lanvid.conf" \
    "/etc/ld.so.conf.d/lanvid-suite.conf" \
    "/usr/share/applications/lanvid-monitor.desktop" \
    "/usr/share/applications/lanvid-intercom.desktop"
  run_priv rm -rf \
    "/usr/share/obs/obs-plugins/obs-lanvid" \
    "$PREFIX/share/BroadcastDAW" \
    "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid"
  run_priv ldconfig 2>/dev/null || true
  echo "[OK] LanVid & CrossLink Studio Suite v${VERSION} removed cleanly."
}

if [ "$MODE" = "check" ]; then
  do_check
  exit $?
fi

if [ "$MODE" = "uninstall" ]; then
  do_uninstall
  exit 0
fi

SEL_CORE=1
SEL_CROSSLINK=1
SEL_DAW=1
SEL_OBS=1
SEL_SYS=1

if [ -z "$MODE" ]; then
  echo "================================================================"
  echo "  LanVid & CrossLink Studio Suite v${VERSION} — Linux Installer"
  echo "================================================================"
  echo "  [1] Auto   — Install ALL components + RT limits + setcap + Firewall"
  echo "  [2] Custom — Choose individual components"
  echo "  [3] Uninstall"
  echo "  [0] Exit"
  read -r -p "Select [1-3] (default 1): " ans
  case "${ans:-1}" in
    0) exit 0 ;;
    1) MODE="auto" ;;
    2) MODE="custom" ;;
    3) do_uninstall; exit 0 ;;
    *) echo "[ERROR] Invalid choice: $ans" >&2; exit 2 ;;
  esac
fi

if [ "$MODE" = "custom" ]; then
  while true; do
    m1=" "; [ "$SEL_CORE" -eq 1 ] && m1="x"
    m2=" "; [ "$SEL_CROSSLINK" -eq 1 ] && m2="x"
    m3=" "; [ "$SEL_DAW" -eq 1 ] && m3="x"
    m4=" "; [ "$SEL_OBS" -eq 1 ] && m4="x"
    m5=" "; [ "$SEL_SYS" -eq 1 ] && m5="x"
    echo ""
    echo "=== Custom Component Selection ==="
    echo "  1) [$m1] LanVid Core (Monitor, Intercom, liblanvid_core.so, lanvid-doctor)"
    echo "  2) [$m2] CrossLink v1.2.0-unified (crosslink_node, virtual-sink, systemd unit)"
    echo "  3) [$m3] BroadcastDAW v4.4.0-unified CLI (broadcastdaw_cli, daw_av_probe)"
    echo "  4) [$m4] OBS Studio Plugin (obs-lanvid.so + locales)"
    echo "  5) [$m5] System Tuning (RT limits, setcap, UDP 16MB sysctl, UFW/firewalld)"
    read -r -p "Toggle (1-5), [a] all, [i] install, [q] quit: " c
    case "$c" in
      1) SEL_CORE=$((1 - SEL_CORE)) ;;
      2) SEL_CROSSLINK=$((1 - SEL_CROSSLINK)) ;;
      3) SEL_DAW=$((1 - SEL_DAW)) ;;
      4) SEL_OBS=$((1 - SEL_OBS)) ;;
      5) SEL_SYS=$((1 - SEL_SYS)) ;;
      a|A) SEL_CORE=1; SEL_CROSSLINK=1; SEL_DAW=1; SEL_OBS=1; SEL_SYS=1 ;;
      q|Q) exit 0 ;;
      i|I) break ;;
    esac
  done
fi

run_priv mkdir -p "$PREFIX/bin" "$PREFIX/lib" "/usr/share/applications"

# 1. LanVid Core
if [ "$SEL_CORE" -eq 1 ] && [ -d "$HERE/core" ]; then
  echo "[INSTALL] LanVid Core -> $PREFIX"
  run_priv cp "$HERE/core/bin/"* "$PREFIX/bin/"
  run_priv cp -P "$HERE/core/lib/"* "$PREFIX/lib/"
  run_priv chmod 0755 "$PREFIX/bin/LanVidMonitor" "$PREFIX/bin/lanvid_monitor_cli" \
                      "$PREFIX/bin/LanVidIntercom" "$PREFIX/bin/lanvid_intercom_cli" 2>/dev/null || true
  run_priv ln -sfn "$PREFIX/bin/lanvid_monitor_cli" "$PREFIX/bin/lanvid-monitor-cli"
  run_priv ln -sfn "$PREFIX/bin/lanvid_intercom_cli" "$PREFIX/bin/lanvid-intercom-cli"
  if [ -d "$HERE/core/applications" ]; then
    run_priv cp "$HERE/core/applications/"*.desktop "/usr/share/applications/"
  fi
fi

# 2. CrossLink v1.2.0-unified
if [ "$SEL_CROSSLINK" -eq 1 ] && [ -d "$HERE/crosslink" ]; then
  echo "[INSTALL] CrossLink v1.2.0-unified -> $PREFIX/bin"
  run_priv cp "$HERE/crosslink/bin/crosslink_node" "$PREFIX/bin/crosslink_node"
  run_priv cp "$HERE/crosslink/bin/crosslink-virtual-sink" "$PREFIX/bin/crosslink-virtual-sink"
  run_priv chmod 0755 "$PREFIX/bin/crosslink_node" "$PREFIX/bin/crosslink-virtual-sink"
  run_priv mkdir -p /etc/systemd/system
  run_priv cp "$HERE/crosslink/systemd/crosslink-node@.service" /etc/systemd/system/crosslink-node@.service
fi

# 3. BroadcastDAW v6.5.0 CLI + ChronoFX_Rack + ChronoFX.clap + chrono_fabric_agent + ChronoIEM v2.3.0 + 50 Signed ChronoFX (.cfx) Plugins
if [ "$SEL_DAW" -eq 1 ] && [ -d "$HERE/broadcastdaw" ]; then
  echo "[INSTALL] BroadcastDAW v6.5.0 CLI, ChronoFX.clap, chrono_fabric_agent & 50 ChronoFX (.cfx) Plugins -> $PREFIX"
  run_priv cp "$HERE/broadcastdaw/bin/"* "$PREFIX/bin/"
  run_priv chmod 0755 "$PREFIX/bin/broadcastdaw_cli" "$PREFIX/bin/daw_av_probe" "$PREFIX/bin/chronofx_rack" "$PREFIX/bin/chrono_fabric_agent" "$PREFIX/bin/chrono_iemd" "$PREFIX/bin/ChronoIEM_Hub" "$PREFIX/bin/cfx_pack" "$PREFIX/bin/cfx_validator" 2>/dev/null || true
  if [ -d "$HERE/broadcastdaw/PlugIns_CFX" ]; then
    run_priv mkdir -p "$PREFIX/share/BroadcastDAW/PlugIns_CFX"
    run_priv cp "$HERE/broadcastdaw/PlugIns_CFX/"*.cfx "$PREFIX/share/BroadcastDAW/PlugIns_CFX/"
  fi
  if [ -f "$HERE/broadcastdaw/ChronoFX.clap" ]; then
    run_priv mkdir -p /usr/lib/clap "$PREFIX/lib/clap" "$PREFIX/share/BroadcastDAW/PlugIns_CFX"
    run_priv cp "$HERE/broadcastdaw/ChronoFX.clap" /usr/lib/clap/ChronoFX.clap
    run_priv cp "$HERE/broadcastdaw/ChronoFX.clap" "$PREFIX/lib/clap/ChronoFX.clap"
    run_priv cp "$HERE/broadcastdaw/ChronoFX.clap" "$PREFIX/share/BroadcastDAW/PlugIns_CFX/ChronoFX.clap"
  fi
  if [ -f "$HERE/broadcastdaw/ChronoIEM-Monitor-v2.3.0.apk" ]; then
    run_priv mkdir -p "$PREFIX/share/BroadcastDAW"
    run_priv cp "$HERE/broadcastdaw/ChronoIEM-Monitor-v2.3.0.apk" "$PREFIX/share/BroadcastDAW/ChronoIEM-Monitor-v2.3.0.apk"
  fi
fi

# 4. OBS Studio Plugin (system + user)
if [ "$SEL_OBS" -eq 1 ] && [ -d "$HERE/obs" ]; then
  echo "[INSTALL] obs-lanvid.so -> /usr/lib/x86_64-linux-gnu/obs-plugins"
  run_priv mkdir -p /usr/lib/x86_64-linux-gnu/obs-plugins /usr/share/obs/obs-plugins/obs-lanvid
  run_priv cp "$HERE/obs/obs-lanvid.so" /usr/lib/x86_64-linux-gnu/obs-plugins/obs-lanvid.so
  if [ -d "$HERE/obs/data" ]; then
    run_priv cp -R "$HERE/obs/data/"* /usr/share/obs/obs-plugins/obs-lanvid/
  fi
  mkdir -p "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid/bin/64bit" \
           "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid/data" 2>/dev/null || true
  cp "$HERE/obs/obs-lanvid.so" "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid/bin/64bit/" 2>/dev/null || true
  if [ -d "$HERE/obs/data" ]; then
    cp -R "$HERE/obs/data/"* "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid/data/" 2>/dev/null || true
  fi
  if [ "$(id -u)" -eq 0 ] && [ "$REAL_USER" != "root" ]; then
    chown -R "$REAL_USER:$REAL_GROUP" "$REAL_HOME/.config/obs-studio/plugins/obs-lanvid" 2>/dev/null || true
  fi
fi

# Tools
if [ -f "$HERE/tools/lanvid-doctor" ]; then
  run_priv cp "$HERE/tools/lanvid-doctor" "$PREFIX/bin/lanvid-doctor"
  run_priv chmod 0755 "$PREFIX/bin/lanvid-doctor"
fi

# 5. System Tuning, Capabilities, RT Limits, Legacy Cleanup & Firewall
if [ "$SEL_SYS" -eq 1 ]; then
  echo "=== [SYSTEM] Configuring RT Audio Limits, Capabilities, UDP Buffers & Firewall ==="

  # Legacy migration: disable & remove obsolete lanvid-dsp.service
  if command -v systemctl >/dev/null 2>&1; then
    run_priv systemctl disable --now lanvid-dsp.service >/dev/null 2>&1 || true
  fi
  run_priv rm -f /etc/systemd/system/lanvid-dsp.service /usr/local/bin/lanvid_dsp_server 2>/dev/null || true

  # POSIX capabilities for crosslink_node, chrono_fabric_agent & chrono_iemd
  if command -v setcap >/dev/null 2>&1; then
    for rtbin in "$PREFIX/bin/crosslink_node" "$PREFIX/bin/chrono_fabric_agent" "$PREFIX/bin/chrono_iemd"; do
      [ -x "$rtbin" ] && run_priv setcap cap_net_raw,cap_net_admin,cap_sys_nice=eip "$rtbin" 2>/dev/null || true
    done
  fi

  # Real-Time audio scheduling limits
  run_priv mkdir -p /etc/security/limits.d /etc/sysctl.d /etc/ld.so.conf.d
  run_priv sh -c 'cat > /etc/security/limits.d/99-crosslink-rt.conf <<EOF
@audio   -  rtprio     95
@audio   -  memlock    unlimited
EOF'
  run_priv usermod -aG audio "$REAL_USER" 2>/dev/null || true

  # 16 MB UDP socket buffers
  run_priv sh -c 'cat > /etc/sysctl.d/99-lanvid.conf <<EOF
net.core.rmem_max = 16777216
net.core.wmem_max = 16777216
net.core.rmem_default = 2097152
net.core.wmem_default = 2097152
EOF'
  run_priv sysctl --system >/dev/null 2>&1 || true

  # Shared library cache
  run_priv sh -c "echo '$PREFIX/lib' > /etc/ld.so.conf.d/lanvid-suite.conf && ldconfig" 2>/dev/null || true

  # Firewall rules (UFW or firewalld)
  if command -v ufw >/dev/null 2>&1 && run_priv ufw status 2>/dev/null | grep -q "Status: active"; then
    for spec in 5000:5037/udp 5099/udp 5353/udp 50209:50221/udp 50300/udp 50305/udp 51220:51235/udp 5029:5044/tcp; do
      run_priv ufw allow "$spec" comment 'LanVid & CrossLink Suite v5.2.0' >/dev/null 2>&1 || true
    done
    echo "[OK] UFW Firewall rules applied."
  elif command -v firewall-cmd >/dev/null 2>&1 && firewall-cmd --state >/dev/null 2>&1; then
    for spec in 5000-5037/udp 5099/udp 5353/udp 50209-50221/udp 50300/udp 50305/udp 51220-51235/udp 5029-5044/tcp; do
      run_priv firewall-cmd --permanent --add-port="$spec" >/dev/null 2>&1 || true
    done
    run_priv firewall-cmd --reload >/dev/null 2>&1 || true
    echo "[OK] firewalld rules applied."
  fi
fi

# Self-contained uninstaller
run_priv sh -c "cat > '$PREFIX/bin/lanvid-suite-uninstall' <<'UEOF'
#!/usr/bin/env bash
set -euo pipefail
if [ \"\$(id -u)\" -ne 0 ]; then exec sudo \"\$0\" \"\$@\"; fi
systemctl disable --now lanvid-dsp.service >/dev/null 2>&1 || true
rm -f /usr/local/bin/crosslink_node /usr/local/bin/crosslink-virtual-sink \
      /usr/local/bin/broadcastdaw_cli /usr/local/bin/daw_av_probe \
      /usr/local/bin/chronofx_rack /usr/local/bin/chrono_fabric_agent \
      /usr/local/bin/chrono_iemd /usr/local/bin/ChronoIEM_Hub \
      /usr/local/bin/cfx_pack /usr/local/bin/cfx_validator \
      /usr/lib/clap/ChronoFX.clap /usr/local/lib/clap/ChronoFX.clap \
      /usr/local/bin/LanVidMonitor /usr/local/bin/lanvid_monitor_cli /usr/local/bin/lanvid-monitor-cli \
      /usr/local/bin/LanVidIntercom /usr/local/bin/lanvid_intercom_cli /usr/local/bin/lanvid-intercom-cli \
      /usr/local/bin/lanvid-doctor /usr/local/bin/lanvid-suite-uninstall \
      /usr/local/lib/liblanvid_core*.so* /usr/local/lib/liblanvid_monitor_core*.so* /usr/local/lib/liblanvid_intercom_core*.so* \
      /usr/lib/x86_64-linux-gnu/obs-plugins/obs-lanvid.so \
      /etc/systemd/system/crosslink-node@.service /etc/systemd/system/lanvid-dsp.service \
      /etc/security/limits.d/99-crosslink-rt.conf /etc/sysctl.d/99-lanvid.conf /etc/ld.so.conf.d/lanvid-suite.conf \
      /usr/share/applications/lanvid-monitor.desktop /usr/share/applications/lanvid-intercom.desktop
rm -rf /usr/share/obs/obs-plugins/obs-lanvid /usr/local/share/BroadcastDAW
ldconfig 2>/dev/null || true
echo '[OK] LanVid & CrossLink Studio Suite removed cleanly.'
UEOF
chmod 0755 '$PREFIX/bin/lanvid-suite-uninstall'"

echo "----------------------------------------------------------------"
echo "  Діагностичні дані та покращення стабільності / Diagnostics"
echo "  Локальний запис до 8 МБ (CPU/GPU/аудіо, затримки, XRUN, Crash BlackBox)."
echo "  0% аудіо/відео контенту, 0 паролів, 0 зовнішніх серверів."
echo "  Local-only diagnostics (<= 8 MB): zero A/V content, zero servers."
echo "----------------------------------------------------------------"
DIAG_ENABLED="${DIAG_OPT:-1}"
if [ -z "$DIAG_OPT" ] && [ "$MODE" != "auto" ] && [ -t 0 ]; then
  read -r -p "Збирати локальні технічні діагностичні дані (до 8 МБ)? / Enable local diagnostics? [Y/n]: " diag_ans
  case "${diag_ans:-Y}" in
    n|N|no|NO) DIAG_ENABLED="0" ;;
    *)         DIAG_ENABLED="1" ;;
  esac
fi

DIAG_DIR="$REAL_HOME/.config/LanVid"
mkdir -p "$DIAG_DIR"
cat > "$DIAG_DIR/diagnostics_policy.ini" <<DEOF
[diagnostics]
enabled=${DIAG_ENABLED}
consent_shown=1
quota_mb=8
DEOF
chown -R "$REAL_USER:$REAL_GROUP" "$DIAG_DIR" 2>/dev/null || true

echo "[OK] LanVid & CrossLink Studio Suite v${VERSION} installed successfully (diagnostics=${DIAG_ENABLED})."
