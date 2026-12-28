# SPDX-License-Identifier: GPL-2.0-or-later
"""One-shot Wi-Fi positioning on the user's session bus. No location signals."""

import http.client
import json
import math
import os
import re
import stat
import threading
import time
from pathlib import Path

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

NAME = "org.ztos.Location1"
PATH = "/org/ztos/Location1"
NM = "org.freedesktop.NetworkManager"
WIRELESS = NM + ".Device.Wireless"
MAX_AGE = 30
INTERVAL = 20


def now():
    return time.clock_gettime(time.CLOCK_BOOTTIME)


def grant():
    """Bind each request and cache entry to one uninterrupted opt-in."""
    path = Path.home() / ".config/ztmetro/network-location"
    try:
        st = path.lstat()
        if (
            stat.S_ISREG(st.st_mode)
            and st.st_uid == os.getuid()
            and stat.S_IMODE(st.st_mode) == 0o600
            and st.st_size == 2
            and path.read_bytes() == b"1\n"
        ):
            return st.st_ino, st.st_ctime_ns
    except OSError:
        pass
    return None


def select_points(objects, when):
    points = {}
    for obj in objects.values():
        ap = obj.get(NM + ".AccessPoint")
        if not ap or ap.get("Mode") != 2:
            continue
        ssid = bytes(ap.get("Ssid", b""))
        mac = str(ap.get("HwAddress", "")).lower()
        if (
            not ssid.strip(b"\0")
            or ssid.lower().endswith(b"_nomap")
            or not re.fullmatch(r"(?:[a-f0-9]{2}:){5}[a-f0-9]{2}", mac)
            or mac == "00:00:00:00:00:00"
            or int(mac[:2], 16) & 3
        ):
            continue
        seen = int(ap.get("LastSeen", -1))
        if seen < 0 or not 0 <= when - seen < MAX_AGE:
            continue
        # NM Strength is a percentage, not dBm. Use it only to rank APs.
        row = int(ap.get("Strength", 0)), seen, int(ap.get("Frequency", 0))
        points[mac] = max(points.get(mac, row), row)
    return sorted(points.items(), key=lambda item: item[1][0], reverse=True)[:12]


class ScanNeeded(Exception):
    """The foreground client may have active-seat permissions we lack."""


def scan(allowed):
    bus = dbus.SystemBus(private=True)
    try:
        manager = dbus.Interface(
            bus.get_object(NM, "/org/freedesktop", introspect=False),
            "org.freedesktop.DBus.ObjectManager",
        )
        end = now() + 5
        requested = False
        while allowed():
            objects = manager.GetManagedObjects(timeout=1.5)
            if not any(o.get(NM, {}).get("WirelessEnabled") for o in objects.values()):
                return []
            points = select_points(objects, now())
            recent = any(
                now() * 1000 - MAX_AGE * 1000
                < int(o[WIRELESS].get("LastScan", -1))
                <= now() * 1000
                and int(o[WIRELESS].get("LastScan", -1)) >= 0
                for o in objects.values()
                if WIRELESS in o
            )
            if len(points) >= 2 or recent or now() >= end:
                return points
            if not requested:
                device = next((p for p, o in objects.items() if WIRELESS in o), None)
                if device is None or not allowed():
                    return []
                wifi = dbus.Interface(
                    bus.get_object(NM, device, introspect=False), WIRELESS
                )
                try:
                    wifi.RequestScan(dbus.Dictionary({}, signature="sv"), timeout=1)
                except dbus.DBusException as exc:
                    if exc.get_dbus_name().endswith("PermissionDenied"):
                        raise ScanNeeded from None
                    # A scan can already be in progress.
                requested = True
            time.sleep(0.6)
        return []
    finally:
        bus.close()


def payload(points):
    when = now()
    radios = []
    for mac, (_, seen, freq) in points:
        age = int((when - seen) * 1000)
        if 0 <= age < MAX_AGE * 1000:
            ap = {"macAddress": mac, "age": age}
            if freq > 0:
                ap["frequency"] = freq
            radios.append(ap)
    if len(radios) < 2:
        return None
    return json.dumps(
        {
            "wifiAccessPoints": radios,
            "considerIp": False,
            "fallbacks": {"ipf": False, "lacf": False},
        }
    ).encode()


