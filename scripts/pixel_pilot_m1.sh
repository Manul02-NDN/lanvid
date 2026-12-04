#!/usr/bin/env bash
# Helper for Gate M1 Pilot on Android devices (Pixel 8 Pro / Galaxy S21) over USB or Wireless ADB.
# Usage (run in macOS Terminal.app):
#   ./scripts/pixel_pilot_m1.sh install [IP:PORT]
#   ./scripts/pixel_pilot_m1.sh pair    <6_DIGIT_CODE> [IP:PAIR_PORT]
#   ./scripts/pixel_pilot_m1.sh pull    [OUT_DIR]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

ADB="${ADB:-/opt/homebrew/share/android-commandlinetools/platform-tools/adb}"
if [ ! -x "$ADB" ]; then
  ADB="$(command -v adb)"
fi

APK="$ROOT_DIR/android/app/build/outputs/apk/debug/app-debug.apk"
DEFAULT_OUT_DIR="$ROOT_DIR/build-ullc-lab/m1_android_dump"

discover_mdns_service() {
  local svc_type="$1"
  python3 - "$svc_type" <<'PY'
import os, pty, re, select, signal, socket, sys, time

svc_type = sys.argv[1]

def run_dnssd(args, wait_s=2.2):
    pid, fd = pty.fork()
    if pid == 0:
        os.execvp("dns-sd", ["dns-sd"] + args)
    buf = b""
    t0 = time.time()
    while time.time() - t0 < wait_s:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            try:
                chunk = os.read(fd, 4096)
                if not chunk:
                    break
                buf += chunk
            except OSError:
                break
    try:
        os.kill(pid, signal.SIGTERM)
    except OSError:
        pass
    return buf.decode("utf-8", "replace")

browse = run_dnssd(["-B", svc_type, "local."], 2.5)
inst = None
for line in browse.splitlines():
    if "Add" in line and svc_type in line:
        inst = line.split()[-1].strip()
        break

if inst:
    lookup = run_dnssd(["-L", inst, svc_type, "local."], 2.2)
    m = re.search(r"can be reached at\s+([^\s:]+):(\d+)", lookup)
    if m:
        host, port = m.group(1).rstrip("."), m.group(2)
        ip_out = run_dnssd(["-G", "v4", host], 1.8)
        ips = [x for x in re.findall(r"\b(\d+\.\d+\.\d+\.\d+)\b", ip_out) if x != "0.0.0.0"]
        if ips:
            print(f"{ips[0]}:{port}")
            sys.exit(0)
        try:
            ip = socket.gethostbyname(host)
            if ip and ip != "0.0.0.0":
                print(f"{ip}:{port}")
                sys.exit(0)
        except OSError:
            pass
PY
}

ensure_connected() {
  local target="${1:-}"
  "$ADB" start-server >/dev/null 2>&1 || true

  if [ -n "$target" ]; then
    "$ADB" connect "$target"
  fi
  if "$ADB" devices | grep -qE $'\tdevice$'; then
    return 0
  fi

  echo "Checking adb mdns services..."
  local adb_ep
  adb_ep="$("$ADB" mdns services 2>/dev/null | awk '/_adb-tls-connect\._tcp/ {print $NF; exit}')"
  if [ -n "$adb_ep" ]; then
    echo "Discovered via adb mdns: $adb_ep"
    "$ADB" connect "$adb_ep"
    if "$ADB" devices | grep -qE $'\tdevice$'; then
      return 0
    fi
  fi

  echo "Searching for Wireless ADB device via Bonjour (_adb-tls-connect._tcp)..."
  local endpoint
  endpoint="$(discover_mdns_service "_adb-tls-connect._tcp")"
  if [ -n "$endpoint" ]; then
    echo "Discovered Wireless ADB endpoint: $endpoint"
    "$ADB" connect "$endpoint"
    if "$ADB" devices | grep -qE $'\tdevice$'; then
      return 0
    fi
  fi

  cat >&2 <<EOF

[!] Жодного активного Android-пристрою по USB або Wireless ADB зараз не видно.
Зробіть один із двох швидких кроків:

Варіант А (найпростіше — по кабелю USB-C):
  Підключіть Pixel 8 Pro або Galaxy S21 кабелем і повторіть:
    $0 install

Варіант Б (по Wi-Fi — Android сам вимикає Wireless Debugging після сну/перепідключення Wi-Fi):
  1. Розблокуйте телефон -> Settings -> Developer options -> Wireless debugging -> УВІМКНІТЬ тумблер
     (переконайтеся, що Mac і телефон в одній Wi-Fi підмережі).
  2. Якщо цей Mac ще не спарений із телефоном, натисніть "Pair device with pairing code" і виконайте:
       $0 pair <6-ЗНАЧНИЙ_КОД>
  3. Повторіть(або передайте IP:PORT прямо з екрана Wireless debugging, напр. <PHONE_IP>:XXXXX):
       $0 install <PHONE_IP>:<PORT>
EOF
  exit 1
}

cmd="${1:-install}"
arg="${2:-}"
arg3="${3:-}"

case "$cmd" in
  pair)
    if [ -z "$arg" ]; then
      echo "Usage: $0 pair <6_DIGIT_CODE> [IP:PAIR_PORT]" >&2
      exit 1
    fi
    pair_ep="$arg3"
    if [ -z "$pair_ep" ]; then
      echo "Searching for _adb-tls-pairing._tcp (keep 'Pair with pairing code' dialog open on phone)..."
      pair_ep="$("$ADB" mdns services 2>/dev/null | awk '/_adb-tls-pairing\._tcp/ {print $NF; exit}')"
      if [ -z "$pair_ep" ]; then
        pair_ep="$(discover_mdns_service "_adb-tls-pairing._tcp")"
      fi
    fi
    if [ -z "$pair_ep" ]; then
      echo "Could not auto-discover pairing port. Pass IP:PAIR_PORT explicitly:" >&2
      echo "  $0 pair $arg <PHONE_IP>:<PAIR_PORT>" >&2
      exit 1
    fi
    echo "Pairing with $pair_ep ..."
    "$ADB" pair "$pair_ep" "$arg"
    ;;
  install)
    ensure_connected "$arg"
    if [ ! -f "$APK" ]; then
      echo "APK not found at $APK — build first with: cd android && gradle :app:assembleDebug" >&2
      exit 1
    fi
    echo "Installing ullcLab debug APK..."
    "$ADB" install -r "$APK"
    "$ADB" shell pm grant com.lanvid.app android.permission.CAMERA || true
    "$ADB" shell pm grant com.lanvid.app android.permission.RECORD_AUDIO || true
    echo "Launching LanVid..."
    "$ADB" shell am start -n com.lanvid.app/.MainActivity
    ;;
  pull)
    ensure_connected ""
    out_dir="${arg:-$DEFAULT_OUT_DIR}"
    mkdir -p "$out_dir"
    echo "Pulling ullc_lab dumps into $out_dir ..."
    "$ADB" pull /sdcard/Android/data/com.lanvid.app/files/ullc_lab/. "$out_dir/"
    ls -lh "$out_dir"
    ;;
  *)
    echo "Usage: $0 {install [IP:PORT] | pair <CODE> [IP:PAIR_PORT] | pull [OUT_DIR]}" >&2
    exit 1
    ;;
esac
