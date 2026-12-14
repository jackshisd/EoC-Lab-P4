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
| R25 | 1 | 180k 1% | 0402 | C25760 | UNI-ROYAL 0402WGF1803TCE |
| C14, C15 | 2 | 100nF 16V X7R | 0402 | C1525 | Samsung CL05B104KO5NNNC |
| C16 | 1 | 10nF 50V X7R | 0402 | C15195 | Samsung CL05B103KB5NNNC |
| C7, C10 | 2 | 10uF 6.3V X5R | 0402 | C15525 | Samsung CL05A106MQ5NUNC |
| C1, C8 | 2 | 100nF 50V X7R | 0603 | C14663 | YAGEO CC0603KRX7R9BB104 |
| C5, C6 | 2 | 10uF 10V X5R | 0603 | C19702 | Samsung CL10A106KP8NNNC |
| C11, C12, C13 | 3 | 22uF 25V X5R | 0805 | C45783 | Samsung CL21A226MAQNNNE |
| D2 (CHRG) | 1 | Red LED | 0603 | C2286 | KENTO KT-0603R |
| D3 (STDBY) | 1 | Green LED | 0603 | C72043 | Everlight 19-217/GHC-YR1S2/3T |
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

## 3. Extended parts NOT on the allowed list: decide before ordering

These parts are on this board but weren't on the previous revision. Either
approve them as Extended, or leave them off the JLCPCB order and hand-solder them.

| Refs | Qty | Part | Package | LCSC # | Notes |
|---|---|---|---|---|---|
| U3 | 1 | TP4056 LiPo charger | ESOP-8 | C16581 | TOPPOWER TP4056-42-ESOP8. No Basic TP4056 exists. |
| U4 | 1 | RV-3028-C7 RTC | 3.2x1.5 | C3019759 | Micro Crystal RV-3028-C7 32.768kHz 1ppm TA QC |
| U5 | 1 | BMI270 IMU | LGA-14 2.5x3 | C2836813 | Bosch. JLCPCB needs X-ray inspection for this part; hand-soldering an LGA is hard. |
| U6 | 1 | TMP112AIDRLR temp sensor | SOT-563 | C28927 | TI |
| BT2 | 1 | CR1220 holder | SMD | C238097 | Keystone 3000 |

## 4. Bought separately and hand-soldered (not JLCPCB assembly)

Every through-hole part is hand-soldered and left off the JLCPCB order.
When uploading the BOM/CPL to JLCPCB, leave these lines unselected.

| Refs | Qty | Part | Source / notes |
|---|---|---|---|
| U1 | 1 | Waveshare ESP32-P4-WIFI6 module | Waveshare. Plugs into the U1 sockets below (removable). |
| U1 sockets | 2 | 1x20 female pin header (socket), 2.54mm, 8.5mm tall | Hand-solder to the carrier; the module's male pins plug in. |
| J2, J3 | 2 | Adafruit 3421 I2S MEMS mic breakout | Adafruit. Solder the included male header to each breakout; it plugs into the J2/J3 sockets below (removable). |
| J2, J3 sockets | 2 | 1x6 female pin header (socket), 2.54mm, 8.5mm tall | Hand-solder to the carrier. |
| J4 | 1 | 0.91" SSD1306 128x32 I2C OLED | Pin order must be GND, VCC, SCL, SDA. |
| J5 | 1 | JST GH 9-pin, side entry | DigiKey SM09B-GHS-TB (link in the previous revision's list) |
| J1 | 1 | 1x4 1.27mm socket | Connects to the module's USB header (data only; pin 1 / 5 V is not connected on the carrier) |
| SW1 | 1 | Power switch, 3-pin 2.54mm footprint | **The footprint is a 1x03 2.54mm through-hole header, so the old SMD PCM12SMTR will not fit.** Use a 3-pin 2.54mm through-hole slide switch (e.g. SS12D00 style), or change the footprint. |
| TP3 | 1 | 1-pin 2.54mm header | Optional test pin |
| BT1 | 1 | JST PH 2-pin, side entry, through-hole (JST S2B-PH-K-S) | LCSC C173752 if ordering from LCSC |
| SW2, SW3 | 2 | 6x6mm through-hole tact switch, 4.3mm (C&K PTS645SM43-2 LFS or any 6x6 THT switch with a 6.5 x 4.5mm pin grid) | Hand-solder. Footprint is KiCad SW_PUSH_6mm. |
| J7 | 1 | 1x4 female pin header (socket), 2.54mm, vertical | Hand-solder. Extra I2C header for jumper wires: 1 GND, 2 3V3, 3 SCL, 4 SDA (same order as the OLED header J4). |
| J8 | 1 | 1x7 female pin header (socket), 2.54mm, vertical | Hand-solder. Spare GPIO header for jumper wires: 1 GPIO52, 2 GPIO51, 3 GPIO31, 4 GPIO30, 5 GPIO29, 6 GPIO20, 7 GPIO21. Pin 1 is the square pad (left, top edge next to J7). |
| - | 1 | CR1220 coin cell | Not rechargeable |
| - | 1 | 1-cell LiPo with protection circuit, JST PH 2.0 plug | Check the plug polarity: pin 1 = + |

BATT1, TP4, TP7, TP9 and VIN1 are bare test pads; nothing to order.

## 5. Previous revision's parts not used on this board

- Inductor C354578 (1uH CKCS4018): replaced by C668312
- MicroSD C585350, op-amp C185041, camera connector C19188801, ferrite bead C1002: not on this board
- EVQ-P7A01P boot/reset buttons: the module has its own; SW2/SW3 here are 6x6 through-hole
- JST GH 6-pin SM06B-GHS-TB: not on this board (the mics are Adafruit breakouts)
- PCM12SMTR power switch: doesn't fit SW1's footprint (see above)

Part numbers and Basic/Extended status were checked against LCSC/JLCPCB in December 2026.
Stock and part class can change, so re-check in the JLCPCB BOM tool when ordering.
