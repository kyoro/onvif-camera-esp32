# Configuration

Settings are changed on the web page or with `PUT /api/v1/config` and stored on the device. They apply at once.

| Setting | Default | Meaning |
|---|---|---|
| `wifi_ssid`, `wifi_password` | – | 2.4 GHz only (ESP32-C6) |
| `static_ip`, `ip`, `netmask`, `gateway`, `dns` | off | Otherwise DHCP. Applies to Wi-Fi if a network name is set, else to Ethernet |
| `ntp_server` | `pool.ntp.org` | Used after a server named by DHCP |
| `camera_name`, `username`, `password` | –, `admin`, – | One account for web page, ONVIF and RTSP. The password needs 8 characters. |
| `width`, `height`, `fps` | 1920, 1080, 30 | The nearest MJPEG mode of the camera is used |
| `bitrate_kbps` | 4000 | |
| `gop` | 30 | Pictures between key frames |
| `qp_min`, `qp_max` | 18, 45 | Quality limits, lower is better |
| `sub_stream`, `sub_bitrate_kbps` | off, 512 | Second stream at half size, only for pictures up to 1280 wide |
| `motion_enabled`, `motion_sensitivity`, `motion_hold_ms` | on, 50, 5000 | Built-in motion detection |

## HTTP API

HTTP Digest, except for the page itself while no password is set.

| Request | Purpose |
|---|---|
| `GET /snapshot.jpg` | Newest picture as the camera sent it |
| `GET /api/v1/status`, `/api/v1/tasks` | Measurements, ONVIF calls received, CPU per task |
| `GET`, `PUT /api/v1/config` | Settings. Passwords are never returned. |
| `GET`, `PUT /api/v1/controls` | Exposure, gain, white balance and so on, as far as the camera has them |
| `POST /api/v1/events/motion` | `{"active":true,"duration_ms":10000}` |
| `POST /api/v1/events/input` | `{"input":0,"active":true}` |
| `POST /api/v1/actions/restart`, `replug`, `drop-wifi`, `factory-reset` | |
| `POST /api/v1/ota` | Firmware file as body |

```sh
curl --digest -u admin -H 'Content-Type: application/json' \
     -d '{"active":true,"duration_ms":10000}' http://CAMERA/api/v1/events/motion
```

## Serial console

115200 baud: `wifi NAME [PASSWORD]`, `password NEW`, `status`, `factory-reset`, `restart`.

## Security

- Without a password ONVIF, RTSP and snapshots refuse everyone; only the page to set one is open. Set it right after the first start.
- **Do not make the camera reachable from the internet.** HTTP and RTSP are not encrypted, and Digest uses MD5 as the standards require. Use a VPN.
- A login overheard on the network does not work from another address or for another HTTP request. The content of a request is not protected, though, and neither is the video.
- Passwords are not logged. They are stored unencrypted in flash, and a core dump in flash can contain them. Someone with the board in hand can read them unless flash encryption is set up, which this project does not do.
