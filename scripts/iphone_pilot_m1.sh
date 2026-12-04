#!/usr/bin/env bash
# Helper for Gate M1 on iOS devices (e.g. iPhone 13 mini / A15) via Xcode CoreDevice (devicectl).
# Usage:
#   ./scripts/iphone_pilot_m1.sh devices
#   ./scripts/iphone_pilot_m1.sh install [UDID_OR_NAME]
#   ./scripts/iphone_pilot_m1.sh pull    [OUT_DIR] [UDID_OR_NAME]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
APP_BUNDLE_ID="com.manul02.lanvid.camera"
APP_PATH="$ROOT_DIR/mobile/ios_camera/build/Build/Products/Release-iphoneos/LanVid Camera.app"
DEFAULT_OUT_DIR="$ROOT_DIR/build-ullc-lab/m1_ios_dump"

resolve_device() {
  local hint="${1:-}"
  if [ -n "$hint" ]; then
    echo "$hint"
    return 0
  fi

  local tmp_json
  tmp_json="$(mktemp -t lanvid_devicectl.XXXXXX.json)"
  xcrun devicectl list devices --json-output "$tmp_json" >/dev/null 2>&1 || true

  local picked
  picked="$(python3 - "$tmp_json" <<'PY'
import json, sys
try:
    data = json.load(open(sys.argv[1]))
    devs = data.get("result", {}).get("devices", [])
except Exception:
    devs = []

avail = []
for d in devs:
    hw = d.get("hardwareProperties", {})
    conn = d.get("connectionProperties", {})
    if hw.get("reality") != "physical":
        continue
    state = conn.get("tunnelState", "") or conn.get("pairingState", "")
    # Prefer connected/available devices; rank iPhone14,4 (iPhone 13 mini) first if multiple connected
    is_conn = conn.get("tunnelState") in ("connected", "available") or d.get("visibilityClass") == "default"
    udid = hw.get("udid") or d.get("identifier", "")
    prod = hw.get("productType", "")
    if conn.get("tunnelState") not in ("unavailable", "disconnected", ""):
        prio = 0 if prod == "iPhone14,4" else 1
        avail.append((prio, udid))

avail.sort()
if avail:
    print(avail[0][1])
PY
)"
  rm -f "$tmp_json"
  if [ -n "$picked" ]; then
    echo "$picked"
    return 0
  fi
  return 1
}

cmd="${1:-help}"
case "$cmd" in
  devices)
    xcrun devicectl list devices
    ;;

  install)
    dev="$(resolve_device "${2:-}" || true)"
    if [ -z "$dev" ]; then
      echo "No active physical iPhone detected via CoreDevice (USB or Wi-Fi)."
      echo "Unlock the iPhone or connect via USB, verify with './scripts/iphone_pilot_m1.sh devices', or pass UDID:"
      echo "  ./scripts/iphone_pilot_m1.sh install <DEVICE_UDID>"
      exit 1
    fi
    if [ ! -d "$APP_PATH" ]; then
      echo "App bundle not found at: $APP_PATH"
      echo "Build first via ./mobile/ios_camera/scripts/build_core.sh && xcodebuild ..."
      exit 1
    fi
    echo "Installing LanVid Camera onto iPhone ($dev)..."
    xcrun devicectl device install app --device "$dev" "$APP_PATH"
    echo "Launching $APP_BUNDLE_ID..."
    xcrun devicectl device process launch --device "$dev" "$APP_BUNDLE_ID" || true
    ;;

  pull)
    out_dir="${2:-$DEFAULT_OUT_DIR}"
    dev="$(resolve_device "${3:-}" || true)"
    if [ -z "$dev" ]; then
      echo "No active physical iPhone detected. Unlock/connect iPhone or pass UDID as 3rd arg:"
      echo "  ./scripts/iphone_pilot_m1.sh pull \"$out_dir\" <DEVICE_UDID>"
      exit 1
    fi
    mkdir -p "$out_dir"
    echo "Pulling Documents/ullc_lab from $APP_BUNDLE_ID on $dev -> $out_dir ..."
    xcrun devicectl device copy from \
      --device "$dev" \
      --domain-type appDataContainer \
      --domain-identifier "$APP_BUNDLE_ID" \
      --source Documents/ullc_lab \
      --destination "$out_dir"
    ls -lh "$out_dir"
    ;;

  *)
    echo "Usage:"
    echo "  $0 devices"
    echo "  $0 install [UDID_OR_NAME]"
    echo "  $0 pull    [OUT_DIR] [UDID_OR_NAME]"
    ;;
esac
