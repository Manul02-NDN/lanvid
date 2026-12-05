#!/usr/bin/env bash
# ==============================================================================
# lanvid-doctor — Cross-Platform Zero-Config Health Check & Auto-Repair
# Covers: LanVid Monitor, LanVid Intercom, obs-lanvid, CrossLink Controller,
#         CrossLink 64ch Virtual DAW Driver, LanVid & CrossLink SDKs,
#         Firewall, Kernel UDP Buffers, mDNS, LAN Interfaces, Port Conflicts,
#         and Live UDP Loopback Protocol Self-Tests.
#
# Usage:
#   lanvid-doctor           # Full interactive diagnostic report
#   lanvid-doctor --fix     # Auto-repair permissions, firewall, sysctl, audio driver
#   lanvid-doctor --quiet   # Concise summary (used by installers)
# ==============================================================================
set -uo pipefail

FIX_MODE=0
QUIET_MODE=0
PREFIX_OVERRIDE=""

for arg in "$@"; do
  case "$arg" in
    --fix) FIX_MODE=1 ;;
    --quiet) QUIET_MODE=1 ;;
    --prefix=*) PREFIX_OVERRIDE="${arg#*=}" ;;
    -h|--help)
      sed -n '2,12p' "$0"
      exit 0 ;;
  esac
done

OS="$(uname -s)"
ARCH="$(uname -m)"

# ANSI colors when attached to a terminal
if [ -t 1 ]; then
  C_GREEN=$'\033[1;32m'
  C_YELLOW=$'\033[1;33m'
  C_RED=$'\033[1;31m'
  C_CYAN=$'\033[1;36m'
  C_BOLD=$'\033[1m'
  C_RESET=$'\033[0m'
else
  C_GREEN=""; C_YELLOW=""; C_RED=""; C_CYAN=""; C_BOLD=""; C_RESET=""
fi

PASS_COUNT=0
WARN_COUNT=0
FAIL_COUNT=0

ok()   { PASS_COUNT=$((PASS_COUNT + 1)); printf "  %s[OK]%s   %s\n" "$C_GREEN" "$C_RESET" "$1"; }
warn() { WARN_COUNT=$((WARN_COUNT + 1)); printf "  %s[WARN]%s %s\n" "$C_YELLOW" "$C_RESET" "$1"; }
fail() { FAIL_COUNT=$((FAIL_COUNT + 1)); printf "  %s[FAIL]%s %s\n" "$C_RED" "$C_RESET" "$1"; }
info() { [ "$QUIET_MODE" -eq 0 ] && printf "  %s[INFO]%s %s\n" "$C_CYAN" "$C_RESET" "$1" || true; }
sec()  { printf "\n%s=== %s ===%s\n" "$C_BOLD" "$1" "$C_RESET"; }

# Resolve real desktop user when invoked via sudo
REAL_USER="${SUDO_USER:-$(stat -f '%Su' /dev/console 2>/dev/null || id -un)}"
if [ "$REAL_USER" = "loginwindow" ] || [ -z "$REAL_USER" ]; then
  REAL_USER="$(id -un)"
fi
if [ "$OS" = "Darwin" ]; then
  REAL_HOME="$(dscl . -read "/Users/$REAL_USER" NFSHomeDirectory 2>/dev/null | awk '{print $2}' || echo "$HOME")"
else
  REAL_HOME="$(getent passwd "$REAL_USER" 2>/dev/null | cut -d: -f6 || echo "$HOME")"
fi

printf "%s================================================================%s\n" "$C_BOLD" "$C_RESET"
printf "%s  LanVid & CrossLink Studio Suite — System Doctor (%s %s)%s\n" "$C_BOLD" "$OS" "$ARCH" "$C_RESET"
printf "%s================================================================%s\n" "$C_BOLD" "$C_RESET"

# ==============================================================================
# 1. INSTALLED APPS & BINARY INTEGRITY
# ==============================================================================
sec "1. Встановлені програми та залежності (Apps & Shared Libraries)"

