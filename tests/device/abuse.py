#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""What somebody without a password can do to the camera: idle and slow connections, reused logins.
Usage: CAMERA_PASSWORD=... abuse.py CAMERA"""
import hashlib, os, re, socket, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from camera import Rtsp

host = sys.argv[1]
user, password = os.environ.get("CAMERA_USER", "admin"), os.environ["CAMERA_PASSWORD"]
failed = []


def check(name, ok, detail=""):
    print("ok  " if ok else "FAIL", name, detail)
    if not ok:
        failed.append(name)


def http(text, timeout=10):
    s = socket.create_connection((host, 80), timeout)
    s.sendall(text.encode())
    answer = b""
    while b"\r\n\r\n" not in answer:
        part = s.recv(4096)
        if not part:
            break
        answer += part
    s.close()
    return answer.decode(errors="replace")


# A login for one request must not work for another.
md5 = lambda t: hashlib.md5(t.encode()).hexdigest()
nonce = re.search('nonce="([^"]+)"', http(f"GET /api/v1/status HTTP/1.1\r\nHost: {host}\r\n\r\n"))[1]
uri = "/api/v1/status"
response = md5(f"{md5(f'{user}:onvif-camera:{password}')}:{nonce}:00000001:x:auth:{md5('GET:' + uri)}")
login = f'Authorization: Digest username="{user}", realm="onvif-camera", nonce="{nonce}", uri="{uri}", qop=auth, nc=00000001, cnonce="x", response="{response}"'
check("login works for its request", " 200 " in http(f"GET {uri} HTTP/1.1\r\nHost: {host}\r\n{login}\r\n\r\n").split("\r\n")[0])
check("and for no other", " 401 " in http(f"GET /api/v1/config HTTP/1.1\r\nHost: {host}\r\n{login}\r\n\r\n").split("\r\n")[0])

# RTSP connections that never log in must not take all places.
idle = [socket.create_connection((host, 554), 5) for _ in range(5)]
for s in idle:
    s.sendall(b"OPTIONS * RTSP/1.0\r\nCSeq: 1\r\n\r\n")
time.sleep(.5)
try:
    client = Rtsp(host)
    n = len(list(client.frames(3)))
    client.close()
    check("RTSP with five idle connections", n > 60, f"{n} pictures in 3 s")
except Exception as e:
    check("RTSP with five idle connections", False, repr(e))
for s in idle:
    s.close()

# A request that arrives a byte at a time must not block the web server for long.
for name, head in (("body", f"POST /onvif/device_service HTTP/1.1\r\nHost: {host}\r\nContent-Length: 16000\r\n\r\n"),
                   ("header", "GET / HTTP/1.1\r\nX: "),
                   ("refused upload", f"POST /api/v1/ota HTTP/1.1\r\nHost: {host}\r\nContent-Length: 2000000000\r\n\r\n")):
    slow = socket.create_connection((host, 80), 5)
    slow.sendall(head.encode())
    start, blocked = time.time(), None
    probe = socket.create_connection((host, 80), 40)
    probe.sendall(f"GET / HTTP/1.1\r\nHost: {host}\r\n\r\n".encode())
    probe.settimeout(1)
    while time.time() - start < 40 and blocked is None:
        try:
            slow.sendall(b"a")
        except OSError:
            pass
        try:
            if probe.recv(100):
                blocked = time.time() - start
        except TimeoutError:
            pass
    slow.close()
    probe.close()
    check(f"slow {name}", blocked is not None and blocked < 25, f"others waited {blocked or 40:.0f} s")

print("FAILED: " + ", ".join(failed) if failed else "PASS")
sys.exit(bool(failed))
