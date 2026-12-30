#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Plays the camera for a long time and records whether it stays healthy.

CAMERA_PASSWORD=... python3 tools/soak.py 192.168.1.50 --hours 24 --csv soak.csv

Writes one CSV line a minute and a summary at the end (or after Ctrl-C). The exit code is 0 when the
camera did not restart, no picture gap was longer than 5 s and free memory did not keep falling.
"""
import argparse, csv, statistics, sys, threading, time
from camera import Api, Rtsp

a = argparse.ArgumentParser()
a.add_argument("host")
a.add_argument("--hours", type=float, default=24)
a.add_argument("--csv", default="soak.csv")
a.add_argument("--interval", type=float, default=60, help="seconds between CSV lines")
a = a.parse_args()
api = Api(a.host)
end = time.time() + a.hours * 3600
state = {"frames": 0, "last": time.time(), "gap": 0.0, "worst": 0.0, "reconnects": 0, "lost": 0}


def play():
    while time.time() < end:
        try:
            r = Rtsp(a.host)
            for now, *_ in r.frames(end - time.time()):
                gap = now - state["last"]
                state.update(frames=state["frames"] + 1, last=now, gap=max(state["gap"], gap), worst=max(state["worst"], gap))
            state["lost"] += r.lost
        except Exception as e:
            if time.time() < end:
                state["reconnects"] += 1
                print(time.strftime("%F %T"), "stream:", type(e).__name__, e, flush=True)
                time.sleep(1)


threading.Thread(target=play, daemon=True).start()
FIELDS = ["time", "uptime_s", "received_fps", "longest_gap_s", "camera_fps", "encoded_fps", "dropped", "bad_frames", "usb_reconnects",
          "wifi_disconnects", "rssi", "internal_free", "internal_min_free", "internal_largest", "psram_free", "temperature", "events_sent"]
rows, restarts, api_errors, last_up, t_last, n_last = [], 0, 0, 0, time.time(), 0
with open(a.csv, "w", newline="") as f:
    out = csv.writer(f)
    out.writerow(FIELDS)
    try:
        while time.time() < end:
            time.sleep(min(a.interval, max(0, end - time.time())))
            gap = max(state["gap"], time.time() - state["last"])
            now, n = time.time(), state["frames"]
            fps = (n - n_last) / (now - t_last)
            t_last, n_last, state["gap"] = now, n, 0.0
            state["worst"] = max(state["worst"], gap)
            try:
                s = api("status")
            except Exception as e:
                api_errors += 1
                print(time.strftime("%F %T"), "status:", type(e).__name__, e, flush=True)
                continue
            up, c, v, y, w = s["device"]["uptime_s"], s["camera"], s["video"], s["system"], s["network"]
            if up < last_up:
                restarts += 1
                print(time.strftime("%F %T"), "camera restarted, reason:", s["device"]["last_reset"], flush=True)
            last_up = up
            row = [time.strftime("%F %T"), up, round(fps, 2), round(gap, 2), v["camera_fps"], v["encoded_fps"], v["dropped"], c["bad_frames"],
                   c["reconnects"], w["wifi_disconnects"], w["rssi"], y["internal_free"], y["internal_min_free"], y["internal_largest"],
                   y["psram_free"], y.get("temperature"), s["events"]["sent"]]
            rows.append(row)
            out.writerow(row)
            f.flush()
    except KeyboardInterrupt:
        pass
if len(rows) < 2:
    sys.exit("too short")


def trend(name):  # median of the last quarter minus median of the first, ignoring the first line
    v = [r[FIELDS.index(name)] for r in rows[1:]] or [0]
    q = max(1, len(v) // 4)
    return (statistics.median(v[-q:]) - statistics.median(v[:q])) / 1024


ram, psram = trend("internal_free"), trend("psram_free")
print(f"{len(rows)} samples, {state['frames']} pictures, average {statistics.mean(r[2] for r in rows):.2f} fps\n"
      f"restarts {restarts}, stream reconnects {state['reconnects']}, failed status requests {api_errors}, "
      f"lost packets {state['lost']}, longest gap {state['worst']:.2f} s\n"
      f"free memory, end minus start: internal {ram:+.1f} KB, PSRAM {psram:+.1f} KB; lowest internal {rows[-1][FIELDS.index('internal_min_free')] / 1024:.0f} KB")
ok = not restarts and state["worst"] < 5 and ram > -8 and psram > -64
print("PASS" if ok else "CHECK THE CSV")
sys.exit(not ok)
