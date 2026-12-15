# Project Babel rev A: ordering list

Part numbers for the ESP32-P4-WIFI6 carrier board (`project_babel.kicad_pcb`).
Quantities are **per board**. "Basic" and "Extended" are JLCPCB assembly classes:
each unique Extended part adds a one-time loading fee per order.

The allowed Extended parts carried over from the previous revision are the
fuse, USB-C receptacle, inductor, buck-boost converter and R16 (560k).
The camera connector and microSD socket from that list are not on this board.

## 1. JLCPCB assembly: Basic parts

| Refs | Qty | Value | Package | LCSC # | Mfr part |
|---|---|---|---|---|---|
| R12, R18, R23, R24, R26, R27, R29 | 7 | 100k 1% | 0402 | C25741 | UNI-ROYAL 0402WGF1003TCE |
| R13, R14 | 2 | 10k 1% | 0402 | C25744 | UNI-ROYAL 0402WGF1002TCE |
| R2, R3, R4, R17 | 4 | 4.7k 1% | 0402 | C25900 | UNI-ROYAL 0402WGF4701TCE |
| R28 | 1 | 1k 1% | 0402 | C11702 | UNI-ROYAL 0402WGF1001TCE |
| R21, R22 | 2 | 5.1k 1% | 0402 | C25905 | UNI-ROYAL 0402WGF5101TCE |
| R15, R30 | 2 | 0R | 0402 | C17168 | UNI-ROYAL 0402WGF0000TCE |
| R19, R20 | 2 | 1M 1% | 0402 | C26083 | UNI-ROYAL 0402WGF1004TCE |
| R1 | 1 | 100R 1% | 0402 | C25076 | UNI-ROYAL 0402WGF1000TCE |
| R25 | 1 | 200k 1% | 0402 | C25764 | UNI-ROYAL 0402WGF2003TCE |
| C14, C15 | 2 | 100nF 16V X7R | 0402 | C1525 | Samsung CL05B104KO5NNNC |
| C16 | 1 | 10nF 50V X7R | 0402 | C15195 | Samsung CL05B103KB5NNNC |
| C7, C10 | 2 | 10uF 6.3V X5R | 0402 | C15525 | Samsung CL05A106MQ5NUNC |
| C1, C8 | 2 | 100nF 50V X7R | 0603 | C14663 | YAGEO CC0603KRX7R9BB104 |
| C5, C6 | 2 | 10uF 10V X5R | 0603 | C19702 | Samsung CL10A106KP8NNNC |
| C11, C12, C13 | 3 | 22uF 25V X5R | 0805 | C45783 | Samsung CL21A226MAQNNNE |
| D2 (CHRG) | 1 | Red LED | 0603 | C2286 | KENTO KT-0603R |
| D3 (STDBY) | 1 | Green LED | 0603 | C72043 | Everlight 19-217/GHC-YR1S2/3T. **Out of stock in Dec 2026 (and Extended):** swap in the JLCPCB BOM tool for a Basic 0603 LED, white KT-0603W C2290 or red KT-0603R C2286. Cathode faces U3. |
| D5, D6, D7 | 3 | SS14 40V 1A Schottky | SMA | C2480 | MDD SS14 |
| Q1, Q2 | 2 | AO3401A P-MOSFET | SOT-23 | C15127 | AOS AO3401A |
| Q4 | 1 | AO3400A N-MOSFET | SOT-23 | C20917 | AOS AO3400A |

## 2. JLCPCB assembly: Extended parts on the allowed list

| Refs | Qty | Value | Package | LCSC # | Mfr part | Notes |
|---|---|---|---|---|---|---|
| U2 | 1 | Buck-boost 3.3V | VSON-10 2x3 | C2845237 | TI TPS63802DLAR | |
| L1 | 1 | 0.47uH | 2016 (0806) | C668312 | Murata DFE201612E-R47M=P2 | **New part.** The old C354578 (1uH, 4x4mm) does not fit this footprint, and the TPS63802 needs 0.47uH. |
| F1 | 1 | 1.1A hold / 2.2A trip PTC | 1206 | C20801 | RUILON SMD1206P110TF | Same fuse as the last revision |
| J6 | 1 | USB-C 16P | SMD | C165948 | HRO TYPE-C-31-M-12 | Same as the last revision |
| R16 | 1 | 560k 1% | 0402 | C132339 | UNI-ROYAL 0402WGF5603TCE | |
| J5 | 1 | JST GH 9-pin, side entry | SMD | C265420 | JST SM09B-GHS-TB(LF)(SN) | Contact-mic connector. Same part as the contact mic board J1. Check in the JLCPCB preview that the opening faces the board edge. |

