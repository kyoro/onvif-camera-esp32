# SPDX-License-Identifier: Apache-2.0
"""Small HTTP and RTSP client for the camera, used by the other tools. Standard library only.

The password is read from CAMERA_PASSWORD, the user name from CAMERA_USER (default admin).
"""
import hashlib, http.client, json, os, re, socket, struct, time, urllib.request

USER = os.environ.get("CAMERA_USER", "admin")
PASSWORD = os.environ.get("CAMERA_PASSWORD", "")


class Api:
    def __init__(self, host):
        self.host = host
        manager = urllib.request.HTTPPasswordMgrWithDefaultRealm()
        manager.add_password(None, f"http://{host}/", USER, PASSWORD)
        self.opener = urllib.request.build_opener(urllib.request.HTTPDigestAuthHandler(manager))

    def __call__(self, path, body=None, method=None, timeout=10):
        data = json.dumps(body).encode() if body is not None else None
        url = f"http://{self.host}/api/v1/{path}"
        # The handler counts failed attempts over its lifetime, which breaks long runs.
        for h in self.opener.handlers:
            if hasattr(h, "reset_retry_count"):
                h.reset_retry_count()
        with self.opener.open(urllib.request.Request(url, data, method=method), timeout=timeout) as r:
            return json.loads(r.read() or b"null")

    def clock_offset(self):
        """(seconds the camera's clock is ahead of ours, uncertainty). GetSystemDateAndTime only has whole seconds,
        so this waits for the moment when the second changes."""
        body = ('<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope"><s:Body>'
                '<GetSystemDateAndTime xmlns="http://www.onvif.org/ver10/device/wsdl"/></s:Body></s:Envelope>')
        http_ = http.client.HTTPConnection(self.host, timeout=5)
        best, last = None, None
        end = time.time() + 20
        while time.time() < end and (not best or best[1] > .015):
            t0 = time.time()
            http_.request("POST", "/onvif/device_service", body, {"Content-Type": "application/soap+xml"})
            text = http_.getresponse().read().decode()
            t1 = time.time()
            f = [int(re.search(rf"<tt:{n}>(\d+)<", text)[1]) for n in ("Year", "Month", "Day", "Hour", "Minute", "Second")]
            second = __import__("calendar").timegm((*f, 0, 0, 0))
            if last and second != last[0]:  # the second changed between the two answers
                error = t1 - last[1]
                if best is None or error < best[1]:
                    best = (second - (t1 + last[1]) / 2, error / 2)
            last = (second, t0)
        return best


class Rtsp:
    """Plays a stream over TCP. frames() yields (arrival time, capture time or None, size, key frame)."""

    def __init__(self, host, stream="main", timeout=10):
        self.sock = socket.create_connection((host, 554), timeout)
        self.file = self.sock.makefile("rb")
        self.url, self.cseq, self.auth, self.session = f"rtsp://{host}:554/stream/{stream}", 0, None, None
        self.lost = 0
        self.request("OPTIONS")
        self.sdp = self.request("DESCRIBE", "Accept: application/sdp\r\n")[1].decode()
        self.request("SETUP", "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n", "/track1")
        self.request("PLAY", "Range: npt=0.000-\r\n")

    def request(self, method, extra="", suffix=""):
        for _ in range(2):
            self.cseq += 1
            url, head = self.url + suffix, ""
            if self.session:
                head += f"Session: {self.session}\r\n"
            if self.auth:
                md5 = lambda s: hashlib.md5(s.encode()).hexdigest()
                realm, nonce = self.auth
                digest = md5(f"{md5(f'{USER}:{realm}:{PASSWORD}')}:{nonce}:{md5(f'{method}:{url}')}")
                head += f'Authorization: Digest username="{USER}", realm="{realm}", nonce="{nonce}", uri="{url}", response="{digest}"\r\n'
            self.sock.sendall(f"{method} {url} RTSP/1.0\r\nCSeq: {self.cseq}\r\n{head}{extra}\r\n".encode())
            status, headers, body = self.response()
            if status == 401 and not self.auth:
                self.auth = [re.search(rf'{k}="([^"]*)"', headers["www-authenticate"])[1] for k in ("realm", "nonce")]
                continue
            if status != 200:
                raise RuntimeError(f"{method}: {status}")
            if "session" in headers:
                self.session = headers["session"].split(";")[0]
            return headers, body

    def response(self):
        while True:  # skip media that is already flowing
            first = self.file.read(1)
            if first != b"$":
                break
            self.file.read(struct.unpack(">BH", self.file.read(3))[1])
        if not first:
            raise ConnectionError("closed")
        status, headers = int((first + self.file.readline()).split()[1]), {}
        while (line := self.file.readline().strip()):
            k, v = line.decode().split(":", 1)
            headers.setdefault(k.lower(), v.strip())
        return status, headers, self.file.read(int(headers.get("content-length", 0)))

    def frames(self, seconds):
        end, seq, size, key, clock = time.time() + seconds, None, 0, False, None
        alive = time.time()
        while time.time() < end:
            head = self.file.read(1)
            if not head:
                raise ConnectionError("closed")
            if head != b"$":  # answer to a keep-alive
                while self.file.readline().strip():
                    pass
                continue
            channel, length = struct.unpack(">BH", self.file.read(3))
            p = self.file.read(length)
            now = time.time()
            if channel == 1:
                if p[1] == 200:  # sender report: wall clock and RTP time of the same moment
                    s, f, rtp = struct.unpack(">III", p[8:20])
                    clock = (s - 2208988800 + f / 2**32, rtp)
                continue
            n, rtp = struct.unpack(">HI", p[2:8])
            if seq is not None:
                self.lost += (n - seq - 1) & 0xFFFF
            seq = n
            size += length - 12
            nal = p[12] & 31
            key |= nal == 5 or (nal == 28 and p[13] & 31 == 5)
            if p[1] & 0x80:
                captured = None
                if clock:
                    d = (rtp - clock[1]) & 0xFFFFFFFF
                    captured = clock[0] + (d - (d >> 31 << 32)) / 90000
                yield now, captured, size, key
                size, key = 0, False
            if now - alive > 20:
                alive = now
                self.cseq += 1
                self.sock.sendall(f"OPTIONS {self.url} RTSP/1.0\r\nCSeq: {self.cseq}\r\n\r\n".encode())

    def close(self):
        self.file.close()
        self.sock.close()
