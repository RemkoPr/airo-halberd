"""USB serial link to a Halberd test firmware: send one command line, get one reply.

Wire format: a command is one line. The board answers with one line, `OK key=value ...` or
`ERR <code> text`. Lines starting with `#` or `EVT`, and boot text, are not replies and are skipped.
"""
from __future__ import annotations

import re
import time
from dataclasses import dataclass, field

import serial
from serial.tools import list_ports

MAX_COMMAND_LEN = 120    # the firmware would split a longer line into two commands
IGNORE_VIDPID = {        # other gear on the bench that must not receive `hello`
    "067b:0323",         # Prolific USB-RS232/RS485 dongle
    "0403:6001",         # FTDI UART adapters
    "0403:6015",         # FTDI JTAG/debug probes
}
SEMVER = re.compile(r"^\d+\.\d+\.\d+")


class HalberdError(RuntimeError):
    """The board answered ERR, did not answer, or the port failed."""

    def __init__(self, message: str, raw: str = "") -> None:
        super().__init__(message)
        self.raw = raw


@dataclass
class Reply:
    raw: str = ""
    kv: dict[str, str] = field(default_factory=dict)


def parse_reply(line: str) -> Reply:
    """`OK a=1 b=2` -> kv {a: 1, b: 2}. Words without `=` are kept under kv['detail']."""
    rep = Reply(raw=line.strip())
    free = []
    for word in rep.raw.split()[1:]:
        key, eq, value = word.partition("=")
        if eq and key:
            rep.kv[key] = value
        else:
            free.append(word)
    if free:
        rep.kv["detail"] = " ".join(free)
    return rep


class HalberdLink:
    def __init__(self, port: str, timeout: float = 1.5, name: str = "") -> None:
        self.port, self.timeout, self.name = port, timeout, name or port
        self._ser: serial.Serial | None = None
        self._buf = bytearray()

    def open(self) -> "HalberdLink":
        if self._ser is not None and self._ser.is_open:
            return self
        ser = serial.Serial()
        ser.port, ser.baudrate = self.port, 115200
        ser.timeout, ser.write_timeout = 0.05, 2.0
        ser.dsrdtr = ser.rtscts = False
        ser.dtr, ser.rts = True, False      # the USB serial of the board only talks while DTR is high
        try:
            ser.open()
        except (serial.SerialException, OSError) as exc:
            raise HalberdError(f"{self.name}: cannot open {self.port}: {exc}") from exc
        self._ser = ser
        self._buf.clear()
        return self

    def close(self) -> None:
        ser, self._ser = self._ser, None
        if ser is not None:
            try:
                ser.close()
            except Exception:                  # noqa: BLE001
                pass

    def _lines(self) -> list[str]:
        out = []
        while (i := self._buf.find(b"\n")) >= 0:
            text = bytes(self._buf[:i]).decode("ascii", "replace").strip()
            del self._buf[:i + 1]
            if text:
                out.append(text)
        if len(self._buf) > 4096:
            self._buf.clear()
        return out

    def cmd(self, line: str, timeout: float | None = None) -> Reply:
        """Send one command and return its OK reply. ERR, silence or a dead port raise HalberdError."""
        text = str(line).strip()[:MAX_COMMAND_LEN]
        ser = self.open()._ser
        assert ser is not None
        try:
            ser.reset_input_buffer()            # old, late replies must not be taken for this one
            self._buf.clear()
            ser.write((text + "\n").encode("ascii"))
            ser.flush()
            deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
            while time.monotonic() < deadline:
                chunk = ser.read(256)
                if not chunk:
                    time.sleep(0.002)
                self._buf.extend(chunk)
                for raw in self._lines():
                    head = raw.split(" ", 1)[0].rstrip(":")
                    if head == "OK":
                        return parse_reply(raw)
                    if head == "ERR":
                        raise HalberdError(f"{self.name}: {raw}", raw=raw)
        except (serial.SerialException, OSError) as exc:
            self.close()
            raise HalberdError(f"{self.name}: {text!r} failed: {exc}") from exc
        raise HalberdError(f"{self.name}: no reply to {text!r}")


@dataclass
class Board:
    port: str
    role: str = ""      # dut | helper
    fw: str = ""
    board: str = ""
    mac: str = ""


def usb_ports() -> list[str]:
    """USB serial ports that may hold a board (built-in ttyS ports and known other gear are left out)."""
    out = []
    for p in list_ports.comports():
        if "USB" not in (p.hwid or "").upper():
            continue
        if p.vid is not None and f"{p.vid:04x}:{p.pid:04x}" in IGNORE_VIDPID:
            continue
        out.append(p.device)
    return sorted(out)


def probe(port: str, timeout: float = 1.2) -> Board | None:
    """Ask `hello` on one port; None when no Halberd test firmware answers."""
    link = HalberdLink(port, timeout=timeout)
    try:
        hello = link.cmd("hello").kv
        if not SEMVER.match(hello.get("fw", "")):
            return None
        try:
            mac = link.cmd("id").kv.get("mac", "")
        except HalberdError:
            mac = ""
        return Board(port, hello.get("dev", ""), hello["fw"], hello.get("board", ""), mac)
    except HalberdError:
        return None
    finally:
        link.close()


def scan() -> list[tuple[str, Board | None]]:
    return [(p, probe(p)) for p in usb_ports()]


def find(role: str) -> list[Board]:
    """Every board whose firmware says it is `role` ('dut' or 'helper')."""
    return [b for _p, b in scan() if b is not None and b.role.lower() == role]