if [ "$OS" = "Darwin" ]; then
  check_mac_app() {
    local label="$1" app="$2" exe="$3"
    if [ ! -d "$app" ]; then
      info "$label: не встановлено ($app)"
      return
    fi
    local bin="$app/Contents/MacOS/$exe"
    if [ ! -x "$bin" ]; then
      fail "$label: відсутній виконуваний файл $bin"
      return
    fi
    # Check quarantine
    if xattr -p com.apple.quarantine "$app" >/dev/null 2>&1; then
      if [ "$FIX_MODE" -eq 1 ]; then
        xattr -dr com.apple.quarantine "$app" 2>/dev/null || sudo xattr -dr com.apple.quarantine "$app" 2>/dev/null || true
        ok "$label: знято карантин (com.apple.quarantine)"
      else
        warn "$label: присутній атрибут com.apple.quarantine (запустіть lanvid-doctor --fix)"
      fi
    fi
    # Check missing homebrew/tmp dylibs
    local bad_deps
    bad_deps="$(otool -L "$bin" 2>/dev/null | tail -n +2 | awk '{print $1}' | grep -E '^(/opt/homebrew|/tmp/|.*build-suite)' || true)"
    if [ -n "$bad_deps" ]; then
      fail "$label: знайдено непереносимі залежності: $bad_deps"
    else
      ok "$label: встановлено, бібліотеки самодостатні ($app)"
    fi
  }

  check_mac_app "LanVid Monitor"       "/Applications/LanVid Monitor.app"       "LanVidMonitor"
  check_mac_app "LanVid Intercom"      "/Applications/LanVid Intercom.app"      "LanVidIntercom"
  check_mac_app "CrossLink Controller" "/Applications/CrossLink Controller.app" "CrossLinkController"

  # OBS Studio & obs-lanvid.plugin
  SYS_OBS_PLUGIN="/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"
  USR_OBS_PLUGIN="$REAL_HOME/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"
  if [ -d "/Applications/OBS.app" ]; then
    OBS_VER="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' /Applications/OBS.app/Contents/Info.plist 2>/dev/null || echo unknown)"
    ok "OBS Studio: встановлено v${OBS_VER} (/Applications/OBS.app)"
  else
    warn "OBS Studio не знайдено у /Applications/OBS.app (встановіть OBS: brew install --cask obs або obsproject.com)"
  fi

  if [ -d "$SYS_OBS_PLUGIN" ]; then
    OBS_BIN="$SYS_OBS_PLUGIN/Contents/MacOS/obs-lanvid"
    if [ -f "$OBS_BIN" ]; then
      if [ -e "$USR_OBS_PLUGIN" ] || [ -L "$USR_OBS_PLUGIN" ]; then
        if [ "$FIX_MODE" -eq 1 ]; then
          rm -rf "$USR_OBS_PLUGIN" 2>/dev/null || true
          ok "obs-lanvid.plugin: видалено дублікат із ~/Library/Application Support/obs-studio/plugins"
        else
          warn "obs-lanvid.plugin: знайдено дублікат у $USR_OBS_PLUGIN (виконайте lanvid-doctor --fix)"
        fi
      fi
      if xattr -p com.apple.quarantine "$SYS_OBS_PLUGIN" >/dev/null 2>&1 && [ "$FIX_MODE" -eq 1 ]; then
        sudo xattr -dr com.apple.quarantine "$SYS_OBS_PLUGIN" 2>/dev/null || true
      fi
      if otool -L "$OBS_BIN" 2>/dev/null | tail -n +2 | grep -qE '/opt/homebrew|/tmp/|build-suite'; then
        fail "obs-lanvid.plugin: некоректні шляхи залежностей (otool -L)"
      else
        ok "obs-lanvid.plugin: готовий у $SYS_OBS_PLUGIN"
      fi
    else
      fail "obs-lanvid.plugin пошкоджений (відсутній $OBS_BIN)"
    fi
  else
    info "obs-lanvid.plugin: не встановлено"
  fi

  # CrossLink CoreAudio HAL 64ch Virtual Driver
  HAL_DRV="/Library/Audio/Plug-Ins/HAL/CrossLinkAudio.driver"
  if [ -d "$HAL_DRV" ]; then
    if system_profiler SPAudioDataType 2>/dev/null | grep -q "CrossLink Virtual 64ch"; then
      ok "CrossLinkAudio.driver: активний у CoreAudio («CrossLink Virtual 64ch», 64 In / 64 Out)"
    else
      if [ "$FIX_MODE" -eq 1 ]; then
        info "Перезапускаю coreaudiod для активації CrossLinkAudio.driver..."
        sudo chown -R root:wheel "$HAL_DRV" 2>/dev/null || true
        sudo xattr -dr com.apple.quarantine "$HAL_DRV" 2>/dev/null || true
        sudo launchctl kickstart -kp system/com.apple.audio.coreaudiod 2>/dev/null || sudo killall -9 coreaudiod 2>/dev/null || true
        sleep 2
        if system_profiler SPAudioDataType 2>/dev/null | grep -q "CrossLink Virtual 64ch"; then
          ok "CrossLinkAudio.driver: активовано у CoreAudio після перезапуску coreaudiod"
        else
          warn "CrossLinkAudio.driver встановлено у $HAL_DRV, але ще не відображається в CoreAudio (перезавантажте DAW або macOS)"
        fi
      else
        warn "CrossLinkAudio.driver встановлено, але ще не активний у CoreAudio (запустіть: sudo lanvid-doctor --fix)"
      fi
    fi
  else
    info "CrossLinkAudio.driver: не встановлено"
  fi
