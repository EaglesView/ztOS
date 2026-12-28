"""Run with dbus-run-session -- python3 -B services/location/test_location.py."""

import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

root = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(root / "os/overlay/usr/lib/ztos"), str(root / "sdk/runtime/ztos")]
import dbus
import location as sdk
import ztos_location as service


def sample(mac, name=b"private", power=60, age=3, mode=2):
    return {
        service.NM + ".AccessPoint": {
            "Ssid": name,
            "Strength": power,
            "LastSeen": int(service.now()) - age,
            "Frequency": 2412,
            "HwAddress": mac,
            "Mode": mode,
        }
    }


def radios():
    return {
        1: sample("00:11:22:33:44:aB"),
        2: sample("00:11:22:33:44:ab", power=85),
        3: sample("00:11:22:33:44:ac"),
        4: sample("00:11:22:33:44:aD", name=b"private_nomap"),
        5: sample("02:11:22:33:44:ae"),
        6: sample("00:11:22:33:44:af", name=b""),
        7: sample("01:11:22:33:44:b0"),
        8: sample("00:11:22:33:44:b1", age=45),
        9: sample("00:11:22:33:44:b2", mode=1),
        10: sample("00:00:00:00:00:00"),
    }


class TestLocation(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        change = patch.dict(os.environ, HOME=tmp.name)
        change.start()
        self.addCleanup(change.stop)

    def test_privacy(self):
        self.assertIsNone(service.grant())
        self.assertEqual(sdk.locate(), ("disabled", None))
        sdk.set_enabled(True)
        key = service.grant()
        self.assertTrue(key)
        self.assertEqual(key, sdk.permission())
        sdk._path().chmod(0o644)
        self.assertIsNone(service.grant())
        sdk.set_enabled(False)
        sdk.set_enabled(True)
        self.assertNotEqual(service.grant(), key)

    def test_filter_and_body(self):
        points = service.select_points(radios(), service.now())
        self.assertEqual(
            [mac for mac, _ in points], ["00:11:22:33:44:ab", "00:11:22:33:44:ac"]
        )
        self.assertEqual(points[0][1][0], 85)
        self.assertIsNone(service.payload(points[:1]))
        body = json.loads(service.payload(points))
        self.assertFalse(body["considerIp"])
        self.assertFalse(any(body["fallbacks"].values()))
        for ap in body["wifiAccessPoints"]:
            self.assertEqual(set(ap), {"macAddress", "frequency", "age"})
        self.assertNotIn("private", str(body))

    def test_fallback_and_malformed(self):
        for raw in [
            b'{"location":{"lat":40,"lng":-74},"accuracy":42,"fallback":"ipf"}',
            b'{"location":{"lat":40,"lng":NaN},"accuracy":42}',
            b'{"location":{"lat":40,"lng":-74},"accuracy":50000}',
            b'{"location":{"lat":90.1,"lng":1},"accuracy":1}',
            b"{",
            b"[]",
        ]:
            self.assertEqual(service.parse(raw, 3), service.failure("no-match"))
        self.assertFalse(sdk.Estimate(40, -74, 10, service.now() - 61).fresh())

    def test_revoke_before_post_and_no_redirect(self):
        with (
            patch.object(
                service,
                "scan",
                return_value=service.select_points(radios(), service.now()),
            ),
            patch.object(service.http.client, "HTTPSConnection") as conn,
        ):
            self.assertEqual(
                service.lookup(iter([True, False]).__next__)[0], "disabled"
            )
            conn.return_value.request.assert_not_called()
            conn.return_value.getresponse.return_value.status = 307
            self.assertEqual(service.lookup(lambda: True)[0], "unavailable")
            conn.return_value.request.assert_called_once()
            self.assertEqual(
                conn.return_value.request.call_args.args[:2], ("POST", "/v1/geolocate")
            )

    def test_too_few_points_never_connects(self):
        with (
            patch.object(service, "scan", return_value=[]),
            patch.object(service.http.client, "HTTPSConnection") as conn,
        ):
            self.assertEqual(service.lookup(lambda: True), service.failure("no-wifi"))
            conn.assert_not_called()

    def test_client_refresh_is_bounded(self):
        sdk.set_enabled(True)
        with (
            patch.object(dbus, "SessionBus") as bus,
            patch.object(sdk, "_refresh", return_value=True) as refresh,
        ):
            request = bus.return_value.call_blocking
            request.return_value = service.failure("scan-needed")
            self.assertEqual(sdk.locate(), ("no-wifi", None))
            self.assertEqual(request.call_count, 2)
            refresh.assert_called_once_with(sdk.permission())

    def test_revocation_discards_inflight_result(self):
        sdk.set_enabled(True)
        key = service.grant()
        result = []

        pending = SimpleNamespace(
            pending=[(key, lambda *value: result.append(value))], cache=None
        )
        sdk.set_enabled(False)
        sdk.set_enabled(True)
        service.Service.finish(pending, key, ("ok", 40.75, -73.99, 100, service.now()))
        self.assertEqual(result, [service.failure("disabled")])
        self.assertIsNone(pending.cache)

    def test_session(self):
        bus = dbus.SessionBus()
        self.assertFalse(bus.name_has_owner(service.NAME), "Use dbus-run-session")
        worker = subprocess.Popen([sys.executable, "-B", __file__, "fake"])
        try:
            for _ in range(100):
                if bus.name_has_owner(service.NAME):
                    break
                time.sleep(0.03)
            self.assertTrue(bus.name_has_owner(service.NAME))
            args = (service.NAME, service.PATH, service.NAME, "Locate", "", ())
            self.assertEqual(bus.call_blocking(*args)[0], "disabled")
            sdk.set_enabled(True)
            result = sdk.locate()
            self.assertEqual(result[0], "ok")
            self.assertEqual(result[1].longitude, -73.99)
            self.assertEqual(sdk.locate(), result)
            sdk.set_enabled(False)
            self.assertEqual(bus.call_blocking(*args)[0], "disabled")
            sdk.set_enabled(True)
            self.assertEqual(sdk.locate(), ("busy", None))
        finally:
            worker.terminate()
            worker.wait(timeout=3)


if __name__ == "__main__":
    if sys.argv[-1] == "fake":
        service.scan = lambda allowed: service.select_points(radios(), service.now())
        with patch.object(service.http.client, "HTTPSConnection") as conn:
            response = conn.return_value.getresponse.return_value
            response.status = 200
            response.read.side_effect = [
                b'{"location":{"lat":40.75,"lng":-73.99},"accuracy":42}'
            ]
            service.main()
    else:
        unittest.main()
