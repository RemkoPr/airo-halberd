#!/usr/bin/env python3
"""Run ONE Halberd v3 test on its own, or flash a firmware image.

Examples:
  halberd_one.py --pair A1 A4             test the wire between A1 and A4
  halberd_one.py --pwm D0 D1              PWM pulse between D0 and D1, both directions
  halberd_one.py --d4                     serial loopback on D4
  halberd_one.py --leds | --ble | --board
  halberd_one.py --rs485 | --serial-bus   need the helper board (--helper-port)
  halberd_one.py --servo-pwm D2           RC servo on D2, you answer if it moved
  halberd_one.py --servo-bus              serial servo on D4
  halberd_one.py --hold-pwm D0 1500       keep a 50 Hz, 1500 us pulse on D0 for a scope or servo
  halberd_one.py --rs485-term on          switch the 120 ohm RS-485 terminator on (off = release); stays set
  halberd_one.py --hold-pin D6 1          hold D6 high (0 = low, in / pu / pd = input) until Enter
  halberd_one.py --test pins              every pin pair of the config (also: pwm, board, leds, d4,
                                          ble, rs485, serial_bus, servo_pwm, servo_bus, 24v)
  halberd_one.py --list                   every serial port and what answers `hello`
  halberd_one.py --flash dut              only flash the test firmware
  halberd_one.py --flash blinky           only flash the blinky program
  halberd_one.py --flash dut --pair A1 A4 flash first, then test

Exit code: 0 passed, 1 failed, 2 could not run.
"""
from __future__ import annotations

import argparse
import os
import sys
from functools import partial

import halberd_link as hl
import halberd_test as ht
from halberd_link import HalberdError
from halberd_test import FAIL, Ctx, Pair, Result


def pair_from_config(c: Ctx, a: str, b: str) -> Pair:
    """A pair given on the command line; the connector names come from the config when it knows them."""
    for p in c.pairs + c.pwm_pairs:
        if {p.a, p.b} == {a, b}:
            return Pair(a, b, p.a_conn if p.a == a else p.b_conn, p.b_conn if p.b == b else p.a_conn)
    return Pair(a, b, c.conn.get(a, ""), c.conn.get(b, ""))


GROUPS = {   # --test NAME: every test of the full run, one group at a time (same code, same config)
    "board": ("Board", ht.t_board), "leds": ("RGB LED", ht.t_leds),
    "pins": ("Pin to pin (all pairs in the config)", ht.t_pins),
    "pwm": ("PWM (all pairs in the config)", ht.t_pwm),
    "d4": ("Serial bus loopback (D4)", ht.t_d4), "ble": ("Bluetooth", ht.t_ble),
    "rs485": ("RS-485 (with helper)", ht.t_rs485), "serial_bus": ("Serial bus (with helper)", ht.t_serial_bus),
    "servo_bus": ("Serial servo", ht.t_servo_bus), "24v": ("24 V supply", ht.t_24v),
}
NEEDS_HELPER = {"rs485", "serial_bus"}


def build_steps(a, c: Ctx) -> list[tuple[str, object]]:
    steps = [GROUPS[n] for n in a.test if n in GROUPS]
    for pin in c.cfg.get("servo_pwm", {}).get("pins", {}) if "servo_pwm" in a.test else []:
        steps.append((f"PWM servo {pin}", partial(ht.t_servo_pwm, pin=pin,
                                                  conn=c.cfg["servo_pwm"]["pins"][pin])))
    if a.board:
        steps.append(("Board", ht.t_board))
    if a.leds:
        steps.append(("RGB LED", ht.t_leds))
    for x, y in a.pair:
        pr = pair_from_config(c, x, y)
        steps.append((f"Pin test {pr.label}", partial(pair_test, pr=pr)))
    for x, y in a.pwm:
        pr = pair_from_config(c, x, y)
        steps.append((f"PWM test {pr.label}", partial(pwm_test, pr=pr)))
    if a.d4:
        steps.append(("Serial bus loopback (D4)", ht.t_d4))
    if a.ble:
        steps.append(("Bluetooth", ht.t_ble))
    if a.rs485:
        steps.append(("RS-485 (with helper)", ht.t_rs485))
    if a.serial_bus:
        steps.append(("Serial bus (with helper)", ht.t_serial_bus))
    for pin in a.servo_pwm:
        steps.append((f"PWM servo {pin}", partial(ht.t_servo_pwm, pin=pin, conn=c.conn.get(pin) or
                                                  c.cfg.get("servo_pwm", {}).get("pins", {}).get(pin, ""))))
    if a.servo_bus:
        steps.append(("Serial servo", ht.t_servo_bus))
    if a.hold_pwm:
        pin, us = a.hold_pwm[0], int(a.hold_pwm[1]) if len(a.hold_pwm) > 1 else 1500
        steps.append((f"Hold PWM on {pin}", partial(hold_pwm, pin=pin, us=us)))
    if a.rs485_term:
        steps.append(("RS-485 terminator", partial(rs485_term, on=a.rs485_term == "on")))
    if a.hold_pin:
        steps.append((f"Hold {a.hold_pin[0]}", partial(hold_pin, pin=a.hold_pin[0], level=a.hold_pin[1].lower())))
    if a.v24:
        steps.append(("24 V supply", ht.t_24v))
    return steps


