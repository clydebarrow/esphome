# D1001 wiring: relay link and BME688

Pad and pin positions come from the reTerminal D1001 main board V1.0 KiCad files
(`reTerminal D1001 main board V1.0 SCH & PCB_251128`). The pictures show the
component side and were plotted from the PCB file.

- `overview.png`: the whole board, with U19 and U20 boxed.
- `u19.png`: the unfitted Wio module footprint, U19.
- `u20.png`: the PCF8563 RTC, U20.

## U19, the Wio module footprint

U19 is not fitted. Its silkscreen says `Wio-LR1121`. It is in the bottom-left
corner of the board, below the mPCIe slot and beside the mounting hole near
`EX_ANT`.

| Pads | Where | Nets |
| ---- | ----- | ---- |
| 1 to 9 | Long row nearest the bottom board edge. From the right: 1, 2, 3, a gap, then 4 to 9. | 1 GND, 2 RF (not connected), 3 GND, 4 GPIO5, 5 GPIO51, 6 GPIO50, 7 GPIO49, 8 GPIO52, 9 GND |
| 10 to 15 | Short row facing the left board edge, from the bottom. | 10 GND, 11 not connected, 12 GPIO53, 13 GND, 14 GPIO54, 15 GND |
| 16 to 24 | Long row facing into the board. From the left: 16 to 21, a gap, then 22 to 24. | 16 to 19 GND, 20 and 21 VDD_3V3, 22 GND, 23 RF (not connected), 24 GND |
| 25 to 27 | Three square pads inside the outline. | Not connected |

How to recognise them:
- Pad 1 and pad 24 are the corner pads at the right-hand end of the long rows.
- Pads 4 to 8 each have a via just inside the outline.
- Pads 20 and 21 are the pair with traces leaving towards the board's interior.
- The GND pads have no trace, because they join the ground pour.

The relay link (`tug-d1001-lora.yaml`) uses pad 6 (GPIO50, TX) and pad 7
(GPIO49, RX), with 3V3 from pad 20 or 21 and GND from pad 1. Pads 4, 5, 8, 12
and 14 are spare.

## BME688 on the misc I2C bus

The BME688 shares `misc_i2c` (GPIO20 SDA, GPIO21 SCL) with the XL9535 (0x20),
the PCF8563 (0x51) and the LSM6DS3 (0x6A). The bus has 2k pull-ups, R99 on SDA
and R98 on SCL. The config (`tug-d1001-board.yaml`) expects address 0x76.

| BME688 | D1001 |
| ------ | ----- |
| VIN / 3V3 | U19 pad 20 or 21 |
| GND | U19 pad 1 or 24 |
| SDA | U20 pin 5 (GPIO20) |
| SCL | U20 pin 6 (GPIO21) |
| SDO | GND, for address 0x76 |
| CS | 3V3, for I2C mode (most breakouts pull it up already) |

U20 is the SOIC-8 near the top right of the board. Pin 1 is at the dot. Pins 5
and 6 are the bottom two on the right-hand side, each next to its pull-up.

U20 is about 110 mm from U19. All four wires can be taken at U20 instead: GND
from U20 pin 4, and 3V3 from the outer end of R98 or R99 (0402 parts).
