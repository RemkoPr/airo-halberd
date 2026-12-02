#!/usr/bin/env python3
"""Halberd v3 production test.

    python3 halberd_test.py                    # one board on USB, pins wired together
    python3 halberd_test.py --helper           # a known-good Halberd is also connected
    python3 halberd_test.py --list             # show what will be tested
    python3 halberd_test.py --variant HALBERD_V3   # board variant (default), picks firmware and config

What is tested and how the pins are wired is in test_config_<variant>.toml. The pins are wired
together in pairs; this script drives one pin of a pair and reads all the others, so a failure says
which pin is the problem (stuck, shorted to another pin, or not connected to its partner).
"""
from __future__ import annotations

import argparse
import os
import sys
import time
import tomllib
from dataclasses import dataclass
from functools import partial
from datetime import datetime, timezone
from pathlib import Path

import halberd_link as hl
from halberd_link import HalberdError, HalberdLink

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent / "platformio"     # the PlatformIO project (platformio.ini)
PASS, FAIL, SKIP = "PASS", "FAIL", "SKIP"
DEFAULT_VARIANT = "HALBERD_V3"
CHUNK = 9          # pins per `dirm`/`rdm` line: USB lines over 64 bytes can lose characters


# ----------------------------------------------------------------------------- results
@dataclass
class Result:
    name: str
    status: str
    detail: str = ""


@dataclass
class Pair:
    a: str
    b: str
    a_conn: str = ""
    b_conn: str = ""

    @property
    def label(self) -> str:
        conn = f" ({self.a_conn} - {self.b_conn})" if self.a_conn or self.b_conn else ""
        return f"{self.a} <-> {self.b}{conn}"


class Abort(Exception):
    pass


# ----------------------------------------------------------------------------- context
class Ctx:
    """The links, the settings, the raw log and the operator."""

    def __init__(self, cfg: dict, args, dut, helper):
        self.cfg, self.args, self.dut, self.helper = cfg, args, dut, helper
        self.raw: list[str] = []
        self.pairs = [Pair(p["a"], p["b"], p.get("a_conn", ""), p.get("b_conn", ""))
                      for p in cfg.get("pair", [])]
        self.pwm_pairs = [Pair(p["a"], p["b"], p.get("a_conn", ""), p.get("b_conn", ""))
                          for p in cfg.get("pwm_pair", [])]
        self.conn = {}
        for p in self.pairs + self.pwm_pairs:
            self.conn[p.a], self.conn[p.b] = p.a_conn, p.b_conn
        self.unattended = bool(cfg["bench"].get("unattended"))
        self.mac = ""

    def cmd(self, link, line: str, timeout: float | None = None):
        tag = getattr(link, "name", "?")
        self.raw.append(f"{time.strftime('%H:%M:%S')} {tag} >> {line}")
        try:
            rep = link.cmd(line, timeout=timeout)
        except HalberdError as exc:
            self.raw.append(f"{time.strftime('%H:%M:%S')} {tag} !! {exc}")
            raise
        self.raw.append(f"{time.strftime('%H:%M:%S')} {tag} << {rep.raw}")
        return rep

    def d(self, line: str, timeout: float | None = None):
        return self.cmd(self.dut, line, timeout)

    def h(self, line: str, timeout: float | None = None):
        return self.cmd(self.helper, line, timeout)

    def ask(self, text: str, default: str = "") -> str:
        if self.unattended:
            return default
        try:
            return input(f"  ? {text} ").strip().lower()
        except EOFError:
            return default

    # -- pin groups ------------------------------------------------------------------
    def set_mode(self, mode: str, pins: list[str]) -> None:
        for i in range(0, len(pins), CHUNK):
            part = pins[i:i + CHUNK]
            for attempt in (1, 2):
                rep = self.d(f"dirm {mode} {','.join(part)}")
                if rep.kv.get("n") == str(len(part)):
                    break
                if attempt == 2:
                    raise HalberdError(f"board only set {rep.kv.get('n')} of {len(part)} pins")

    def read(self, pins: list[str]) -> dict[str, int]:
        out: dict[str, int] = {}
        for i in range(0, len(pins), CHUNK):
            part = pins[i:i + CHUNK]
            for attempt in (1, 2):
                rep = self.d(f"rdm {','.join(part)}")
                v = rep.kv.get("v", "")
                if len(v) == len(part):
                    break
                if attempt == 2:
                    raise HalberdError(f"board answered {len(v)} of {len(part)} pin levels")
            out.update({p: int(ch) for p, ch in zip(part, v)})
        return out

    def where(self, pin: str) -> str:
        return f"{pin} ({self.conn[pin]})" if self.conn.get(pin) else pin


