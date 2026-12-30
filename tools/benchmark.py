#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Measures the camera in several modes and prints a Markdown table.

CAMERA_PASSWORD=... python3 tools/benchmark.py 192.168.1.50 [--seconds 12] [--modes 1080p30,720p30] [--sub]

Each mode is played over RTSP/TCP by this computer. The settings are put back afterwards.
"Capture to client" uses RTCP sender reports and needs both clocks set by NTP; it runs from the arrival
of the picture's first USB data to the arrival of its last RTP packet, so it contains neither the
camera's own exposure and compression nor the player.
"""
import argparse, json, statistics, sys, time
from camera import Api, Rtsp

MODES = {"1080p30": (1920, 1080, 30), "1080p25": (1920, 1080, 25), "1080p15": (1920, 1080, 15),
         "720p30": (1280, 720, 30), "720p15": (1280, 720, 15), "480p30": (640, 480, 30)}
a = argparse.ArgumentParser()
a.add_argument("host")
a.add_argument("--seconds", type=float, default=12)
a.add_argument("--modes", default=",".join(MODES))
a.add_argument("--sub", action="store_true", help="also enable and play the sub stream")
a.add_argument("--json", help="append the raw results to this file")
a = a.parse_args()
api = Api(a.host)
before = api("config")
offset, uncertainty = api.clock_offset()
print(f"clock offset {offset * 1000:.0f} ms, corrected; latency is uncertain by {uncertainty * 1000:.0f} ms\n", file=sys.stderr)
print("| Mode | Camera fps | Encoded fps | Received fps | JPEG decode ms | H.264 encode ms | In the camera ms | "
      "Capture to client ms (median / 95 %) | kbit/s | Lost packets | Dropped pictures | CPU 0 / 1 % | "
      "Internal RAM free KB | PSRAM free KB |\n" + "|---" * 14 + "|")
try:
    for name in a.modes.split(","):
        w, h, fps = MODES[name]
        api("config", {"width": w, "height": h, "fps": fps, "sub_stream": a.sub}, "PUT")
        time.sleep(3)
        for _ in range(40):
            v = api("status")["video"]
            if (v["width"], v["height"]) == (w, h) and v["encoded_fps"] > 0:
                break
            time.sleep(0.5)
        else:
            print(f"| {name} | no video |")
            continue
        client = Rtsp(a.host)
        sub = Rtsp(a.host, "sub") if a.sub and v["sub_width"] else None
        list(client.frames(3))  # let the rates settle
        dropped = api("status")["video"]["dropped"]
        got = list(client.frames(a.seconds))
        s = api("status")
        client.close()
        if sub:
            sub.close()
        v, y = s["video"], s["system"]
        span = got[-1][0] - got[0][0]
        lat = sorted((t - c + offset) * 1000 for t, c, *_ in got if c)
        r = {"mode": name, "latency_uncertainty_ms": uncertainty * 1000, "sub": a.sub, "received_fps": (len(got) - 1) / span, "kbps": sum(g[2] for g in got[1:]) * 8 / span / 1000,
             "latency_ms": [statistics.median(lat), lat[int(len(lat) * .95)]], "lost": client.lost, "dropped": v["dropped"] - dropped, "video": v, "system": y, "rssi": s["network"]["rssi"]}
        if a.json:
            open(a.json, "a").write(json.dumps(r) + "\n")
        print(f"| {name} | {v['camera_fps']} | {v['encoded_fps']} | {r['received_fps']:.1f} | {v['decode_us']['avg'] / 1000:.1f} | "
              f"{v['encode_us']['avg'] / 1000:.1f} | {v['latency_us']['avg'] / 1000:.0f} | {r['latency_ms'][0]:.0f} / {r['latency_ms'][1]:.0f} | "
              f"{r['kbps']:.0f} | {client.lost} | {r['dropped']} | {y['cpu_percent'][0]:.0f} / {y['cpu_percent'][1]:.0f} | "
              f"{y['internal_free'] // 1024} | {y['psram_free'] // 1024} |", flush=True)
finally:
    api("config", {k: before[k] for k in ("width", "height", "fps", "sub_stream")}, "PUT")
