#!/usr/bin/env python3
"""Upload one file to the board's storage over HTTP, or format a volume.

    python tools/upload.py <device-ip> <local-file> <remote-path> [--area card|flash]
    python tools/upload.py <device-ip> --format card|flash

Two volumes exist: the microSD card (/fs/, large files) and the on-board W25Q16
(/flash/, the web site and small configuration). The token is taken from --token
or the UPLOAD_TOKEN environment variable and must match the firmware build
(cmake -DUPLOAD_TOKEN=...).

Uploads store the file under <remote-path> relative to the volume root, e.g.
apps/led.bin. Writes go to a temporary name and replace the old file only when the
whole body arrived.

--format erases the chosen volume and everything on it. The request carries the
explicit confirmation the firmware requires (?confirm=ERASE); there is no other way
to format a volume that already holds data.

Exit status: 0 on success (201 for an upload, 200 for a format), 1 otherwise.
"""

from __future__ import annotations

import argparse
import http.client
import os
import sys

AREA_PREFIX = {"card": "/fs/", "flash": "/flash/"}
SUCCESS = {"upload": 201, "format": 200}


def send(host: str, port: int, token: str, method: str, target: str,
         body: bytes | None, timeout: float) -> tuple[int, str]:
    """One request to the device. Returns (HTTP status, reply text)."""
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        # http.client sets Content-Length from the body; the token travels as a header only.
        headers = {"X-Upload-Token": token}
        if body is not None:
            headers["Content-Type"] = "application/octet-stream"
        conn.request(method, target, body=body, headers=headers)
        resp = conn.getresponse()
        text = resp.read().decode("utf-8", errors="replace").strip()
        return resp.status, text
    finally:
        conn.close()


def upload(host: str, port: int, token: str, area: str, remote: str, data: bytes,
           timeout: float) -> tuple[int, str]:
    """Store @p data under <area>/<remote>. Returns (HTTP status, reply text)."""
    path = AREA_PREFIX[area] + remote.replace("\\", "/").lstrip("/")
    return send(host, port, token, "PUT", path, data, timeout)


def format_volume(host: str, port: int, token: str, area: str, timeout: float) -> tuple[int, str]:
    """Erase and format a volume. Returns (HTTP status, reply text)."""
    return send(host, port, token, "POST", AREA_PREFIX[area] + "format?confirm=ERASE",
                None, timeout)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("host", help="device IP or host name")
    parser.add_argument("local", nargs="?", help="file to send (upload only)")
    parser.add_argument("remote", nargs="?",
                        help="path on the volume, relative to its root (upload only)")
    parser.add_argument("--area", choices=sorted(AREA_PREFIX), default="card",
                        help="volume to write to (default: card)")
    parser.add_argument("--format", dest="format_area", choices=sorted(AREA_PREFIX),
                        help="erase and format this volume instead of uploading")
    parser.add_argument("--port", type=int, default=80)
    parser.add_argument("--token", default=os.environ.get("UPLOAD_TOKEN", ""),
                        help="upload token (default: $UPLOAD_TOKEN)")
    parser.add_argument("--timeout", type=float, default=120.0,
                        help="socket timeout in seconds (large files over ESP-AT are slow)")
    args = parser.parse_args()

    if not args.token:
        print("no token: pass --token or set UPLOAD_TOKEN", file=sys.stderr)
        return 1

    if args.format_area:
        if args.local or args.remote:
            print("--format takes no file arguments", file=sys.stderr)
            return 1
        status, text = format_volume(args.host, args.port, args.token, args.format_area,
                                     args.timeout)
        expected = SUCCESS["format"]
    else:
        if not args.local or not args.remote:
            print("upload needs <local-file> and <remote-path>, or use --format", file=sys.stderr)
            return 1
        with open(args.local, "rb") as f:
            data = f.read()
        status, text = upload(args.host, args.port, args.token, args.area, args.remote, data,
                              args.timeout)
        expected = SUCCESS["upload"]

    print(f"{status} {text}")
    return 0 if status == expected else 1


if __name__ == "__main__":
    sys.exit(main())
