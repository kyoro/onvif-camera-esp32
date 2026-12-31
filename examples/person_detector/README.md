# Person detector (experimental)

Finds people and birds in the camera's picture with [LibreYOLO26](https://github.com/LibreYOLO/libreyolo26) on the ESP32-P4 itself, using the model from [libreyolo26-esp32](https://github.com/kyoro/libreyolo26-esp32). A person, or a bird if you like, raises the ONVIF motion event and switches an output pin. The normal firmware does not contain any of this.

## Build

```sh
idf.py -B build-person -DPERSON_DETECTOR=1 -DSDKCONFIG=build-person/sdkconfig build
```

```sh
idf.py -B build-person -DPERSON_DETECTOR=1 -DSDKCONFIG=build-person/sdkconfig flash
```

The build downloads the model (3.8 MB) and checks its SHA-256. The partition table has one more entry, `model`, so the first installation needs USB. The settings are kept.

## Use

Open `http://CAMERA/detections`, or follow the link on the camera's settings page. It shows a picture with boxes, the settings and the addresses for checking (video, snapshot, JSON, ONVIF).

| Setting | Default | |
|---|---|---|
| Detection | on | Off frees the CPU; the model stays in memory |
| Seconds between detections | 1 | 0.1 to 60 |
| Lowest score | 50 % | 25 to 95 |
| Signal for persons / birds | on / off | ONVIF motion event and output pin |
| Signal lasts after the last sighting | 5 s | 1 to 600 |
| Signal for any motion | on | The built-in motion detection, the same switch as on the camera's settings page. Switch it off to have signals only from detections. |

They apply at once and are kept after a restart. A factory reset clears them. `idf.py menuconfig` → Person detector sets the defaults of a build.

- `GET /api/v1/detections` returns the result as JSON. Boxes are left, top, right, bottom from 0 to 1.
- `GET` and `PUT /api/v1/detections/config` read and change the settings, for example `{"interval_ms": 3000, "score": 60}`. `"two_cores": true` uses both CPU cores.

Everything asks for the camera's login.

## Output pins

| Pin | HIGH while | Switch | Stays HIGH after the last sighting |
|---|---|---|---|
| GPIO32 | a person is detected | Signal for persons | as set on the detection page, 5 s by default |
| GPIO33 | a bird is detected | Signal for birds, **off by default** | the same |
| GPIO36 | the built-in motion detection sees motion | Signal for any motion | motion hold time on the camera's settings page, 5 s by default |

Otherwise they are LOW, also while their switch is off. With detection off, GPIO32 and GPIO33 stay LOW. `GET /api/v1/detections` shows the levels read back from the pins under `outputs`. A test event (`POST /api/v1/events/motion`) does not switch a pin. Other pins, or none, can be chosen with `idf.py menuconfig` → Person detector; check that the board does not use them.

- The outputs have 3.3 V and little current. Use a transistor or a driver module for relays, lamps and buzzers, never the load itself.
- From reset until the firmware has started (a few seconds) the pins are not driven. If the connected device must not switch then, add a pull-down resistor (10 kΩ) to GPIO32 and GPIO33.
- **GPIO36 is a strapping pin.** It is ignored in a normal start, but [must be high to flash over USB](https://docs.espressif.com/projects/esptool/en/latest/esp32p4/advanced-topics/boot-mode-selection.html). If something connected to it pulls it down, disconnect that before flashing, or choose another pin.

## Measured

ESP32-P4-NANO, one RTSP client on Ethernet, 12 s for each row, one person in the picture:

| Video | Detection every | Received fps | H.264 encode ms | In the camera ms (average / max) | Dropped pictures | One detection ms | CPU 0 / 1 % |
|---|---|---|---|---|---|---|---|
| 1280x720 | off | 28.5 | 14.6 | 26 / 26 | 0 | | 11 / 5 |
| 1280x720 | 3 s | 28.6 | 14.6 | 26 / 26 | 0 | 266 | 12 / 14 |
| 1280x720 | **1 s** | 28.4 | 14.6 | 26 / 26 | 0 | 262 | 13 / 32 |
| 1280x720 | as fast as possible (3.1 per second) | 28.6 | 14.8 | 26 / 27 | 0 | 262 | 17 / 89 |
| 1920x1080 | off | 28.7 | 33.3 | 65 / 69 | 0 | | 21 / 8 |
| 1920x1080 | 3 s | 28.6 | 34.0 | 73 / 126 | 3 | 451 | 23 / 20 |
| 1920x1080 | **1 s** | 27.6 | 36.0 | 96 / 136 | 8 | 447 | 31 / 54 |
| 1920x1080 | as fast as possible (1.8 per second) | 25.8 | 38.6 | 110 / 138 | 27 | 463 | 42 / 94 |

- **At 720p detection costs the video nothing.** At 1080p the encoder has only 5 % to spare, and the model competes with it for the PSRAM.
- The second CPU core makes a detection 10 % faster at 720p and not at all at 1080p, so one is used.
- Making the small picture takes another 22 ms at 720p and 40 ms at 1080p.
- Free memory: 1.8 MB PSRAM instead of 6.7 MB, and 70 to 90 KB internal RAM, about as before. Firmware: 2.0 instead of 1.4 MB.
- Ten minutes at 1080p with a detection every second: 27.2 fps received, 610 detections of 453 ms on average and 507 ms at most, no restart, no lost packets, free memory constant, 48 °C at most. The longest gap between two pictures was 1.5 s, in the first minute; its cause is not known.

## Limits

- Accuracy was not measured here. The table for the model is in [libreyolo26-esp32](https://github.com/kyoro/libreyolo26-esp32#readme). The picture is reduced to 256x144, so people far away are missed. Birds were not tried with this camera.
- ONVIF clients see a motion event, not a person: the type of object is not transmitted.
- Only tried with one webcam, for minutes rather than days.

## Licences

`libreyolo26.cpp` comes from libreyolo26-esp32 (Apache-2.0) and follows the YOLO11 postprocessor of [ESP-DL](https://github.com/espressif/esp-dl) (MIT, [text](licenses/esp-dl-LICENSE.txt)). The model is derived from the LibreYOLO26n weights by Xuban Ceccon (Apache-2.0); [NOTICE of libreyolo26-esp32](https://github.com/kyoro/libreyolo26-esp32/blob/main/NOTICE) lists the changes. Include it if you give away firmware with the model.
