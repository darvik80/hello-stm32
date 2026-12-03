#!/usr/bin/env python3
"""Publish the applet images to the board's on-board flash, under /flash/apps/.

    python tools/publish_apps.py <device-ip> [--token <token>] [--port 80] [--dir <folder>]

Every <name>.app in the folder (default build/debug/apps, made by
`cmake --build --preset stm32-debug --target applets`) is stored as
/flash/apps/<name>.app. Existing images are replaced.

An image takes effect when the applet is started: over the iot-platform with the
"app" RPC (action=start, name=<name>), or at the next boot if the applet is in the
autostart list. An applet that is already running keeps its old image until it is
stopped and started again.

Exit status 0 when every image was stored.
"""

from __future__ import annotations

import argparse
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import upload  # noqa: E402  (tools/upload.py, next to this file)

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_DIR = ROOT / "build" / "debug" / "apps"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("host", help="device IP or host name")
    parser.add_argument("--port", type=int, default=80)
    parser.add_argument("--dir", type=pathlib.Path, default=DEFAULT_DIR,
                        help="folder with the .app images (default: build/debug/apps)")
    parser.add_argument("--token", default=os.environ.get("UPLOAD_TOKEN", ""),
                        help="upload token (default: $UPLOAD_TOKEN)")
    parser.add_argument("--timeout", type=float, default=120.0,
                        help="socket timeout in seconds")
    args = parser.parse_args()

    if not args.token:
        print("no token: pass --token or set UPLOAD_TOKEN", file=sys.stderr)
        return 1

    images = sorted(args.dir.glob("*.app"))
    if not images:
        print(f"no .app images in {args.dir}: run the applets target first", file=sys.stderr)
        return 1

    failed = 0
    for image in images:
        remote = f"apps/{image.name}"
        data = image.read_bytes()
        status, text = upload.upload(args.host, args.port, args.token, "flash", remote, data,
                                     args.timeout)
        ok = status == upload.SUCCESS["upload"]
        failed += 0 if ok else 1
        print(f"{'ok ' if ok else 'ERR'} {remote} ({len(data)} B): {status} {text}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
