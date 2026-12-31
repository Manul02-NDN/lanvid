#!/usr/bin/env python3
"""
LanVid & CrossLink Studio Suite Signed Release Manifest Generator (LVSMNF01, Ed25519)
Copyright (c) 2026 LanVid Project. Licensed under the MIT License.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import time
from pathlib import Path

# Minimal pure-Python Ed25519 (RFC 8032) so zero external pip dependencies are required on CI runners
_Q = 2**255 - 19
_L = 2**252 + 27742317777372353535851937790883648493
_D = -121665 * pow(121666, _Q - 2, _Q) % _Q
_I = pow(2, (_Q - 1) // 4, _Q)


def _xrecover(y: int) -> int:
    xx = (y * y - 1) * pow(_D * y * y + 1, _Q - 2, _Q)
    x = pow(xx, (_Q + 3) // 8, _Q)
    if (x * x - xx) % _Q != 0:
        x = (x * _I) % _Q
    if x % 2 != 0:
        x = _Q - x
    return x


_BY = 4 * pow(5, _Q - 2, _Q) % _Q
_BX = _xrecover(_BY)
_B = (_BX % _Q, _BY % _Q, 1, (_BX * _BY) % _Q)


def _edwards_add(P, Qp):
    x1, y1, z1, t1 = P
    x2, y2, z2, t2 = Qp
    a = ((y1 - x1) * (y2 - x2)) % _Q
    b = ((y1 + x1) * (y2 + x2)) % _Q
    c = (t1 * 2 * _D * t2) % _Q
    d = (z1 * 2 * z2) % _Q
    e = (b - a) % _Q
    f = (d - c) % _Q
    g = (d + c) % _Q
    h = (b + a) % _Q
    return ((e * f) % _Q, (g * h) % _Q, (f * g) % _Q, (e * h) % _Q)


def _scalarmult(P, e: int):
    R = (0, 1, 1, 0)
    while e > 0:
        if e & 1:
            R = _edwards_add(R, P)
        P = _edwards_add(P, P)
        e >>= 1
    return R


def _encodepoint(P) -> bytes:
    x, y, z, _ = P
    zi = pow(z, _Q - 2, _Q)
    x = (x * zi) % _Q
    y = (y * zi) % _Q
    bits = y | ((x & 1) << 255)
    return bits.to_bytes(32, "little")


def _ed25519_pubkey(seed32: bytes) -> bytes:
    h = hashlib.sha512(seed32).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return _encodepoint(_scalarmult(_B, a))


def _ed25519_sign(seed32: bytes, msg: bytes) -> bytes:
    h = hashlib.sha512(seed32).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    pk = _encodepoint(_scalarmult(_B, a))
    r = int.from_bytes(hashlib.sha512(h[32:] + msg).digest(), "little") % _L
    R = _encodepoint(_scalarmult(_B, r))
    k = int.from_bytes(hashlib.sha512(R + pk + msg).digest(), "little") % _L
    S = (r + k * a) % _L
    return R + S.to_bytes(32, "little")


def sha256_file(p: Path) -> tuple[int, str]:
    h = hashlib.sha256()
    sz = 0
    with p.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            sz += len(chunk)
            h.update(chunk)
    return sz, h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate Ed25519-signed suite_release.manifest (LVSMNF01)")
    ap.add_argument("--version", required=True, help="Suite version, e.g. 3.6.0")
    ap.add_argument("--key-file", default="", help="Path to 64-hex Ed25519 seed file")
    ap.add_argument("--key-hex", default="", help="64-hex Ed25519 seed (or SUITE_SIGNING_KEY env)")
    ap.add_argument("--dir", required=True, help="Directory containing release artifacts")
    ap.add_argument("--out", required=True, help="Output manifest path")
    ap.add_argument("--sha256sums-in", default="", help="Optional SHA256SUMS.txt path to detached-sign")
    ap.add_argument("--sha256sums-sig", default="", help="Optional output path for SHA256SUMS.txt.ed25519")
    args = ap.parse_args()

    key_hex = (args.key_hex or os.environ.get("SUITE_SIGNING_KEY", "")).strip()
    if not key_hex and args.key_file:
        key_hex = Path(args.key_file).read_text(encoding="utf-8").strip()
    if len(key_hex) < 64:
        raise SystemExit("ERROR: 32-byte (64-hex) Ed25519 signing seed required via --key-file / --key-hex / SUITE_SIGNING_KEY")
    seed = bytes.fromhex(key_hex[:64])
    pk = _ed25519_pubkey(seed)

    base = Path(args.dir)
    v = args.version
    candidates = {
        "windows_x64":    [f"LanVid-Suite-v{v}-Windows-x64-Setup.exe", "LanVid-Suite-Windows-x64-Setup.exe"],
        "macos_arm64_pkg":[f"LanVid-Suite-v{v}-macOS.pkg", "LanVid-Suite-macOS.pkg"],
        "macos_arm64_dmg":[f"LanVid-Suite-v{v}-macOS.dmg", "LanVid-Suite-macOS.dmg"],
        "linux_x64_run":  [f"LanVid-Suite-v{v}-Linux-x86_64.run", "LanVid-Suite-Linux-x86_64.run"],
        "linux_x64_deb":  [f"lanvid-suite_{v}_amd64.deb", "lanvid-suite_amd64.deb"],
        "android_apk":    [f"LanVid-Camera-v{v}-android.apk", f"LanVid-Camera-v{v}.apk", "LanVid-Camera-latest.apk", "LanVid-Camera-android.apk"],
        "chronoiem_apk":  [f"ChronoIEM-Monitor-v{v}.apk", "ChronoIEM-Monitor-latest.apk", "ChronoIEM-Monitor-v2.3.0.apk"],
        "chronoos_musl_daemons": ["ChronoOS-v2.4.0-linux-x86_64-musl-daemons.tar.gz", "ChronoOS-latest-linux-x86_64-musl-daemons.tar.gz"],
    }
    artifacts: dict[str, dict] = {}
    for k, names in candidates.items():
        for nm in names:
            p = base / nm
            if p.is_file():
                sz, digest = sha256_file(p)
                artifacts[k] = {"filename": nm, "size": sz, "sha256": digest}
                break

    core = {
        "format": "LVSMNF01",
        "suite_version": v,
        "build_timestamp": int(time.time()),
        "signer_pubkey": pk.hex(),
        "artifacts": artifacts,
    }
    core_json = json.dumps(core, separators=(",", ":"), sort_keys=False)
    sig = _ed25519_sign(seed, b"LVSMNF01" + core_json.encode("utf-8"))
    signed_json = core_json[:-1] + f',"ed25519_sig_hex":"{sig.hex()}"' + "}"
    Path(args.out).write_text(signed_json + "\n", encoding="utf-8")
    print(f"[OK] Signed suite_release.manifest v{v} ({len(artifacts)} artifacts, pubkey={pk.hex()[:16]}...) -> {args.out}")
    if args.sha256sums_in and args.sha256sums_sig and Path(args.sha256sums_in).is_file():
        sums_bytes = Path(args.sha256sums_in).read_bytes()
        sums_sig = _ed25519_sign(seed, sums_bytes)
        Path(args.sha256sums_sig).write_text(sums_sig.hex() + "\n", encoding="utf-8")
        print(f"[OK] Signed SHA256SUMS.txt.ed25519 -> {args.sha256sums_sig}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
