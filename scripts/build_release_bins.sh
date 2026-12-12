#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

VERSION="$(tr -d '[:space:]' < version.txt)"
if [[ -z "$VERSION" ]]; then
  echo "ERROR: version.txt is empty" >&2
  exit 1
fi

BOOT_BIN="build/bootloader/bootloader.bin"
PART_BIN="build/partition_table/partition-table.bin"
OTA_BIN="build/ota_data_initial.bin"
APP_BIN="build/esp32-c64-fabgl2.bin"

for f in "$BOOT_BIN" "$PART_BIN" "$OTA_BIN" "$APP_BIN"; do
  if [[ ! -f "$f" ]]; then
    echo "ERROR: missing build artifact '$f'. Run './scripts/test.sh --firmware' first." >&2
    exit 1
  fi
done

if ! python -m esptool version >/dev/null 2>&1; then
  if [[ -f /opt/esp-idf/export.sh ]]; then
    # shellcheck disable=SC1091
    source /opt/esp-idf/export.sh >/dev/null
  else
    echo "ERROR: esptool not found in PATH and /opt/esp-idf/export.sh is missing" >&2
    exit 1
  fi
fi

mkdir -p dist docs/firmware

MERGED_NAME="esp32-c64-fabgl2-v${VERSION}-merged.bin"
APP_NAME="esp32-c64-fabgl2-v${VERSION}-app.bin"

python -m esptool --chip esp32 merge-bin \
  -o "dist/${MERGED_NAME}" \
  --flash-mode dio --flash-freq 40m --flash-size 4MB \
  0x1000  "$BOOT_BIN" \
  0x8000  "$PART_BIN" \
  0xe000  "$OTA_BIN" \
  0x10000 "$APP_BIN"

cp "$APP_BIN" "dist/${APP_NAME}"

(
  cd dist
  sha256sum "$MERGED_NAME" "$APP_NAME" > SHA256SUMS.txt
)

cp "dist/${MERGED_NAME}" docs/firmware/esp32-c64-fabgl2-merged.bin

if [[ -f docs/manifest.json ]]; then
  python3 - "$VERSION" <<'PY'
import json
import sys

version = sys.argv[1]
path = "docs/manifest.json"
with open(path, "r", encoding="utf-8") as f:
    data = json.load(f)
data["version"] = version
with open(path, "w", encoding="utf-8") as f:
    json.dump(data, f, indent=2)
    f.write("\n")
PY
fi

echo "=== Release artifacts ready (v${VERSION}) ==="
ls -lh "dist/${MERGED_NAME}" "dist/${APP_NAME}" dist/SHA256SUMS.txt docs/firmware/esp32-c64-fabgl2-merged.bin
