#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Changes the video settings again and again and checks that video comes back each time.

CAMERA_PASSWORD=... python3 tests/device/settings_churn.py 192.168.1.50 [rounds]     (standard library only)
"""
import os, random, re, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from camera import Api, Rtsp

host, rounds = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 12
api = Api(host)
before = api("config")
keys = ("width", "height", "fps", "gop", "bitrate_kbps", "sub_stream", "qp_max")
uptime, times, failed = api("status")["device"]["uptime_s"], [], 0
random.seed(1)
try:
    for i in range(rounds):
        w, h = random.choice([(1920, 1080), (1920, 1080), (1280, 720), (640, 480)])
        c = {"width": w, "height": h, "fps": random.choice([30, 15]), "gop": random.choice([30, 60]), "qp_max": random.choice([45, 40]),
             "bitrate_kbps": random.choice([2000, 4000]), "sub_stream": random.random() < .4}
        api("config", c, "PUT")
        t = time.time()
        while time.time() - t < 15:
            try:
                r = Rtsp(host)
                ok = re.search(rf"\b{w}[-, ]{h}\b", r.sdp) and len([1 for _ in zip(range(10), r.frames(5))]) == 10
                r.close()
                if ok:
                    break
            except (RuntimeError, OSError):
                time.sleep(.2)
        else:
            failed += 1
            print("no video:", c)
        times.append(time.time() - t)
finally:
    api("config", {k: before[k] for k in keys}, "PUT")
s = api("status")
print(f"{rounds} changes, {failed} without video, ten pictures after {sum(times) / len(times):.1f} s on average, {max(times):.1f} s at most; "
      f"free internal {s['system']['internal_free'] // 1024} KB, PSRAM {s['system']['psram_free'] // 1024} KB")
sys.exit(failed > 0 or s["device"]["uptime_s"] < uptime)
