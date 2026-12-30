# Licences

The project is licensed under Apache-2.0. The firmware contains:

| Software | Version | Licence |
|---|---|---|
| ESP-IDF | 5.5.7 | Apache-2.0 |
| – FreeRTOS kernel | | MIT |
| – lwIP | | BSD-3-Clause |
| – mbedTLS | | Apache-2.0 |
| – cJSON | | MIT |
| – newlib | | BSD and similar, see ESP-IDF |
| esp_h264 (hardware encoder part) | 1.5.2 | Apache-2.0 |
| usb, usb_host_uvc | 1.7.0, 2.6.1 | Apache-2.0 |
| esp_hosted | 3.1.0 | Apache-2.0 |
| esp_wifi_remote, wifi_remote_over_eppp, eppp_link, esp_serial_slave_link | 1.6.5, 0.3.3, 1.1.7, 1.1.2 | Apache-2.0 |
| mdns | 1.16.1 | Apache-2.0 |

ESP-IDF's full list: [Copyrights and Licenses](https://docs.espressif.com/projects/esp-idf/en/v5.5.7/esp32p4/COPYRIGHT.html). `tests/device/onvif_check.py` uses `onvif-zeep-async` (MIT), which is not part of the firmware.

H.264 may be covered by patents in some countries. Check this before selling products.

ONVIF is a trademark of ONVIF, Inc., UniFi and UniFi Protect are trademarks of Ubiquiti Inc. This project is not connected with either.