## 3. Other Extended parts: decision made for the rev A order

| Refs | Qty | Part | Package | LCSC # | rev A order |
|---|---|---|---|---|---|
| U3 | 1 | TP4056 LiPo charger | ESOP-8 | C16581 | **Assembled.** TOPPOWER TP4056-42-ESOP8. No Basic TP4056 exists. |
| U4 | 1 | RV-3028-C7 RTC | 3.2x1.5 | C3019759 | **Assembled.** Micro Crystal RV-3028-C7 32.768kHz 1ppm TA QC |
| U6 | 1 | TMP112AIDRLR temp sensor | SOT-563 | C28927 | **Not placed** (unticked in the JLCPCB BOM to stay under budget; it is a redundant safety sensor and sits by the module, not the battery). Pads stay; hand-solder later with hot air if wanted. Any TMP112A/N SOT-563 (DRL) fits, e.g. TMP112NAIDRLR. If JLCPCB places it on a later order, keep the 180° rotation fix (section 6). |
| U5 | 1 | BMI270 IMU | LGA-14 2.5x3 | C2836813 | **Not placed.** JLCPCB only places it with Standard PCBA (+$25 setup, edge rails). Use the SparkFun breakout on J7 instead (section 4), or hot-air it onto a spare board later. |
| BT2 | 1 | CR1220 holder | SMD | C238097 | **Not placed.** Hand-soldered to save the Extended fee (section 4). |

## 4. Bought separately and hand-soldered (not JLCPCB assembly)

Leave these lines unselected (or not in the BOM) when ordering assembly.
The MPNs are examples: any part with the same pitch, pin count and height fits.

### Soldered to the carrier

| Refs | Qty | Part | Example MPN | Notes |
|---|---|---|---|---|
| BT2 | 1 | CR1220 coin-cell holder, SMD | Keystone 3000 (LCSC C238097) | Solder the two side tabs first, then the centre pad. |
| U1 sockets | 2 | 1x20 female header, 2.54mm, 8.5mm tall | Sullins PPTC201LFBN-RC | The module plugs in (removable). |
| J2, J3 sockets | 2 | 1x6 female header, 2.54mm, 8.5mm tall | Sullins PPTC061LFBN-RC | For the mic breakouts. |
| J4 | 1 | 1x4 female header, 2.54mm (optional) | Sullins PPTC041LFBN-RC | Or solder the OLED straight in. |
| J7 | 1 | 1x4 female header, 2.54mm, vertical | Sullins PPTC041LFBN-RC | I2C header: 1 GND, 2 3V3, 3 SCL, 4 SDA (same order as J4). The BMI270 breakout connects here. |
| J8 | 1 | 1x7 female header, 2.54mm, vertical | Sullins PPTC071LFBN-RC | Spare GPIO: 1 GPIO52, 2 GPIO51, 3 GPIO31, 4 GPIO30, 5 GPIO29, 6 GPIO20, 7 GPIO21. Pin 1 is the square pad (left, top edge next to J7). |
| J1 | 1 | 4-pin Molex PicoBlade (MX1.25) vertical THT header | Molex 53047-0410 | Footprint is 1.27mm pitch; 1.25mm PicoBlade fits. Cable to the module's USB header (see Cables). |
| BT1 | 1 | JST PH 2-pin, side entry, THT | JST S2B-PH-K-S (LCSC C173752) | LiPo connector. |
| SW1 | 1 | Slide switch, 3 pins at 2.54mm, THT | C&K OS102011MA1QN1, or any SS12D00-style | **The footprint is a 1x03 2.54mm through-hole header; the old SMD PCM12SMTR will not fit.** |
| SW2, SW3 | 2 | 6x6mm through-hole tact switch, 4.3mm | C&K PTS645SM43-2 LFS (or any 6x6 THT switch on a 6.5 x 4.5mm grid) | Footprint is KiCad SW_PUSH_6mm. |
| TP3 | 1 | 1-pin 2.54mm male header (optional) | any | 5V_USB test pin. |

