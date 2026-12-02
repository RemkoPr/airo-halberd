# Halberd board test

Production test for the Halberd board (nRF52840). You wire pins of the
board together in pairs (see Wiring); the script checks every pair and says which pin is at fault.
A second, known-good Halberd (the helper) is optional and adds RS-485 and serial-bus tests.

The test is made for one board variant at a time, `HALBERD_V3` by default. Every script has
`--variant NAME`; it picks the firmware (`*_NAME` in `platformio/platformio.ini`) and the settings
(`pc/test_config_NAME.toml`).

```
pc/                           Python scripts and settings
  halberd_test.py               the full test
  halberd_one.py                one test at a time, flashing, port list
  halberd_bootloader.py         first-time programming: bootloader + blinky over J-Link
  halberd_link.py               USB serial link to the boards
  test_config_HALBERD_V3.toml   pins, pairs and options for HALBERD_V3
platformio/                   firmware (PlatformIO): dut, helper and blinky images per variant
                              (the variant itself comes from the airo-nrf52840-boards repo)
```

Setup: `pip install -r pc/requirements.txt` and `pip install platformio`. `bleak` is only needed
for the Bluetooth test; without it that test is skipped.

### First-time programming (bootloader)

A bare board needs the Arduino bootloader once, over a J-Link (10-pin header next to the module).
`pc/halberd_bootloader.py` does what the airo-halberd README describes: it builds blinky, merges it
with the bootloader from the boards repo (the same `.with_bootloader.hex` the Arduino IDE makes) and
flashes it. Afterwards the board is a USB serial port and the test scripts flash it over USB.

```
python3 halberd_bootloader.py                  # build, merge and flash with JLinkExe
python3 halberd_bootloader.py --build-only     # only write pc/build/blinky_<variant>.with_bootloader.hex
python3 halberd_bootloader.py --hex FILE       # flash an existing .hex
python3 halberd_bootloader.py --list           # show the J-Link probes
python3 halberd_bootloader.py --tool openocd   # OpenOCD (from PlatformIO) instead of JLinkExe
```

Other flags: `--serial N` (pick a probe), `--erase` (erase the whole chip first), `--boards-dir`,
`--variant`, `--no-wait`. It needs the SEGGER J-Link software (`JLinkExe`) and `pip install intelhex`.
Afterwards it waits for the USB serial port; the green LED should blink.

### Board variant

