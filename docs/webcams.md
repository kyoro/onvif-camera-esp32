# Webcams

The camera needs an MJPEG mode with a width that is a multiple of 16, up to 1920x1088. Nothing is specific to one model.

| Camera | USB ID | Modes used | Result |
|---|---|---|---|
| UGREEN Camera | 0c45:2283 | MJPEG 1920x1080, 1280x720, 640x480 at 30, 25 and 15 fps | Works. Delivers 28.6 fps when 30 are asked for. All 11 controls work. |

Reports about other cameras are welcome: please add the `camera` part of `GET /api/v1/status` and whether the stream was stable. Cameras that only offer YUY2 or H.264 do not work.
