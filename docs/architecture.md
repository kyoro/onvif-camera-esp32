# Architecture

```mermaid
flowchart LR
  cam[USB webcam] -->|MJPEG| uvc[camera_uvc]
  uvc -->|JPEG buffer| dec[JPEG decoder]
  dec -->|YUV 4:2:0| enc[H.264 encoder]
  enc -->|shared picture| rtsp[rtsp_server]
  dec -. single rows .-> md[motion_detector / your tap]
  md --> ev[onvif_events]
  http[HTTP API, C API] --> ev
  ev --> onvif[onvif_server]
  uvc -. newest JPEG .-> snap[/snapshot.jpg/]
  rtsp --> net[network_manager: Wi-Fi or Ethernet]
  onvif --> net
```

## Pictures

- Every buffer comes from a fixed pool (`frame_pool`) and is reference-counted. Pixels are never copied by the CPU: USB driver buffer → decoder DMA → raw buffer → encoder DMA → H.264 → `writev()`/`sendmsg()`. Only the finished H.264 picture is copied, into a block of its size, so that waiting pictures do not each occupy the largest possible size.
- The memory behind these pools is set aside at start for 1080p (24 MB PSRAM, 160 KB internal), so changing the settings cannot fail because of fragmentation. Before each picture the encoder checks that the largest possible result would fit. About 6.7 MB PSRAM and 85 KB internal RAM stay free for everything else.
- Between two stages there is a queue of one. If a stage is late, the older picture is replaced, so delay never builds up.
- Decoder and encoder run at the same time on different pictures. At 1080p both need about 32 ms per picture; one after the other they would reach 15 fps.
- All RTSP clients share one encoded stream. Each has a short queue of references. If a client's queue overflows, its queue is emptied and it continues at the next key frame. A client that stops reading is dropped after 5 s, or after 0.7 s when the encoder waits for its buffer.

## Tasks

| Task | Core | Priority | Work |
|---|---|---|---|
| USB host, UVC | any / 0 | 19 / 20 | Late handling loses isochronous data |
| encode | 1 | 17 | Waits for the encoder, hands pictures to clients |
| decode | 1 | 16 | Waits for the decoder, rebuilds on changes |
| rtsp_client (one per client) | 0 | 12 | RTP packets and requests |
| camera | any | 10 | Opens and reopens the camera |
| httpd, discovery | any | 5 | ONVIF, web page. `PullMessages` waits without occupying the server. |
| tap | 1 | 4 | Motion detection, user callbacks |
| supervisor | any | 3 | Measurements every 5 s, restart if stuck |

## Components

| Component | Purpose |
|---|---|
| `camera_uvc` | USB camera; `video_source.h` is the interface another source would implement |
| `video_encoder` | JPEG decoder and H.264 encoder, thin wrappers |
| `video_pipeline` | Pools, tasks, subscribers, taps |
| `rtp_h264` | RTP/RTCP packets and SPS, plain C |
| `rtsp_server` | RTSP over TCP and UDP |
| `onvif_server`, `onvif_discovery`, `onvif_events` | SOAP services, WS-Discovery, event state |
| `xml_lite` | XML reader without allocation; refuses DTDs |
| `motion_detector` | Background comparison on 64x36 cells |
| `http_server` | Shared web server, Digest and WS-Security checks |
| `network_manager` | Wi-Fi, setup access point, Ethernet, SNTP, mDNS |
| `app_config` | Settings in NVS, change listeners |
| `diagnostics` | Status, health supervision |
| `web_config` | Web page, HTTP API, firmware update |

## Recovery

| Fault | Reaction |
|---|---|
| Camera unplugged | Stream stops, clients stay connected, camera is reopened when it returns |
| No frames for some seconds | Reopen, then power-cycle the USB port |
| Camera does not come back after that | Power-cycle again every 30 s |
| Encoder without output for 30 s, camera silent for 300 s | Restart |
| Task blocked for 20 s, crash | Restart; core dump is kept in flash |
| Wi-Fi lost | Reconnect; restart after 600 s offline, or when the Wi-Fi chip has not answered for 5 minutes |
| HTTP request or answer that takes too long (10 s, 20 s) | Connection closed; firmware uploads may take 300 s |
| RTSP connections without login | Closed after 30 s, or at once when a place is needed |
| New firmware does not reach the network within 300 s, or crashes | Previous firmware comes back |

## Adding your own trigger

From any task: `onvif_event_trigger_motion(ms)`, `onvif_event_set_motion(bool)` or `onvif_event_set_digital_input(id, bool)`.
For pictures: `video_pipeline_add_tap()` with a `camera_frame_callback_t`. [`examples/frame_hook`](../examples/frame_hook/frame_hook.c) shows both. Without a tap nothing is computed. GRAY8 is cheap; the RGB formats use the scaler: once a second cost nothing measurable at 1080p, but every picture would halve the frame rate there.
