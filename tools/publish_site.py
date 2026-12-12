#!/usr/bin/env python3
"""Publish the web site to the board's on-board flash, under /flash/site/.

    python tools/publish_site.py <device-ip> [--token <token>] [--port 80]

The site is:
  * index.html.gz  gzip of targets/stm32/src/web/assets/html/index.html, made here;
  * every file in site/ (cat.jpg, cat-broken.jpg, favicon.ico), as it is.

The firmware maps a URL onto this folder: "/" is index.html, "/cat.jpg" is
site/cat.jpg, and a missing file is looked up again with ".gz" (sent gzip).
Existing files are replaced. Exit status 0 when every file was stored.
"""

from __future__ import annotations

import argparse
import gzip
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import upload  # noqa: E402  (tools/upload.py, next to this file)

ROOT = pathlib.Path(__file__).resolve().parent.parent
SITE_DIR = ROOT / "site"
INDEX_SOURCE = ROOT / "targets" / "stm32" / "src" / "web" / "assets" / "html" / "index.html"


def site_files():
    """Yield (path under the volume, bytes) for each file of the site."""
    html = INDEX_SOURCE.read_bytes()
    yield "site/index.html.gz", gzip.compress(html, compresslevel=9, mtime=0)
    for path in sorted(SITE_DIR.iterdir()):
        if path.is_file():
            yield f"site/{path.name}", path.read_bytes()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("host", help="device IP or host name")
    parser.add_argument("--port", type=int, default=80)
    parser.add_argument("--token", default=os.environ.get("UPLOAD_TOKEN", ""),
                        help="upload token (default: $UPLOAD_TOKEN)")
    parser.add_argument("--timeout", type=float, default=120.0,
                        help="socket timeout in seconds")
    args = parser.parse_args()

    if not args.token:
        print("no token: pass --token or set UPLOAD_TOKEN", file=sys.stderr)
        return 1

    failed = 0
    for remote, data in site_files():
        status, text = upload.upload(args.host, args.port, args.token, "flash", remote, data,
                                     args.timeout)
        ok = status == upload.SUCCESS["upload"]
        failed += 0 if ok else 1
        print(f"{'ok ' if ok else 'ERR'} {remote} ({len(data)} B): {status} {text}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
