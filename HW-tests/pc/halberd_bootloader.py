#!/usr/bin/env python3
"""Put the Arduino bootloader and the blinky program on a Halberd with a J-Link.

This is the first-time programming of a bare board (see the README of airo-halberd). Afterwards
the board shows up as a USB serial port and halberd_test.py / halberd_one.py flash it over USB.

  halberd_bootloader.py                 build blinky, merge it with the bootloader, flash it
  halberd_bootloader.py --build-only    only write the merged .hex
  halberd_bootloader.py --hex FILE      flash a ready-made .hex instead of building
  halberd_bootloader.py --list          show the connected J-Link probes
  halberd_bootloader.py --serial 123456 pick a probe when several are connected
  halberd_bootloader.py --erase         erase the whole chip first (also clears UICR)
  halberd_bootloader.py --tool openocd  flash with OpenOCD (PlatformIO's copy) instead of JLinkExe

The bootloader (src/bootloaders/nano33ble/bootloader.hex) and the blinky variant both come from
the airo-nrf52840-boards repo: online by default, or a local checkout with --boards-dir /
HALBERD_BOARDS_DIR (see README, "Board variant"). The merged file is the same thing the Arduino IDE
writes as Blink.ino.with_bootloader.hex. Needs the SEGGER J-Link software (JLinkExe) for the
default tool, and `pip install intelhex`.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent / "platformio"
CACHE = PROJECT / ".boards-cache"
BOOT_REL = Path("bootloaders") / "nano33ble" / "bootloader.hex"
DEFAULT_VARIANT = "HALBERD_V3"
JLINK_DEVICE = "NRF52840_XXAA"     # the NINA-B301 module is an nRF52840


class BootError(Exception):
    pass


def run(cmd: list[str], **kw) -> subprocess.CompletedProcess:
    try:
        return subprocess.run(cmd, capture_output=True, text=True, **kw)
    except FileNotFoundError:
        raise BootError(f"'{cmd[0]}' not found")


def tail(text: str, n: int = 12) -> str:
    return "\n".join(text.strip().splitlines()[-n:])


# ------------------------------------------------------------------ boards repo
def pio() -> str:
    exe = shutil.which("pio") or shutil.which("platformio")
    if not exe:
        cand = Path.home() / ".platformio" / "penv" / "bin" / "pio"
        exe = str(cand) if cand.exists() else ""
    if not exe:
        raise BootError("PlatformIO not found (pip install platformio)")
    return exe


def find_bootloader() -> Path:
    local = os.environ.get("HALBERD_BOARDS_DIR", "").strip()
    if local:
        base = Path(local).expanduser()
        for cand in (base, base / "src"):
            if (cand / BOOT_REL).is_file():
                return cand / BOOT_REL
        raise BootError(f"{BOOT_REL} not found in {base}")
    if not (CACHE / ".git").is_dir():
        raise BootError("no boards repo cache yet (build first)")
    if not (CACHE / "src" / BOOT_REL).is_file():
        print("  fetching the bootloader folder of the boards repo ...")
        r = run(["git", "sparse-checkout", "add", "src/bootloaders"], cwd=CACHE)
        if r.returncode:
            raise BootError(f"git sparse-checkout failed:\n{tail(r.stderr)}")
    if not (CACHE / "src" / BOOT_REL).is_file():
        raise BootError(f"{BOOT_REL} not in the boards repo ({CACHE}); use --boards-dir with a local checkout")
    return CACHE / "src" / BOOT_REL


def build_blinky(variant: str) -> Path:
    env = f"blinky_{variant}"
    print(f"  building '{env}' ...", flush=True)
    r = run([pio(), "run", "-e", env], cwd=PROJECT)
    out = r.stdout + r.stderr
    for line in out.splitlines():
        if line.startswith(("boards repo:", "***")):
            print("  " + line)
    if r.returncode or "SUCCESS" not in out:
        raise BootError(f"building '{env}' failed:\n{tail(out)}")
    build = PROJECT / ".pio" / "build" / env
    elf, hexfile = build / "firmware.elf", build / "firmware.hex"
    if not elf.is_file():
        raise BootError(f"{elf} was not produced")
    r = run([objcopy(), "-O", "ihex", str(elf), str(hexfile)])
    if r.returncode or not hexfile.is_file():
        raise BootError(f"objcopy failed:\n{tail(r.stderr)}")
    return hexfile


def objcopy() -> str:
    exe = shutil.which("arm-none-eabi-objcopy")
    if not exe:
        cand = Path.home() / ".platformio" / "packages" / "toolchain-gccarmnoneeabi" / "bin" / "arm-none-eabi-objcopy"
        exe = str(cand) if cand.exists() else ""
    if not exe:
        raise BootError("arm-none-eabi-objcopy not found (it comes with PlatformIO's nordicnrf52 platform)")
    return exe


def merge(bootloader: Path, app: Path, out: Path) -> None:
    try:
        from intelhex import IntelHex
    except ImportError:
        raise BootError("python module 'intelhex' missing (pip install intelhex)")
    boot, prog = IntelHex(str(bootloader)), IntelHex(str(app))
    prog.start_addr = None   # keep the bootloader's entry point
    try:
        boot.merge(prog, overlap="error")
    except Exception as e:
        raise BootError(f"bootloader and program overlap: {e}")
    out.parent.mkdir(parents=True, exist_ok=True)
    boot.write_hex_file(str(out))
    parts = ", ".join(f"0x{a:05X}-0x{b - 1:05X}" for a, b in boot.segments())
    print(f"  merged {bootloader.name} + {app.name} -> {out} ({parts})")
    if boot.minaddr() != 0 or not any(a >= 0x10000 for a, _ in boot.segments()):
        raise BootError("merged image should hold the bootloader at 0x0 and the program from 0x10000")


# ------------------------------------------------------------------ J-Link
def jlink_exe() -> str:
    exe = shutil.which("JLinkExe") or shutil.which("JLink")
    if not exe:
        raise BootError("JLinkExe not found: install the SEGGER J-Link software, or use --tool openocd")
    return exe


def jlink_cmd(script: str, serial: str) -> list[str]:
    cmd = [jlink_exe(), "-NoGui", "1", "-ExitOnError", "1", "-device", JLINK_DEVICE,
           "-if", "SWD", "-speed", "4000", "-autoconnect", "1"]
    if serial:
        cmd += ["-SelectEmuBySN", serial]
    with tempfile.NamedTemporaryFile("w", suffix=".jlink", delete=False) as f:
        f.write(script)
    return cmd + ["-CommandFile", f.name]


def jlink_list() -> int:
    r = run(jlink_cmd("ShowEmuList\nexit\n", ""), timeout=30)
    probes = [l.strip() for l in r.stdout.splitlines() if l.strip().startswith("J-Link[")]
    if not probes:
        print("No J-Link probe found.")
        return 1
    print("\n".join(probes))
    return 0


def flash_jlink(hexfile: Path, serial: str, erase: bool) -> None:
    lines = ["r"]
    if erase:
        lines += ["exec EnableEraseAllFlashBanks", "erase"]
    lines += [f"loadfile {hexfile}", "r", "g", "exit"]
    r = run(jlink_cmd("\n".join(lines) + "\n", serial), timeout=180)
    out = r.stdout + r.stderr
    if r.returncode or "FAILED" in out or "O.K." not in out:
        hint = ""
        if "Cannot connect" in out:
            hint = "\nCheck the 10-pin cable, that the board is powered and that no other tool holds the probe."
        raise BootError(f"JLinkExe failed:\n{tail(out, 15)}{hint}")


def flash_openocd(hexfile: Path, serial: str, erase: bool) -> None:
    root = Path.home() / ".platformio" / "packages" / "tool-openocd"
    exe = shutil.which("openocd") or str(root / "bin" / "openocd")
    scripts = root / "openocd" / "scripts"
    if not Path(exe).exists() and not shutil.which("openocd"):
        raise BootError("OpenOCD not found (it comes with PlatformIO's nordicnrf52 platform)")
    cmd = [exe] + (["-s", str(scripts)] if scripts.is_dir() else []) + ["-f", "interface/jlink.cfg"]
    if serial:
        cmd += ["-c", f"adapter serial {serial}"]
    steps = "init; reset init; halt;" + (" nrf5 mass_erase;" if erase else "")
    target = "target/nordic/nrf52.cfg" if (scripts / "target" / "nordic" / "nrf52.cfg").is_file() else "target/nrf52.cfg"
    cmd += ["-c", "transport select swd", "-f", target,
            "-c", f"{steps} program {hexfile} verify; reset run; shutdown"]
    r = run(cmd, timeout=180)
    out = r.stdout + r.stderr
    if r.returncode or "Verified OK" not in out:
        raise BootError(f"OpenOCD failed:\n{tail(out, 15)}")


# ------------------------------------------------------------------ after flashing
def wait_for_board(seconds: float) -> str | None:
    try:
        from serial.tools import list_ports
    except ImportError:
        return None
    end = time.time() + seconds
    while time.time() < end:
        for p in list_ports.comports():
            if p.vid == 0x2341:
                return p.device
        time.sleep(0.5)
    return ""


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Flash the Arduino bootloader + blinky to a Halberd over J-Link",
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("--variant", default=DEFAULT_VARIANT, help=f"board variant, default {DEFAULT_VARIANT}")
    ap.add_argument("--boards-dir", default="", help="local airo-nrf52840-boards checkout (default: online repo, cached)")
    ap.add_argument("--hex", default="", help="flash this .hex (must already contain the bootloader) instead of building")
    ap.add_argument("--out", default="", help="where to write the merged .hex (default pc/build/)")
    ap.add_argument("--build-only", action="store_true", help="only build the merged .hex")
    ap.add_argument("--tool", choices=("jlink", "openocd"), default="jlink")
    ap.add_argument("--serial", default="", help="serial number of the J-Link probe")
    ap.add_argument("--erase", action="store_true", help="erase the whole chip first")
    ap.add_argument("--list", action="store_true", help="list J-Link probes and exit")
    ap.add_argument("--no-wait", action="store_true", help="do not wait for the USB serial port afterwards")
    a = ap.parse_args(argv)
    if a.boards_dir:
        os.environ["HALBERD_BOARDS_DIR"] = a.boards_dir

    try:
        if a.list:
            return jlink_list()
        if a.hex:
            hexfile = Path(a.hex).expanduser().resolve()
            if not hexfile.is_file():
                raise BootError(f"{hexfile} not found")
        else:
            print("1. build")
            app = build_blinky(a.variant)
            boot = find_bootloader()
            hexfile = (Path(a.out) if a.out else HERE / "build" / f"blinky_{a.variant}.with_bootloader.hex").resolve()
            merge(boot, app, hexfile)
        if a.build_only:
            return 0
        print(f"2. flash with {a.tool}" + (" (full chip erase)" if a.erase else ""))
        (flash_jlink if a.tool == "jlink" else flash_openocd)(hexfile, a.serial, a.erase)
        print("  programmed and verified.")
        if not a.no_wait:
            port = wait_for_board(10)
            if port:
                print(f"3. board is up: USB serial port {port}, the green LED should blink.")
            elif port == "":
                print("3. no USB serial port appeared within 10 s. Check the USB cable; the green LED should blink.")
        return 0
    except BootError as e:
        print(f"\nERROR: {e}")
        return 1
    except subprocess.TimeoutExpired:
        print("\nERROR: the programming tool timed out")
        return 1


if __name__ == "__main__":
    sys.exit(main())