def num(rep, key: str) -> float | None:
    raw = (rep.kv.get(key) if rep else "") or ""
    out = ""
    for ch in raw.strip().lstrip("~"):
        if ch.isdigit() or ch in "+-.":
            out += ch
        elif out:
            break
    try:
        return float(out)
    except ValueError:
        return None


# ----------------------------------------------------------------------------- tests
def t_board(c: Ctx) -> list[Result]:
    rep = c.d("hello")
    if rep.kv.get("dev") != "dut":
        return [Result("board answers", FAIL, f"expected the DUT firmware, got dev={rep.kv.get('dev')}")]
    info = c.d("info")
    c.mac = c.d("id").kv.get("mac", "")
    vdd = num(info, "vdd")
    board = rep.kv.get("board", "")
    if board and board != c.args.variant:
        return [Result("board answers", FAIL, f"the firmware is for {board}, this test is for {c.args.variant}")]
    out = [Result("board answers", PASS, f"firmware {rep.kv.get('fw')}, MAC {c.mac}")]
    if vdd is None or not 2900 <= vdd <= 3700:
        out.append(Result("3.3 V supply", FAIL, f"measured {info.kv.get('vdd')} mV, expected 2900-3700"))
    else:
        out.append(Result("3.3 V supply", PASS, f"{vdd:.0f} mV"))
    return out


def t_leds(c: Ctx) -> list[Result]:
    if c.unattended:
        return [Result("RGB LED", SKIP, "needs an operator")]
    missing = []
    try:
        for mask, colour in (("1", "RED"), ("2", "GREEN"), ("4", "BLUE")):
            c.d(f"led {mask}")                     # stays on until the operator answers
            ans = c.ask(f"The LED should now be {colour}. Is it? [Enter = yes / n = no]", "")
            if ans.startswith("n"):
                missing.append(colour.lower())
    finally:
        c.d("led 0")
    if missing:
        return [Result("RGB LED", FAIL, f"operator did not see: {', '.join(missing)}")]
    return [Result("RGB LED", PASS, "red, green, blue seen")]


def short_label(c: Ctx, pins: set[str], partner: dict[str, str]) -> str:
    """'A1/A4 (J8.6/J8.7)': a foreign net, named by both its pins when both answer."""
    seen, names = set(), []
    for z in sorted(pins):
        if z in seen:
            continue
        seen.add(z)
        w = partner.get(z)
        if w and w in pins:
            seen.add(w)
            names.append(f"{z}/{w} ({c.conn.get(z, '?')}/{c.conn.get(w, '?')})")
        else:
            names.append(c.where(z))
    return ", ".join(names)