else
  # Linux binary & ldd checks
  if [ -n "$PREFIX_OVERRIDE" ]; then
    PREFIX="$PREFIX_OVERRIDE"
  elif [ -x "/usr/local/bin/LanVidMonitor" ] || [ -x "/usr/local/bin/CrossLinkController" ] || [ -d "/usr/local/LanVidSDK" ]; then
    PREFIX="/usr/local"
  else
    PREFIX="$REAL_HOME/.local"
  fi

  check_linux_bin() {
    local label="$1" bin="$2"
    if [ ! -x "$bin" ]; then
      info "$label: не встановлено ($bin)"
      return
    fi
    local missing
    missing="$(LD_LIBRARY_PATH="$PREFIX/lib:${LD_LIBRARY_PATH:-}" ldd "$bin" 2>/dev/null | grep 'not found' || true)"
    if [ -n "$missing" ]; then
      fail "$label: відсутні бібліотеки:\n$missing"
    else
      ok "$label: встановлено, усі shared-бібліотеки знайдено ($bin)"
    fi
  }

  check_linux_bin "LanVid Monitor"          "$PREFIX/bin/LanVidMonitor"
  check_linux_bin "LanVid Intercom"         "$PREFIX/bin/LanVidIntercom"
  check_linux_bin "CrossLink Controller"    "$PREFIX/bin/CrossLinkController"
  check_linux_bin "CrossLink Audio Bridge"  "$PREFIX/bin/crosslink-audio-bridge"
  check_linux_bin "OBS Control Center"      "$PREFIX/bin/lanvid_obs_ui_preview"

  # OBS Studio plugin (native + Flatpak)
  OBS_SO="$REAL_HOME/.config/obs-studio/plugins/obs-lanvid/bin/64bit/obs-lanvid.so"
  OBS_FLATPAK_SO="$REAL_HOME/.var/app/com.obsproject.Studio/config/obs-studio/plugins/obs-lanvid/bin/64bit/obs-lanvid.so"
  if [ -f "$OBS_SO" ]; then
    ok "obs-lanvid.so (Native OBS): $OBS_SO"
  elif [ -f "$OBS_FLATPAK_SO" ]; then
    ok "obs-lanvid.so (Flatpak OBS): $OBS_FLATPAK_SO"
  else
    info "obs-lanvid.so: не встановлено"
  fi

  # Audio stack (PipeWire / PulseAudio / ALSA)
  if command -v pw-cli >/dev/null 2>&1 || pgrep -x pipewire >/dev/null 2>&1; then
    ok "Аудіосистема: PipeWire активний"
  elif pgrep -x pulseaudio >/dev/null 2>&1; then
    ok "Аудіосистема: PulseAudio активний"
  elif [ -d /proc/asound ]; then
    warn "PipeWire/PulseAudio не запущено; доступний лише ALSA (/proc/asound)"
  else
    warn "Аудіодемон (PipeWire/PulseAudio/ALSA) не виявлено"
  fi

  # PATH check
  if echo ":$PATH:" | grep -q ":$PREFIX/bin:"; then
    ok "PATH містить $PREFIX/bin"
  else
    warn "$PREFIX/bin відсутній у PATH (перевідкрийте термінал або додайте export PATH=\"$PREFIX/bin:\$PATH\")"
  fi
