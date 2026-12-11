#!/usr/bin/env python3
"""Level 2 firmware build, memory budget, and hardware-constraint guardrail."""

from __future__ import annotations

import json
import os
import pathlib
import re
import subprocess
import sys


ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILD_DIR = ROOT / "build"
BIN_PATH = BUILD_DIR / "esp32-c64-fabgl2.bin"
MAP_PATH = BUILD_DIR / "esp32-c64-fabgl2.map"
VERSION_PATH = ROOT / "version.txt"
PARTITIONS_PATH = ROOT / "partitions.csv"
SDKCONFIG_PATH = ROOT / "sdkconfig"
MAIN_DIR = ROOT / "main"

APP_DESC_MAGIC = b"\x32\x54\xcd\xab"  # ESP_APP_DESC_MAGIC_WORD 0xABCD5432 LE
MIN_FACTORY_FREE = 65536
MIN_IRAM_FREE = 2048
MIN_DRAM_FREE = 8192

REQUIRED_SDKCONFIG = [
    'CONFIG_IDF_TARGET="esp32"',
    "CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0=y",
    "CONFIG_SPIRAM=y",
    "CONFIG_SPIRAM_CACHE_WORKAROUND=y",
    "CONFIG_ULP_COPROC_ENABLED=y",
    "CONFIG_ESP_WIFI_TASK_PINNED_TO_CORE_0=y",
    "CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU0=y",
    "CONFIG_BTDM_CTRL_PINNED_TO_CORE_0=y",
    "CONFIG_BT_NIMBLE_PINNED_TO_CORE_0=y",
    "CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL=y",
    "CONFIG_BT_NIMBLE_LOW_SPEED_MODE=y",
    "CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y",
]

FORBIDDEN_TOKENS = [
    "driver/i2s.h",
    "i2s_set_dac_mode",
    "DAC_CHANNEL_MASK_CH1",
    "DAC_CHAN_1",
]


def strip_c_comments(src: str) -> str:
    """Remove /* ... */ and // ... comments while preserving string literals."""
    out: list[str] = []
    i = 0
    n = len(src)
    while i < n:
        ch = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if ch == '"' or ch == "'":
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = src[i]
                out.append(c)
                if c == "\\" and i + 1 < n:
                    out.append(src[i + 1])
                    i += 2
                    continue
                i += 1
                if c == quote:
                    break
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch == "/" and nxt == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def check_version_in_bin(failures: list[str]) -> None:
    expected = VERSION_PATH.read_text(encoding="utf-8").strip()
    data = BIN_PATH.read_bytes()
    idx = data.find(APP_DESC_MAGIC)
    if idx < 0 or idx + 48 > len(data):
        failures.append("esp_app_desc magic not found in firmware binary")
        print("  [FAIL] version_in_bin: esp_app_desc magic not found")
        return
    raw_ver = data[idx + 16 : idx + 48].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    if raw_ver != expected:
        failures.append(f"firmware version '{raw_ver}' != version.txt '{expected}'")
        print(f"  [FAIL] version_in_bin: bin='{raw_ver}' expected='{expected}'")
    else:
        print(f"  [PASS] version_in_bin: '{raw_ver}' matches version.txt")


def check_factory_budget(failures: list[str]) -> None:
    factory_size = None
    for line in PARTITIONS_PATH.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = [p.strip() for p in line.split(",")]
        if len(parts) >= 5 and parts[0] == "factory":
            factory_size = int(parts[4], 0)
            break

    if factory_size is None:
        failures.append("factory partition not found in partitions.csv")
        print("  [FAIL] factory_budget: factory partition missing")
        return

    bin_size = BIN_PATH.stat().st_size
    free_bytes = factory_size - bin_size
    if bin_size > factory_size or free_bytes < MIN_FACTORY_FREE:
        failures.append(
            f"factory budget violated: bin=0x{bin_size:x}, factory=0x{factory_size:x}, free={free_bytes} B"
        )
        print(
            f"  [FAIL] factory_budget: bin={bin_size} B (0x{bin_size:x}), "
            f"factory={factory_size} B (0x{factory_size:x}), free={free_bytes} B (< {MIN_FACTORY_FREE} B)"
        )
    else:
        pct = 100.0 * free_bytes / factory_size
        print(
            f"  [PASS] factory_budget: bin=0x{bin_size:x} ({bin_size} B) / "
            f"0x{factory_size:x}, free=0x{free_bytes:x} ({free_bytes} B, {pct:.1f}%)"
        )


