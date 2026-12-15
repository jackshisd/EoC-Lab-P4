# EoC-Lab-P4 — Project Babel

Carrier board for the **Waveshare ESP32-P4-WIFI6** module: battery-powered audio and sensor
platform with stereo MEMS mics, a contact-mic codec input, IMU, temperature sensor, RTC and a
small OLED.

Designed in **KiCad 10**. Revision A (silkscreen "PROJECT BABEL rev A", 2026-11).

## Board at a glance

| | |
|---|---|
| Size | 71 × 71 mm, 4 M2 mounting holes |
| Stackup | 4 layers, 1.6 mm, HASL lead-free: F.Cu / GND plane / +3V3 plane / B.Cu |
| Power in | Carrier USB-C (J6) or the module's USB-C (diode-OR, D6/D7), or 1-cell LiPo; TP4056 charger (~250 mA), PTC fuse, power switch |
| 3.3 V rail | TPS63802 buck-boost, runs the module and all peripherals |
| Audio | 2× I2S MEMS mic breakouts (stereo, J2 left / J3 right), contact-mic codec header (J5) |
| Sensors | BMI270 IMU (0x68), TMP112 temperature (0x48, **not placed in rev A**), RV-3028-C7 RTC with CR1220 backup (0x52) |
| Display | 0.91" SSD1306 128×32 OLED on J4 (0x3C) |
| I/O | 2 buttons (REC, PRIVACY), extra I2C jumper header (J7), spare GPIO header (J8), USB data header to the module (J1) |
| Antenna | Module antenna at the right edge, copper keepout on all layers |

## Repository layout

```
Hardware/
  project_babel.kicad_pro / .kicad_sch / .kicad_pcb   main KiCad project
  Power/                                               power sub-sheet (charger, buck-boost, battery sense)
  Project Babel Footprint Library/                     custom footprints (module, ICs, OLED)
  Project Babel Symbol Library/                        custom symbols
  production/                                          JLCPCB upload files (generated)
  3D/                                                  STEP model of the assembled board + top/bottom/iso renders
  JLCPCB_PARTS.md                                      what JLCPCB assembles vs. what you hand-solder
  project_babel_layout.pdf                             printable layer views with reference labels
  project_babel_firmware_pins.pdf                      pin map and setup notes for firmware
```

## Ordering from JLCPCB

Upload the three files in `Hardware/production/`:

1. **PCB:** `Project_Babel_-_ESP32-P4-WIFI6_carrier_main_board_A.zip` (Gerbers + drill)
2. **BOM:** `bom.csv` — every line has an LCSC part number
3. **Placement:** `positions.csv` — 53 SMD parts, top side only

PCB options: 4 layers, 1.6 mm, HASL lead-free, 1 oz outer copper, default stackup.

Before paying, check the assembly preview: J6 (USB-C) sits on its pads, pin 1 of U2/U4 matches
the silkscreen dot, J5 has pin 1 on the right, and LED/diode polarity on D2, D3, D5, D6, D7 is correct.
In the rev A order U5 (BMI270), U6 (TMP112) and BT2 were left unplaced to stay in budget; U3, U4, J5 and
the other Extended parts were assembled. See [`Hardware/JLCPCB_PARTS.md`](Hardware/JLCPCB_PARTS.md).

### Hand-soldered parts (not in the JLCPCB files)

ESP32-P4-WIFI6 module (U1) and the two mic breakouts (J2/J3), which plug into female socket headers
(2× 1x20 and 2× 1x6, 2.54 mm) so they can be removed; other headers (J1, J4), I2C jumper header (J7), spare GPIO header (J8, 1x7 female), slide power
switch (SW1, 3-pin 2.54 mm THT), 6×6 mm THT buttons (SW2/SW3), battery connector (BT1), plus a
CR1220 coin cell and the LiPo. Part numbers are in `JLCPCB_PARTS.md`.

### Regenerating the production files

After any board change: in KiCad's PCB editor, refill zones (`B`), run DRC, save, then run
**Fabrication Toolkit** with rotation corrections enabled. It rewrites `Hardware/production/`.
Parts are excluded from the BOM/placement files with the footprint's "Exclude from BOM" and
"Exclude from position files" flags; LCSC numbers live in each symbol's `LCSC Part #` field.

## Firmware quick reference

Full details, including power-up sequences and sleep notes, are in
[`Hardware/project_babel_firmware_pins.pdf`](Hardware/project_babel_firmware_pins.pdf).

| GPIO | Signal | Notes |
|---|---|---|
| 7 / 8 | I2C SDA / SCL | Shared bus, 4.7 kΩ pull-ups on board. Also on J4 (OLED), J5 and J7 |
| 2 | RTC_INT | RV-3028, open-drain active LOW, deep-sleep wake |
| 3 | BTN_REC | Button to GND, **enable internal pull-up**, deep-sleep wake |
| 22 | BTN_PRIV | Button to GND, **enable internal pull-up** |
| 5 | IMU_INT1 | BMI270 interrupt, deep-sleep wake |
| 23 | TEMP_ALERT | TMP112, open-drain, **enable internal pull-up** (U6 not placed in rev A: nothing drives it) |
| 4 | VBAT_SENSE_EN | HIGH only while measuring the battery |
| 50 | VBAT_SENSE | ADC, V<sub>BAT</sub> = 2 × V<sub>ADC</sub> |
| 28 | USB_DET | HIGH when USB-C power is present |
| 49 | PG_3V3 | HIGH when the 3.3 V regulator is in regulation |
| 46 / 48 / 47 | MIC BCLK / WS / DOUT | Stereo MEMS mics, I2S master |
| 33 / 32 / 27 / 26 | CM SCLK / LRCK / ASDOUT / MCLK | Contact-mic codec on J5 |

Spare GPIOs 52, 51, 31, 30, 29, 20, 21 are brought out on J8 (see below). GPIO24/25 are left for the module's own USB-Serial-JTAG.

The RV-3028 ships with backup switchover **disabled**; enable it once in EEPROM or the coin cell
won't keep time.

### Header pinouts

| Header | Pin 1 | Pin 2 | Pin 3 | Pin 4 |
|---|---|---|---|---|
| J4 OLED | GND | 3V3 | SCL | SDA |
| J7 I2C jumper | GND | 3V3 | SCL | SDA |
| J1 module USB | NC | D− | D+ | GND |

J1 pin 1 is deliberately left unconnected. On the module it is the 5 V rail, and wiring it to the
carrier's USB 5 V would back-feed the carrier from the module's USB-C (and vice versa).

The module's own 3.3 V regulator is held off (3V3_EN tied to GND through R30), so the carrier's
TPS63802 is the only 3.3 V supply. Both USB-C ports can power the carrier: J6 through D6 and the
module's USB-C (module pin 40, VBUS) through D7, diode-ORed onto the carrier's USB 5 V rail. So a
single cable to the module's USB-C flashes the module, runs the board and charges the battery
(power switch SW1 must be on for the 3.3 V rail). Plugging both ports in at once is safe; the
diodes stop either port feeding the other. The cost is about 0.4 V of diode drop, so the USB rail
sits around 4.6 V.

Use the module's USB-C for flashing and the serial console. J6 carries the module's high-speed USB
(via J1) for the firmware's own USB device, e.g. USB mass storage to a laptop.

J8 spare GPIO (1x7, top edge next to J7, pin 1 = square pad on the left):

| Pin | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|
| GPIO | 52 (ADC) | 51 (ADC) | 31 | 30 | 29 | 20 (ADC) | 21 (ADC) |

GND and 3V3 for anything wired to J8 are on J7 next to it.
