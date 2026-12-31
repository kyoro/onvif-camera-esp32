# Measurements

Measured on 30 December 2026 on one board with one webcam. Other webcams, boards and networks will differ.

| | |
|---|---|
| Board | Waveshare ESP32-P4-NANO, ESP32-P4 revision 3.2, 32 MB PSRAM |
| Wi-Fi | ESP32-C6 over SDIO, ESP-Hosted 3.1.0, 2.4 GHz, RSSI about -40 to -50 dBm |
| Webcam | UGREEN (0c45:2283), USB High Speed, MJPEG, about 220 KB per picture at 1080p |
| Client | Mac on the same network (5 GHz), RTSP over TCP |
| Settings | 4 Mbit/s, a key frame every 30 pictures, motion detection on, no sub stream |

## Modes

| Mode | Webcam fps | Encoded fps | JPEG decode ms | H.264 encode ms | In the camera ms | Capture to client ms (median / 95 %) | kbit/s | Lost packets | Dropped pictures | CPU 0 / 1 % | Internal RAM free KB | PSRAM free KB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1080p30 | 28.6 | 28.6 | 31.9 | 33.6 | 66 | 82 / 286 | 3900 | 0 | 0 | 19 / 10 | 80 | 2646 |
| 1080p25 | 24.2 | 24.4 | 29.5 | 33.2 | 63 | 102 / 321 | 3974 | 0 | 0 | 16 / 10 | 80 | 2594 |
| 1080p15 | 14.6 | 14.6 | 24.5 | 33.0 | 58 | 82 / 493 | 3873 | 0 | 0 | 10 / 8 | 85 | 2576 |
| 720p30 | 28.8 | 28.6 | 11.1 | 14.6 | 26 | 40 / 190 | 3772 | 0 | 0 | 10 / 7 | 100 | 2613 |
| 720p15 | 14.4 | 14.6 | 11.1 | 14.6 | 26 | 47 / 180 | 3810 | 0 | 0 | 7 / 5 | 100 | 2646 |
| 480p30 | 28.6 | 28.6 | 3.9 | 4.9 | 9 | 18 / 74 | 3856 | 0 | 0 | 7 / 5 | 100 | 2643 |

Each row is one 10-second run.

- The webcam sends 28.6 pictures per second when asked for 30. The camera encodes all of them; **30.0 fps was not reached**.
- "In the camera" runs from the end of the USB transfer to the finished H.264 picture. "Capture to client" adds sending, Wi-Fi and reception. It does not include the webcam's exposure and compression, the player's buffer or the display, so **what you see on a screen is later than this**. The clocks were compared over the network; the latency column is uncertain by about 20 ms.
- The 95 % value varies a lot between runs (131 and 286 ms for 1080p30), because Wi-Fi often stalls for some 100 ms.
- With the 640x360 sub stream switched on, 720p30 stays at 28.6 fps on both streams (scaling 11.5 ms per picture).

## Ethernet

The same runs through the camera's Ethernet port (100 Mbit/s, full duplex). The Mac was still on Wi-Fi, so this removes the camera's radio but not the client's. Only the columns that differ:

| Mode | Encoded fps | Capture to client ms (median / 95 %) | Lost packets | CPU 0 / 1 % |
|---|---|---|---|---|
| 1080p30 | 28.6 | 75 / 134 | 0 | 18 / 6 |
| 1080p25 | 24.2 | 71 / 134 | 0 | 15 / 6 |
| 1080p15 | 14.4 | 63 / 140 | 0 | 10 / 4 |
| 720p30 | 28.6 | 32 / 92 | 0 | 9 / 4 |
| 720p15 | 14.6 | 41 / 110 | 0 | 6 / 3 |
| 480p30 | 28.6 | 21 / 79 | 0 | 6 / 3 |

- Losing Wi-Fi does not interrupt a stream on Ethernet (3 tries, no lost packets; longest gaps 0.34, 0.29 and once 1.2 s).
- Cable pulled and plugged in again, twice: the camera switched to its Wi-Fi address and back. A stream over Wi-Fi went on without a gap above 1 s. A stream on Ethernet ends, as its address is gone; after replugging, video was back 0.5 to 0.8 s after the camera had its address.
- RTSP over UDP still lost 4 to 10 % of the packets. The losses come in bursts right after pauses of up to 0.5 s in reception, which points to the client's Wi-Fi, but **a client on a cable has not been tried**.