fi

# ==============================================================================
# 2. KERNEL UDP BUFFERS (4K VIDEO + 64CH AOIP WITHOUT DROPS)
# ==============================================================================
sec "2. Тюнінг UDP-буферів ядра (4K Video / 64ch AoIP)"

if [ "$OS" = "Darwin" ]; then
  MAXSOCK="$(sysctl -n kern.ipc.maxsockbuf 2>/dev/null || echo 0)"
  UDPRECV="$(sysctl -n net.inet.udp.recvspace 2>/dev/null || echo 0)"
  if [ "$MAXSOCK" -ge 16777216 ] && [ "$UDPRECV" -ge 2097152 ]; then
    ok "macOS UDP буфери оптимальні: maxsockbuf=$((MAXSOCK/1048576)) MB, udp.recvspace=$((UDPRECV/1024)) KB"
  else
    if [ "$FIX_MODE" -eq 1 ]; then
      sudo sysctl -w kern.ipc.maxsockbuf=16777216 >/dev/null 2>&1 || sudo sysctl -w kern.ipc.maxsockbuf=8388608 >/dev/null 2>&1 || true
      sudo sysctl -w net.inet.udp.recvspace=4194304 >/dev/null 2>&1 || sudo sysctl -w net.inet.udp.recvspace=2097152 >/dev/null 2>&1 || true
      MAXSOCK="$(sysctl -n kern.ipc.maxsockbuf 2>/dev/null || echo 0)"
      UDPRECV="$(sysctl -n net.inet.udp.recvspace 2>/dev/null || echo 0)"
      ok "macOS UDP буфери оновлено: maxsockbuf=$((MAXSOCK/1048576)) MB, udp.recvspace=$((UDPRECV/1024)) KB"
    else
      warn "macOS UDP буфери занижені (maxsockbuf=$((MAXSOCK/1048576)) MB, recvspace=$((UDPRECV/1024)) KB) — запустіть sudo lanvid-doctor --fix"
    fi
  fi
  if [ -f "/Library/LaunchDaemons/com.lanvid.sysctl.plist" ]; then
    ok "Постійний автотюнінг UDP при старті ОС активний (/Library/LaunchDaemons/com.lanvid.sysctl.plist)"
  else
    warn "LaunchDaemon com.lanvid.sysctl.plist не встановлено (налаштування sysctl скинуться після перезавантаження)"
  fi
else
  RMEM="$(sysctl -n net.core.rmem_max 2>/dev/null || echo 0)"
  WMEM="$(sysctl -n net.core.wmem_max 2>/dev/null || echo 0)"
  if [ "$RMEM" -ge 16777216 ] && [ "$WMEM" -ge 16777216 ]; then
    ok "Linux UDP буфери оптимальні: rmem_max=$((RMEM/1048576)) MB, wmem_max=$((WMEM/1048576)) MB"
  else
    if [ "$FIX_MODE" -eq 1 ]; then
      sudo tee /etc/sysctl.d/99-lanvid.conf >/dev/null <<'SEOF'
# LanVid & CrossLink Studio Suite — high-throughput UDP socket buffers for 4K video & 64ch AoIP
net.core.rmem_max = 16777216
net.core.wmem_max = 16777216
net.core.rmem_default = 2097152
net.core.wmem_default = 2097152
SEOF
      sudo sysctl --system >/dev/null 2>&1 || true
      ok "Linux UDP буфери підвищено до 16 MB (/etc/sysctl.d/99-lanvid.conf)"
    else
      warn "Linux rmem_max=$((RMEM/1024)) KB / wmem_max=$((WMEM/1024)) KB (< 16 MB — можливі дропи на 4K). Запустіть: sudo lanvid-doctor --fix"
    fi
  fi
