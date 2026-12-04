#!/usr/bin/env bash
# Helper for Gate M1 Pilot on Android devices (e.g. Pixel 8 Pro / Galaxy S21) over Wireless/USB ADB.
# Usage (run in macOS Terminal.app):
#   ./scripts/pixel_pilot_m1.sh install [IP:PORT]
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

ensure_connected() {
  local target="${1:-}"
  if [ -n "$target" ]; then
    "$ADB" connect "$target"
  fi
  if "$ADB" devices | grep -qE $'\tdevice$'; then
    return 0
  fi

  echo "Searching for Wireless ADB device via mDNS (_adb-tls-connect._tcp)..."
  local endpoint
  endpoint="$(python3 - <<'PY'
import pty, os, re, select, signal, time

def run_dnssd(args, wait_s=2.0):
    pid, fd = pty.fork()
    if pid == 0:
        os.execvp("dns-sd", ["dns-sd"] + args)
    buf = b""
    t0 = time.time()
    while time.time() - t0 < wait_s:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            try:
                buf += os.read(fd, 4096)
            except OSError:
                break
    try:
        os.kill(pid, signal.SIGTERM)
    except OSError:
        pass
    return buf.decode("utf-8", "replace")

browse = run_dnssd(["-B", "_adb-tls-connect._tcp", "local."], 2.2)
inst = None
for line in browse.splitlines():
    if "Add" in line and "_adb-tls-connect._tcp." in line:
        inst = line.split()[-1].strip()
        break
if inst:
    lookup = run_dnssd(["-L", inst, "_adb-tls-connect._tcp", "local."], 2.0)
    m = re.search(r"can be reached at\s+([^\s:]+):(\d+)", lookup)
    if m:
        host, port = m.group(1).rstrip("."), m.group(2)
        ip_out = run_dnssd(["-G", "v4", host], 1.5)
        ip_m = re.search(r"\b(\d+\.\d+\.\d+\.\d+)\b", ip_out)
        if ip_m:
            print(f"{ip_m.group(1)}:{port}")
PY
)"
  if [ -n "$endpoint" ]; then
    echo "Discovered Wireless ADB endpoint: $endpoint"
    "$ADB" connect "$endpoint"
  else
    echo "Could not auto-discover _adb-tls-connect._tcp." >&2
    echo "Ensure Wireless Debugging is active on the phone, or pass IP:PORT explicitly:" >&2
    echo "  $0 install <PHONE_IP>:<PORT>" >&2
    exit 1
  fi
}

cmd="${1:-install}"
arg="${2:-}"

case "$cmd" in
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
    echo "Usage: $0 {install [IP:PORT] | pull [OUT_DIR]}" >&2
    exit 1
    ;;
esac
