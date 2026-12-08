#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:---all}"
HIL_PORT="${2:-/dev/ttyACM0}"

usage() {
    echo "Usage: $0 [--host | --firmware | --all | --hil [PORT] | --full [PORT]]"
    exit 1
}

run_host_tests() {
    echo ">>> Running Level 1: Native Host C++ Unit & Regression Tests (ASan/UBSan)..."
    local host_build="${ROOT_DIR}/tests/host/build"
    cmake -S "${ROOT_DIR}/tests/host" -B "${host_build}"
    cmake --build "${host_build}" -j
    "${host_build}/test_c64_host"
}

run_firmware_checks() {
    echo ">>> Running Level 2: ESP-IDF Firmware Build & Memory/Hardware Guardrail..."
    if ! command -v idf.py >/dev/null 2>&1; then
        # shellcheck disable=SC1091
        source /opt/esp-idf/export.sh >/dev/null
    fi
    (
        cd "${ROOT_DIR}"
        idf.py build
        python3 "${ROOT_DIR}/tools/check_build.py"
    )
}

run_hil_smoke() {
    echo ">>> Running Level 3: Live HIL Smoke Test on ${HIL_PORT}..."
    python3 "${ROOT_DIR}/tests/hil/smoke_test.py" --port "${HIL_PORT}"
}

case "${MODE}" in
    --host)
        run_host_tests
        ;;
    --firmware)
        run_firmware_checks
        ;;
    --all)
        run_host_tests
        run_firmware_checks
        ;;
    --hil)
        run_hil_smoke
        ;;
    --full)
        run_host_tests
        run_firmware_checks
        run_hil_smoke
        ;;
    *)
        usage
        ;;
esac
