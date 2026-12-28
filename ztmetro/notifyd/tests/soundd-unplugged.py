# SPDX-License-Identifier: GPL-2.0-or-later
"""When ztos-soundd says that the headphones went away. No PipeWire: what it
would see is written here."""
import importlib.machinery
import importlib.util
import os
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
PATH = os.path.join(HERE, "../../../rootfs/overlay/usr/local/bin/ztos-soundd")
loader = importlib.machinery.SourceFileLoader("soundd", PATH)
soundd = importlib.util.module_from_spec(importlib.util.spec_from_loader("soundd", loader))
loader.exec_module(soundd)


def world(route="Speaker", bt=None, bt_device=False):
    """The phone's one sink with its route, and a headset's node and device."""
    out = [{"type": "PipeWire:Interface:Device", "id": 1,
            "info": {"params": {"Route": [{"direction": "Output", "name": route, "description": route}]}}},
           {"type": "PipeWire:Interface:Node", "id": 2,
            "info": {"props": {"media.class": "Audio/Sink", "node.name": "alsa", "device.id": 1, "priority.session": 1}}}]
    if bt or bt_device:
        out.append({"type": "PipeWire:Interface:Device", "id": 9, "info": {"params": {}}})
    if bt:
        out.append({"type": "PipeWire:Interface:Node", "id": 10,
                    "info": {"props": {"media.class": "Audio/Sink", "node.name": bt, "device.id": 9,
                                       "priority.session": 5}}})
    return out


def run(*worlds, choose=None):
    d = soundd.Daemon.__new__(soundd.Daemon)
    soundd.Daemon.load, load = (lambda self: None), soundd.Daemon.load
    d.__init__()
    soundd.Daemon.load = load
    told = []
    d.rebuild = d.write_state = d.after_profile_change = lambda: None
    d.tell_unplugged = lambda: told.append(True)
    for i, w in enumerate(worlds):
        if choose and i == len(worlds) - 1:
            d.cfg["output"] = choose
        d.pw_dump = lambda w=w: w
        assert d.evaluate()
    return len(told)


BT = "bluez_output.AA"
assert run(world(), world()) == 0
assert run(world("Headphones"), world("Speaker"), world("Speaker")) == 1, "the plug pulled, once"
assert run(world("Speaker"), world("Headphones")) == 0, "plugged in"
assert run(world(bt=BT), world()) == 1, "the headset switched off"
assert run(world(bt=BT), world("Headphones")) == 0, "to the headphones that are in"
assert run(world(bt=BT), world(bt=BT), choose="alsa") == 0, "the speaker chosen by hand"
assert run(world(bt=BT), world(bt_device=True), world(bt=BT + ".1")) == 0, "from music to a call"
assert run(world(bt=BT), []) == 1, "nothing left at all"
print("PASS: headphones and headsets that go away")
