#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""RTP over UDP must come from the address the client connected to, also when the camera is on Wi-Fi and Ethernet.

CAMERA_PASSWORD=... python3 tests/device/udp_source.py ADDRESS [ADDRESS...]
"""
import collections, os, socket, sys, threading, time
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from camera import Rtsp

SECONDS = 20


class UdpRtsp(Rtsp):
    def __init__(self, host):
        while True:
            self.rtp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.rtp.bind(("", 0))
            port = self.rtp.getsockname()[1]
            self.rtcp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                if port % 2 == 0:
                    self.rtcp.bind(("", port + 1))
                    break
            except OSError:
                pass
        self.rtp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2 << 20)
        self.rtp.settimeout(3)
        self.ports = f"{port}-{port + 1}"
        super().__init__(host)

    def request(self, method, extra="", suffix=""):
        if method == "SETUP":
            extra = f"Transport: RTP/AVP;unicast;client_port={self.ports}\r\n"
        return super().request(method, extra, suffix)


def check(host, results):
    r = UdpRtsp(host)
    senders, seqs, end = collections.Counter(), [], time.time() + SECONDS
    while time.time() < end:
        try:
            p, a = r.rtp.recvfrom(2048)
        except socket.timeout:
            break
        senders[a[0]] += 1
        seqs.append(int.from_bytes(p[2:4], "big"))
    r.close()
    expected = (sum((b - a + 32768) % 65536 - 32768 for a, b in zip(seqs, seqs[1:])) + 1) if seqs else 0
    ok = set(senders) == {socket.gethostbyname(host)}
    results.append(ok)
    print(f"{'ok  ' if ok else 'FAIL'} {host}: from {dict(senders)}, lost {expected - len(set(seqs))} of {expected}", flush=True)


results = []
for h in sys.argv[1:]:  # one at a time, so that the loss figures do not influence each other
    check(h, results)
sys.exit(0 if results and all(results) else 1)
