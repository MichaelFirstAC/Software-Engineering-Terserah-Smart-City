# Smart City wiring (two Arduino Uno R3 boards)

The modules are split over two Unos. Each Uno has its own half-size breadboard and its own USB cable to the laptop.
Each Uno powers only its own breadboard: never join the 5V of the two boards.

Every LED: pin -> 220 ohm resistor -> LED long leg (+), short leg -> GND.

## Uno #1: streetlight + parking (`firmware/streetlight_parking/streetlight_parking.ino`)

| Module | Part | Arduino pin |
|---|---|---|
| Streetlight | PIR OUT | D2 (VCC 5V, GND) |
| Streetlight | LDR divider middle | A0 (5V - LDR - A0 - 10k - GND) |
| Streetlight | Lamp LED (warm white/yellow) | D8 |
| Parking | HC-SR04 TRIG / ECHO | D3 / D4 |
| Parking | Green LED (free) / Red LED (occupied) | D5 / D6 |

Serial output: `BOOT,node1_streetlight_parking`, then `SL,...` and `PK,...` lines.

## Uno #2: traffic light (`firmware/traffic/traffic.ino`)

| Module | Part | Arduino pin |
|---|---|---|
| Traffic | Sensor A TRIG / ECHO (overhead, lane A) | D9 / D10 |
| Traffic | Sensor B TRIG / ECHO (overhead, lane B) | D11 / D12 |
| Traffic | Direction A Red / Yellow / Green | A1 / A2 / A3 |
| Traffic | Direction B Red / Yellow / Green | A4 / A5 / D7 |

Serial output: `BOOT,node2_traffic`, then `TR,...` lines.

On both boards D0/D1 stay free (USB serial). All other unused pins are spare.

LDR note: with this divider, a higher reading = brighter. If yours reads the opposite way, swap the LDR and the 10k.

## Upload
1. Plug in Uno #1 only. Upload `streetlight_parking.ino`. Note its port (e.g. COM3).
2. Plug in Uno #2. Upload `traffic.ino` to the new port (e.g. COM8).
3. Label the boards and cables #1 and #2 with tape.

## Build and test order
1. Uno #1, streetlight: cover the LDR, wave a hand; LED on only when dark AND motion, stays 10 s.
2. Uno #1, parking: hand or toy car under 15 cm from the sensor = red, far away = green.
3. Uno #2, traffic: watch its Serial Monitor (9600) for `TR,...` lines.
4. Close every Serial Monitor, then run `python dashboard.py COM3 COM8` (your two ports, any order).

## Traffic sensor mounting (overhead)
Mount each traffic HC-SR04 on a small gantry over its lane at the stop line, pointing straight down, about 12 cm above the road.
Empty road reads ~12 cm; a toy car (~4 cm tall) reads ~8 cm. The code counts a car when the reading is 2-10 cm (`DETECT_CM = 10`).
If your mount height or cars differ: measure the empty reading and the car reading in Uno #2's Serial Monitor and set `DETECT_CM` halfway between them.

## Older version
`firmware/old_single_board/smart_city/smart_city.ino` is the earlier one-Uno version (all three modules on one board), kept for reference.
