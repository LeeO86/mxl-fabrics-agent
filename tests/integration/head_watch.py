#!/usr/bin/env python3
"""Watches the head index of an origin flow and of its mirror (read from the flows' data files).

  head_watch.py <origin flow dir> <mirror flow dir> <seconds>

Waits for the first new grain in the origin, then for the first grain from then on in the mirror, and prints
the time between the two in milliseconds. Exit 1 when one of them does not come within <seconds>.
"""

import os
import struct
import sys
import time


def head(flow_dir):
    """(inode, head index) of the flow, or None while it is not there or has no grain."""
    try:
        with open(os.path.join(flow_dir, "data"), "rb") as f:
            inode = os.fstat(f.fileno()).st_ino
            data = f.read(208)
    except OSError:
        return None
    if len(data) < 208:
        return None
    value = struct.unpack_from("<Q", data, 200)[0]
    return None if value in (0, 2**64 - 1) else (inode, value)


def main():
    origin, mirror, seconds = sys.argv[1], sys.argv[2], float(sys.argv[3])
    end = time.monotonic() + seconds
    before = head(origin)
    first = None
    while time.monotonic() < end:
        now = head(origin)
        if now is not None and now != before:
            first = now[1]
            break
        time.sleep(0.002)
    if first is None:
        print("no new grain in the origin")
        return 1
    start = time.monotonic()
    while time.monotonic() < end:
        now = head(mirror)
        if now is not None and now[1] >= first:
            print(int((time.monotonic() - start) * 1000))
            return 0
        time.sleep(0.002)
    print("no new grain in the mirror")
    return 1


if __name__ == "__main__":
    sys.exit(main())
