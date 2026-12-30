#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercises a camera's ONVIF services with onvif-zeep-async, which validates against the WSDL.

pip install onvif-zeep-async
CAMERA_USER=admin CAMERA_PASSWORD=... python tests/device/onvif_check.py 192.168.1.50
"""
import asyncio, datetime as dt, hashlib, os, re, socket, struct, sys, time, urllib.error, urllib.request, uuid
from onvif import ONVIFCamera
import onvif

HOST = sys.argv[1]
USER, PASSWORD = os.environ.get("CAMERA_USER", "admin"), os.environ["CAMERA_PASSWORD"]
failed = 0


def check(name, ok, detail=""):
    global failed
    failed += not ok
    print(("ok    " if ok else "FAIL  ") + name + (f": {detail}" if detail != "" else ""))


def discover(types="dn:NetworkVideoTransmitter", scopes="", body=None, wait=2.0):
    mid = f"uuid:{uuid.uuid4()}"
    body = body or f"<d:Probe><d:Types>{types}</d:Types><d:Scopes>{scopes}</d:Scopes></d:Probe>"
    action = "Resolve" if "<d:Resolve>" in body else "Probe"
    msg = f"""<?xml version="1.0"?><e:Envelope xmlns:e="http://www.w3.org/2003/05/soap-envelope" xmlns:w="http://schemas.xmlsoap.org/ws/2004/08/addressing" xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery" xmlns:dn="http://www.onvif.org/ver10/network/wsdl"><e:Header><w:MessageID>{mid}</w:MessageID><w:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery</w:To><w:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/{action}</w:Action></e:Header><e:Body>{body}</e:Body></e:Envelope>"""
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); probe.connect((HOST, 9)); own = probe.getsockname()[0]
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(own))
    s.settimeout(0.3)
    end = time.time() + wait
    n = 0
    while time.time() < end:
        if n < 3:  # multicast over Wi-Fi gets lost
            s.sendto(msg.encode(), ("239.255.255.250", 3702)); n += 1
        try:
            data, src = s.recvfrom(65535)
            if src[0] == HOST:
                text = data.decode()
                return text if mid in text else None
        except socket.timeout:
            pass
    return None


def raw(body, path="device_service", header=""):
    data = f'<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope"><s:Header>{header}</s:Header><s:Body>{body}</s:Body></s:Envelope>'
    return post(data.encode(), path)


def post(data, path="device_service"):
    r = urllib.request.Request(f"http://{HOST}/onvif/{path}", data, {"Content-Type": "application/soap+xml"})
    try:
        with urllib.request.urlopen(r, timeout=10) as f:
            return f.status, f.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


def discovery_checks():
    m = discover()
    check("discovery Probe", bool(m) and f"http://{HOST}/onvif/device_service" in m)
    addr = re.search(r"urn:uuid:[0-9a-f-]{36}(?=</a:Address>)", m or "")
    check("discovery other type is ignored", discover("dn:Printer", wait=1) is None)
    check("discovery scope", bool(discover(scopes="onvif://www.onvif.org/hardware")))
    check("discovery other scope is ignored", discover(scopes="onvif://www.onvif.org/hardware/XYZ", wait=1) is None)
    if addr:
        m = discover(body=f'<d:Resolve><w:EndpointReference><w:Address>{addr[0]}</w:Address></w:EndpointReference></d:Resolve>')
        check("discovery Resolve", bool(m) and "ResolveMatch" in m)


def security_checks():
    dev = 'xmlns="http://www.onvif.org/ver10/device/wsdl"'
    code, _ = raw(f"<GetSystemDateAndTime {dev}/>")
    check("time without credentials", code == 200, code)
    for op, ns in (("GetDeviceInformation", dev), ("GetProfiles", 'xmlns="http://www.onvif.org/ver10/media/wsdl"'),
                   ("CreatePullPointSubscription", 'xmlns="http://www.onvif.org/ver10/events/wsdl"'), ("NoSuchThing", dev)):
        code, text = raw(f"<{op} {ns}/>")
        check(f"{op} without credentials is refused", code == 401 and "NotAuthorized" in text, code)
    code, _ = post(b'<!DOCTYPE x [<!ENTITY a "b">]><x>&a;</x>')
    check("DTD is refused", code == 400, code)
    code, _ = post(b"<a><b></a>")
    check("broken XML is refused", code == 400, code)
    code, _ = post(b"<a>" + b" " * 20000 + b"</a>")
    check("oversized request is refused", code == 413, code)
    try:
        urllib.request.urlopen(f"http://{HOST}/snapshot.jpg", timeout=5)
        check("snapshot without credentials is refused", False)
    except urllib.error.HTTPError as e:
        check("snapshot without credentials is refused", e.code == 401, e.code)