def failure(status):
    return status, 0.0, 0.0, 0.0, 0.0


def parse(raw, stamp):
    try:
        obj = json.loads(raw)
        if not isinstance(obj, dict) or obj.get("fallback"):
            return failure("no-match")
        loc = obj["location"]
        lat, lon, radius = loc["lat"], loc["lng"], obj["accuracy"]
        if (
            all(
                type(n) in (int, float) and math.isfinite(n) for n in (lat, lon, radius)
            )
            and -90 <= lat <= 90
            and -180 <= lon <= 180
            and 0 < radius <= 5000
        ):
            return "ok", float(lat), float(lon), float(radius), stamp
    except (KeyError, TypeError, ValueError, OverflowError, RecursionError):
        pass
    return failure("no-match")


def lookup(allowed):
    try:
        points = scan(allowed)
    except ScanNeeded:
        return failure("scan-needed")
    if not allowed():
        return failure("disabled")
    if len(points) < 2:
        return failure("no-wifi")
    conn = http.client.HTTPSConnection("api.beacondb.net", timeout=5)
    try:
        conn.connect()
        body = payload(points)
        if body is None:
            return failure("no-wifi")
        if not allowed():
            return failure("disabled")
        conn.request(
            "POST",
            "/v1/geolocate",
            body,
            {
                "Content-Type": "application/json",
                "User-Agent": "ztOS-Location/0.1 (Linux; Wi-Fi geolocation)",
            },
        )
        response = conn.getresponse()
        if response.status != 200:
            return failure("no-match" if response.status == 404 else "unavailable")
        raw = response.read(8193)
        if len(raw) > 8192:
            return failure("unavailable")
        return parse(raw, min(row[1] for _, row in points))
    finally:
        conn.close()


class Service(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, PATH)
        self.last = -INTERVAL
        self.pending = []
        self.cache = None
        self.idle = now()

    @dbus.service.method(
        NAME, in_signature="", out_signature="sdddd", async_callbacks=("reply", "fail")
    )
    def Locate(self, reply, fail):
        self.idle = now()
        key = grant()
        if not key:
            self.cache = None
            return reply(*failure("disabled"))
        if self.pending:
            if self.pending[0][0] != key or len(self.pending) >= 16:
                return reply(*failure("busy"))
            self.pending.append((key, reply))
            return
        if now() - self.last < INTERVAL:
            if self.cache and self.cache[0] == key:
                return reply(*self.cache[1])
            return reply(*failure("busy"))
        self.last = now()
        self.cache = None
        self.pending.append((key, reply))
        threading.Thread(target=self.run, args=(key,), daemon=True).start()

    def run(self, key):
        try:
            result = lookup(lambda: grant() == key)
        except (
            OSError,
            dbus.DBusException,
            http.client.HTTPException,
            ValueError,
            TypeError,
        ):
            result = failure("unavailable")
        GLib.idle_add(self.finish, key, result)

    def finish(self, key, result):
        if grant() != key:
            result = failure("disabled")
        elif result[0] == "scan-needed":
            # No provider contact. A new scan from the foreground may follow.
            self.last = now() - INTERVAL + 1
        elif result[0] == "ok" and now() - result[-1] >= 60:
            result = failure("no-match")
        else:
            self.cache = (key, result)
        pending, self.pending = self.pending, []
        for _, reply in pending:
            reply(*result)
        return False

    def sweep(self, loop):
        if self.cache and (now() - self.last >= INTERVAL or grant() != self.cache[0]):
            self.cache = None
        if not self.pending and now() - self.idle > 60:
            loop.quit()
            return False
        return True


def main():
    DBusGMainLoop(set_as_default=True)
    loop = GLib.MainLoop()
    bus = dbus.SessionBus()
    service = Service(bus)
    service.name = dbus.service.BusName(NAME, bus=bus, do_not_queue=True)
    GLib.timeout_add_seconds(5, service.sweep, loop)
    loop.run()


if __name__ == "__main__":
    main()
