#!/usr/bin/env python3
"""Record what the knob is showing, frame by frame, with the log lines in between.

Usage: python scripts/record.py out_dir [seconds] [port]
Writes out_dir/<ms>.png and out_dir/log.txt. Create out_dir/stop to end early.
Only takes screenshots: it never presses, turns or starts anything.
"""
import pathlib
import re
import sys
import time

import numpy as np
import serial
from PIL import Image

W, H = 360, 360
HEAD = re.compile(rb"\n--FBRLE %d %d ([0-9a-f]{8})--\n" % (W, H))
BELT = ["standby", "idle", "starting", "running"]


def decode(pairs):
    a = np.frombuffer(pairs, dtype="<u2").reshape(-1, 2)
    px = np.repeat(a[:, 1], a[:, 0]).reshape(H, W)
    rgb = [((px >> 11) & 31) << 3, ((px >> 5) & 63) << 2, (px & 31) << 3]
    return Image.fromarray(np.dstack(rgb).astype("uint8"))


class Recorder:
    def __init__(self, out, port="/dev/ttyACM0"):
        self.out = pathlib.Path(out)
        self.out.mkdir(parents=True, exist_ok=True)
        self.log = open(self.out / "log.txt", "a", buffering=1)
        # DTR and RTS stay at their defaults: changing them one at a time restarts the knob.
        self.ser = serial.Serial(port, 115200, timeout=0.02, write_timeout=2)
        self.ser.reset_input_buffer()
        self.buf, self.t0, self.frames, self.asked = b"", time.time(), 0, None
        # What the pad last reported, from the newest frame. None while there is no link.
        self.belt, self.speed, self.target, self.seen = None, None, None, 0.0

    def ms(self, t=None):
        return int(((t or time.time()) - self.t0) * 1000)

    def step(self):
        """Read what is there. Returns the log text that arrived, if any."""
        if self.asked is None or time.time() - self.asked > 2:
            self.asked = time.time()
            self.ser.write(b"R")
        self.buf += self.ser.read(max(1, self.ser.in_waiting))
        head = HEAD.search(self.buf)
        if not head:
            return ""
        at, body = head.span()
        pos = body
        total = 0
        while total < W * H and pos + 4 <= len(self.buf):
            total += self.buf[pos] | self.buf[pos + 1] << 8
            pos += 4
        if total < W * H:
            if time.time() - self.asked > 1.9:
                self.buf = self.buf[body:]      # damaged frame
            return ""
        text = self.buf[:at].decode("utf8", "replace").replace("--FBEND--", "").strip()
        if text:
            self.log.write(f"[{self.ms()}] {text}\n")
        if total == W * H:
            decode(self.buf[body:pos]).save(self.out / f"{self.ms(self.asked):07d}.png", compress_level=1)
            self.frames += 1
            known, belt, speed, self.target = bytes.fromhex(head[1].decode())
            self.belt, self.speed = (BELT[belt], speed) if known else (None, None)
            self.seen = time.time()
        self.buf, self.asked = self.buf[pos:], None
        return text


def main():
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 60
    r = Recorder(sys.argv[1], *sys.argv[3:4])
    while r.ms() < seconds * 1000 and not (r.out / "stop").exists():
        r.step()
    print(f"{r.frames} frames in {r.ms() / 1000:.1f} s")


if __name__ == "__main__":
    main()
