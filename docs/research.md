# Research: components and earlier work

State of 30 December 2026. "Checked" means the code was read or run here, not only its description.

## Chosen

| Part | Choice | Why |
|---|---|---|
| SDK | ESP-IDF 5.5.7 | Current 5.5 release. It has the JPEG decoder's direct 4:2:2 → 4:2:0 output for chip revision 3 and works with all components below. |
| USB camera | [`usb_host_uvc`](https://github.com/espressif/esp-usb) 2.6.1, `usb` 1.7.0 | Espressif's UVC driver: format list, isochronous and bulk transfer, frame buffers in PSRAM, camera controls. |
| JPEG → YUV | `esp_driver_jpeg` (ESP-IDF) | Hardware. On chip revision 3 it writes the layout that the H.264 encoder reads, so no colour conversion and no copy is needed. |
| H.264 | [`esp_h264`](https://github.com/espressif/esp-h264-component) 1.5.2 | Espressif's driver for the hardware encoder. Its software encoder is not linked into the firmware. |
| Wi-Fi | [`esp_hosted`](https://github.com/espressif/esp-hosted-mcu) 3.1.0, [`esp_wifi_remote`](https://github.com/espressif/esp-wifi-remote) 1.6.5 | The normal `esp_wifi` API through the ESP32-C6 on SDIO. |
| mDNS | `mdns` 1.16.1 | |
| RTSP, RTP, ONVIF, WS-Discovery | own code | See below. |

Versions are pinned in `main/idf_component.yml` and `dependencies.lock`.

## Looked at and not used

| Project | Licence | Finding |
|---|---|---|
| [ESP-ADF](https://github.com/espressif/esp-adf) (`esp_rtsp`) | Espressif's own terms | The RTSP library is made for ADF's own media elements and its licence is tied to Espressif chips. A server that sends straight from the encoder's buffers to several clients was simpler to write than to adapt. |
| [onvif-server](https://github.com/daniela-hase/onvif-server) | MIT | Node.js, puts virtual ONVIF cameras in front of RTSP streams for UniFi Protect. Read for the set of calls Protect needs. No code was taken. |
| [onvif-motion-bridge](https://github.com/leeshellard/onvif-motion-bridge) | MIT | Adds motion events to cameras in Protect. Read for topics and message format. No code was taken. |
| [onvif-events-bridge](https://github.com/jwallen2139/onvif-events-bridge) | MIT | Describes in detail how Protect 7.2 subscribes. See [protect.md](protect.md). No code was taken. |

A repository `espressif/esp-h264`, which is sometimes named, does not exist; the component lives in `esp-h264-component`.

## Hardware facts that shaped the design

All were found on a Waveshare ESP32-P4-NANO with chip revision 3.2.

- The H.264 encoder needs **33.4 ms** for a 1920x1080 picture. That is just enough for 30 fps, so whatever makes it wait for memory costs frames. While the JPEG decoder worked at the same time it took 37.4 ms and only 26.7 fps were reached. Raising the encoder's priority on the memory bus (`axi_icm_ll_set_h264_dma_qos_arbiter_prio`) brought it back to 33.4 ms.
- The hardware scaler (PPA) needs 31 ms to halve a 1080p picture and slows the encoder. A sub stream beside 1080p would halve the frame rate, so it is offered up to 1280x720 only. Grey pictures for motion detection are sampled by the CPU from single rows (0.6 ms) instead.
- The encoder needs one block of about 140 KB of internal RAM for 1080p. Once released, such a block could not be found again in the common heap, and neither could the 3 MB blocks in PSRAM. `video_memory.c` therefore sets memory aside for video at start.
- `usb_host_uvc` 2.6.1 frees its transfers twice when it cannot allocate all of them (`uvc_transfers_allocate()` and then `uvc_device_remove()`), which destroys the heap. `camera_uvc.c` therefore tries the allocation first. The same happens when the camera's packets are so small that a transfer would need more than the driver allows; no such camera was available to try.
- esp_h264 1.5.2 can wait forever for the encoder's DMA after a restart without a power cycle (seen in 1 of 5 restarts). `h264_encoder.c` resets the encoder first; no hang in 24 restarts since.
- The encoder's own SPS has no colour description. JPEG pictures are full-range BT.601, so the firmware writes its own SPS.
- H.264 from the camera is not used. Many webcams have none, and the hardware path is fast enough.

## Standards

- Profile S covers streaming, Profile T adds H.265 and event details. The firmware implements what clients use to view and to receive motion events. It is **not** tested or certified by ONVIF.
- ONVIF accepts no new Profile S products after 31 March 2027 (see [onvif.org](https://www.onvif.org/profiles/profile-s/)).
- Ubiquiti's help pages about third-party cameras refused automated reading (HTTP 403), so statements about UniFi Protect come from the projects above.
