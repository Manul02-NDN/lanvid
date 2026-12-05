#!/usr/bin/env bash
# ==============================================================================
# LanVid & CrossLink Studio Suite — 1-Line Zero-Config Online Installer
# Supports macOS (arm64) and Linux (x86_64).
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/Manul02-NDN/lanvid/main/installer/install.sh | bash
#   curl -fsSL https://raw.githubusercontent.com/Manul02-NDN/lanvid/main/installer/install.sh | bash -s -- --auto
# ==============================================================================
set -euo pipefail

REPO="Manul02-NDN/lanvid"
OS="$(uname -s)"
ARCH="$(uname -m)"
PASS_ARGS=("$@")

echo "================================================================"
echo "  LanVid & CrossLink Studio Suite — Online Installer ($OS $ARCH)"
echo "================================================================"

# Resolve latest suite-v* release tag via GitHub API
API_URL="https://api.github.com/repos/${REPO}/releases"
RELEASE_JSON="$(curl -fsSL "$API_URL")"
TAG="$(printf '%s' "$RELEASE_JSON" | python3 -c '
import json, sys
rels = json.load(sys.stdin)
for r in rels:
    t = r.get("tag_name", "")
    if t.startswith("suite-v") and not r.get("draft"):
        print(t)
        break
' 2>/dev/null || true)"

if [ -z "$TAG" ]; then
  echo "[ERROR] Не вдалося знайти реліз suite-v* на GitHub ($REPO)." >&2
  exit 1
fi
VER="${TAG#suite-v}"
echo "[INFO] Знайдено актуальний реліз: ${TAG} (v${VER})"

TMPDIR_DL="$(mktemp -d /tmp/lanvid-online-install.XXXXXX)"
trap 'rm -rf "$TMPDIR_DL"' EXIT

case "$OS" in
  Darwin)
    if [ "$ARCH" != "arm64" ]; then
      echo "[ERROR] macOS інсталятор наразі підтримує Apple Silicon (arm64); поточна архітектура: $ARCH." >&2
      exit 1
    fi
    ASSET="LanVid-Suite-v${VER}-macOS-arm64.pkg"
    ;;
  Linux)
    if [ "$ARCH" != "x86_64" ]; then
      echo "[ERROR] Linux інсталятор підтримує x86_64; поточна архітектура: $ARCH." >&2
      exit 1
    fi
    ASSET="LanVid-Suite-v${VER}-Linux-x86_64.run"
    ;;
  *)
    echo "[ERROR] Непідтримувана ОС: $OS (для Windows використовуйте installer/install.ps1)." >&2
    exit 1
    ;;
esac

BASE_URL="https://github.com/${REPO}/releases/download/${TAG}"
echo "[INFO] Завантаження ${ASSET}..."
curl -fL --progress-bar "${BASE_URL}/${ASSET}" -o "${TMPDIR_DL}/${ASSET}"

# Verify SHA-256 checksum if SHA256SUMS.txt is published
if curl -fsSL "${BASE_URL}/SHA256SUMS.txt" -o "${TMPDIR_DL}/SHA256SUMS.txt" 2>/dev/null; then
  EXPECTED="$(awk -v f="$ASSET" '$2 == f || $2 == "*"f {print $1}' "${TMPDIR_DL}/SHA256SUMS.txt" | head -n 1)"
  if [ -n "$EXPECTED" ]; then
    if command -v shasum >/dev/null 2>&1; then
      ACTUAL="$(shasum -a 256 "${TMPDIR_DL}/${ASSET}" | awk '{print $1}')"
    else
      ACTUAL="$(sha256sum "${TMPDIR_DL}/${ASSET}" | awk '{print $1}')"
    fi
    if [ "$EXPECTED" != "$ACTUAL" ]; then
      echo "[ERROR] Контрольна сума SHA-256 не збігається! Очікувалось: $EXPECTED, отримано: $ACTUAL" >&2
      exit 1
    fi
    echo "[OK] Перевірка SHA-256 пройдена."
  fi
fi

if [ "$OS" = "Darwin" ]; then
  echo "[INFO] Встановлення ${ASSET} (потрібен пароль адміністратора sudo)..."
  sudo installer -pkg "${TMPDIR_DL}/${ASSET}" -target /
  echo ""
  if [ -x /usr/local/bin/lanvid-doctor ]; then
    /usr/local/bin/lanvid-doctor || true
  fi
else
  chmod +x "${TMPDIR_DL}/${ASSET}"
  if [ "${#PASS_ARGS[@]}" -eq 0 ]; then
    PASS_ARGS=("--auto")
  fi
  exec "${TMPDIR_DL}/${ASSET}" "${PASS_ARGS[@]}"
fi
