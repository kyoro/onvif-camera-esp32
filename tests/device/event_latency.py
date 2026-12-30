#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Measures the time from the HTTP motion trigger to its arrival at two PullMessages clients.

CAMERA_PASSWORD=... python tests/device/event_latency.py 192.168.1.50 [rounds]     (standard library only)
"""
import base64, hashlib, http.client, os, re, sys, threading, time, urllib.request

HOST = sys.argv[1]
ROUNDS = int(sys.argv[2]) if len(sys.argv) > 2 else 20
USER, PASSWORD = os.environ.get("CAMERA_USER", "admin"), os.environ["CAMERA_PASSWORD"]


def token():
    nonce, created = os.urandom(16), time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    digest = base64.b64encode(hashlib.sha1(nonce + created.encode() + PASSWORD.encode()).digest()).decode()
    ns = "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-"
    return (f'<w:Security xmlns:w="{ns}wssecurity-secext-1.0.xsd" xmlns:u="{ns}wssecurity-utility-1.0.xsd"><w:UsernameToken>'
            f'<w:Username>{USER}</w:Username><w:Password Type="{ns}username-token-profile-1.0#PasswordDigest">{digest}</w:Password>'
            f'<w:Nonce>{base64.b64encode(nonce).decode()}</w:Nonce><u:Created>{created}</u:Created></w:UsernameToken></w:Security>')


class Client:
    def __init__(self):
        self.http = http.client.HTTPConnection(HOST, timeout=20)
        self.url = "/onvif/event_service"
        self.url = "/" + re.search(r"Address>http://[^/]+/([^<]+)", self.call("<e:CreatePullPointSubscription/>"))[1]
        self.pull(1)  # initial state

    def call(self, body):
        self.http.request("POST", self.url, f'<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:e="http://www.onvif.org/ver10/events/wsdl"'
                          f' xmlns:n="http://docs.oasis-open.org/wsn/b-2"><s:Header>{token()}</s:Header><s:Body>{body}</s:Body></s:Envelope>',
                          {"Content-Type": "application/soap+xml"})
        r = self.http.getresponse()
        text = r.read().decode()
        assert r.status == 200, text
        return text

    def pull(self, seconds):
        text = self.call(f"<e:PullMessages><e:Timeout>PT{seconds}S</e:Timeout><e:MessageLimit>10</e:MessageLimit></e:PullMessages>")
        return re.findall(r'Name="State" Value="(\w+)"', text)


mgr = urllib.request.HTTPPasswordMgrWithDefaultRealm()
mgr.add_password(None, f"http://{HOST}/", USER, PASSWORD)
opener = urllib.request.build_opener(urllib.request.HTTPDigestAuthHandler(mgr))


def api(path, body, method="POST"):
    opener.open(urllib.request.Request(f"http://{HOST}/api/v1/{path}", body.encode(), method=method), timeout=20).read()


api("config", '{"motion_enabled":false}', "PUT")  # only our own events
api("events/motion", '{"active":false}')
try:
    clients = [Client(), Client()]
    times, wrong = [], 0
    for i in range(ROUNDS):
        want = "false" if i % 2 else "true"
        got = [None] * len(clients)

        def wait(k):
            states = clients[k].pull(5)
            got[k] = (time.perf_counter(), states)

        threads = [threading.Thread(target=wait, args=(k,)) for k in range(len(clients))]
        [t.start() for t in threads]
        time.sleep(0.3)
        t0 = time.perf_counter()
        api("events/motion", '{"active":%s}' % ("true" if want == "true" else "false"))
        [t.join() for t in threads]
        for t, states in got:
            wrong += states != [want]
            times.append((t - t0) * 1000)
    for c in clients:
        c.call("<n:Unsubscribe/>")
finally:
    api("config", '{"motion_enabled":true}', "PUT")
times.sort()
print(f"{len(times)} deliveries, {wrong} wrong; request sent to event received: median {times[len(times) // 2]:.0f} ms, "
      f"95% {times[int(len(times) * .95)]:.0f} ms, max {times[-1]:.0f} ms (includes the trigger's own HTTP round trips)")