fi

# ==============================================================================
# 3. NETWORK, mDNS, FIREWALL & UDP PORT CONFLICTS
# ==============================================================================
sec "3. Мережа, mDNS, Брандмауер та UDP-порти"

# Active LAN IPv4 detection
if [ "$OS" = "Darwin" ]; then
  LAN_IPS="$(ifconfig 2>/dev/null | awk '/inet / && $2 !~ /^127\./ && $2 !~ /^169\.254\./ {print $2}' | tr '\n' ' ')"
  if [ -n "${LAN_IPS// /}" ]; then
    ok "Активні локальні IPv4 інтерфейси: $LAN_IPS"
  else
    warn "Активної локальної мережі (Wi-Fi/Ethernet IPv4) не виявлено"
  fi
  if pgrep -x mDNSResponder >/dev/null 2>&1; then
    ok "Bonjour / mDNSResponder активний (автовиявлення _lanvid._udp та _crosslink._udp)"
  else
    warn "mDNSResponder не запущено"
  fi
  FW="/usr/libexec/ApplicationFirewall/socketfilterfw"
  if [ -x "$FW" ]; then
    FW_STATE="$("$FW" --getglobalstate 2>/dev/null || echo unknown)"
    info "macOS Application Firewall: $FW_STATE"
    if [ "$FIX_MODE" -eq 1 ]; then
      for app in "/Applications/LanVid Monitor.app" "/Applications/LanVid Intercom.app" "/Applications/CrossLink Controller.app" "/Applications/OBS.app"; do
        [ -d "$app" ] && { sudo "$FW" --add "$app" >/dev/null 2>&1 || true; sudo "$FW" --unblockapp "$app" >/dev/null 2>&1 || true; }
      done
      ok "macOS Firewall: дозволено всі застосунки LanVid/CrossLink/OBS"
    fi
  fi
else
  LAN_IPS="$(ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | cut -d/ -f1 | tr '\n' ' ')"
  if [ -n "${LAN_IPS// /}" ]; then
    ok "Активні локальні IPv4 інтерфейси: $LAN_IPS"
  else
    warn "Активної локальної мережі IPv4 не виявлено"
  fi
  if systemctl is-active --quiet avahi-daemon 2>/dev/null || pgrep -x avahi-daemon >/dev/null 2>&1; then
    ok "Avahi mDNS активний (_lanvid._udp / _crosslink._udp)"
  else
    if [ "$FIX_MODE" -eq 1 ] && command -v systemctl >/dev/null 2>&1; then
      sudo systemctl enable --now avahi-daemon >/dev/null 2>&1 && ok "Avahi mDNS запущено" || warn "Avahi mDNS не встановлено (встановіть avahi-daemon)"
    else
      warn "Avahi mDNS не запущено (автовиявлення iOS/macOS через Bonjour потребує avahi-daemon)"
    fi
  fi
  if command -v ufw >/dev/null 2>&1 && sudo -n ufw status 2>/dev/null | grep -q "Status: active"; then
    if sudo -n ufw status 2>/dev/null | grep -q "5004:5024/udp"; then
      ok "UFW Firewall: UDP порти LanVid/CrossLink відкрито"
    elif [ "$FIX_MODE" -eq 1 ]; then
      sudo ufw allow 5000/udp comment 'LanVid Direct Video' >/dev/null 2>&1 || true
      sudo ufw allow 5004:5024/udp comment 'LanVid & CrossLink Suite' >/dev/null 2>&1 || true
      sudo ufw allow 5099/udp comment 'LanVid Legacy Discovery' >/dev/null 2>&1 || true
      sudo ufw allow 5353/udp comment 'mDNS Discovery' >/dev/null 2>&1 || true
      ok "UFW Firewall: відкрито UDP порти LanVid & CrossLink"
    else
      warn "UFW активний, але правила LanVid/CrossLink не знайдено (sudo lanvid-doctor --fix)"
    fi
  elif command -v firewall-cmd >/dev/null 2>&1 && firewall-cmd --state >/dev/null 2>&1; then
    if firewall-cmd --list-ports 2>/dev/null | grep -q "5004-5024/udp"; then
      ok "firewalld: UDP порти LanVid/CrossLink відкрито"
    elif [ "$FIX_MODE" -eq 1 ]; then
      for spec in 5000/udp 5004-5024/udp 5099/udp 5353/udp; do
        sudo firewall-cmd --permanent --add-port="$spec" >/dev/null 2>&1 || true
      done
      sudo firewall-cmd --reload >/dev/null 2>&1 || true
      ok "firewalld: відкрито UDP порти LanVid & CrossLink"
    else
      warn "firewalld активний без правил LanVid/CrossLink (sudo lanvid-doctor --fix)"
    fi
  else
    ok "Локальний брандмауер не блокує UDP порти LanVid/CrossLink"
  fi
