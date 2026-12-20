#!/usr/bin/env python3
# qr_decode.py - common/ng_qr.c's codes read by a library's reader (OpenCV), not NG's own (tests/host/qr_test.c).
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   qr_decode.py <qr_test binary>            every text below, through `qr_test --dump`
#   qr_decode.py --lines <file> <text>       a dump made elsewhere (lines of 0 and 1)
# Without OpenCV (python3-opencv) nothing is read: a note, and the test passes.
import subprocess
import sys

TEXTS = ["http://192.168.1.100:8111/?k=482913", "http://10.0.0.2:8111/?k=000000",
         "http://255.255.255.255:65535/?k=999999", "FGNG", "http://192.168.100.100:8111/",
         "a text of fifty-three bytes, the most of version 3..."]


def read(lines, cv2, np, quiet=4):
    """the text OpenCV reads, at the first of a few sizes it finds the code at (its finder is known to miss a valid
    code at one size and read it at the next: a miss at every size is the failure)"""
    n = len(lines)
    for scale in (6, 4, 8, 10):
        side = (n + 2 * quiet) * scale
        img = np.full((side, side), 255, np.uint8)
        for y, line in enumerate(lines):
            for x, c in enumerate(line):
                if c == "1":
                    img[(y + quiet) * scale:(y + quiet + 1) * scale, (x + quiet) * scale:(x + quiet + 1) * scale] = 0
        text, points, _ = cv2.QRCodeDetector().detectAndDecode(img)
        if text:
            return text
    return ""


def main():
    try:
        import cv2
        import numpy as np
    except ImportError:
        print("note: no OpenCV for Python: the library's reader is not run")
        print("ok qr_decode (not run)")
        return 0
    if len(sys.argv) == 4 and sys.argv[1] == "--lines":
        jobs = [(sys.argv[3], open(sys.argv[2]).read().split())]
    else:
        jobs = [(t, subprocess.run([sys.argv[1], "--dump", t], check=True, capture_output=True, text=True).stdout.split())
                for t in TEXTS]
    bad = 0
    for text, lines in jobs:
        got = read(lines, cv2, np)
        if got != text:
            bad += 1
            print("FAIL: %r read as %r (%d modules a side)" % (text, got, len(lines)))
    print("%s qr_decode (%d codes read by OpenCV %s)" % ("FAILED" if bad else "ok", len(jobs) - bad, cv2.__version__))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