def t_pins(c: Ctx) -> list[Result]:
    pairs = c.pairs
    pins = [p for pr in pairs for p in (pr.a, pr.b)]
    partner = {}
    for pr in pairs:
        partner[pr.a], partner[pr.b] = pr.b, pr.a
    for en in ("EN_I2C1", "EN_I2C2"):      # release the I2C pull-ups so D5/D6/D15/D16 float like the rest
        c.d(f"lvl {en} 1")

    c.set_mode("pu", pins)
    pu = c.read(pins)
    c.set_mode("pd", pins)
    pd = c.read(pins)
    hi: dict[str, dict[str, int]] = {}
    lo: dict[str, dict[str, int]] = {}
    for p in pins:
        others = [q for q in pins if q != p]
        c.set_mode("pd", others)            # everything else pulled down: a pin that follows is connected
        c.d(f"lvl {p} 1")
        hi[p] = c.read(pins)
        c.set_mode("pu", others)            # everything else pulled up
        c.d(f"lvl {p} 0")
        lo[p] = c.read(pins)
    c.set_mode("in", pins)

    def pin_problems(p: str) -> tuple[list[str], bool]:
        """(messages with {P}/{is} placeholders, pad_is_bad): a faulty pad's pair cannot be judged."""
        msg, bad = [], False
        if pu[p] == 0:
            msg.append("{P} {is} held low even with the pull-up on (short to GND?)")
            bad = True
        if pd[p] == 1:
            msg.append("{P} {is} held high even with the pull-down on (short to a supply?)")
            bad = True
        if not bad and hi[p][p] == 0:
            msg.append("{P} read{s} low while driving high (driver or short to GND)")
            bad = True
        if not bad and lo[p][p] == 1:
            msg.append("{P} read{s} high while driving low (driver or short to supply)")
            bad = True
        foreign = {z for z in pins if z not in (p, partner[p])
                   and ((hi[p][z] == 1 and pd[z] == 0) or (lo[p][z] == 0 and pu[z] == 1))}
        if foreign:
            msg.append("{P} {is} shorted to " + short_label(c, foreign, partner))
            bad = True
        return msg, bad

    out = []
    for pr in pairs:
        problems, pads_ok = [], True
        ma, bad_a = pin_problems(pr.a)
        mb, bad_b = pin_problems(pr.b)
        pads_ok = not (bad_a or bad_b)
        if ma == mb:     # both pads of a connected pair see the same fault: the test cannot tell which one
            names = f"{c.where(pr.a)} and {c.where(pr.b)}"
            problems += [m.replace("{P}", names).replace("{is}", "are").replace("{s}", "")
                         + " (wired together, so either pad)" for m in ma]
        else:
            for p, msgs in ((pr.a, ma), (pr.b, mb)):
                problems += [m.replace("{P}", c.where(p)).replace("{is}", "is").replace("{s}", "s")
                             for m in msgs]
        if pads_ok:
            ab = (hi[pr.a][pr.b] == 1, lo[pr.a][pr.b] == 0)
            ba = (hi[pr.b][pr.a] == 1, lo[pr.b][pr.a] == 0)
            if not any(ab + ba):
                problems.append(f"{pr.a} and {pr.b} are not connected: check the wire between "
                                f"{pr.a_conn or pr.a} / {pr.b_conn or pr.b} (both pads work on their own)")
            else:
                for src, dst, flags in ((pr.a, pr.b, ab), (pr.b, pr.a, ba)):
                    if not flags[0] and not flags[1]:
                        problems.append(f"{src} driving does not reach {dst}")
                    elif not flags[0]:
                        problems.append(f"{src} -> {dst}: high level does not arrive")
                    elif not flags[1]:
                        problems.append(f"{src} -> {dst}: low level does not arrive")
        out.append(Result(pr.label, FAIL if problems else PASS, "; ".join(problems)))
    return out


def pwm_check(c: Ctx, src: str, dst: str) -> str | None:
    """None when dst sees a 50 Hz / 1.5 ms pulse from src, else a short reason."""
    c.d(f"pwm {src} us=1500 period=20000")
    time.sleep(0.05)
    rep = c.d(f"count {dst} 300", timeout=3.0)
    c.d(f"pwm off {src}")
    edges, high_us, hi_n = num(rep, "edges"), num(rep, "high_us"), num(rep, "hi")
    if not edges:
        return "no pulses seen"
    pulse = high_us / hi_n if high_us and hi_n else 0
    if not 8 <= edges <= 25:
        return f"{edges:.0f} pulses in 300 ms, expected about 15"
    if not 1200 <= pulse <= 1800:
        return f"pulse is {pulse:.0f} us, expected 1500"
    return None


def t_pwm(c: Ctx) -> list[Result]:
    out = []
    for pr in c.pwm_pairs:
        ab = pwm_check(c, pr.a, pr.b)
        ba = pwm_check(c, pr.b, pr.a)
        name = f"PWM {pr.label}"
        if not ab and not ba:
            out.append(Result(name, PASS))
        elif ab and ba:
            out.append(Result(name, FAIL, f"{pr.a} -> {pr.b}: {ab}; {pr.b} -> {pr.a}: {ba}. "
                                          f"Check the wire ({pr.a_conn} - {pr.b_conn}) first"))
        else:
            src, dst, why = (pr.a, pr.b, ab) if ab else (pr.b, pr.a, ba)
            out.append(Result(name, FAIL, f"{src} -> {dst}: {why}. The other direction works, so the "
                                          f"connection is fine: {src} output or {dst} input (level shifter) is bad"))
    c.d("pwm off all")
    return out


