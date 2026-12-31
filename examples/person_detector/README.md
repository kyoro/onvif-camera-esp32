# Person detector (experimental)

Finds people and birds in the camera's picture with [LibreYOLO26](https://github.com/LibreYOLO/libreyolo26) on the ESP32-P4 itself, using the model from [libreyolo26-esp32](https://github.com/kyoro/libreyolo26-esp32). A person raises the ONVIF motion event, in addition to the built-in motion detection. The normal firmware does not contain any of this.

## Build

```sh
idf.py -B build-person -DPERSON_DETECTOR=1 -DSDKCONFIG=build-person/sdkconfig build
```

```sh
idf.py -B build-person -DPERSON_DETECTOR=1 -DSDKCONFIG=build-person/sdkconfig flash
```

The build downloads the model (3.8 MB) and checks its SHA-256. The partition table has one more entry, `model`, so the first installation needs USB. The settings are kept.

## Use

- `http://CAMERA/detections` shows a picture with boxes.
- `GET /api/v1/detections` returns the result as JSON. Boxes are left, top, right, bottom from 0 to 1.
- `POST /api/v1/detections` with `{"interval_ms": 3000}` changes the interval until the next restart; 0 pauses. `"cores": 2` uses both CPU cores.
- `idf.py menuconfig` → Person detector: interval (1 s), lowest score (50 %), length of the event (5 s).

Both need the camera's login. To have events from persons only, switch the built-in motion detection off.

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
