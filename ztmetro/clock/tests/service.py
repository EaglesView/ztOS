#!/usr/bin/env python3
"""The real service with a folder, a shell and an output of its own: nothing is
heard. service.py PATH-OF-ztos-alarmd [SINK]. About 25 s."""
import os, shutil, socket, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

EXE, SINK = os.path.abspath(sys.argv[1]), sys.argv[2] if len(sys.argv) > 2 else "nothing"


class Phone:
    def __init__(self):
        self.dir = Path(tempfile.mkdtemp(prefix="ztclock"))
        os.mkfifo(self.dir / "ztmetro.ctl")
        self.ctl = os.open(self.dir / "ztmetro.ctl", os.O_RDWR | os.O_NONBLOCK)
        self.said, self.p = "", None

    def start(self):
        env = dict(os.environ, XDG_RUNTIME_DIR=str(self.dir), XDG_DATA_HOME=str(self.dir / "data"),
                   ZTOS_ALARM_SINK=SINK, PULSE_SERVER=f"unix:/run/user/{os.getuid()}/pulse/native")
        self.log = open(self.dir / "log", "a")
        self.p = subprocess.Popen([EXE], env=env, stderr=self.log)
        for _ in range(100):
            if self.ask("state"):
                return self
            time.sleep(0.02)
        raise AssertionError("it did not start: " + self.logged())

    def logged(self):
        return (self.dir / "log").read_text()

    def ask(self, line):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        s.settimeout(3)
        try:
            s.connect(str(self.dir / "ztos-alarm.sock"))
            s.send(line.encode())
            return s.recv(65536).decode()
        except OSError:
            return ""
        finally:
            s.close()

    def ok(self, line):
        r = self.ask(line)
        assert r.startswith("ok"), (line, r)
        return r.split()

    def shell(self):
        try:
            while True:
                self.said += os.read(self.ctl, 65536).decode()
        except BlockingIOError:
            pass
        out, self.said = self.said, ""
        return out

    def ringing(self):
        return next((l for l in self.ask("state").splitlines() if l.startswith("ring ")), "")

    def until(self, what, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if what():
                return True
            time.sleep(0.05)
        return False

    def edit(self, change):
        f = self.dir / "data/ztos/clock/state"
        f.write_text(change(f.read_text()))

    def stop(self, sig=15):
        t = time.monotonic()
        self.p.send_signal(sig)
        self.p.wait(5)
        return time.monotonic() - t

    def close(self):
        if self.p.poll() is None:
            self.stop()
        shutil.rmtree(self.dir)


def due(phone, seconds_ago, **more):
    """An alarm whose time was that long ago, put in the file while it is down."""
    ident = phone.ok("add 07:30 0 3 0 9 wake up")[1]
    phone.stop()
    def change(text):
        out = []
        for l in text.splitlines():
            if l.startswith(f"alarm {ident} "):
                f = l.split(" ")
                f[9] = str(int(time.time()) - seconds_ago)
                f[4] = str(more.get("days", 0))
                l = " ".join(f)
            out.append(l)
        return "\n".join(out) + "\n"
    phone.edit(change)
    phone.shell()
    phone.start()
    return ident


def requests(p):
    assert p.ask("add 25:00").startswith("error") and p.ask("add 7").startswith("error")
    assert p.ask("nonsense").startswith("error") and p.ask("snooze").startswith("error")
    a = p.ok("add 7:30 62 1 1 10 work")[1]
    b = p.ok("add 09:05 lazy day")[1]
    state = p.ask("state")
    assert f"alarm {a} 7 30 62 1 1 1 10 " in state and "|lazy day" in state, state
    p.ok(f"off {a}")
    assert f"alarm {a} 7 30 62 0 1 1 10 0 0 " in p.ask("state")
    p.ok(f"set {a} 8:00 1 0 0 5 later")
    assert f"alarm {a} 8 0 1 1 0 0 5 " in p.ask("state")
    p.ok("volume 0")
    assert "volume 5\n" in p.ask("state")          # never silent
    before = p.ask("state")
    p.stop(9)                                      # killed outright
    p.start()
    assert p.ask("state") == before
    p.ok(f"delete {a}"), p.ok(f"delete {b}")
    for i in range(64):
        p.ok("add 6:00")
    assert p.ask("add 6:00").startswith("error")


def a_timer(p):
    t0 = time.monotonic()
    p.ok("timer add 2 tea")
    q = p.ok("timer add 3600")[1]
    p.ok(f"timer pause {q}")
    assert p.until(p.ringing, 4)
    late = time.monotonic() - t0 - 2
    assert -0.05 < late < 0.4, late
    assert "alarm_screen\n" in p.shell()
    p.ok("dismiss")
    assert not p.ringing() and "alarm_screen end\n" in p.shell() and "|tea" not in p.ask("state")
    left = [l for l in p.ask("state").splitlines() if l.startswith(f"timer {q} ")][0].split()
    assert 3_595_000 < int(left[6]) <= 3_600_000, left
    p.ok(f"timer resume {q}")


def rings_after_being_down(p):
    i = due(p, 60)
    assert p.until(p.ringing, 2) and p.ringing() == f"ring a {i}"
    p.stop(9)                                      # it dies while ringing: rings again
    p.start()
    assert p.until(p.ringing, 2)
    p.ok("snooze")
    a = [l for l in p.ask("state").splitlines() if l.startswith("alarm")][0].split()
    assert abs(int(a[10]) - time.time() - 540) < 3 and not p.ringing(), a
    p.ok(f"off {i}")


def missed_when_long_ago(p):
    due(p, 3600)
    time.sleep(0.3)
    assert not p.ringing() and "notify Clock|Missed alarm 07:30|wake up" in p.shell()
    assert " 7 30 0 0 " in p.ask("state")


def repeats(p):
    i = due(p, 5, days=127)
    assert p.until(p.ringing, 2)
    p.ok("dismiss")
    a = [l for l in p.ask("state").splitlines() if l.startswith("alarm")][0].split()
    assert a[5] == "1" and time.time() < int(a[9]) < time.time() + 49 * 3600, a


def nobody_answers(p):
    p.ok("ringminutes 1")
    i = due(p, 5)
    assert p.until(p.ringing, 2)
    assert p.stop() < 1.5                          # stops quickly with sound and motor on


def cut_short(p):
    p.ok("add 6:10 first")
    p.stop()
    p.edit(lambda t: t[:-4])
    p.start()
    assert "|first" in p.ask("state") and (p.dir / "data/ztos/clock/state.bad").exists()


def sounds(p):
    if SINK == "nothing":
        return
    p.ok("volume 40")
    p.ok("preview 1")
    inputs = lambda: subprocess.run(["pactl", "list", "sink-inputs"], capture_output=True, text=True).stdout
    assert p.until(lambda: "ztOS Clock" in inputs(), 3), p.logged()
    assert p.until(lambda: "through " + SINK in p.logged(), 2), p.logged()
    assert p.until(lambda: "ztOS Clock" not in inputs(), 7)


def one(test):
    p = Phone().start()
    try:
        test(p)
        return test.__name__, None
    except Exception as e:
        return test.__name__, f"{type(e).__name__}: {e}\n{p.logged()}"
    finally:
        p.close()


tests = [requests, a_timer, rings_after_being_down, missed_when_long_ago, repeats, nobody_answers, cut_short, sounds]
with ThreadPoolExecutor(4) as pool:
    bad = [r for r in pool.map(one, tests) if r[1]]
for name, why in bad:
    print("FAILED", name, why)
print(f"service: {len(tests) - len(bad)} of {len(tests)} passed")
sys.exit(bool(bad))