def t_d4(c: Ctx) -> list[Result]:
    sb = c.cfg.get("serial_bus", {"pin": "D4", "conn": "J7.3"})
    pin, conn = sb["pin"], sb.get("conn", "")
    name = f"{pin} ({conn}) serial loopback"
    c.d("sb release")
    c.d(f"dirm in {pin}")
    if c.read([pin])[pin] != 1:
        return [Result(name, FAIL, f"{pin} is low when idle: stuck low (short to GND or bus driver Q8/Q9)")]
    c.d("lvl SBUS 0")
    low = c.read([pin])[pin]
    c.d("sb release")
    back = c.read([pin])[pin]
    if low != 0:
        return [Result(name, FAIL, f"{pin} does not go low when the board pulls the bus low (Q8/Q9 or {conn})")]
    if back != 1:
        return [Result(name, FAIL, f"{pin} stays low after release (Q9 stuck on)")]
    c.d("sb cfg 115200")
    bad = []
    for pat in ("55AA00FF3CC3", "0123456789ABCDEF"):
        rep = c.d(f"sb tx {pat} {len(pat) // 2} 200", timeout=2.0)
        got = (rep.raw.split() or [""])[-1]
        if got.upper() != pat:
            bad.append(f"sent {pat}, got {got if got != 'none' else 'nothing'}")
    c.d("sb release")
    if bad:
        return [Result(name, FAIL, "; ".join(bad) + f". The {pin} receiver or transmitter is bad")]
    return [Result(name, PASS, "idles high, pulls low, bytes come back at 115200")]


def pc_ble_scan(prefix: str, seconds: float):
    try:
        import asyncio
        from bleak import BleakScanner
    except ImportError:
        return None

    async def go():
        found = await BleakScanner.discover(timeout=seconds, return_adv=True)
        out = []
        for _addr, (dev, adv) in found.items():
            name = adv.local_name or dev.name or ""
            if name.upper().startswith(prefix.upper()):
                out.append((name, adv.rssi))
        return out

    return asyncio.run(go())


def t_ble(c: Ctx) -> list[Result]:
    name = "Bluetooth (PC hears the board)"
    try:
        rep = c.d("ble on", timeout=6.0)
    except HalberdError as exc:
        return [Result(name, FAIL, f"board cannot start BLE: {exc}")]
    try:
        for _ in range(12):
            if rep.kv.get("advertising") == "yes":
                break
            time.sleep(0.5)
            rep = c.d("ble status")
        if rep.kv.get("advertising") != "yes":
            return [Result(name, FAIL, "board does not start advertising")]
        want = rep.kv.get("name") or ("HALBERD-" + rep.kv.get("mac", "")[-6:].upper())
        found = pc_ble_scan("HALBERD-", 8.0)
        if found is None:
            return [Result(name, SKIP, "bleak is not installed on this PC (pip install bleak)")]
    except HalberdError:
        raise
    except Exception as exc:                       # noqa: BLE001 - a missing adapter is not a board fault
        return [Result(name, SKIP, f"PC radio unavailable ({type(exc).__name__}: {exc})")]
    finally:
        c.d("ble off")
    heard = [(n, r) for n, r in found if n.upper() == want.upper()]
    if not heard:
        others = ", ".join(n for n, _ in found) or "no HALBERD board"
        return [Result(name, FAIL, f"board advertises as {want} but the PC heard: {others}")]
    return [Result(name, PASS, f"{want} at {heard[0][1]} dBm")]


def t_rs485(c: Ctx) -> list[Result]:
    out = []
    for tx, rx, label in ((c.dut, c.helper, "DUT -> helper"), (c.helper, c.dut, "helper -> DUT")):
        c.cmd(tx, "rs485 baud 115200")
        c.cmd(rx, "rs485 baud 115200")
        c.cmd(rx, "rs485 echo on")
        try:
            rep = c.cmd(tx, "rs485 loop 8 800", timeout=4.0)
        finally:
            c.cmd(rx, "rs485 echo off")
        okn, bad = num(rep, "ok") or 0, num(rep, "bad") or 0
        name = f"RS-485 {label}"
        if okn == 0:
            out.append(Result(name, FAIL, "nothing valid came back: check the A / B / GND wires between the boards"))
        elif bad:
            out.append(Result(name, FAIL, f"{okn:.0f} good, {bad:.0f} damaged frames: noisy or half-connected A/B"))
        else:
            out.append(Result(name, PASS, f"{okn:.0f} frames at 115200"))
    c.h("rs485 echo on")
    try:
        rep = c.d("rs485 loop 8 800 term", timeout=4.0)
    finally:
        c.h("rs485 echo off")
    okn, bad = num(rep, "ok") or 0, num(rep, "bad") or 0
    if okn == 0 or bad:
        out.append(Result("RS-485 120 ohm terminator", FAIL,
                          f"link breaks with the terminator on ({okn:.0f} good, {bad:.0f} damaged): relay or resistor"))
    elif rep.kv.get("term") not in ("1", "yes"):
        out.append(Result("RS-485 120 ohm terminator", FAIL, f"terminator did not switch on ({rep.raw})"))
    else:
        out.append(Result("RS-485 120 ohm terminator", PASS,
                          "switches on and the link stays clean (the resistor value cannot be measured)"))
    return out


