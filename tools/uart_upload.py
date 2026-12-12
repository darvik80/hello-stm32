#!/usr/bin/env python3
"""Upload applets or files directly to the STM32 board over UART (USART2) or ST-Link SWD.

Uses the line-based ASCII+Base64+CRC32 protocol handled by targets/stm32/src/kernel/uart_loader.cpp.
Zero network applets are needed on the board — suitable for bootstrapping a blank flash or
recovering after an ABI bump.

Examples:
    python tools/uart_upload.py COM3 ping
    python tools/uart_upload.py swd ping
    python tools/uart_upload.py swd put-apps build/debug/apps
    python tools/uart_upload.py swd start http
    python tools/uart_upload.py COM3 put build/debug/apps/http.app apps/http.app
"""

from __future__ import annotations

import argparse
import base64
import os
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import time
import zlib

CHUNK_BYTES = 192
SWD_MAGIC = 0x4C445231


class SerialLink:
    def __init__(self, port: str, baud: int) -> None:
        import serial

        self._ser = serial.Serial(port, baud, timeout=0.25)

    def __enter__(self) -> "SerialLink":
        return self

    def __exit__(self, *exc) -> None:
        self._ser.close()

    def reset_input(self) -> None:
        self._ser.reset_input_buffer()

    def write(self, data: bytes) -> None:
        self._ser.write(data)
        self._ser.flush()

    def readline(self, timeout: float) -> str | None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            raw = self._ser.readline()
            if raw:
                return raw.decode("utf-8", errors="replace").strip()
        return None