def check_iram_dram_budget(failures: list[str]) -> None:
    cmd = [sys.executable, "-m", "esp_idf_size", "--format", "json2", str(MAP_PATH)]
    proc = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ROOT))
    if proc.returncode != 0:
        failures.append(f"esp_idf_size failed: {proc.stderr.strip()}")
        print(f"  [FAIL] iram_dram_budget: esp_idf_size exited {proc.returncode}")
        return

    info = json.loads(proc.stdout)
    regions = {entry["name"]: entry for entry in info.get("layout", [])}
    for name, min_free in (("IRAM", MIN_IRAM_FREE), ("DRAM", MIN_DRAM_FREE)):
        reg = regions.get(name)
        if not reg:
            failures.append(f"{name} section missing in esp_idf_size output")
            print(f"  [FAIL] {name.lower()}_budget: missing from size report")
            continue
        used = int(reg["used"])
        total = int(reg["total"])
        free = int(reg["free"])
        if free < min_free:
            failures.append(f"{name} free {free} B < minimum {min_free} B")
            print(f"  [FAIL] {name.lower()}_budget: used={used}/{total}, free={free} B (< {min_free} B)")
        else:
            print(f"  [PASS] {name.lower()}_budget: used={used}/{total} B, free={free} B (>= {min_free} B)")


def check_sdkconfig(failures: list[str]) -> None:
    lines = set(SDKCONFIG_PATH.read_text(encoding="utf-8").splitlines())
    missing = [item for item in REQUIRED_SDKCONFIG if item not in lines]
    if missing:
        failures.append("missing/disabled sdkconfig options: " + ", ".join(missing))
        print("  [FAIL] sdkconfig_constraints: missing " + ", ".join(missing))
    else:
        print(f"  [PASS] sdkconfig_constraints: all {len(REQUIRED_SDKCONFIG)} critical flags verified")


def check_hardware_source_constraints(failures: list[str]) -> None:
    exts = {".c", ".cc", ".cpp", ".h", ".hpp"}
    hits: list[str] = []
    for path in sorted(MAIN_DIR.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in exts:
            continue
        stripped = strip_c_comments(path.read_text(encoding="utf-8", errors="replace"))
        for lineno, line in enumerate(stripped.splitlines(), 1):
            for tok in FORBIDDEN_TOKENS:
                if tok in line:
                    rel = path.relative_to(ROOT)
                    hits.append(f"{rel}:{lineno} ({tok})")
    if hits:
        failures.append("forbidden DAC/I2S usage in main/: " + ", ".join(hits))
        print("  [FAIL] hardware_constraints: " + ", ".join(hits))
    else:
        print("  [PASS] hardware_constraints: no legacy I2S or GPIO26 DAC_CHAN_1 usage in main/")


def main() -> int:
    print("=== Level 2 Build, Memory & Hardware Guardrail ===")
    failures: list[str] = []

    for required in (BIN_PATH, MAP_PATH, VERSION_PATH, PARTITIONS_PATH, SDKCONFIG_PATH):
        if not required.is_file():
            failures.append(f"missing required artifact: {required}")
            print(f"  [FAIL] required_file: {required} not found")
            return 1

    check_version_in_bin(failures)
    check_factory_budget(failures)
    check_iram_dram_budget(failures)
    check_sdkconfig(failures)
    check_hardware_source_constraints(failures)

    if failures:
        print(f"=== Result: FAILED ({len(failures)} check(s)) ===")
        return 1

    print("=== Result: ALL LEVEL 2 CHECKS PASSED ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())
