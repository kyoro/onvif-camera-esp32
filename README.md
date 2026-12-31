# onvif-camera-esp32

[日本語](README.ja.md)

Firmware that turns a USB webcam into an ONVIF network camera, using an **ESP32-P4**. The webcam's MJPEG is decoded and encoded as H.264 in hardware and served over RTSP, with ONVIF discovery and motion events. It is meant for network video recorders such as UniFi Protect.

> **Status:** early, but complete enough to use. Tested on one board with one webcam. **UniFi Protect itself has not been tried**, see [docs/protect.md](docs/protect.md). This is not an ONVIF-certified product.

## Measured

Waveshare ESP32-P4-NANO, UGREEN webcam, 2.4 GHz Wi-Fi, one RTSP client over TCP:

| Mode | Encoded | Capture to client (median) |
|---|---|---|
| 1920x1080, 30 fps asked | 28.6 fps, every picture the webcam sends | 82 ms |
| 1280x720, 30 fps asked | 28.6 fps | 40 ms |

One hour at 1080p over Wi-Fi: 103,070 pictures received, 28.6 fps on average, no restart, no reconnection, longest gap 0.85 s, free memory unchanged. A 24-hour run is still to be done.

Details, method and limits: [docs/benchmarks.md](docs/benchmarks.md).

## Features

- Any UVC webcam with MJPEG; reopened by itself after unplugging. Exposure, white balance and other controls.
- H.264 Constrained Baseline up to 1080p30, adjustable bitrate, key frame interval and quality
- RTSP over TCP and UDP, up to 5 clients sharing one encoded stream, Digest login. A slow client does not slow the others.
- Optional second stream (up to 1280x720 main stream)
- ONVIF Device, Media and Events (pull point) services, WS-Discovery, snapshots
- Motion events from built-in detection, `POST /api/v1/events/motion`, or your own C code, for example [a detector working on the pictures](examples/frame_hook/frame_hook.c)
- Experimental, not in the normal build: [person detection on the device](examples/person_detector/README.md)
- Web page for settings and status, firmware update with automatic return to the old version, setup access point
- Wi-Fi through the ESP32-C6; Ethernet (100 Mbit/s), which is preferred when both are connected

## Hardware

| Board | State |
|---|---|
| Waveshare ESP32-P4-NANO (ESP32-P4 revision 3.x) | Used for development |

Chip revisions before 3.0 do not work: they cannot turn webcam JPEG into the encoder's format directly. `esptool.py chip_id` shows the revision. Webcams: [docs/webcams.md](docs/webcams.md).

## Install

You need [ESP-IDF 5.5.7](https://docs.espressif.com/projects/esp-idf/en/v5.5.7/esp32p4/get-started/index.html).

```sh
git clone https://github.com/kyoro/onvif-camera-esp32.git
cd onvif-camera-esp32
idf.py -p PORT flash monitor
```

1. Plug the webcam into the board's USB-A port.
2. Join the Wi-Fi network `onvifcam-xxxxxx`, which is open, and open <http://192.168.4.1/>.
3. Enter your Wi-Fi (2.4 GHz) and a password for the camera. It restarts and is then found at `http://onvifcam-xxxxxx.local/`.

Instead of step 2 you can type `wifi NAME PASSWORD` and `password NEW` in the serial monitor.

Then:

```
rtsp://admin:PASSWORD@CAMERA:554/stream/main     ONVIF: http://CAMERA/onvif/device_service
```

Prefer TCP on Wi-Fi: `ffplay -rtsp_transport tcp rtsp://…`. Over UDP we lost up to 12 % of the packets.

The ESP32-C6 must run ESP-Hosted firmware that matches version 3.1. Ours did already; if Wi-Fi does not start, see [Espressif's guide](https://github.com/espressif/esp-hosted-mcu).

**Do not expose the camera to the internet.** Its protocols are not encrypted. See [security](docs/configuration.md#security).

## Documentation

[Configuration and HTTP API](docs/configuration.md) · [Architecture](docs/architecture.md) · [Measurements](docs/benchmarks.md) · [UniFi Protect](docs/protect.md) · [Research](docs/research.md) · [Webcams](docs/webcams.md) · [Licences](docs/licenses.md)

## Tests

```sh
tests/host/run.sh                                                     # needs only a C compiler
export CAMERA_PASSWORD=...                                            # the rest needs a camera
python3 tests/device/settings_churn.py CAMERA
python3 tests/device/stalled_client.py CAMERA
python3 tests/device/abuse.py CAMERA
python3 tests/device/event_latency.py CAMERA
pip install onvif-zeep-async && python3 tests/device/onvif_check.py CAMERA
python3 tools/benchmark.py CAMERA
python3 tools/soak.py CAMERA --hours 24                               # long run
```

## Acknowledgements

This firmware stands on other people's work. Thank you to:

- **[Espressif](https://github.com/espressif)** for [ESP-IDF](https://github.com/espressif/esp-idf), the [USB host and UVC drivers](https://github.com/espressif/esp-usb), the [H.264 encoder driver](https://github.com/espressif/esp-h264-component), [ESP-Hosted](https://github.com/espressif/esp-hosted-mcu), [esp_wifi_remote](https://github.com/espressif/esp-wifi-remote) and [mDNS](https://github.com/espressif/esp-protocols)
- the authors of [FreeRTOS](https://www.freertos.org/), [lwIP](https://savannah.nongnu.org/projects/lwip/), [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), [cJSON](https://github.com/DaveGamble/cJSON), [http_parser](https://github.com/nodejs/http-parser), [linenoise](https://github.com/antirez/linenoise) and [argtable3](https://github.com/argtable/argtable3), which are part of ESP-IDF
- **Xuban Ceccon** for [LibreYOLO26](https://github.com/LibreYOLO/libreyolo26), and Espressif for [ESP-DL](https://github.com/espressif/esp-dl), used by the experimental person detector
- [onvif-server](https://github.com/daniela-hase/onvif-server), [onvif-motion-bridge](https://github.com/leeshellard/onvif-motion-bridge) and [onvif-events-bridge](https://github.com/jwallen2139/onvif-events-bridge), whose published findings showed what UniFi Protect expects. No code was taken.
- [FFmpeg](https://ffmpeg.org/) and [onvif-zeep-async](https://github.com/openvideolibs/python-onvif-zeep-async), used for testing

The firmware was developed together with [Claude Code](https://claude.com/claude-code).

## Licence

[Apache-2.0](LICENSE). See also [NOTICE](NOTICE). Software contained in built firmware: [docs/licenses.md](docs/licenses.md).
