# ztOS Wi-Fi location

Location1 provides one-shot approximate positioning for the signed-in account. It runs on demand on the session bus, independently of the map renderer and GNSS. The base image supplies NetworkManager, python-dbus and python-gobject. The activation file and service live in os/overlay. Apps built with the SDK include ztos.location.

## Consent and scope

Wi-Fi location starts off. The optional Wi-Fi location quick action in Action Centre and **Maps → offline → location services** control the same preference. The switch does not affect GPS, Wi-Fi connectivity, map streaming or motion sensors.

An account opt-in permits requests by clients sharing that session. The preference is a private regular file at ~/.config/ztmetro/network-location containing the two bytes 1 and LF. Its inode and change time bind in-flight requests and cache entries to one grant. Removing it revokes consent for future requests. Revocation cannot recall an already transmitted request. Apps sharing the same Unix user are trusted. This is not a permission boundary between those apps.

The service uses NetworkManager's scan cache. If stale it may request a refresh. If the service lacks interactive seat privileges the SDK can ask NetworkManager from the foreground app once. Neither path turns on Wi-Fi or elevates privileges.

The service requires two distinct, recent, globally administered unicast BSSIDs. It excludes hidden networks and names ending in _nomap. It sends at most 12 AP identifiers, ages and available frequencies to [beaconDB](https://beacondb.net/) over HTTPS. Signal strength only orders observations locally. There are no submissions, SSIDs, GPS readings, device identifiers, Bluetooth or cell tower inputs. The provider sees the network address and client user agent. See its [privacy notice](https://beacondb.net/privacy/). Revisit the provider's deployment guidance before making this a default service.

## SDK

On a worker thread, after the person explicitly requests a location, call

```python
from ztos import location

status, estimate = location.locate()
if estimate and estimate.fresh():
    show_area(estimate.latitude, estimate.longitude, estimate.accuracy)
```

Marshal the result back to the UI thread. Check freshness and the permission identity again before display. Discard results on revocation, backgrounding or arrival of a GNSS fix. Use the radius for approximate display only. Do not feed this estimate to route matching.

The object /org/ztos/Location1 exports org.ztos.Location1.Locate() on bus name org.ztos.Location1. Its return signature is sdddd for status, latitude, longitude, accuracy radius in metres and the oldest observation time in CLOCK_BOOTTIME seconds. Use coordinates only for ok. Failure statuses are disabled, no-wifi, no-match, unavailable, scan-needed and busy. Wi-Fi matches with a reported fallback or a radius above 5 km are rejected. IP fallback is explicitly disabled in the request. Coverage and accuracy are experimental.

Concurrent requests share a worker. Provider attempts are spaced at least 20 seconds apart, with a short in-memory cache. There are no persistent location records or broadcast signals. The service exits after about one idle minute. The SDK rejects observations older than a minute, including time spent suspended.

## Checks

From the repository root run

```sh
dbus-run-session -- python3 -B services/location/test_location.py
cc -std=c11 -Wall -o /tmp/ztos-location-switch ztmetro/tests/location.c
/tmp/ztos-location-switch
```

These use temporary homes, synthetic observations and a mocked HTTPS connection. To check activation on a phone with Wi-Fi location **off**, run

```sh
busctl --user call org.ztos.Location1 /org/ztos/Location1 org.ztos.Location1 Locate
```

Expect disabled and four zeros. On an opted-in phone this command requests a real estimate.