def hold_pwm(c: Ctx, pin: str, us: int) -> list[Result]:
    c.d(f"pwm {pin} us={us} period=20000")
    print(f"  {pin} now outputs a pulse of {us} us every 20 ms (50 Hz, duty {us / 200:.1f} %, "
          f"the pulse is the HIGH part)")
    c.ask("Press Enter to stop", "")
    c.d(f"pwm off {pin}")
    return [Result(f"{pin} pulse {us} us", "PASS")]


def hold_pin(c: Ctx, pin: str, level: str) -> list[Result]:
    if level in ("in", "pu", "pd"):
        c.d(f"dirm {level} {pin}")
        what = {"in": "a floating input", "pu": "an input with pull-up", "pd": "an input with pull-down"}[level]
    elif level in ("0", "1"):
        if pin.upper() == "D4":          # D4 is open-drain: it can pull low or release (R22 pulls it high)
            c.d(f"od D4 {'0' if level == '0' else 'z'}")
        else:
            c.d(f"lvl {pin} {level}")
        what = "driven " + ("high" if level == "1" else "low")
    else:
        return [Result(f"{pin} hold", "FAIL", "level must be 0, 1, in, pu or pd")]
    rd = c.d(f"read {pin}").raw
    print(f"  {pin} is {what}; the board reads: {rd}")
    c.ask("Press Enter to release the pin", "")
    c.d(f"dirm in {pin}")
    return [Result(f"{pin} {what}", "PASS")]


def rs485_term(c: Ctx, on: bool) -> list[Result]:
    c.d(f"rs485 term {'on' if on else 'off'}")
    word = "ON" if on else "off"
    print(f"  RS-485 terminator {word}" + (" (keeps the relay LED powered until you run --rs485-term off)" if on else ""))
    return [Result(f"RS-485 terminator {word}", "PASS")]


def pair_test(c: Ctx, pr: Pair) -> list[Result]:
    c.pairs = [pr]
    c.conn.setdefault(pr.a, pr.a_conn)
    c.conn.setdefault(pr.b, pr.b_conn)
    return ht.t_pins(c)


def pwm_test(c: Ctx, pr: Pair) -> list[Result]:
    c.pwm_pairs = [pr]
    c.conn.setdefault(pr.a, pr.a_conn)
    c.conn.setdefault(pr.b, pr.b_conn)
    return ht.t_pwm(c)


def pick_port(a) -> str:
    if a.port:
        return a.port
    helper, others = ht.bench_scan()
    ports = others + ([helper] if helper else [])
    if len(ports) != 1:
        raise HalberdError("no board found: plug it in" if not ports else
                           f"several boards found ({', '.join(ports)}): use --port")
    return ports[0]


def do_flash(a, need_helper: bool) -> None:
    if a.flash == "dut":
        ht.prepare(a, need_helper)       # flashes, waits for the board to come back, sets a.port
    else:
        port = pick_port(a)
        ht.flash(a.flash, port, a.variant)
        print(f"Done: '{a.flash}' is on {port}")