class SwdLink:
    """Talks to `g_swd_loader_bridge` in STM32 SRAM through OpenOCD's TCL port."""

    def __init__(self, elf_path: pathlib.Path, openocd_path: str | None) -> None:
        self._addr = self._find_symbol(elf_path)
        self._openocd = openocd_path or self._find_openocd()
        self._proc: subprocess.Popen[bytes] | None = None
        self._sock: socket.socket | None = None
        self._rx_buf = bytearray()
        self._cap = 512

    @staticmethod
    def _find_openocd() -> str:
        env = os.environ.get("OPENOCD_PATH")
        if env and pathlib.Path(env).exists():
            return env
        default = pathlib.Path(r"D:\tools\xpack-openocd-0.12.0-7\bin\openocd.exe")
        if default.exists():
            return str(default)
        found = shutil.which("openocd")
        if not found:
            raise RuntimeError("openocd not found; pass --openocd <path>")
        return found

    @staticmethod
    def _find_symbol(elf_path: pathlib.Path) -> int:
        nm = shutil.which("arm-none-eabi-nm")
        if not nm:
            cand = pathlib.Path(
                r"D:\tools\arm-gnu-toolchain\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin\arm-none-eabi-nm.exe"
            )
            if cand.exists():
                nm = str(cand)
        if not nm:
            raise RuntimeError("arm-none-eabi-nm not found")
        out = subprocess.check_output([nm, str(elf_path)], text=True)
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[2] == "g_swd_loader_bridge":
                return int(parts[0], 16)
        raise RuntimeError(f"g_swd_loader_bridge not found in {elf_path}")

    def _tcl(self, cmd: str) -> str:
        assert self._sock is not None
        self._sock.sendall(cmd.encode("ascii") + b"\x1a")
        buf = bytearray()
        while True:
            chunk = self._sock.recv(4096)
            if not chunk:
                raise RuntimeError("OpenOCD TCL connection closed")
            idx = chunk.find(0x1A)
            if idx != -1:
                buf.extend(chunk[:idx])
                return buf.decode("utf-8", errors="replace")
            buf.extend(chunk)

    def _read_u32(self, addr: int) -> int:
        out = self._tcl(f"read_memory 0x{addr:08x} 32 1").strip()
        return int(out, 0)

    def _write_u32(self, addr: int, val: int) -> None:
        self._tcl(f"write_memory 0x{addr:08x} 32 {{0x{val:08x}}}")

    def _read_bytes(self, addr: int, n: int) -> bytes:
        if n == 0:
            return b""
        out = self._tcl(f"read_memory 0x{addr:08x} 8 {n}").strip()
        return bytes(int(tok, 0) for tok in out.split())

    def _write_bytes(self, addr: int, data: bytes) -> None:
        if not data:
            return
        vals = " ".join(f"0x{b:02x}" for b in data)
        self._tcl(f"write_memory 0x{addr:08x} 8 {{{vals}}}")

    def __enter__(self) -> "SwdLink":
        self._proc = subprocess.Popen(
            [
                self._openocd,
                "-f", "interface/stlink.cfg",
                "-f", "target/stm32f4x.cfg",
                "-c", "gdb_port disabled; telnet_port disabled; tcl_port 6666; init",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        deadline = time.monotonic() + 8.0
        while time.monotonic() < deadline:
            try:
                self._sock = socket.create_connection(("127.0.0.1", 6666), timeout=5.0)
                break
            except OSError:
                time.sleep(0.1)
        if self._sock is None:
            raise RuntimeError("could not connect to OpenOCD TCL port")

        magic = self._read_u32(self._addr)
        if magic != SWD_MAGIC:
            raise RuntimeError(f"bad SWD bridge magic 0x{magic:08x} at 0x{self._addr:08x}")
        self._cap = self._read_u32(self._addr + 4)
        self.reset_input()
        return self

    def __exit__(self, *exc) -> None:
        if self._sock is not None:
            try:
                self._tcl("shutdown")
            except OSError:
                pass
            self._sock.close()
        if self._proc is not None:
            try:
                self._proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                self._proc.kill()

    def reset_input(self) -> None:
        tx_head = self._read_u32(self._addr + 16)
        self._write_u32(self._addr + 20, tx_head)
        self._rx_buf.clear()

    def write(self, data: bytes) -> None:
        rx_base = self._addr + 24
        mask = self._cap - 1
        off = 0
        while off < len(data):
            rx_head = self._read_u32(self._addr + 8)
            rx_tail = self._read_u32(self._addr + 12)
            free = self._cap - ((rx_head - rx_tail) & 0xFFFFFFFF)
            if free == 0:
                time.sleep(0.01)
                continue
            take = min(free, len(data) - off)
            idx = rx_head & mask
            first = min(take, self._cap - idx)
            self._write_bytes(rx_base + idx, data[off : off + first])
            if take > first:
                self._write_bytes(rx_base, data[off + first : off + take])
            self._write_u32(self._addr + 8, (rx_head + take) & 0xFFFFFFFF)
            off += take

    def readline(self, timeout: float) -> str | None:
        tx_base = self._addr + 24 + self._cap
        mask = self._cap - 1
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            nl = self._rx_buf.find(b"\n")
            if nl != -1:
                line = self._rx_buf[:nl].decode("utf-8", errors="replace").strip()
                del self._rx_buf[: nl + 1]
                return line

            tx_head = self._read_u32(self._addr + 16)
            tx_tail = self._read_u32(self._addr + 20)
            avail = (tx_head - tx_tail) & 0xFFFFFFFF
            if avail > 0:
                avail = min(avail, self._cap)
                idx = tx_tail & mask
                first = min(avail, self._cap - idx)
                self._rx_buf.extend(self._read_bytes(tx_base + idx, first))
                if avail > first:
                    self._rx_buf.extend(self._read_bytes(tx_base, avail - first))
                self._write_u32(self._addr + 20, (tx_tail + avail) & 0xFFFFFFFF)
                continue
            time.sleep(0.01)
        return None


def read_reply(link, timeout: float = 5.0) -> str:
    """Wait for a line starting with '!OK' or '!ERR', ignoring normal firmware log lines."""
    deadline = time.monotonic() + timeout
    while True:
        rem = deadline - time.monotonic()
        if rem <= 0:
            break
        line = link.readline(rem)
        if not line:
            continue
        if line.startswith("!OK") or line.startswith("!ERR"):
            return line
    raise TimeoutError("no response from board")


def send_cmd(link, cmd: str, timeout: float = 5.0) -> str:
    link.reset_input()
    link.write((cmd + "\n").encode("ascii"))
    reply = read_reply(link, timeout=timeout)
    if reply.startswith("!ERR"):
        raise RuntimeError(f"{cmd.split()[0]} failed: {reply}")
    return reply


def upload_file(link, volume: str, remote_path: str, data: bytes) -> None:
    total_crc = zlib.crc32(data) & 0xFFFFFFFF
    send_cmd(link, f"!PUT {volume} {remote_path} {len(data)} {total_crc:08x}", timeout=8.0)

    seq = 0
    for off in range(0, len(data), CHUNK_BYTES):
        chunk = data[off : off + CHUNK_BYTES]
        chunk_crc = zlib.crc32(chunk) & 0xFFFFFFFF
        b64 = base64.b64encode(chunk).decode("ascii")
        try:
            send_cmd(link, f"!D {seq} {chunk_crc:08x} {b64}", timeout=5.0)
        except (TimeoutError, RuntimeError):
            send_cmd(link, f"!D {seq} {chunk_crc:08x} {b64}", timeout=5.0)
        seq += 1

    reply = send_cmd(link, "!END", timeout=10.0)
    print(f"ok  {volume}:{remote_path} ({len(data)} B, crc={total_crc:08x}): {reply}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Upload files/applets over STM32 UART or SWD.")
    parser.add_argument("port", help="Serial port (e.g. COM3) or 'swd' for ST-Link SWD bridge")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--elf", type=pathlib.Path, default=pathlib.Path("build/debug/hello_rtos.elf"))
    parser.add_argument("--openocd", default=None)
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
    p_boot = sub.add_parser("boot", help="show boot status, or set next-boot mode: normal | safe")
    p_boot.add_argument("mode", choices=["normal", "safe"], nargs="?")

    args = parser.parse_args()

    ctx = (
        SwdLink(args.elf, args.openocd)
        if args.port.lower() == "swd"
        else SerialLink(args.port, args.baud)
    )

    with ctx as link:
        if args.cmd == "ping":
            print(send_cmd(link, "!PING"))
        elif args.cmd == "ls":
            suffix = f" {args.dir}" if args.dir else ""
            print(send_cmd(link, f"!LS {args.volume}{suffix}"))
        elif args.cmd == "put":
            upload_file(link, args.volume, args.remote, args.local.read_bytes())
        elif args.cmd == "put-apps":
            files = sorted(args.dir.glob("*.app")) + sorted(args.dir.glob("*.json"))
            if not files:
                print(f"no .app files in {args.dir}", file=sys.stderr)
                return 1
            for f in files:
                upload_file(link, "flash", f"apps/{f.name}", f.read_bytes())
        elif args.cmd == "rm":
            print(send_cmd(link, f"!RM {args.volume} {args.remote}"))
        elif args.cmd == "apps":
            print(send_cmd(link, "!APPS"))
        elif args.cmd == "boot":
            print(send_cmd(link, "!BOOT" + (f" {args.mode}" if args.mode else "")))
        elif args.cmd == "start":
            print(send_cmd(link, f"!START {args.name}", timeout=10.0))
        elif args.cmd == "stop":
            print(send_cmd(link, f"!STOP {args.name}", timeout=10.0))
        elif args.cmd == "reboot":
            print(send_cmd(link, "!REBOOT"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