The pin map, mbed libraries and build flags of the board are not stored in this project. They come
from the `variants/<NAME>/` folder of the
[airo-nrf52840-boards](https://github.com/RemkoPr/airo-nrf52840-boards) repo
(`platformio/scripts/boards_repo.py` fetches it at build time):

- By default the online repo is cloned once (only `src/variants`) into `platformio/.boards-cache/`.
  `HALBERD_BOARDS_UPDATE=1` pulls it before a build. A cache that lacks the variant is pulled
  automatically. `HALBERD_BOARDS_URL` and `HALBERD_BOARDS_REF` pick another remote or branch.
- To use a local checkout instead, set `HALBERD_BOARDS_DIR=/path/to/airo-nrf52840-boards`, or pass
  `--boards-dir /path/to/airo-nrf52840-boards` to `halberd_test.py` or `halberd_one.py`.

## Wiring (HALBERD_V3)

**Always:** connect the USB cable and wire these pins together. The pairs are listed in
`pc/test_config_HALBERD_V3.toml` and can be changed there.

| Wire between | Connector pins | Test |
|---|---|---|
| A0 - A3 | J8.1 - J8.2 | pin to pin |
| A1 - A4 | J8.6 - J8.7 | pin to pin |
| A2 - A5 | J8.11 - J8.12 | pin to pin |
| A6 - A7 | J8.3 - J8.8 | pin to pin |
| D7 - D10 | J8.13 - J8.14 | pin to pin |
| D8 - D9 | J8.4 - J8.9 | pin to pin |
| D11 - D12 | J8.5 - J8.10 | pin to pin |
| D13 - D14 | J8.15 - J4.2 | pin to pin |
| D15 - D16 | J4.1 - J3.2 | pin to pin |
| D5 - D6 | J7.2 - J7.1 | pin to pin |
| D0 - D1 | J15.1 - J15.2 | PWM |
| D2 - D3 | J15.3 - J15.4 | PWM |
| D4 (J7.3) | nothing to wire | serial loopback |

**With a helper** (a good Halberd with the helper firmware, also on USB), also wire these between
the two boards:

| Board under test | Helper | Test |
|---|---|---|
| J10.8 (RS485+) | J10.8 | RS-485 |
| J10.7 (RS485-) | J10.7 | RS-485 |
| J10.9 (RS485 GND) | J10.9 | RS-485 |
| J7.3 (D4) | J7.3 (D4) | serial bus |
| J6.2 (GND) | J6.2 (GND) | serial bus |

## The full test: `halberd_test.py`

```
cd pc
python3 halberd_test.py                # one board
python3 halberd_test.py --helper       # helper board also connected
python3 halberd_test.py --list         # show what will be tested
python3 halberd_test.py --variant HALBERD_V3   # the default
```

Each run flashes the test firmware into the board first (the connected board that is not the
helper) and a blinky program at the end, so you only swap boards. Helper firmware can be flashed manually or by using `halberd_one.py` (see below). Tests:

| Test | What it checks |
|---|---|
| Board | board answers over USB, 3.3 V supply is 2.9 - 3.7 V |
| RGB LED | red, green, blue each stay on until you answer yes or no |
| Pin to pin | each pair in the config: both pins go high and low and the partner follows, both ways |
| PWM pairs | a 50 Hz, 1.5 ms pulse from one pin is seen on the other, both ways |
| D4 serial loopback | D4 idles high, the board can pull it low, bytes at 115200 come back |
| Bluetooth | the board advertises and the PC radio hears it |
| RS-485 (helper) | frames both ways at 115200, and with the 120 ohm terminator switched on |
| Serial bus (helper) | bytes D4 to D4, both ways |
| PWM servo, serial servo, 24 V | optional, see below |

Output is one line per test:

```
Pin to pin (wired pairs)
  PASS  A0 <-> A3 (J8.1 - J8.2)
  FAIL  A1 <-> A4 (J8.6 - J8.7)  -  A1 (J8.6) and A4 (J8.7) are shorted to D8/D9 (J8.4/J8.9) ...
```

On a failure it asks: Enter = test again, `s` = skip, `q` = stop. At the end it prints a summary
and writes `pc/reports/report-<board>-<time>.md` and a `.log` with every command and reply.

**How the pin test finds the pin.** For each pin it reads all pins with pull-up and pull-down, then
while that pin drives high and while it drives low. So it can tell: `held low` (short to GND),
`held high` (short to a supply), `does not read what it drives` (driver fault), `shorted to D8/D9`
(another pair's pins follow), `not connected` (both pins work alone, but do not follow each other,
check the wire) and `high/low level does not arrive`. A pair is wired together, so a stuck pin
shows on both; the message then says either pad.

### Optional tests

These need extra hardware, so they are off by default. In the full test they run after the other
tests and are turned on in the settings file; with `halberd_one.py` you start them directly (see
below). All of them ask you to connect the hardware first, so they cannot run with `--yes`.

**PWM servo** (RC servo on D0 - D3). For each pin in `[servo_pwm].pins` the script asks you to
connect the servo signal wire to that pin (D0 = J15.1, D1 = J15.2, D2 = J15.3, D3 = J15.4), plus
the servo ground and its own power supply, and press Enter. It then sends 50 Hz pulses of
1.0 ms, 2.0 ms, 1.0 ms and 1.5 ms, and asks "Did the servo move back and forth?". Answer `n` and
the pin fails. Repeat for each pin, one servo at a time. This checks that the pin outputs a pulse
the servo can use.
  Turn on: `[servo_pwm] enabled = true`. Single pin: `halberd_one.py --servo-pwm D2`.

**Serial servo** (Feetech-type servo on the D4 bus). The script asks you to connect the servo data
wire to D4 (J7.3), plus ground and the servo's own power supply, and press Enter. It then asks for
the baud rate and the servo ID (Enter takes the defaults from the settings file) and sends a PING.
If the servo answers, it passes and shows the model number. It then turns the servo about 25 degrees and back, and checks the position the servo reports
(STS/SMS servos such as the STS3215; set `move = false` in `[servo_bus]` for other types). Without an answer it says to check
power, wiring, baud rate and ID. If the board does not even hear its own bytes on D4 it reports a
board fault instead. With `ask_settings = false` the baud rate and ID are not asked, but the
script still asks you to connect the servo.
  Turn on: `[servo_bus] enabled = true`. Settings: `baud`, `id`, `ask_settings`.
  Single test: `halberd_one.py --servo-bus`.

**24 V**. The script asks you to switch the 24 V supply on and checks that the board still answers
and its 3.3 V rail is in range.
  Turn on: `[bench] test_24v = true` or `--test-24v`.

### Settings: `pc/test_config_<variant>.toml`

| Section | What it sets |
|---|---|
| `[bench]` | `helper`, `flash`, `test_24v`, `unattended` |
| `[tests]` | switch single tests on or off |
| `[[pair]]`, `[[pwm_pair]]` | the pin pairs and their connector pins |
| `[serial_bus]` | the D4 pin and connector |
| `[servo_pwm]`, `[servo_bus]` | the optional servo tests (above) |

Command line options override `[bench]`: `--helper` / `--no-helper`, `--test-24v`, `--yes` (no
questions; LED and servo tests are skipped), `--no-flash`, `--port`, `--helper-port`, `--sn`,
`--variant`, `--config`.

## One test at a time: `halberd_one.py`

Runs a single test on its own and prints the result. Exit code: 0 passed, 1 failed, 2 could not run.

```
python3 halberd_one.py --list              # every USB port and what answers hello (DUT / HELPER)
python3 halberd_one.py --pair A1 A4        # the wire between two pins
python3 halberd_one.py --pwm D0 D1         # PWM between two pins, both ways
python3 halberd_one.py --d4                # serial loopback on D4
python3 halberd_one.py --rs485             # needs the helper (--helper-port if not found)
python3 halberd_one.py --serial-bus        # D4 to D4 between the boards
python3 halberd_one.py --servo-pwm D2      # RC servo on D2
python3 halberd_one.py --servo-bus         # serial servo on D4
python3 halberd_one.py --hold-pwm D0 1500  # steady 50 Hz, 1500 us pulse on D0 until Enter (scope)
python3 halberd_one.py --hold-pin D6 1     # hold D6 high until Enter (0 = low, in / pu / pd = input)
python3 halberd_one.py --rs485-term on   # switch the 120 ohm RS-485 terminator on (stays on until `off`)
python3 halberd_one.py --test pins         # a whole group of the full test
python3 halberd_one.py --flash dut         # only flash: dut, helper or blinky
python3 halberd_one.py --flash dut --pair A1 A4    # flash, then test
```

Other flags: `--leds`, `--ble`, `--board`, `--24v`, and `--test NAME` with
`board leds pins pwm d4 ble rs485 serial_bus servo_pwm servo_bus 24v`. `--variant NAME` selects
the board variant (default HALBERD_V3). Use `--port` when more than one board is connected.
Flashing by hand: `cd platformio; pio run -e dut_HALBERD_V3 -t upload --upload-port <port>`
(add `HALBERD_BOARDS_DIR=<path>` in front to build from a local boards repo).

## Adding a variant

Add the variant to the boards repo first. Then copy the three `*_HALBERD_V3` environments in
`platformio/platformio.ini` under the new name (and change the `HAL_PINS_HEADER` define), add
`platformio/src/pins/<NAME>.h` and `pc/test_config_<NAME>.toml`. Then run the scripts with
`--variant <NAME>`.

Pin names are not typed into the firmware or the scripts. The settings file uses the names from
the variant, in the list `HAL_PIN_TABLE` of `platformio/src/pins/<NAME>.h`: each row is a pin
symbol (its name and number come from the variant's `pins_arduino.h`) and up to two alternative
names. If you rename or renumber a
pin, change it there and the firmware follows. The build stops if a pin is missing from the list
or `NUM_DIGITAL_PINS` does not match `variant.cpp`. The scripts also use the alternative name
`SBUS` for the servo bus transmit pin, so keep it in the list.

## Notes

- RS-485 is tested at 115200 only. The terminator test shows that the relay switches and the link
  stays clean; the resistor value cannot be measured by the board.
- Not tested: analogue voltage levels (analogue pins are used as plain digital pins), Von, 24 V
  output, J10 signals other than RS-485, I2C / SPI traffic.