## Other values

| Item | Result |
|---|---|
| Colour conversion | None: the JPEG decoder writes the encoder's YUV 4:2:0 format directly |
| Packetizing and sending one 1080p picture | 7.5 ms on average, up to 0.5 s when Wi-Fi stalls. Not measured apart from the network |
| Motion detection | 0.6 ms per examined picture |
| Motion event, trigger to queued notification | 1.3 ms on average, 2.7 ms at most (inside the camera) |
| Motion event, HTTP request sent to event received | median 55 ms, 95 % 143 ms (40 events, two HTTP round trips over Wi-Fi) |
| Video after the USB port was switched off and on | about 2.6 s |
| Webcam cable pulled and plugged in again, 3 times | video back each time by itself, 7 to 10 s after the last picture including the time unplugged; the RTSP client stayed connected, no lost packets, free memory back to the same level |
| Video after a change of settings | 1.3 s on average, 2.0 s at most |
| Several clients, 1080p | 5 at once: the encoder keeps 28.6 fps, each client got 17 to 25 fps (see below) |
| Wi-Fi throughput | 8 to 10 Mbit/s in total with 5 RTSP clients; 5.2 Mbit/s for one HTTP client fetching snapshots in a loop |
| RTSP over UDP | 0.7 to 12 % of the packets lost, depending on the run. **Use TCP on Wi-Fi** |
| RGB565 tap, 240x135 once a second at 1080p | main stream stays at 28.6 fps |
| Chip temperature | 42 to 46 °C, open board, room temperature |
| Power | **not measured** |

## Long run

One hour, 1080p30, one client over TCP and Wi-Fi:

| | |
|---|---|
| Pictures received | 103,070, 28.63 fps on average (encoded: 28.67) |
| Restarts, stream reconnects, USB reconnects, Wi-Fi disconnects | 0 |
| Damaged USB pictures, pictures dropped by the camera's pipeline | 0 |
| Lost RTP packets | 0 |
| Longest gap between two pictures | 0.85 s |
| Free internal RAM, start / end | 82 / 82 KB, lowest 54 KB |
| Free PSRAM, start / end | 2681 / 2682 KB |
| Chip temperature | 45 to 46 °C |

Every 20 seconds: [measurements/soak-1h-wifi.csv](measurements/soak-1h-wifi.csv). **24 hours have not been tested yet.** To do it:

```sh
CAMERA_PASSWORD=... python3 tools/soak.py CAMERA --hours 24 --csv soak.csv
```

## Bottlenecks

1. **Decoding and encoding at 1080p** take 32 and 34 ms per picture. They run at the same time on different hardware, so the slower one sets the limit: calculated about 29.8 fps. There is no reserve for a webcam that really sends 30, and none for scaling: a sub stream would halve the main stream's rate at 1080p, which is why it is only offered up to 1280x720.
2. **Wi-Fi** stalls for 0.3 to 0.9 s now and then. Each client has a queue of 16 pictures (0.55 s); when it overflows, the client skips to the next key frame. Skipping is preferred to growing delay.
3. **Memory:** at 1080p about 80 KB internal RAM and 6.7 MB PSRAM stay free (2.6 MB when the tables above were made).

## What could improve this

- Ethernet on both sides. On the camera's side alone it halved the 95 % latency in most modes (above).
- 1080p25 or 720p30 where an even picture rate matters more than the maximum.
- A webcam that sends smaller JPEG pictures: at 15 fps the same webcam's pictures decode in 24.5 instead of 31.9 ms.
- H.264 directly from webcams that offer it (not implemented).

## Method

```sh
python3 tools/benchmark.py CAMERA --json modes.jsonl          # table above
python3 tests/device/event_latency.py CAMERA
python3 tests/device/settings_churn.py CAMERA 20
python3 tests/device/stalled_client.py CAMERA
python3 tests/device/abuse.py CAMERA
python3 tests/device/udp_source.py CAMERA
```

Rates, processing times, CPU load and memory come from `/api/v1/status` while one client plays; received pictures, losses and latency from the client, which compares arrival with the capture time in the RTP/RTCP timestamps. Raw values: [Wi-Fi](measurements/modes-wifi.jsonl), [Ethernet](measurements/modes-ethernet.jsonl).