def t_serial_bus(c: Ctx) -> list[Result]:
    out = []
    for tx, rx, label in ((c.dut, c.helper, "DUT -> helper"), (c.helper, c.dut, "helper -> DUT")):
        c.cmd(tx, "sb cfg 115200")
        c.cmd(rx, "sb cfg 115200")
        c.cmd(rx, "sb echo on")
        try:
            rep = c.cmd(tx, "sb tx 55AA00FF 8 300", timeout=2.0)
        finally:
            c.cmd(rx, "sb echo off")
            c.cmd(tx, "sb release")
            c.cmd(rx, "sb release")
        got = (rep.raw.split() or [""])[-1].upper()
        name = f"serial bus {label}"
        if got == "55AA00FF55AA00FF":
            out.append(Result(name, PASS))
        elif got == "55AA00FF":
            out.append(Result(name, FAIL, "only the sender's own echo came back: the other board does not "
                                          "answer; check the D4 wire (J7.3) and GND"))
        else:
            out.append(Result(name, FAIL, f"expected 55AA00FF55AA00FF, got {got.lower() if got != 'NONE' else 'nothing'}"))
    return out


def t_servo_pwm(c: Ctx, pin: str, conn: str) -> list[Result]:
    name = f"PWM servo on {pin} ({conn})"
    if c.unattended:
        return [Result(name, SKIP, "needs an operator")]
    c.ask(f"Connect the servo signal to {pin} ({conn}) and give the servo power, then press Enter", "")
    for us in (1000, 2000, 1000, 1500):
        c.d(f"pwm {pin} us={us} period=20000")
        time.sleep(0.7)
    c.d(f"pwm off {pin}")
    moved = not c.ask("Did the servo move back and forth? [Enter = yes / n = no]", "").startswith("n")
    return [Result(name, PASS if moved else FAIL, "" if moved else "operator saw no movement")]


def t_servo_bus(c: Ctx) -> list[Result]:
    sc = c.cfg.get("servo_bus", {})
    sb = c.cfg.get("serial_bus", {"pin": "D4", "conn": "J7.3"})
    baud, sid = int(sc.get("baud", 1000000)), int(sc.get("id", 1))
    if c.unattended:
        return [Result("serial servo", SKIP, "needs an operator")]
    c.ask(f"Connect the serial servo to {sb['pin']} ({sb.get('conn', '')}), GND and its power, "
          f"then press Enter", "")
    if sc.get("ask_settings", True):
        b = c.ask(f"Servo baud rate? [Enter = {baud}]", "")
        i = c.ask(f"Servo ID? [Enter = {sid}]", "")
        baud = int(b) if b.isdigit() else baud
        sid = int(i) if i.isdigit() else sid
    name = f"serial servo (id {sid}, {baud} baud)"
    c.d(f"sb cfg {baud}")
    try:
        rep = c.d(f"sb feetech ping {sid}", timeout=2.5)
    except HalberdError as exc:
        c.d("sb release")
        if "noecho" in str(exc):
            return [Result(name, FAIL, "the board does not see its own bytes on D4: board fault")]
        return [Result(name, FAIL, "servo did not answer: check power, wiring, baud rate and ID")]
    out = [Result(name, PASS, f"answered, model {rep.kv.get('model')}")]
    if sc.get("move", True):
        try:
            out.append(servo_bus_move(c, sid, baud))
        finally:
            c.d("sb release")
    else:
        c.d("sb release")
    return out


def servo_bus_move(c: Ctx, sid: int, baud: int) -> Result:
    """Nudge an STS/SMS servo by about 25 degrees and back; the servo's own position readback proves it."""
    name = f"serial servo moves (id {sid})"

    def pos() -> int:
        data = bytes.fromhex(c.d(f"sb feetech read {sid} 56 2", timeout=2.5).kv["data"])
        return data[0] | (data[1] << 8)

    def goto(target: int) -> None:       # acceleration, goal position, time, speed (STS registers 41..47)
        d = bytes([40]) + target.to_bytes(2, "little") + (0).to_bytes(2, "little") + (1000).to_bytes(2, "little")
        c.d(f"sb feetech write {sid} 41 {d.hex()}", timeout=2.5)

    try:
        start = pos()
        step = 300 if start < 3500 else -300
        c.d(f"sb feetech write {sid} 40 01", timeout=2.5)        # torque on
        goto(start + step)
        time.sleep(1.0)
        there = pos()
        goto(start)
        time.sleep(1.0)
        back = pos()
        c.d(f"sb feetech write {sid} 40 00", timeout=2.5)        # torque off
    except HalberdError as exc:
        return Result(name, FAIL, f"servo stopped answering during the move: {exc}")
    if abs(there - start) < 100:
        return Result(name, FAIL, f"position stayed at {start} (moved {there - start}): "
                                  "servo blocked, unpowered motor, or not an STS/SMS servo")
    return Result(name, PASS, f"position {start} -> {there} -> {back}")