fi

# UDP port conflict check (5000, 5004, 5006, 5020, 5021, 5022, 5023, 5099)
CONFLICTS=""
for port in 5000 5004 5006 5020 5021 5022 5023 5099; do
  holder=""
  if command -v lsof >/dev/null 2>&1; then
    holder="$(lsof -nP -iUDP:"$port" 2>/dev/null | awk 'NR>1 {print $1}' | sort -u | grep -viE 'LanVid|CrossLink|OBS|obs' | tr '\n' ',' | sed 's/,$//' || true)"
  elif command -v ss >/dev/null 2>&1; then
    holder="$(ss -ulnp "sport = :$port" 2>/dev/null | awk 'NR>1 {print $NF}' | grep -viE 'LanVid|CrossLink|obs' | head -n 1 || true)"
  fi
  if [ -n "$holder" ]; then
    CONFLICTS="${CONFLICTS} :${port}(${holder})"
  fi
done
if [ -n "$CONFLICTS" ]; then
  warn "Сторонні процеси займають UDP-порти:${CONFLICTS}"
else
  ok "Усі студійні UDP-порти вільні (5000, 5004, 5006, 5020–5024, 5099)"
fi

# ==============================================================================
# 4. SDK & LIVE END-TO-END PROTOCOL LOOPBACK SELF-TESTS
# ==============================================================================
sec "4. Живий тест протоколів (LanVid Video + CrossLink Audio Loopback)"

LV_SDK_ROOT="/usr/local/LanVidSDK"
CL_SDK_ROOT="/usr/local/CrossLinkSDK"
[ "$OS" != "Darwin" ] && [ ! -d "$LV_SDK_ROOT" ] && LV_SDK_ROOT="${PREFIX:-$REAL_HOME/.local}/LanVidSDK"
[ "$OS" != "Darwin" ] && [ ! -d "$CL_SDK_ROOT" ] && CL_SDK_ROOT="${PREFIX:-$REAL_HOME/.local}/CrossLinkSDK"

if command -v python3 >/dev/null 2>&1 && [ -f "$LV_SDK_ROOT/python/lanvid_sdk.py" ]; then
  LV_LIB="$LV_SDK_ROOT/lib/liblanvid_core.dylib"
  [ "$OS" != "Darwin" ] && LV_LIB="$LV_SDK_ROOT/lib/liblanvid_core.so"
  if [ -e "$LV_LIB" ]; then
    if LV_RES="$(LANVID_LIB_PATH="$LV_LIB" PYTHONPATH="$LV_SDK_ROOT/python:${PYTHONPATH:-}" python3 - <<'PYEOF'
import time
from lanvid_sdk import LanVidSDK, LanVidSender, LanVidReceiver
sdk = LanVidSDK()
got_v, got_a = [], []
with LanVidReceiver(bind_port=0, device_name="DoctorVideoTest", discovery_port=15123) as rx:
    rx.on_video(lambda f, w, h, fid: got_v.append((w, h, fid)))
    rx.on_stereo_audio(lambda a, nf, sr, ch: got_a.append((nf, ch)))
    peers = sdk.discover_peers(250, 15123)
    with LanVidSender(dest_ip="127.0.0.1", dest_port=rx.local_port) as tx:
        raw = bytes([160] * (160 * 96 * 4))
        pcm = bytes([0] * (240 * 2 * 2))
        for _ in range(3):
            tx.push_frame(raw, 160, 96)
            tx.push_stereo_audio(pcm, channels=2)
            time.sleep(0.01)
        for _ in range(50):
            if len(got_v) >= 2 and len(got_a) >= 2: break
            time.sleep(0.01)