async def main():
    discovery_checks()
    security_checks()
    wsdl = os.path.join(os.path.dirname(onvif.__file__), "wsdl")
    cam = ONVIFCamera(HOST, 80, USER, PASSWORD, wsdl)
    await cam.update_xaddrs()
    check("services found", len(cam.xaddrs) >= 3, sorted(k.split("/")[-2] for k in cam.xaddrs))
    dev = await cam.create_devicemgmt_service()
    info = await dev.GetDeviceInformation()
    check("GetDeviceInformation", bool(info.SerialNumber), f"{info.Manufacturer} {info.Model} {info.FirmwareVersion}")
    t = (await dev.GetSystemDateAndTime()).UTCDateTime
    at = dt.datetime(t.Date.Year, t.Date.Month, t.Date.Day, t.Time.Hour, t.Time.Minute, t.Time.Second, tzinfo=dt.timezone.utc)
    off = abs((dt.datetime.now(dt.timezone.utc) - at).total_seconds())
    check("clock", off < 5, f"{off:.1f} s off")
    for op in ("GetHostname", "GetScopes", "GetNetworkInterfaces", "GetDNS", "GetNTP", "GetNetworkProtocols",
               "GetNetworkDefaultGateway", "GetServiceCapabilities", "GetUsers", "GetDiscoveryMode"):
        check(op, (await getattr(dev, op)()) is not None)
    check("GetCapabilities", (await dev.GetCapabilities({"Category": "All"})).Events.WSPullPointSupport is True)
    check("GetServices", len(await dev.GetServices({"IncludeCapability": True})) == 3)

    media = await cam.create_media_service()
    profiles = await media.GetProfiles()
    p = profiles[0]
    r = p.VideoEncoderConfiguration.Resolution
    check("GetProfiles", bool(profiles), f"{[x.token for x in profiles]}, {r.Width}x{r.Height}")
    for op, args in (("GetProfile", {"ProfileToken": p.token}), ("GetVideoSources", {}), ("GetVideoSourceConfigurations", {}),
                     ("GetVideoSourceConfiguration", {"ConfigurationToken": p.VideoSourceConfiguration.token}),
                     ("GetVideoSourceConfigurationOptions", {}), ("GetVideoEncoderConfigurations", {}),
                     ("GetCompatibleVideoEncoderConfigurations", {"ProfileToken": p.token}),
                     ("GetGuaranteedNumberOfVideoEncoderInstances", {"ConfigurationToken": p.VideoSourceConfiguration.token}),
                     ("GetServiceCapabilities", {})):
        check(op, (await getattr(media, op)(args)) is not None)
    token = p.VideoEncoderConfiguration.token
    opts = await media.GetVideoEncoderConfigurationOptions({"ConfigurationToken": token})
    check("GetVideoEncoderConfigurationOptions", len(opts.H264.ResolutionsAvailable) > 0,
          [f"{x.Width}x{x.Height}" for x in opts.H264.ResolutionsAvailable])
    conf = await media.GetVideoEncoderConfiguration({"ConfigurationToken": token})
    old = conf.RateControl.BitrateLimit
    conf.RateControl.BitrateLimit = 3000
    await media.SetVideoEncoderConfiguration({"Configuration": conf, "ForcePersistence": True})
    got = await media.GetVideoEncoderConfiguration({"ConfigurationToken": token})
    check("SetVideoEncoderConfiguration", got.RateControl.BitrateLimit == 3000)
    conf.RateControl.BitrateLimit = old
    await media.SetVideoEncoderConfiguration({"Configuration": conf, "ForcePersistence": True})
    conf.Resolution.Width = 1234
    try:
        await media.SetVideoEncoderConfiguration({"Configuration": conf, "ForcePersistence": True})
        check("impossible resolution is refused", False)
    except Exception as e:
        check("impossible resolution is refused", "resolution" in str(e), e)
    setup = {"Stream": "RTP-Unicast", "Transport": {"Protocol": "RTSP"}}
    uri = await media.GetStreamUri({"StreamSetup": setup, "ProfileToken": p.token})
    check("GetStreamUri", uri.Uri.startswith("rtsp://"), uri.Uri)
    snap = (await media.GetSnapshotUri({"ProfileToken": p.token})).Uri
    m = urllib.request.HTTPPasswordMgrWithDefaultRealm()
    m.add_password(None, f"http://{HOST}/", USER, PASSWORD)
    try:
        data = urllib.request.build_opener(urllib.request.HTTPDigestAuthHandler(m)).open(snap, timeout=10).read()
        check("snapshot", data[:2] == b"\xff\xd8" and b"\xff\xc4" in data[:2000], f"{len(data)} bytes")
    except Exception as e:
        check("snapshot", False, e)

    ev = await cam.create_events_service()
    props = await ev.GetEventProperties()
    check("GetEventProperties", props.FixedTopicSet is True)
    pull = await cam.create_pullpoint_manager(dt.timedelta(seconds=60), lambda: None)
    svc = pull.get_service()
    msgs = (await svc.PullMessages({"Timeout": dt.timedelta(seconds=5), "MessageLimit": 10})).NotificationMessage
    check("initial events", len(msgs) == 4, [m.Topic._value_1 for m in msgs])
    t0 = time.time()
    quiet = (await svc.PullMessages({"Timeout": dt.timedelta(seconds=2), "MessageLimit": 10})).NotificationMessage
    check("PullMessages waits", not quiet and 1.8 < time.time() - t0 < 4, f"{time.time() - t0:.2f} s, {len(quiet)} events")
    waiting = asyncio.create_task(svc.PullMessages({"Timeout": dt.timedelta(seconds=5), "MessageLimit": 10}))
    await asyncio.sleep(0.3)
    t0 = time.time()
    await dev.GetHostname()
    check("other requests while a pull waits", time.time() - t0 < 1.5, f"{time.time() - t0:.2f} s")
    await waiting
    sub = await cam.create_subscription_service("PullPointSubscription")
    check("Renew", (await sub.Renew({"TerminationTime": "PT2M"})) is not None)
    await sub.Unsubscribe()
    try:
        await svc.PullMessages({"Timeout": dt.timedelta(seconds=1), "MessageLimit": 1})
        check("pull after Unsubscribe is refused", False)
    except Exception as e:
        check("pull after Unsubscribe is refused", "expired" in str(e), e)
    await cam.close()


asyncio.run(main())
print(f"{failed} failed" if failed else "all passed")
sys.exit(failed > 0)
