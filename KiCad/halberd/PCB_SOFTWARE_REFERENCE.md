# Halberd Ring — Firmware Pin Reference (v3 board)

This file can be used as a basis for software development by developers an AI agents. It gives basic hardware knowledge needed to develop software on this board.

MCU: **u-blox NINA-B301-00B** (Nordic nRF52840, BLE only — no Wi-Fi).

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


| Pin | Net | Function | Connector | Port¹ | Can be used as | Notes |
|---|---|---|---|---|---|---|
| 1 | `/Logic/D_LEDB` | Blue LED | — | P0.13 | Out / PWM | **active-HIGH** — write 1 to turn on. No gate pull-down exists, so it floats at reset (see caveats). ⚠ **Same pad as SWO/TRACE_D0** — keep `TRACECONFIG`=0 or the blue LED and trace output fight |
| 2 | `SDA2/D6` | I²C bus 2 data | `J7.1` | P0.14 | I²C SDA / GPIO | pull-up controlled by `EN_I2C2`; Arduino name **`D6`** |
| 3 | `SCL2/D5` | I²C bus 2 clock | `J7.2` | P0.15 | I²C SCL / GPIO | pull-up controlled by `EN_I2C2`; Arduino name **`D5`** |
| 4 | *(free)* | **Spare GPIO** | — | P0.16 | Any (no ADC) | unused. **Not ADC-capable** — SAADC inputs are only P0.02–05 and P0.28–31 |
| 8 | *(free)* | **Spare GPIO** | — | P1.00 | Any (SWO/TRACE_D0) | unused — the other SWO candidate; needs a debug probe to coexist |
| 29 | *(free)* | **Spare GPIO** | — | P0.10 | Any (also NFC2) | unused — NFC2 on this pad, **keep NFC disabled** |
| 35 | *(free)* | **Spare GPIO** | — | P1.01 | Any | unused |
| 36 | *(free)* | **Spare GPIO** | — | P1.02 | Any | unused |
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
| 31 | `/Logic/VBUS_filtered` | **USB VBUS sense (dedicated pad)** | via `J1` | — (none) | **not a GPIO** | Module pad 31 is the nRF52840 **dedicated VBUS** pin (diode-OR'd from `J1`) — it has **no port pin**, so `digitalRead()` cannot see it. Infer USB presence from the USB stack (`SerialUSB` state), never from a GPIO |
| 32 | `SCK/D14` | SPI clock | `J4.2` | P0.11 | SPI SCLK | shared pads with I²C1 |
| 33 | `SCL1/MOSI/D15` | I²C bus 1 clock | `J4.1` | P1.09 | **I²C SCL or SPI MOSI** ⚠ | pull-up gated by `EN_I2C1` |
| 34 | `SDA1/MISO/D16` | I²C bus 1 data | `J3.2` | P1.08 | **I²C SDA or SPI MISO** ⚠ | pull-up gated by `EN_I2C1` |
| 37 | `D11` | Digital tool I/O 11 | `J8.5` | P1.03 | In / Out | 3.3 V |
| 38 | `D10` | Digital tool I/O 10 | `J8.14` | P1.10 | In / Out | 3.3 V |
| 39 | `D9` | Digital tool I/O 9 | `J8.9` | P1.11 | In / Out | 3.3 V |
| 40 | `D12` | Digital tool I/O 12 | `J8.10` | P1.15 | In / Out | 3.3 V |
| 41 | `D13` | Digital tool I/O 13 | `J8.15` | P1.14 | In / Out | 3.3 V |
| 42 | `/Logic/EN_I2C2` | **I²C bus 2 pull-up switch (de-bias)** | — | P0.26 | push-pull out | HIGH = `R7`/`R8` tied to 3V3; LOW = pull-ups disconnected, bus floats. Undriven at reset — see caveat 3 |
| 43 | `/Logic/D0` | Servo/head line 0 | `J15.1` (`S0`) | P0.06 | Out / PWM / UART | 3.3 V side of `U3` |
| 44 | `D4` | Expansion line / open-drain | `J7.3` | P0.27 | **open-drain in/out only** | the servo-bus line itself — board definition aliases it **`SERVO_BUS_RX`**. ⚠ sunk to GND by `Q9` whenever `SERVO_BUS_TX` is LOW — see caveat 6 |
| 45 | `/Logic/EN_I2C1` | **I²C bus 1 pull-up switch (de-bias)** | — | P0.07 | push-pull out | HIGH = `R3`/`R5` tied to 3V3; LOW = pull-ups disconnected, bus floats. Undriven at reset — see caveat 3 |
| 46 | `/Logic/SERVO_BUS_TX` | **Active-LOW sink driver for `D4`** (`Q8`→`Q9`) | affects `J7.3` | P0.12 | push-pull out | **idle = HIGH** (`R23` pull-up). Drive LOW to sink `D4`; never fight `D4` HIGH at the same time |
| 47 | `/Logic/RS485_UART_RX` | RS-485 RX | `J10/J11/J12` | P0.23 | UART RX ← `U5 RO` | from `U5` RO. Arduino alias `RS485_RX` (31) |
| 48 | `/Logic/RS485_UART_TX` | RS-485 TX | `J10/J11/J12` | P0.21 | UART TX → `U5 DI` | to `U5` DI. Arduino alias `RS485_TX` (30) |
| 49 | `/Logic/RS485_DE` | RS-485 direction | — | P0.22 | Push-pull out | `R24` 10 k ⇒ **LOW at boot = receive mode**. HIGH = transmit |
| 50 | `/Logic/D_LEDG` | Green LED | — | P0.20 | Out / PWM | **active-HIGH**; floats at reset |
| 51 | `/Logic/D_LEDR` | Red LED | — | P0.17 | Out / PWM | **active-HIGH**; floats at reset |
| 52 | `/Logic/RS485_TERM_CTRL` | RS-485 termination | — | P0.19 | Push-pull out | HIGH = 120 Ω `R25` switched in through SSR `U6` (LED side via `R26` 390 Ω). **Draws continuous LED current — never leave on across sleep.** Arduino alias `RS485_TERM` (33) |

> ¹ Port names come from the HALBERD_V3 board definition — the schematic itself stores no port data.
> As always, confirm with a `gpio_get_status` sweep or your devicetree before shipping.

### HALBERD_V3 Arduino pin numbers

Same pins, indexed the way the `HALBERD_V3` board definition exposes them. Use these with
`digitalRead` / `analogWrite` / `Serial`; the previous table is the physical one.

| Arduino | Name | Port | Module pad | Notes |
|---|---|---|---|---|
| 0–3 | `D0`–`D3` | P0.06 / P0.25 / P0.09 / P0.24 | 43, 7, 28, 5 | servo/head lines, 3.3 V side (`S0`–`S3` on `J15`) |
| 4 | `D4` | P0.27 | 44 | `J7.3` — aliased **`SERVO_BUS_RX`**, the half-duplex servo-bus line — open-drain only, see caveat 6 |
| 5 | `D5` | P0.15 | 3 | `SCL2` on `J7.2` |
| 6 | `D6` | P0.14 | 2 | `SDA2` on `J7.1` |
| 7–9 | `D7`–`D9` | P1.13 / P1.12 / P1.11 | 22, 21, 23 | tool I/O `J8` |
| 10–13 | `D10`–`D13` | P1.10 / P1.03 / P1.15 / P1.14 | 38, 37, 40, 41 | tool I/O `J8` |
| 14–16 | `D14`–`D16` | P0.11 / P1.09 / P1.08 | 32, 33, 34 | SPI `SCK`/`MOSI`/`MISO` = gated I²C1 |
| 17–24 | `A0`–`A7` | P0.05 P0.04 P0.30 P0.29 P0.31 P0.02 P0.28 P0.03 | 27, 25, 24, 23, 20, 18, 17, 16 | SAADC only; AIN map P0.02–05 + P0.28–31 |
| 25 | `LED_R` | P0.17 | 51 | active-HIGH |
| 26 | `LED_G` | P0.20 | 50 | active-HIGH |
| 27 | `LED_B` | P0.13 | 1 | active-HIGH ⚠ pad shared with SWO/TRACE |
| 28 | `EN_I2C1` | **P0.07** | 45 | pull-up de-bias, `J3`/`J4` bus |
| 29 | `EN_I2C2` | **P0.26** | 42 | pull-up de-bias, `J7` bus |
| 30 | `RS485_TX` | **P0.21** | 48 | → `U5` DI |
| 31 | `RS485_RX` | **P0.23** | 47 | ← `U5` RO |
| 32 | `RS485_DE` | **P0.22** | 49 | HIGH = transmit; `R24` holds it LOW (receive) at boot |
| 33 | `RS485_TERM` | **P0.19** | 52 | HIGH = 120 Ω in via SSR `U6`; continuous LED current |
| 34 | `SERVO_BUS_TX` | **P0.12** | 46 | active-LOW sink for `D4`, idle HIGH via `R23` |

⚠ `Arduino 31` (`RS485_RX`) is **not** module pad 31 (the VBUS sense pin) — the two numbering
systems are independent and that pair is the easiest trap on this board.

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
6. **`D4` (= `SERVO_BUS_RX`) is driven by two paths and must be treated as open-drain, never push-pull.**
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
8. **USB presence is *not* a GPIO.** Module pad 31 is the nRF52840 dedicated VBUS pin; the filtered
    VBUS from `D1`/`J1` feeds it directly and it has **no port pin**, so `digitalRead()` cannot see it.
    Detect a host through the USB stack (`SerialUSB` state / DTR). Firmware cannot disconnect VBUS,
    cannot control the 5 V rails and cannot control the 24 V output — and since `5V` also comes from
    USB, 5 V presence alone does not prove a host is connected.
9. **The 3V3 rail is budgeted at 600 mA for everything**, including the BLE radio. It is fine for
   the current design — it becomes relevant if you add an I²C device on `J7` or drive external circuits.
10. **There are only 5 spare GPIOs** (pins 4, 8, 29, 35, 36) and no spare ADC channel. Design new
    features onto the I²C buses or the `J8` tool lines.
11. **No brown-out / power-good signal reaches the MCU**, and no battery charger, fuel gauge or
    real-time clock exists on this board. Timekeeping and power-state reporting must be done in
    software against VBUS and the 5 V presence, which firmware can only infer indirectly.
12. **Drive strength is assumed standard** — nothing in the schematic implies otherwise. If you add a load to
    `J8` or `J7`, verify the resulting levels on a scope rather than assuming headroom.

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
