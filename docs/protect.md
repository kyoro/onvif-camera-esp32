# UniFi Protect

> **Not verified.** No Protect console was available. Nothing on this page was tried with Protect; the camera was only checked with other ONVIF and RTSP clients.

## Expected steps

1. Set a password and check that the clock is set (`time_synced` on the status page). ONVIF logins depend on the time.
2. In Protect, enable third-party cameras (reported to exist since Protect 5.0.33).
3. If the camera is not found by itself, add it by IP address with the camera's user name and password.
4. Leave events enabled before adopting. Protect is said to notice an event service only during adoption.

## What others report about Protect 7.2

From [onvif-events-bridge](https://github.com/jwallen2139/onvif-events-bridge); not confirmed here:

| Behaviour | What the firmware does |
|---|---|
| Subscribes without a topic filter | Sends all topics |
| Uses `CreatePullPointSubscription`, `PullMessages`, `Renew`, `Unsubscribe` | Supported |
| Reads `GetEventProperties` about once a minute | Supported |
| Files every event as "motion" | – |
| Motion that never ends hides later events | Motion ends after 10 minutes at the latest |

## If you try it

Please open an issue with the Protect version, what worked, and `onvif_calls` and `rtsp.clients` from `GET /api/v1/status`. They list the calls Protect made; remove addresses if you like. Things to check: discovery, adoption, live view, recording over an hour, motion events on the timeline, behaviour after a camera restart and after an address change.