def t_24v(c: Ctx) -> list[Result]:
    name = "24 V supply"
    c.ask("Switch the 24 V supply on, then press Enter", "")
    try:
        info = c.d("info", timeout=6.0)
    except HalberdError as exc:
        return [Result(name, FAIL, f"board stops answering with 24 V applied: {exc}")]
    vdd = num(info, "vdd")
    if vdd is None or not 2900 <= vdd <= 3700:
        return [Result(name, FAIL, f"3.3 V rail is {info.kv.get('vdd')} mV with 24 V applied")]
    return [Result(name, PASS, f"board alive, 3.3 V rail {vdd:.0f} mV")]


# (key in [tests], title, function, needs helper, what to check on failure)
PLAN = [
    (None,         "Board",                     t_board,      False, "the USB cable"),
    ("leds",       "RGB LED",                   t_leds,       False, "the LED"),
    ("pins",       "Pin to pin (wired pairs)",     t_pins,       False, "the wires between the pins"),
    ("pwm",        "PWM pairs (wired)",      t_pwm,        False, "the wires between the pins"),
    ("d4",         "Serial bus loopback (D4)",  t_d4,         False, "the D4 driver (Q8/Q9) and J7.3"),
    ("ble",        "Bluetooth",                 t_ble,        False, "that the PC Bluetooth is on"),
    ("rs485",      "RS-485 (with helper)",      t_rs485,      True,  "the RS485 A/B/GND wires between the boards"),
    ("serial_bus", "Serial bus (with helper)",  t_serial_bus, True,  "the D4 wire and GND between the boards"),
]


# ----------------------------------------------------------------------------- flashing
def _pio() -> list[str]:
    import shutil
    exe = shutil.which("pio") or shutil.which("platformio")
    if not exe:
        cand = Path.home() / ".platformio" / "penv" / "bin" / "pio"
        exe = str(cand) if cand.exists() else ""
    if not exe:
        raise HalberdError("PlatformIO not found (pip install platformio)")
    return [exe]


def bench_scan() -> tuple[str | None, list[str]]:
    helper, others = None, []
    for port, board in hl.scan():
        if board is not None and board.role.lower() == "helper":
            helper = port
        else:
            others.append(port)
    return helper, others


def config_path(variant: str) -> Path:
    return HERE / f"test_config_{variant}.toml"


def variants() -> list[str]:
    return sorted(p.stem[len("test_config_"):] for p in HERE.glob("test_config_*.toml"))


def flash(env: str, port: str, variant: str = DEFAULT_VARIANT) -> None:
    """Build and upload image `env` (dut, helper, blinky) of a board variant; PlatformIO env '<env>_<variant>'."""
    import subprocess
    name = f"{env}_{variant}"
    last = ""
    for attempt in range(1, 4):
        print(f"  flashing '{name}' to {port} (try {attempt}/3) ...", flush=True)
        proc = subprocess.run(_pio() + ["run", "-e", name, "-t", "upload", "--upload-port", port],
                              cwd=PROJECT, capture_output=True, text=True)
        if proc.returncode == 0 and "SUCCESS" in proc.stdout:
            return
        last = "\n".join((proc.stdout + proc.stderr).strip().splitlines()[-6:])
        time.sleep(3.0)
        _, others = bench_scan()
        if port not in others and len(others) == 1:
            port = others[0]
    raise HalberdError(f"flashing '{name}' failed:\n{last}")