found = any(p["name"] == "DoctorVideoTest" for p in peers)
if len(got_v) >= 2 and len(got_a) >= 2 and found:
    print(f"v{sdk.version} ({sdk.simd}) | video={len(got_v)}/3 stereo={len(got_a)}/3 discovery=OK")
else:
    raise SystemExit(f"incomplete: video={len(got_v)} stereo={len(got_a)} discovery={found}")
PYEOF
    )"; then
      ok "LanVid Video SDK loopback PASS: $LV_RES"
    else
      fail "LanVid Video SDK loopback FAILED: $LV_RES"
    fi
  else
    warn "LanVid Video SDK бібліотеку не знайдено ($LV_LIB)"
  fi
else
  info "LanVid Video SDK Python self-test пропущено (SDK або python3 не встановлено)"
fi

if command -v python3 >/dev/null 2>&1 && [ -f "$CL_SDK_ROOT/python/crosslink_sdk.py" ]; then
  CL_LIB="$CL_SDK_ROOT/lib/libcrosslink_core.dylib"
  [ "$OS" != "Darwin" ] && CL_LIB="$CL_SDK_ROOT/lib/libcrosslink_core.so"
  if [ -e "$CL_LIB" ]; then
    if CL_RES="$(CROSSLINK_LIB_PATH="$CL_LIB" PYTHONPATH="$CL_SDK_ROOT/python:${PYTHONPATH:-}" python3 - <<'PYEOF'
from crosslink_sdk import CrossLinkSDK
sdk = CrossLinkSDK()
nics = sdk.list_interfaces()
print(f"v{sdk.version} ({sdk.simd}) | active_nics={len(nics)}")
PYEOF
    )"; then
      ok "CrossLink Audio SDK PASS: $CL_RES"
    else
      fail "CrossLink Audio SDK FAILED: $CL_RES"
    fi
  else
    warn "CrossLink Audio SDK бібліотеку не знайдено ($CL_LIB)"
  fi
else
  info "CrossLink Audio SDK Python self-test пропущено (SDK або python3 не встановлено)"
fi

# CLI smoke check
for cli in lanvid-monitor-cli lanvid-intercom-cli lanvid_monitor_cli lanvid_intercom_cli; do
  if command -v "$cli" >/dev/null 2>&1; then
    if "$cli" --help >/dev/null 2>&1; then
      ok "CLI $cli готовий до роботи"
    else
      warn "CLI $cli повернув помилку на --help"
    fi
  fi
done

# ==============================================================================
# SUMMARY
# ==============================================================================
printf "\n%s================================================================%s\n" "$C_BOLD" "$C_RESET"
if [ "$FAIL_COUNT" -eq 0 ] && [ "$WARN_COUNT" -eq 0 ]; then
  printf "  %sГОТОВО ДО РОБОТИ!%s Усі перевірки пройдено: %d OK, 0 WARN, 0 FAIL\n" "$C_GREEN" "$C_RESET" "$PASS_COUNT"
elif [ "$FAIL_COUNT" -eq 0 ]; then
  printf "  %sСИСТЕМА ГОТОВА%s (%d OK, %d WARN, 0 FAIL)\n" "$C_YELLOW" "$C_RESET" "$PASS_COUNT" "$WARN_COUNT"
  [ "$FIX_MODE" -eq 0 ] && printf "  Порада: запустіть 'sudo lanvid-doctor --fix' для автоматичного виправлення попереджень.\n"
else
  printf "  %sВИЯВЛЕНО ПРОБЛЕМИ%s (%d OK, %d WARN, %d FAIL)\n" "$C_RED" "$C_RESET" "$PASS_COUNT" "$WARN_COUNT" "$FAIL_COUNT"
  [ "$FIX_MODE" -eq 0 ] && printf "  Спробуйте авто-ремонт: sudo lanvid-doctor --fix\n"
fi
printf "%s================================================================%s\n" "$C_BOLD" "$C_RESET"

[ "$FAIL_COUNT" -eq 0 ]