def list_ports() -> int:
    """Ask every USB serial port `hello` and say what answers."""
    ports = hl.scan()
    if not ports:
        print("No USB serial ports found.")
    for port, b in ports:
        if b is None:
            print(f"  {port:<16} no Halberd answer to `hello`")
            continue
        role = {"dut": "DUT (test firmware)", "helper": "HELPER"}.get(b.role.lower(), b.role or "unknown")
        print(f"  {port:<16} {role}   fw {b.fw}   board {b.board or '?'}   MAC {b.mac or '?'}")
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="halberd_one", description=__doc__.split("\n\n")[0],
                                 epilog=__doc__.split("\n\n", 1)[1], formatter_class=argparse.RawDescriptionHelpFormatter)
    t = ap.add_argument_group("tests (give one or more)")
    t.add_argument("--pair", nargs=2, action="append", default=[], metavar=("PIN", "PIN"),
                   help="wire between two pins, e.g. --pair A1 A4")
    t.add_argument("--pwm", nargs=2, action="append", default=[], metavar=("PIN", "PIN"),
                   help="PWM between two pins, both directions")
    t.add_argument("--d4", action="store_true", help="serial loopback on D4")
    t.add_argument("--leds", action="store_true")
    t.add_argument("--ble", action="store_true")
    t.add_argument("--board", action="store_true", help="board answers over USB")
    t.add_argument("--rs485", action="store_true", help="needs the helper")
    t.add_argument("--serial-bus", action="store_true", help="D4 to D4 between the boards, needs the helper")
    t.add_argument("--servo-pwm", action="append", default=[], metavar="PIN", help="RC servo on D0..D3")
    t.add_argument("--servo-bus", action="store_true", help="serial servo on D4")
    t.add_argument("--hold-pwm", nargs="+", metavar=("PIN", "US"),
                   help="keep a 50 Hz servo pulse (default 1500 us) on PIN until you press Enter")
    t.add_argument("--rs485-term", choices=("on", "off"), help="switch the 120 ohm RS-485 terminator on or off")
    t.add_argument("--hold-pin", nargs=2, metavar=("PIN", "LEVEL"),
                   help="hold one pin at LEVEL (0, 1, in, pu, pd) until you press Enter")
    t.add_argument("--24v", dest="v24", action="store_true")
    t.add_argument("--test", action="append", default=[], metavar="NAME",
                   choices=sorted(GROUPS) + ["servo_pwm"],
                   help="a whole test group of the full run: " + ", ".join(sorted(GROUPS) + ["servo_pwm"]))
    ap.add_argument("--list", action="store_true", help="list every serial port and what answers `hello` on it")
    ap.add_argument("--flash", choices=("dut", "blinky", "helper"),
                    help="flash this image (before the test, if one is given)")
    ap.add_argument("--port", default="", help="serial port of the board under test")
    ap.add_argument("--helper-port", default="", help="serial port of the helper board")
    ap.add_argument("--variant", default=ht.DEFAULT_VARIANT, help=f"board variant, default {ht.DEFAULT_VARIANT}")
    ap.add_argument("--config", default="", help="settings file (default: test_config_<variant>.toml)")
    ap.add_argument("--timeout", type=float, default=1.5)
    ap.add_argument("--boards-dir", default="", help="local airo-nrf52840-boards checkout to build the variant from "
                    "(default: the online repo, cached)")
    a = ap.parse_args(argv)
    if a.boards_dir:
        os.environ["HALBERD_BOARDS_DIR"] = a.boards_dir

    if a.list:
        return list_ports()
    if not a.config:
        a.config = str(ht.config_path(a.variant))
    if not ht.Path(a.config).exists():
        print(f"No settings for variant {a.variant}: {a.config} not found (known: {', '.join(ht.variants()) or 'none'})")
        return 2
    cfg = ht.load_config(a.config)
    need_helper = a.rs485 or a.serial_bus or bool(NEEDS_HELPER & set(a.test))
    a.helper = need_helper
    a.yes = False
    if need_helper and not a.helper_port:
        helper, _ = ht.bench_scan()
        a.helper_port = helper or ""
        if not a.helper_port:
            print("Cannot start: no helper board found (use --helper-port)")
            return 2

    has_test = any((a.test, a.pair, a.pwm, a.d4, a.leds, a.ble, a.board, a.rs485, a.serial_bus,
                    a.servo_pwm, a.servo_bus, a.hold_pwm, a.hold_pin, a.rs485_term, a.v24))
    if not a.flash and not has_test:
        ap.print_help()
        return 2

    if a.flash:
        try:
            do_flash(a, need_helper)
        except HalberdError as exc:
            print(f"Cannot flash: {exc}")
            return 2
        if not has_test:
            return 0

    try:
        dut, helper = ht.open_links(a, need_helper)
    except HalberdError as exc:
        print(f"Cannot open the boards: {exc}")
        return 2

    c = Ctx(cfg, a, dut, helper)
    c.unattended = False
    steps = build_steps(a, c)
    results: list[Result] = []
    try:
        c.d("id")
        for title, fn in steps:
            print(f"\n{title}")
            try:
                res = fn(c)
            except (HalberdError, AssertionError) as exc:
                res = [Result(title, FAIL, f"board did not answer properly: {exc}")]
            except Exception as exc:                   # noqa: BLE001
                res = [Result(title, FAIL, f"{type(exc).__name__}: {exc}")]
            for r in res:
                print(f"  {r.status:<4}  {r.name}" + (f"  -  {r.detail}" if r.detail else ""))
            results += res
    except (HalberdError, KeyboardInterrupt) as exc:
        print(f"\nStopped: {exc or 'interrupted'}")
        return 2
    finally:
        for link in (dut, helper):
            if link is None:
                continue
            keep = a.rs485_term == "on" and link is dut      # the terminator is meant to stay on
            for line in ("rs485 echo off", "sb echo off") + (() if keep else ("safe",)):
                try:
                    link.cmd(line)
                except Exception:                      # noqa: BLE001
                    pass
            try:
                link.close()
            except Exception:                          # noqa: BLE001
                pass
    failed = [r for r in results if r.status == FAIL]
    print(f"\n{'PASSED' if not failed else 'FAILED'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