def prepare(a, want_helper: bool) -> None:
    """Flash the DUT image into the board that is not the helper; sets a.port / a.helper_port."""
    helper, others = bench_scan()
    if a.helper_port:
        helper = a.helper_port
        others = [p for p in others if p != helper]
    if want_helper and not helper:
        raise HalberdError("helper requested but no board answers `hello dev=helper` "
                           f"(flash it with: python3 halberd_one.py --flash helper --variant {a.variant})")
    target = a.port or (others[0] if len(others) == 1 else "")
    if not target:
        raise HalberdError("no board to test found: plug it in" if not others
                           else f"several boards found ({', '.join(others)}): use --port")
    print(f"Flashing the test firmware to {target}" + (f" (helper on {helper})" if want_helper else ""))
    flash("dut", target, a.variant)
    deadline = time.monotonic() + 25.0
    while time.monotonic() < deadline:
        time.sleep(1.0)
        found = [f for f in hl.find("dut") if f.port != helper]
        if found:
            time.sleep(4.0)               # USB must settle before it is opened
            found = [f for f in hl.find("dut") if f.port != helper]
            if found:
                a.port = found[0].port
                a.helper_port = helper if want_helper else ""
                return
    raise HalberdError("the board did not come back after flashing: replug it and retry")


# ----------------------------------------------------------------------------- run
def open_links(a, want_helper: bool) -> tuple[HalberdLink, HalberdLink | None]:
    """Open the board under test (a.port or the one that says dev=dut) and, if wanted, the helper."""
    def pick(role: str, port: str) -> HalberdLink:
        if not port:
            found = hl.find(role)
            if not found:
                raise HalberdError(f"no board answers `hello dev={role}`" +
                                   (": flash it with --flash dut or use --port" if role == "dut" else ""))
            port = found[0].port
        return HalberdLink(port, timeout=a.timeout, name=role).open()
    dut = pick("dut", a.port)
    return dut, (pick("helper", a.helper_port) if want_helper else None)


def run_group(c: Ctx, title: str, fn, hint: str) -> list[Result]:
    print(f"\n{title}")
    while True:
        try:
            results = fn(c)
        except (HalberdError, AssertionError) as exc:
            results = [Result(title, FAIL, f"board did not answer properly: {exc}")]
        except Exception as exc:                   # noqa: BLE001
            results = [Result(title, FAIL, f"{type(exc).__name__}: {exc}")]
        for r in results:
            print(f"  {r.status:<4}  {r.name}" + (f"  -  {r.detail}" if r.detail else ""))
        if not any(r.status == FAIL for r in results):
            return results
        ans = c.ask(f"Check {hint}. Enter = test again, s = skip, q = stop:", "s")
        if ans.startswith("q"):
            raise Abort()
        if not ans.startswith("s"):
            continue
        return results


