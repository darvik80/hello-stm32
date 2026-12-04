#!/usr/bin/env python3
"""Upload applets or files directly to the STM32 board over the console UART (USART2).

Uses the line-based ASCII+Base64+CRC32 protocol handled by src-rtos/kernel/uart_loader.cpp.
Zero network applets are needed on the board — suitable for bootstrapping a blank flash or
recovering after an ABI bump.

Examples:
    python tools/uart_upload.py COM3 ping
    python tools/uart_upload.py COM3 ls flash apps
    python tools/uart_upload.py COM3 put build/debug/apps/http.app apps/http.app
    python tools/uart_upload.py COM3 put-apps build/debug/apps
    python tools/uart_upload.py COM3 apps
    python tools/uart_upload.py COM3 start http
    python tools/uart_upload.py COM3 reboot
"""

from __future__ import annotations

import argparse
import base64
import pathlib
import sys
import time
import zlib

import serial

CHUNK_BYTES = 192


def read_reply(ser: serial.Serial, timeout: float = 5.0) -> str:
    """Wait for a line starting with '!OK' or '!ERR', ignoring normal firmware log lines."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        raw = ser.readline()
        if not raw:
            continue
        line = raw.decode("utf-8", errors="replace").strip()
        if line.startswith("!OK") or line.startswith("!ERR"):
            return line
    raise TimeoutError("no response from board")


def send_cmd(ser: serial.Serial, cmd: str, timeout: float = 5.0) -> str:
    ser.reset_input_buffer()
    ser.write((cmd + "\n").encode("ascii"))
    ser.flush()
    reply = read_reply(ser, timeout=timeout)
    if reply.startswith("!ERR"):
        raise RuntimeError(f"{cmd.split()[0]} failed: {reply}")
    return reply


def upload_file(ser: serial.Serial, volume: str, remote_path: str, data: bytes) -> None:
    total_crc = zlib.crc32(data) & 0xFFFFFFFF
    send_cmd(ser, f"!PUT {volume} {remote_path} {len(data)} {total_crc:08x}", timeout=8.0)

    seq = 0
    for off in range(0, len(data), CHUNK_BYTES):
        chunk = data[off : off + CHUNK_BYTES]
        chunk_crc = zlib.crc32(chunk) & 0xFFFFFFFF
        b64 = base64.b64encode(chunk).decode("ascii")
        # Retry a chunk once on transient UART glitch.
        try:
            send_cmd(ser, f"!D {seq} {chunk_crc:08x} {b64}", timeout=5.0)
        except (TimeoutError, RuntimeError):
            send_cmd(ser, f"!D {seq} {chunk_crc:08x} {b64}", timeout=5.0)
        seq += 1

    reply = send_cmd(ser, "!END", timeout=10.0)
    print(f"ok  {volume}:{remote_path} ({len(data)} B, crc={total_crc:08x}): {reply}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Upload files/applets over STM32 console UART.")
    parser.add_argument("port", help="Serial port (e.g. COM3 or /dev/ttyACM0)")
    parser.add_argument("--baud", type=int, default=115200)
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("ping")
    p_ls = sub.add_parser("ls")
    p_ls.add_argument("volume", choices=["flash", "sd"], default="flash", nargs="?")
    p_ls.add_argument("dir", default="", nargs="?")

    p_put = sub.add_parser("put")
    p_put.add_argument("local", type=pathlib.Path)
    p_put.add_argument("remote")
    p_put.add_argument("--volume", choices=["flash", "sd"], default="flash")

    p_apps_dir = sub.add_parser("put-apps")
    p_apps_dir.add_argument("dir", type=pathlib.Path, default=pathlib.Path("build/debug/apps"), nargs="?")

    p_rm = sub.add_parser("rm")
    p_rm.add_argument("remote")
    p_rm.add_argument("--volume", choices=["flash", "sd"], default="flash")

    sub.add_parser("apps")
    p_start = sub.add_parser("start")
    p_start.add_argument("name")
    p_stop = sub.add_parser("stop")
    p_stop.add_argument("name")
    sub.add_parser("reboot")

    args = parser.parse_args()

    with serial.Serial(args.port, args.baud, timeout=0.25) as ser:
        if args.cmd == "ping":
            print(send_cmd(ser, "!PING"))
        elif args.cmd == "ls":
            suffix = f" {args.dir}" if args.dir else ""
            print(send_cmd(ser, f"!LS {args.volume}{suffix}"))
        elif args.cmd == "put":
            upload_file(ser, args.volume, args.remote, args.local.read_bytes())
        elif args.cmd == "put-apps":
            files = sorted(args.dir.glob("*.app"))
            if not files:
                print(f"no .app files in {args.dir}", file=sys.stderr)
                return 1
            for f in files:
                upload_file(ser, "flash", f"apps/{f.name}", f.read_bytes())
        elif args.cmd == "rm":
            print(send_cmd(ser, f"!RM {args.volume} {args.remote}"))
        elif args.cmd == "apps":
            print(send_cmd(ser, "!APPS"))
        elif args.cmd == "start":
            print(send_cmd(ser, f"!START {args.name}", timeout=10.0))
        elif args.cmd == "stop":
            print(send_cmd(ser, f"!STOP {args.name}", timeout=10.0))
        elif args.cmd == "reboot":
            print(send_cmd(ser, "!REBOOT"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
