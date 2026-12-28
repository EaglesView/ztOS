# SPDX-License-Identifier: GPL-2.0-or-later
"""Opt-in ztOS Wi-Fi location. Call locate() from a worker, never the UI thread."""

import os
import stat
import subprocess
import time
from dataclasses import dataclass
from pathlib import Path


def _path():
    return Path.home() / ".config/ztmetro/network-location"


def permission():
    """Opaque identity for this opt-in, or None. Discard fixes if it changes."""
    path = _path()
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


def set_enabled(enabled: bool):
    """Change the user-wide setting only after an explicit, informed choice."""
    path = _path()
    if not enabled:
        path.unlink(missing_ok=True)
    elif not permission():
        path.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
        with os.fdopen(
            os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600), "wb"
        ) as f:
            f.write(b"1\n")


@dataclass(frozen=True)
class Estimate:
    latitude: float
    longitude: float
    accuracy: float
    observed: float

    def fresh(self):
        return 0 <= time.clock_gettime(time.CLOCK_BOOTTIME) - self.observed < 60


def _refresh(key):
    # The D-Bus user manager can lack the active seat of the requesting app.
    # Request one scan under existing permissions. Never prompt or elevate.
    if key != permission():
        return False
    try:
        scan = subprocess.run(
            ["/usr/bin/nmcli", "--wait", "2", "device", "wifi", "rescan"],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
            timeout=3,
        )
    except (OSError, subprocess.TimeoutExpired):
        return False
    if scan.returncode:
        return False
    time.sleep(4)
    return key == permission()


def locate():
    """Return (status, Estimate | None). Accuracy is in metres. Never a GNSS fix."""
    key = permission()
    if not key:
        return "disabled", None
    try:
        import dbus
    except ImportError:
        return "unavailable", None
    try:
        bus = dbus.SessionBus(private=True)
        try:

            def request():
                return bus.call_blocking(
                    "org.ztos.Location1",
                    "/org/ztos/Location1",
                    "org.ztos.Location1",
                    "Locate",
                    "",
                    (),
                    timeout=18,
                )

            result = request()
            if result[0] == "scan-needed":
                if not _refresh(key):
                    return "no-wifi", None
                result = request()
                if result[0] == "scan-needed":
                    return "no-wifi", None
        finally:
            bus.close()
        if permission() != key:
            return "disabled", None
        status, lat, lon, radius, stamp = result
        if status in ("disabled", "busy", "no-match", "no-wifi", "unavailable"):
            return str(status), None
        estimate = Estimate(*map(float, (lat, lon, radius, stamp)))
        if (
            status == "ok"
            and estimate.fresh()
            and -90 <= estimate.latitude <= 90
            and -180 <= estimate.longitude <= 180
            and 0 < estimate.accuracy <= 5000
        ):
            return "ok", estimate
    except (dbus.DBusException, TypeError, ValueError, OverflowError, OSError):
        pass
    return "unavailable", None
