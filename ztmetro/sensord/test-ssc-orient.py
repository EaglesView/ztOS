#!/usr/bin/env python3
"""ztos-ssc-orient's decision, on made-up readings (ssccli's sign: upright is y = -9.8)."""
import math, subprocess, sys

exe = sys.argv[1]


def run(*parts):
    """parts: (degrees the phone is turned, how much of gravity goes through the screen, ms)"""
    lines, t = [], 0
    for turn, flat, ms in parts:
        side = 9.8 * math.sqrt(1 - flat * flat)
        for _ in range(ms // 100):
            a = math.radians(turn)
            lines.append(f"{t} {-side * math.sin(a):.3f} {-side * math.cos(a):.3f} {-9.8 * flat:.3f}")
            t += 100
    out = subprocess.run([exe, "--selftest"], input="\n".join(lines), capture_output=True, text=True, check=True).stdout
    return [int(l.split()[1]) for l in out.splitlines()]


assert run((0, 0.1, 1000)) == [0]
assert run((0, 0.1, 1000), (90, 0.1, 1500), (0, 0.1, 1500), (270, 0, 1500), (180, 0, 1500)) == [0, 90, 0, 270, 180]
assert run((90, 0, 1000)) == [90]                                     # held sideways from the start
assert run((0, 0.1, 1000), (90, 0.1, 200), (0, 0.1, 1000)) == [0]     # a moment is not a turn
assert run((0, 0.1, 1000), (44, 0.1, 2000), (40, 0.1, 2000)) == [0]   # nor is halfway
assert run((90, 0, 1000), (0, 0.99, 3000)) == [90]                    # laid flat: as it was
assert run((0, 0.99, 1000), (270, 0.8, 1500)) == [270]                # taken up from flat, aimed down
print("ssc-orient: ok")
