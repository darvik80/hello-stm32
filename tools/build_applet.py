#!/usr/bin/env python3
"""Build applet images (<name>.app) for the firmware's applet slots.

    python tools/build_applet.py [--cxx arm-none-eabi-g++] [--out build/apps] [site store]

Each applet is linked for the SRAM slot it runs from (the table in
src-rtos/applet/applet_loader.cpp must agree with APPLETS below). The output file is
a 48-byte AppletHeader (src-rtos/applet/applet_abi.h) followed by the image: the
linked program bytes, from the slot base up to the end of .data. The zeroed .bss is
not stored; the header gives its end as mem_size.

Applets are built without libc (src-applet/runtime/applet_rt.c supplies the few
string and memory functions they use).
"""

from __future__ import annotations

import argparse
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
APPLET_ABI = 1
APPLET_MAGIC = 0x4C505041          # "APPL" little-endian
HEADER_FMT = "<IHHIIII16sII"       # AppletHeader, 48 bytes
NAME_CAP = 16

APPLETS = {
    "site": {
        "base": 0x20018000,
        "size": 16 * 1024,
        "sources": ["src-applet/site/site_applet.cpp"],
    },
    "store": {
        "base": 0x2001C000,
        "size": 16 * 1024,
        "sources": ["src-applet/store/store_applet.cpp"],
    },
}

RUNTIME_SOURCES = ["src-applet/runtime/applet_rt.c"]

COMMON_FLAGS = [
    "-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=soft",
    "-Os", "-g0",
    "-ffunction-sections", "-fdata-sections", "-fno-common",
    "-fno-asynchronous-unwind-tables", "-ffreestanding",
    "-Wall", "-Wextra", "-Wshadow",
    "-I", str(ROOT / "src-rtos"), "-I", str(ROOT / "src-applet"),
]
CXX_FLAGS = [
    "-std=gnu++17",
    "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-fno-use-cxa-atexit",
]


def tool(cxx: str, name: str) -> str:
    """arm-none-eabi-<name> next to the compiler driver, keeping a .exe suffix."""
    folder, base = os.path.split(cxx)
    ext = ".exe" if base.lower().endswith(".exe") else ""
    candidate = os.path.join(folder, f"arm-none-eabi-{name}{ext}")
    if folder and os.path.exists(candidate):
        return candidate
    found = shutil.which(f"arm-none-eabi-{name}")
    if not found:
        sys.exit(f"cannot find arm-none-eabi-{name}")
    return found


def run(cmd: list[str]) -> None:
    result = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        sys.exit(f"command failed: {' '.join(cmd)}")


def symbol_addresses(nm: str, elf: pathlib.Path, names: set[str]) -> dict[str, int]:
    out = subprocess.run([nm, "-n", str(elf)], capture_output=True, text=True, check=True).stdout
    found: dict[str, int] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] in names:
            found[parts[2]] = int(parts[0], 16)
    missing = names - found.keys()
    if missing:
        sys.exit(f"missing linker symbols: {', '.join(sorted(missing))}")
    return found


def linker_script(name: str, base: int, size: int, out_dir: pathlib.Path) -> pathlib.Path:
    template = (ROOT / "src-applet" / "applet.ld").read_text(encoding="utf-8")
    text = template.replace("@BASE@", f"0x{base:08X}").replace("@SIZE@", str(size))
    path = out_dir / f"{name}.ld"
    path.write_text(text, encoding="utf-8")
    return path


def build(name: str, cxx: str, out_dir: pathlib.Path) -> pathlib.Path:
    spec = APPLETS[name]
    base, size = spec["base"], spec["size"]
    work = out_dir / name
    work.mkdir(parents=True, exist_ok=True)

    ld = linker_script(name, base, size, work)
    objects = []
    for src in RUNTIME_SOURCES + spec["sources"]:
        src_path = ROOT / src
        obj = work / (pathlib.Path(src).stem + ".o")
        if src.endswith(".c"):
            # The runtime must not have its loops turned back into memcpy/memset calls.
            cmd = [cxx, "-x", "c", "-std=gnu11", *COMMON_FLAGS,
                   "-fno-tree-loop-distribute-patterns", "-c", str(src_path), "-o", str(obj)]
        else:
            cmd = [cxx, *CXX_FLAGS, *COMMON_FLAGS, "-c", str(src_path), "-o", str(obj)]
        run(cmd)
        objects.append(str(obj))

    elf = work / f"{name}.elf"
    run([cxx, *COMMON_FLAGS, "-nostdlib", "-nostartfiles",
         f"-Wl,-T,{ld}", "-Wl,--gc-sections", f"-Wl,-Map,{work / (name + '.map')}",
         *objects, "-lgcc", "-o", str(elf)])

    objcopy = tool(cxx, "objcopy")
    nm = tool(cxx, "nm")
    image_path = work / f"{name}.bin"
    run([objcopy, "-O", "binary", str(elf), str(image_path)])
    image = image_path.read_bytes()

    syms = symbol_addresses(nm, elf, {"__applet_image_end", "__applet_bss_end"})
    image_size = syms["__applet_image_end"] - base
    mem_size = syms["__applet_bss_end"] - base
    if image_size != len(image):
        sys.exit(f"{name}: image is {len(image)} bytes, linker says {image_size}")
    if mem_size > size:
        sys.exit(f"{name}: needs {mem_size} bytes, slot holds {size}")
    if len(name.encode()) >= NAME_CAP:
        sys.exit(f"{name}: name too long")

    header = struct.pack(
        HEADER_FMT,
        APPLET_MAGIC,
        APPLET_ABI,
        struct.calcsize(HEADER_FMT),
        base,
        image_size,
        mem_size,
        zlib.crc32(image) & 0xFFFFFFFF,
        name.encode("ascii").ljust(NAME_CAP, b"\0"),
        0, 0,
    )
    app = out_dir / f"{name}.app"
    app.write_bytes(header + image)
    print(f"{app}: {len(header) + len(image)} bytes "
          f"(image {image_size}, memory {mem_size} of {size}, base 0x{base:08X})")
    return app


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("names", nargs="*", default=sorted(APPLETS),
                        help="applets to build (default: all)")
    parser.add_argument("--cxx", default="arm-none-eabi-g++",
                        help="ARM GCC C++ driver (default: arm-none-eabi-g++ on PATH)")
    parser.add_argument("--out", default=str(ROOT / "build" / "apps"),
                        help="output folder (default: build/apps)")
    args = parser.parse_args()

    unknown = [n for n in args.names if n not in APPLETS]
    if unknown:
        parser.error(f"unknown applet: {', '.join(unknown)}")

    cxx = args.cxx if os.path.isabs(args.cxx) else (shutil.which(args.cxx) or args.cxx)
    out_dir = pathlib.Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    for name in args.names:
        build(name, cxx, out_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
