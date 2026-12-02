# Halberd Ring v2 — Firmware Pin Reference

MCU: **u-blox NINA-B301-00B** (Nordic nRF52840, BLE only — no Wi-Fi).
This file is the authoritative pin/function map for firmware work and supersedes
`halberd_v2_pin_mapping.ods`, which is out of date (see [Errata](#errata-vs-the-ods)).

Derivation: schematic netlist + live PCB read; both agree. Connectivity is authoritative,
the nRF port names are best-effort (see note under the port-name column).

---

## Electrical rules that apply to every pin

| | |
|---|---|
| Logic level (all GPIO) | **3.3 V**, `3V3` rail. Not 5 V tolerant — with one exception below. |
| The one exception | `D0`–`D3` appear as `S0`–`S3` on `J15` **at 5 V** (level-shifted by `U3`/`U4`). Never touch those 5 V nets directly. |
| Analogue inputs `A0`–`A7` | 0–3.3 V only. No on-board divider, mux, PGA, buffer or excitation. A tool that outputs anything above 3.3 V must be divided down *externally*. |
| `J8` header | **3.3 V only** in both directions. Verify the connected tool is 3.3 V before plugging in. |
| Analogue scaling | 12-bit nRF52840 SAADC, internal reference only — the module exposes no `AREF` pin on this board. Absolute input range is limited by VDD (3.3 V); effective accuracy is well below 12 bits, so calibrate against a known reference rather than trusting raw codes. |
| Power rails visible to firmware | `5V` = input buck **or** USB VBUS (diode-OR'd, never isolated). `3V3` = MCU + all logic, 600 mA budget. USB VBUS also reaches a pin (below). |
| 24 V rails | **Not under firmware control at all.** `24Vin` is plain input power. `24Vout` is switched by a load switch whose control comes from the `Von` pin on `J10.5` (through `R10`) — i.e. from the *mating connector*, never from the MCU. There is no GPIO, I²C or PWM path to it. |
| RF / antenna | `J2` µCoax only, 50 Ω matched (0.35 mm trace). No on-board PCB antenna. Nothing to configure in firmware. |
| Clocks | The board has **no crystal at all** (not even 32.768 kHz) and the module exposes no `XI`/`XO` pins — the NINA-B301 carries its own reference internally. So **LFXO cannot be used**: any low-power 32 kHz timebase must come from the nRF internal RC (RCLF), with its accuracy limits. |
| LEDs | Only the RGB is firmware-controllable. `LED1` is wired 3V3 → `R14` 560 Ω → GND: it is a power-good indicator, always on when 3V3 is up, not a status LED. |
| Not fitted | battery, charger, fuel gauge, external RTC or external temperature sensor. The board is mains/tool-powered only — but the nRF52840 *on-chip* temperature sensor is available. |

---

## Pin map — NINA-B301-00B

> **About the `nRF52840 port` column.** The schematic stores no port data, so these come from the
> legacy ODS. The ODS is demonstrably unreliable (it has the D5/D6 labels transposed, see
> [Errata](#errata-vs-the-ods)), so **treat the port names as *unverified* — cross-check them against
> your devicetree/board definition or a `gpio_get_status` sweep before trusting them.** The `Net`
> and `Connector` columns are verified three independent ways and are authoritative.
> Ten GPIO-class pins have no port entry in the ODS at all (shown as `—`): 1, 42, 45, 46, 47, 48,
> 49, 50, 51, 52 — all of the QSPI-block and trace/function pins, i.e. the LEDs, both RS-485 control
> lines, both I²C enables and the servo enable. Those are exactly the pins you most need mapped, so
> resolve them from the module datasheet before writing board definitions.

| Pin | Net | Function | Connector | Port¹ | Can be used as | Notes |
|---|---|---|---|---|---|---|
| 1 | `/Logic/D_LEDB` | Blue LED | — | — | Out / PWM | **active-HIGH** — write 1 to turn on. No gate pull-down exists, so it floats at reset (see caveats) |
| 2 | `SDA2/D6` | I²C bus 2 data | `J7.1` | P0.14 | I²C SDA / GPIO | pull-up controlled by `EN_I2C2`; **ODS wrongly labels this `D5`** |
| 3 | `SCL2/D5` | I²C bus 2 clock | `J7.2` | P0.15 | I²C SCL / GPIO | pull-up controlled by `EN_I2C2`; **ODS wrongly labels this `D6`** |
| 4 | *(free)* | **Spare GPIO** | — | — | Any / ADC | unused |
| 8 | *(free)* | **Spare GPIO** | — | — | Any (also SWO) | unused — needs a debug probe to coexist |
| 29 | *(free)* | **Spare GPIO** | — | — | Any (also NFC2) | unused |
| 35 | *(free)* | **Spare GPIO** | — | — | Any | unused |
| 36 | *(free)* | **Spare GPIO** | — | — | Any | unused |
| 5 | `/Logic/D3` | Servo/head line 3 | `J15.4` (`S3`) | P0.24 | Out / PWM / UART | 3.3 V side of level shifter `U4` |
| 7 | `/Logic/D1` | Servo/head line 1 | `J15.2` (`S1`) | P0.25 | Out / PWM / UART | 3.3 V side of `U3` |
| 16 | `A7` | Analogue in 7 | `J8.8` | P0.03 | ADC | 0–3.3 V |
| 17 | `A6` | Analogue in 6 | `J8.3` | P0.28 | ADC | 0–3.3 V |
| 18 | `A5` | Analogue in 5 | `J8.12` | P0.02 | ADC | 0–3.3 V |
| 20 | `A4` | Analogue in 4 | `J8.7` | P0.31 | ADC | 0–3.3 V |
| 21 | `D8` | Digital tool I/O 8 | `J8.4` | P1.12 | In / Out | 3.3 V |
| 22 | `D7` | Digital tool I/O 7 | `J8.13` | P1.13 | In / Out | 3.3 V |
| 23 | `A3` | Analogue in 3 | `J8.2` | P0.29 | ADC | 0–3.3 V |
| 24 | `A2` | Analogue in 2 | `J8.11` | P0.30 | ADC | 0–3.3 V |
| 25 | `A1` | Analogue in 1 | `J8.6` | P0.04 | ADC | 0–3.3 V |
| 27 | `A0` | Analogue in 0 | `J8.1` | P0.05 | ADC | 0–3.3 V |
| 28 | `/Logic/D2` | Servo/head line 2 | `J15.3` (`S2`) | P0.09 | Out / PWM / UART | 3.3 V side of `U4`; also NFC1 |
| 31 | `/Logic/VBUS_filtered` | **USB VBUS present** | via `J1` | — | Input only (digital or comparator) | HIGH = USB host connected. Reads the *filtered* VBUS; the chip's own USB peripheral state is independent of this |
| 32 | `SCK/D14` | SPI clock | `J4.2` | P0.11 | SPI SCLK | shared pads with I²C1 |
| 33 | `SCL1/MOSI/D15` | I²C bus 1 clock | `J4.1` | P1.09 | **I²C SCL or SPI MOSI** ⚠ | pull-up gated by `EN_I2C1` |
| 34 | `SDA1/MISO/D16` | I²C bus 1 data | `J3.2` | P1.08 | **I²C SDA or SPI MISO** ⚠ | pull-up gated by `EN_I2C1` |
| 37 | `D11` | Digital tool I/O 11 | `J8.5` | P1.03 | In / Out | 3.3 V |
| 38 | `D10` | Digital tool I/O 10 | `J8.14` | P1.10 | In / Out | 3.3 V |
| 39 | `D9` | Digital tool I/O 9 | `J8.9` | P1.11 | In / Out | 3.3 V |
| 40 | `D12` | Digital tool I/O 12 | `J8.10` | P1.15 | In / Out | 3.3 V |
| 41 | `D13` | Digital tool I/O 13 | `J8.15` | P1.14 | In / Out | 3.3 V |
| 42 | `/Logic/EN_I2C2` | **I²C bus 2 pull-up switch (de-bias)** | — | — | push-pull out | HIGH = `R7`/`R8` tied to 3V3; LOW = pull-ups disconnected, bus floats. Undriven at reset — see caveat 3 |
| 43 | `/Logic/D0` | Servo/head line 0 | `J15.1` (`S0`) | P0.06 | Out / PWM / UART | 3.3 V side of `U3` |
| 44 | `D4` | Expansion line / open-drain | `J7.3` | P0.27 | **open-drain in/out only** | ⚠ sunk to GND by `Q9` whenever `SERVO_BUS_TX` is LOW — see caveat 6 |
| 45 | `/Logic/EN_I2C1` | **I²C bus 1 pull-up switch (de-bias)** | — | — | push-pull out | HIGH = `R3`/`R5` tied to 3V3; LOW = pull-ups disconnected, bus floats. Undriven at reset — see caveat 3 |
| 46 | `/Logic/SERVO_BUS_TX` | **Active-LOW sink driver for `D4`** (`Q8`→`Q9`) | affects `J7.3` | — | push-pull out | **idle = HIGH** (`R23` pull-up). Drive LOW to sink `D4`; never fight `D4` HIGH at the same time |
| 47 | `/Logic/RS485_UART_RX` | RS-485 RX | `J10/J11/J12` | — | UART RX ← `U5 RO` | |
| 48 | `/Logic/RS485_UART_TX` | RS-485 TX | `J10/J11/J12` | — | UART TX → `U5 DI` | |
| 49 | `/Logic/RS485_DE` | RS-485 direction | — | — | Push-pull out | `R24` 10 k ⇒ **LOW at boot = receive mode**. HIGH = transmit |
| 50 | `/Logic/D_LEDG` | Green LED | — | — | Out / PWM | **active-HIGH**; floats at reset |
| 51 | `/Logic/D_LEDR` | Red LED | — | — | Out / PWM | **active-HIGH**; floats at reset |
| 52 | `/Logic/RS485_TERM_CTRL` | RS-485 termination | — | — | Push-pull out | HIGH = 120 Ω `R25` switched in (SSR `U6`). **Draws continuous LED current — do not leave on in sleep** |

¹ Port names are transcribed from the legacy ODS and could **not** be verified against the
> schematic — the schematic stores no port data, so they are absent for pins 37–39 and 45–52.
> Treat them as a starting point and confirm each one in your board definition / devicetree.

### Not listed here, on purpose

`13 ANT`, `11/15 SWD`, `19 ~RESET`, `54/55 USB_D±`, power and GND pins are not firmware-visible;
they are collected in [Appendix — bootloader / bring-up only](#appendix--bootloader--bring-up-only).

---

## Connectors, from firmware's point of view

### `J8` — 15-pin tool header *(the main I/O surface)*

| Pin | Net | | Pin | Net | | Pin | Net |
|---|---|---|---|---|---|---|---|
| 1 | `A0` | | 6 | `A1` | | 11 | `A2` |
| 2 | `A3` | | 7 | `A4` | | 12 | `A5` |
| 3 | `A6` | | 8 | `A7` | | 13 | `D7` |
| 4 | `D8` | | 9 | `D9` | | 14 | `D10` |
| 5 | `D11` | | 10 | `D12` | | 15 | `D13` |

8 analogue + 7 digital, all 3.3 V. No power or ground on this header.

### `J7` — I²C bus 2 + one spare line

| Pin | Net | Notes |
|---|---|---|
| 1 | `SDA2/D6` | 3.3 V, pull-ups only if `EN_I2C2` = HIGH |
| 2 | `SCL2/D5` | 3.3 V, same |
| 3 | `D4` | open-drain, 4 k7 pulled up to 3V3; **contested with the servo driver — see pin 44** |

### `J3` / `J4` / `J6` — SPI **or** I²C bus 1

| Pin | Net | | Pin | Net |
|---|---|---|---|---|
| `J4.1` | `SCL1/MOSI/D15` | | `J3.1` | `GND` |
| `J4.2` | `SCK/D14` | | `J3.2` | `SDA1/MISO/D16` |
| `J6.1` | `3V3` | | `J6.2` | `GND` |

These three lines can be **SPI or I²C** depending on what tool is attached — the netlist gives no
hint which is intended, so firmware must decide. ⚠ The net names pair I²C-SCL with SPI-MOSI and
I²C-SDA with SPI-MISO; the S3/any-MCU pin matrix makes either assignment free, so **confirm
MOSI/MISO orientation with the tool protocol before you rely on it.**

### `J15` — servo / head connector (5 V domain)

| Pin | Name | Signal | Notes |
|---|---|---|---|
| 1 | S0 | `D0` shifted to 5 V | |
| 2 | S1 | `D1` shifted to 5 V | |
| 3 | S2 | `D2` shifted to 5 V | |
| 4 | S3 | `D3` shifted to 5 V | |
| 5 | PWR | `5V` | present whenever 5 V is up — not switchable |
| 6 | GND | `GND` | |

`S0`–`S3` are 5 V levels, sourced from `D0`–`D3` through always-enabled TXB0102 shifters.
Direction is auto-sensed by the shifter — firmware sees plain 3.3 V GPIO on its own side.
`SERVO_BUS_TX` sinks `D4` through `Q9` and is **active-LOW** (idle HIGH) — leave it HIGH.

### `J10` / `J11` / `J12` — RS-485 and 24 V

| Signal | Pins | Firmware relevance |
|---|---|---|
| `RS485+` / `RS485-` | J10.8/7, J11.9-10/5-6, J12.5/3 | the bus; use `RS485_TX/RX` + `RS485_DE` + `RS485_TERM_CTRL` |
| `RS485G` | J10.9, J11.7/8, J12.4 | signal ground, tied to GND through a 0 Ω link |
| `24Vin` | J11.3/4, J12.2 | input only, no firmware control |
| `24Vout` | J10.3/4 | switched 24 V — **not software-controlled** (see `Von`) |
| `Von` | J10.5 | external control/sense for the 24 V load switch (through `R10`) — **not** driven by the MCU |
| `3V3_out` | J10.10 | marked *no-connect* in the symbol — do **not** draw power from it |
| `CASE` | J10.6 | chassis |
| `24Vout` | J10.3, J10.4 | switched 24 V out; also on `TP7` |

---

## Behaviour you must code around

1. **RS-485 direction.** `RS485_DE` ties `DE` and `~RE` together, pulled LOW by `R24` — the chip is a
   receiver at power-up. Assert HIGH to send and de-assert **after the last stop bit has left the
   shift register**, or the trailing edge is clipped.
2. **RS-485 termination is a solid-state relay, not a logic pin.** `RS485_TERM_CTRL` drives the SSR
   LED through `R26` and draws continuous current. Toggle it explicitly; never leave it on across
   a sleep transition.
3. **`EN_I2C1` / `EN_I2C2` switch the I²C pull-ups in and out — they are de-bias controls, not power
   switches.** Traced through the RN2903 (whose `B1`/`B2` are control inputs, `E1`/`E2` sit on `3V3`
   and `C1`/`C2` feed the resistors): the switch is **in series with the pull-up's supply side**, so
   * **HIGH** = contact closed = the ~7 k32 pull-ups (`R3`/`R5` on bus 1, `R7`/`R8` on bus 2) are
     connected to 3V3 and the bus works normally.
   * **LOW** = contact open = **the pull-ups are disconnected** and the bus floats. It does not drive
     the bus low, and it does not remove power from a slave — devices are fed from `J6` independently.
   * One GPIO drives both halves of the package, so a bus's **SCL and SDA always de-bias together**.
   Firmware consequences:
   * **At reset these control nodes are undriven.** An nRF GPIO comes up as a high-Z input and nothing
     external biases `EN_I2Cx`, so the pull-up state is **undefined until your code drives it**.
     Drive the pin HIGH before touching I²C, and do not assume a controller reset restores it —
     a reset leaves the GPIOs floating again, which can look like a dead bus.
   * To recover a stuck slave, use the I²C peripheral's SDA-squeeze/bus-recovery routine; disabling
     the pull-up only floats the line, it does not clock it.
   * Single-supplied analog switches without a charge pump pass a rail poorly, so the switch's
     on-resistance adds to the 7 k32 and may slow the rise time. Verify the levels yourself —
     I could not obtain an RN2903 datasheet to confirm the pin roles or the switching polarity,
     which I inferred from the symbols (`B` being the control input is the only reading consistent
     with `E`=3V3 and `C`=resistor). Bench-confirmed before shipping.

4. **I²C1 and SPI share the same three pins** (`J3`/`J4`) and `J7` is a second complete I²C bus.
   Two independent buses with independent pull-up enables and independent bus-recovery control.
5. **The RGB LED is common-anode and active-HIGH — write 1 to turn a colour ON.**
   Verified chain: `3V3` → `D3` anode (pin 2) → cathode → `R2`/`R4`/`R6` → NMOS drain (pin 3), NMOS
   source (pin 2) → `GND`, gate (pin 1) = the MCU net. There is **no gate pull-down**, so all three
   gates float during reset/boot and the LED may glow or flicker until firmware drives the pins —
   configure them early and to a known level. Current limiting is on the cathode side, so LEDC PWM
   on all three is expected. No 5 V gating — these are live whenever 3V3 is up.
6. **`D4` is driven by two paths and must be treated as open-drain, never push-pull.**
   `R22` 4 k7 pulls it up to 3V3. The MCU (pin 44) can drive it, and separately `Q9` can sink it to
   GND whenever `SERVO_BUS_TX` (pin 46) is LOW. Verified chain:
   `SERVO_BUS_TX` LOW → `Q8` off → `Q9` gate pulled up by `R21` → `Q9` on → `D4` sunk to GND.
   `SERVO_BUS_TX` HIGH (its default, thanks to `R23`) → `Q8` on → `Q9` gate held low → `Q9` off →
   `D4` floats up.
   So: **do not configure `D4` as a push-pull output**, and do not drive `D4` HIGH while holding
   `SERVO_BUS_TX` LOW — that is a direct short through `Q9` (limited only by the FET). Pick one
   owner for `D4` at a time.
7. **Default states at reset.** `SERVO_BUS_TX` is pulled HIGH by `R23` ⇒ `D4` released. `RS485_DE` is
   pulled LOW by `R24` ⇒ receive mode. The three LED gates and `EN_I2C1`/`EN_I2C2` have **no** external
   bias — they float during reset and until your bootloader configures them, so an LED can glow and
   the I²C pull-ups are undefined. Drive all five to a known level as the first thing boot does.
8. **VBUS is observable but not switchable.** Pin 31 tells you a host is plugged in. Firmware cannot
   disconnect VBUS, cannot control the 5 V rails, and cannot control the 24 V output.
9. **The 3V3 rail is budgeted at 600 mA for everything**, including the BLE radio. It is fine for the
   current design — it becomes relevant if you add an I²C device on `J7` or drive external circuits.
10. **There are only 5 spare GPIOs** (pins 4, 8, 29, 35, 36) and no spare ADC channel. Design new
    features onto the I²C buses or the `J8` tool lines.
11. **No brown-out / power-good signal reaches the MCU**, and no battery charger, fuel gauge or
    real-time clock exists on this board. Timekeeping and power-state reporting must be done in
    software against VBUS and the 5 V presence, which firmware can only infer indirectly.
12. **Drive strength is assumed standard** — nothing in the schematic implies otherwise. If you add a load to
    `J8` or `J7`, verify the resulting levels on a scope rather than assuming headroom.
    add a load to `J8` or `J7`, check the resulting levels on a scope rather than assuming.

---

## Appendix — bootloader / bring-up only

Not needed by application firmware.

| Pin | Net | Use |
|---|---|---|
| 13 | `/Logic/ANT` | 50 Ω RF to `J2` µCoax. Nothing to program; don't move the trace |
| 11 / 15 | `SWC` / `SWD` | SWD debug → `J9.4` / `J9.2`, `TP4` / `TP3`. Probe access; unused at runtime |
| 19 | `NRESET` | active-LOW, internal pull-up, `SW1` shorts it to GND, `J9.10` / `TP5`. No external RC |
| 54 / 55 | `USB_DP` / `USB_DM` | nRF native USB → `J1` (via `D1` ESD). DFU/bootloader live here. USB is full-speed device only — no host mode |
| 6,12,14,26,30,53 + EGP | `GND` | ground |
| 9 / 10 | `3V3` | `VCC` and `VCC_IO`, both on the same 3V3 rail (as the module requires) |
| `J9` | — | `1 3V3 · 2 SWD · 3,5 GND · 4 SWC · 6–9 unconnected · 10 NRESET` |

---

## Errata vs. the ODS

| Item | ODS | Correct |
|---|---|---|
| Pins 2 / 3 | "SDA2/D5", "SCL2/D6" | **`SDA2/D6`** (pin 2), **`SCL2/D5`** (pin 3) — transposed |
| LED, I²C-enable, RS-485, servo-bus, SWD, VBUS, USB rows | absent | all present on the board |
| `D0`–`D3` | named `D0`–`D3` | appear as `S0`–`S3` on `J15` (5 V side) |
| nRF52840 port names | missing for pins 1, 42, 45–52, 54–55 | still missing — the schematic carries no port data |
| Everything else | | trust this file for pin→net connectivity |

---

*Derived read-only: `kicad-cli` netlist export, direct `.kicad_sch` parsing, and a live IPC read of
the open board. The KiCad project was never saved, modified, or closed. Hardware/TC details are in
the schematic; the ESP32-S3 replacement study is in
[ESP32-S3-WROOM-1U-N8R8_MAPPING.md](./ESP32-S3-WROOM-1U-N8R8_MAPPING.md).*