BATT1, TP4, TP7, TP9 and VIN1 are bare test pads; nothing to order.
H1-H4 are 2.2mm holes for M2 screws and standoffs (4 of each).

### Plug-in modules

| Qty | Part | Notes |
|---|---|---|
| 1 | Waveshare ESP32-P4-WIFI6 module | Plugs into the U1 sockets. |
| 2 | Adafruit 3421 I2S MEMS mic breakout | Solder the included male header to each breakout. |
| 1 | 0.91" SSD1306 128x32 I2C OLED | Pin order must be GND, VCC, SCL, SDA. |
| 1 | SparkFun Micro 6DoF IMU Breakout - BMI270 (Qwiic), SEN-22398 | Replaces U5. Same chip and address (0x68), runs on 3.3V; its pull-ups can stay. |

### Cables

| Qty | Part | Notes |
|---|---|---|
| 1 | Molex PicoBlade / MX1.25 4-pin cable, **same direction (pin 1 to pin 1)** | Carrier J1 to the module's USB header P1. Waveshare P1 is 1 = 5V, 2 = D-, 3 = D+, 4 = GND, matching J1 (J1 pin 1 is not connected on the carrier). |
| 1 | JST GH 1.25mm 9-pin cable, **same direction (pin 1 to pin 1)** | Carrier J5 to the contact mic board J1. **A reversed cable puts 3.3V on GND.** |
| 1 | Qwiic to breadboard-jumper cable, 4-pin | BMI270 breakout to J7: black GND, red 3V3, yellow SCL, blue SDA. |

Check both 1:1 cables with a multimeter before first power-up:
carrier J1 pin 4 must reach the module's GND, and J5 pin 9 (3.3V) must reach
the contact mic board's pin 9.

### Power

| Qty | Part | Notes |
|---|---|---|
| 1 | CR1220 coin cell | Not rechargeable; keep the RTC trickle charger off. |
| 1 | 1-cell LiPo, 250 mAh or more, with protection circuit, JST PH 2.0 plug | Check the plug polarity: pin 1 = +. Charge current is about 255 mA. |

## 5. Previous revision's parts not used on this board

- Inductor C354578 (1uH CKCS4018): replaced by C668312
- MicroSD C585350, op-amp C185041, camera connector C19188801, ferrite bead C1002: not on this board
- EVQ-P7A01P boot/reset buttons: the module has its own; SW2/SW3 here are 6x6 through-hole
- JST GH 6-pin SM06B-GHS-TB: not on this board (the mics are Adafruit breakouts)
- PCM12SMTR power switch: doesn't fit SW1's footprint (see above)

## 6. JLCPCB order settings and placement fixes (rev A)

- PCB: 4 layers, 1.6mm, FR4 TG135, HASL (leaded is fine), min via 0.3mm/(0.4/0.45mm) (the default; all holes are 0.3mm or larger), Remove Mark.
- Assembly: Economic, top side, Confirm Parts Placement: Yes.
- Two placement corrections are built into `positions.csv` through footprint fields the Fabrication Toolkit reads:
  - U6 (TMP112): `FT Rotation Offset` = 180. JLCPCB's model is 180° from the custom footprint.
  - J6 (USB-C): `FT Position Offset` = 0,1.6. JLCPCB's model sat 1.6mm toward the board edge.
- In the placement preview, check U4 (pin-1 dot top-right), U6 if placed (pin-1 dot bottom-left, next to the silkscreen dot), J5 (pin 1 on the right, opening facing the top edge), and that J6's pins sit on their pads.

Part numbers and Basic/Extended status were checked against LCSC/JLCPCB in December 2026.
Stock and part class can change, so re-check in the JLCPCB BOM tool when ordering.