def load_config(path: str) -> dict:
    with open(path, "rb") as fh:
        cfg = tomllib.load(fh)
    cfg.setdefault("bench", {})
    cfg.setdefault("tests", {})
    return cfg


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="halberd_test", description=__doc__.split("\n\n")[0])
    ap.add_argument("--variant", default=DEFAULT_VARIANT, help=f"board variant, default {DEFAULT_VARIANT}")
    ap.add_argument("--config", default="", help="settings file (default: test_config_<variant>.toml)")
    ap.add_argument("--port", default="", help="serial port of the board under test")
    ap.add_argument("--helper-port", default="", help="serial port of the helper board")
    ap.add_argument("--helper", dest="helper", action="store_true", default=None)
    ap.add_argument("--no-helper", dest="helper", action="store_false")
    ap.add_argument("--test-24v", action="store_true")
    ap.add_argument("--yes", action="store_true", help="unattended: never ask anything")
    ap.add_argument("--no-flash", action="store_true")
    ap.add_argument("--boards-dir", default="", help="local airo-nrf52840-boards checkout to build the variant from "
                    "(default: the online repo, cached)")
    ap.add_argument("--sn", default="", help="board name for the report (default: its MAC tail)")
    ap.add_argument("--out", default=str(HERE), help="folder for reports/")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--timeout", type=float, default=1.5)
    a = ap.parse_args(argv)
    if a.boards_dir:
        os.environ["HALBERD_BOARDS_DIR"] = a.boards_dir

    if not a.config:
        a.config = str(config_path(a.variant))
    if not Path(a.config).exists():
        print(f"No settings for variant {a.variant}: {a.config} not found (known: {', '.join(variants()) or 'none'})")
        return 2
    cfg = load_config(a.config)
    bench = cfg["bench"]
    if a.helper is not None:
        bench["helper"] = a.helper
    if a.test_24v:
        bench["test_24v"] = True
    if a.yes:
        bench["unattended"] = True
    if a.no_flash:
        bench["flash"] = False
    want_helper = bool(bench.get("helper"))
    tests = cfg["tests"]

    steps = [s for s in PLAN
             if (s[0] is None or tests.get(s[0], True)) and (want_helper or not s[3])]
    if cfg.get("servo_pwm", {}).get("enabled"):
        for pin, conn in cfg["servo_pwm"].get("pins", {}).items():
            steps.append(("servo_pwm", f"PWM servo {pin}", partial(t_servo_pwm, pin=pin, conn=conn),
                          False, "the servo wiring and its power"))
    if cfg.get("servo_bus", {}).get("enabled"):
        steps.append(("servo_bus", "Serial servo", t_servo_bus, False, "the servo wiring, baud rate and ID"))
    if bench.get("test_24v"):
        steps.append(("24v", "24 V supply", t_24v, False, "the 24 V supply"))

    if a.list:
        print(f"helper: {'yes' if want_helper else 'no'}   flash: {'yes' if bench.get('flash', True) else 'no'}")
        for _k, title, *_ in steps:
            print(f"  - {title}")
        print("Pin pairs:")
        for p in cfg.get("pair", []):
            print(f"  {p['a']} <-> {p['b']}  ({p.get('a_conn', '')} - {p.get('b_conn', '')})")
        for p in cfg.get("pwm_pair", []):
            print(f"  PWM {p['a']} <-> {p['b']}  ({p.get('a_conn', '')} - {p.get('b_conn', '')})")
        return 0

    do_flash = bool(bench.get("flash", True))
    try:
        if do_flash:
            prepare(a, want_helper)
        dut, helper = open_links(a, want_helper)
    except HalberdError as exc:
        print(f"Cannot start: {exc}")
        return 2

    c = Ctx(cfg, a, dut, helper)
    print("Halberd v3 test   helper: " + ("yes" if want_helper else "no"))
    results: list[Result] = []
    aborted = False
    try:
        for _key, title, fn, _needs, hint in steps:
            results += run_group(c, title, fn, hint)
    except Abort:
        aborted = True
        print("\nStopped by operator.")
    except KeyboardInterrupt:
        aborted = True
        print("\nInterrupted.")
    finally:
        for link in (dut, helper):
            if link is None:
                continue
            for line in ("rs485 echo off", "sb echo off", "safe"):
                try:
                    link.cmd(line)
                except Exception:                  # noqa: BLE001
                    pass
        port = getattr(dut, "port", "")
        for link in (dut, helper):
            try:
                if link is not None:
                    link.close()
            except Exception:                      # noqa: BLE001
                pass
        if do_flash and port:
            print("\nLeaving the board with the blinky program ...")
            try:
                flash("blinky", port, a.variant)
                print("  done: the board blinks")
            except HalberdError as exc:
                print(f"  could not flash blinky: {exc}")

    passed = sum(r.status == PASS for r in results)
    failed = [r for r in results if r.status == FAIL]
    skipped = sum(r.status == SKIP for r in results)
    sn = a.sn or c.mac.replace(":", "")[-6:] or "board"
    ok = not failed and not aborted
    print("\n" + "=" * 60)
    print(f"{'BOARD OK' if ok else 'BOARD FAILED'}   {sn}: {passed} passed, {len(failed)} failed, {skipped} skipped")
    for r in failed:
        print(f"  FAIL  {r.name}: {r.detail}")
    write_report(a, sn, results, c.raw, aborted)
    return 0 if ok else 1


def write_report(a, sn: str, results: list[Result], raw: list[str], aborted: bool) -> None:
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    root = Path(a.out) / "reports"
    root.mkdir(parents=True, exist_ok=True)
    safe = "".join(ch for ch in sn if ch.isalnum() or ch in "-_")[:24] or "board"
    md, log = root / f"report-{safe}-{stamp}.md", root / f"report-{safe}-{stamp}.log"
    failed = any(r.status == FAIL for r in results) or aborted
    lines = [f"# Halberd v3 test - {sn}", "",
             f"Result: **{'FAILED' if failed else 'OK'}**{' (stopped early)' if aborted else ''}  ",
             f"Time: {stamp} UTC", "",
             "| Test | Result | Details |", "|---|---|---|",
             *[f"| {r.name} | {r.status} | {r.detail} |" for r in results], ""]
    try:
        md.write_text("\n".join(lines), encoding="utf-8")
        log.write_text("\n".join(raw) + "\n", encoding="utf-8")
        print(f"report: {md}")
    except OSError as exc:
        print(f"could not write the report: {exc}", file=sys.stderr)


if __name__ == "__main__":
    raise SystemExit(main())
