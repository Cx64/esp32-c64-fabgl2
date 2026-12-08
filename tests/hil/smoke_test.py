#!/usr/bin/env python3
"""Level 3 Live Hardware-in-the-Loop (HIL) boot & smoke test over USB serial."""

from __future__ import annotations

import argparse
import pathlib
import re
import sys
import time

try:
    import serial
except ImportError as exc:
    print(f"ERROR: pyserial is required ({exc})", file=sys.stderr)
    sys.exit(2)

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
VERSION_PATH = ROOT / "version.txt"

PANIC_PATTERNS = [
    "Guru Meditation Error",
    "assert failed",
    "Backtrace:",
    "Task watchdog got triggered",
    "LoadProhibited",
    "StoreProhibited",
    "InstrFetchProhibited",
    "abort() was called",
    "ESP_ERROR_CHECK failed",
]


def capture_boot_log(port: str, baud: int, timeout_s: float, do_reset: bool) -> str:
    chunks: list[str] = []
    with serial.Serial(port, baudrate=baud, timeout=0.2) as ser:
        if do_reset:
            # Keep DTR false (IO0 high -> normal SPI flash boot) and pulse RTS (EN) low
            ser.dtr = False
            ser.rts = True
            time.sleep(0.12)
            ser.reset_input_buffer()
            ser.rts = False

        deadline = time.monotonic() + timeout_s
        bridge_ready_at: float | None = None
        while time.monotonic() < deadline:
            raw = ser.read(4096)
            if raw:
                text = raw.decode("utf-8", errors="replace")
                chunks.append(text)
                joined = "".join(chunks)
                if bridge_ready_at is None and "Bridge ready:" in joined:
                    bridge_ready_at = time.monotonic()
            elif bridge_ready_at is not None and (time.monotonic() - bridge_ready_at) >= 2.0:
                break

    return "".join(chunks)


def main() -> int:
    parser = argparse.ArgumentParser(description="ESP32 C64 FabGL2 Live HIL Smoke Test")
    parser.add_argument("--port", default="/dev/ttyACM0", help="Serial port (default: /dev/ttyACM0)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument("--timeout", type=float, default=12.0, help="Capture timeout seconds (default: 12.0)")
    parser.add_argument("--no-reset", action="store_true", help="Do not toggle RTS to reset board")
    parser.add_argument("--allow-no-sd", action="store_true", help="Allow running without MicroSD inserted")
    args = parser.parse_args()

    print(f"=== Level 3 Live HIL Smoke Test ({args.port} @ {args.baud}) ===")

    try:
        log = capture_boot_log(args.port, args.baud, args.timeout, not args.no_reset)
    except serial.SerialException as exc:
        print(f"  [FAIL] serial_open: {exc}")
        return 1

    if not log.strip():
        print("  [FAIL] serial_capture: no output received from board")
        return 1

    failures: list[str] = []
    expected_ver = VERSION_PATH.read_text(encoding="utf-8").strip()

    # 1. App version
    ver_match = re.search(r"App version:\s*(\S+)", log)
    if ver_match and ver_match.group(1) == expected_ver:
        print(f"  [PASS] app_version: '{ver_match.group(1)}' matches version.txt")
    else:
        got = ver_match.group(1) if ver_match else "<missing>"
        failures.append(f"app_version mismatch: got '{got}', expected '{expected_ver}'")
        print(f"  [FAIL] app_version: got '{got}', expected '{expected_ver}'")

    # 2. PSRAM test
    if "SPI SRAM memory test OK" in log:
        print("  [PASS] psram_ok: SPI SRAM memory test OK")
    else:
        failures.append("PSRAM memory test OK not seen")
        print("  [FAIL] psram_ok: 'SPI SRAM memory test OK' missing")

    # 3. MicroSD mount
    if "MicroSD mounted at /sdcard" in log:
        print("  [PASS] sdcard_mounted: MicroSD mounted at /sdcard")
    elif args.allow_no_sd:
        print("  [PASS] sdcard_mounted: skipped (--allow-no-sd)")
    else:
        failures.append("MicroSD mount message missing")
        print("  [FAIL] sdcard_mounted: 'MicroSD mounted at /sdcard' missing")

    # 4. Bridge ready (VGA Core 1 isolation + Input + DAC GPIO25)
    bridge_match = re.search(r"Bridge ready:\s*([^\r\n]+)", log)
    if (
        bridge_match
        and "Core 1 ISR isolated" in bridge_match.group(1)
        and "DAC=GPIO25@22050Hz" in bridge_match.group(1)
    ):
        print(f"  [PASS] bridge_ready: {bridge_match.group(1)}")
    else:
        got_b = bridge_match.group(1) if bridge_match else "<missing>"
        failures.append(f"bridge_ready incomplete: {got_b}")
        print(f"  [FAIL] bridge_ready: {got_b}")

    # 5. Single boot (no crash reboot loop)
    boot_count = log.count("Calling app_main()")
    if boot_count == 1:
        print("  [PASS] single_boot: Calling app_main() seen once")
    else:
        failures.append(f"Calling app_main() seen {boot_count} times")
        print(f"  [FAIL] single_boot: Calling app_main() seen {boot_count} times")

    # 6. Zero panics / asserts / watchdogs
    found_panics = [p for p in PANIC_PATTERNS if p in log]
    if not found_panics:
        print("  [PASS] no_panics: zero crashes, asserts, or watchdog triggers")
    else:
        failures.append("panic markers found: " + ", ".join(found_panics))
        print("  [FAIL] no_panics: found " + ", ".join(found_panics))

    if failures:
        print("--- Captured Boot Log Tail ---")
        for line in log.splitlines()[-30:]:
            print("  " + line)
        print(f"=== Result: FAILED ({len(failures)} check(s)) ===")
        return 1

    print("=== Result: ALL LEVEL 3 HIL CHECKS PASSED ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())
