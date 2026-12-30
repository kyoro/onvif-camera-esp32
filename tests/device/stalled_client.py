#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Checks that a client which stops reading disturbs neither other clients nor a change of settings.

CAMERA_PASSWORD=... python3 tests/device/stalled_client.py 192.168.1.50     (standard library only)
"""
import os, sys, threading, time
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from camera import Api, Rtsp

host = sys.argv[1]
api = Api(host)
good = Rtsp(host)
list(good.frames(2))
stalled = [Rtsp(host), Rtsp(host)]  # these never read their pictures
seen = [t for t, *_ in good.frames(12)]
fps = (len(seen) - 1) / (seen[-1] - seen[0])
gap = max(b - a for a, b in zip(seen, seen[1:]))
want = api("config")["fps"]
print(f"with two stalled clients: {fps:.1f} fps, longest gap {gap * 1000:.0f} ms")
for s in stalled:
    s.close()
stalled = Rtsp(host)
time.sleep(1.5)
before = api("config")
threading.Timer(.5, lambda: api("config", {"gop": before["gop"] + 1}, "PUT")).start()
seen = [t for t, *_ in good.frames(8)]
change = max(b - a for a, b in zip(seen, seen[1:]))
print(f"changing the GOP with a stalled client: {change * 1000:.0f} ms without pictures")
api("config", {"gop": before["gop"]}, "PUT")
ok = fps > want * .85 and gap < 1.5 and change < 3
print("PASS" if ok else "FAIL")
sys.exit(not ok)
