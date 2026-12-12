#!/usr/bin/env python3
"""Build relocatable applet images (<name>.app) for the firmware's applet loader.

    python tools/build_applet.py [--cxx arm-none-eabi-g++] [--out build/apps] [name ...]

An applet lives in applets/<name>/ with entry point <name>_applet.cpp; any other
*.cpp in that folder and any shared firmware sources listed in EXTRA_SOURCES are compiled
and linked into the same image. Nothing about its address is fixed: it is linked at 0 and
the core relocates it when it loads it. The output file is

    AppletHeader (48 bytes, targets/stm32/src/applet/applet_abi.h)
    image        the linked bytes, from 0 up to the end of .data
    relocations  one uint32 per absolute address in the image (the image offset of the word)

Absolute addresses are found from the ELF relocations (--emit-relocs): R_ARM_ABS32 words
are listed; PC-relative branches stay as they are, since the whole image moves together.
The build stops on any other kind of absolute relocation (for example movw/movt pairs):
the image would not be relocatable. -mword-relocations keeps the compiler from making them.

Applets are built without libc (applets/runtime/applet_rt.c supplies the few string
and memory functions they use).
"""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
APPLET_ABI = 4
APPLET_MAGIC = 0x4C505041          # "APPL" little-endian
HEADER_FMT = "<IHHIIII16sII"       # AppletHeader, 48 bytes
NAME_CAP = 16
NAME_RE = re.compile(r"[a-z0-9_]{1,%d}" % (NAME_CAP - 1))
IMAGE_LIMIT = 32 * 1024            # heap budget for applet images (targets/stm32/ld/STM32F407VE.ld)

# ELF constants (32-bit little-endian).
SHT_REL = 9
SHF_ALLOC = 0x2
R_ARM_NONE, R_ARM_ABS32, R_ARM_REL32 = 0, 2, 3
R_ARM_TARGET1 = 38                 # ABS32 in the ARM EABI tables (only in discarded sections)
# PC-relative kinds: fine in a relocatable image, because code and data move together.
R_ARM_PC_RELATIVE = {10, 28, 29, 30, 42, 51, 52, 102, 103}  # THM_CALL, CALL, JUMP24, THM_JUMP24, PREL31, THM_JUMP19, THM_JUMP6, THM_JUMP11, THM_JUMP8

COMMON_FLAGS = [
    "-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=soft",
    "-mword-relocations",
    "-Os", "-g0",
    "-ffunction-sections", "-fdata-sections", "-fno-common",
    "-fno-asynchronous-unwind-tables",
    "-Wall", "-Wextra", "-Wshadow",
    "-I", str(ROOT / "targets" / "stm32" / "src"), "-I", str(ROOT / "applets"),
    "-I", str(ROOT / "third_party/etl/include"),
]
CXX_FLAGS = [
    "-std=gnu++17",
    "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-fno-use-cxa-atexit",
]
RUNTIME_SOURCES = ["applets/runtime/applet_rt.c"]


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


# Firmware sources an applet compiles in besides the .cpp files of its own folder.
# The http applet answers with the router and the 404 page that the firmware used to carry.
EXTRA_SOURCES = {
    "http": ["targets/stm32/src/web/web_router.cpp"],
    "site": ["targets/stm32/src/web/assets/not_found_page.cpp"],
    "coap": ["targets/stm32/src/coap/coap_codec.cpp"],
    "mqtt": ["targets/stm32/src/mqtt/mqtt_codec.cpp", "targets/stm32/src/mqtt/mqtt_frame.cpp"],
    "uart": ["targets/stm32/src/kernel/uart_loader.cpp"],
    "rpc": ["targets/stm32/src/kernel/uart_loader.cpp"],
}


def discover() -> dict[str, pathlib.Path]:
    """Every applets/<name>/<name>_applet.cpp is an applet named <name>."""
    found: dict[str, pathlib.Path] = {}
    for folder in sorted((ROOT / "applets").iterdir()):
        src = folder / f"{folder.name}_applet.cpp"
        if folder.is_dir() and src.is_file():
            if not NAME_RE.fullmatch(folder.name):
                sys.exit(f"{folder.name}: not a legal applet name ([a-z0-9_], up to {NAME_CAP - 1})")
            found[folder.name] = src
    return found


def applet_sources(name: str, entry: pathlib.Path) -> list[pathlib.Path]:
    """The entry file, the other .cpp files of the folder, then the shared firmware sources."""
    own = sorted(entry.parent.glob("*.cpp"))
    shared = [ROOT / p for p in EXTRA_SOURCES.get(name, [])]
    return own + shared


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


def absolute_words(elf: pathlib.Path, image_size: int, name: str) -> list[int]:
    """Image offsets of every word that holds an absolute address, from the ELF relocations."""
    data = elf.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        sys.exit(f"{name}: not a 32-bit little-endian ELF")
    e_shoff, = struct.unpack_from("<I", data, 0x20)
    e_shentsize, e_shnum = struct.unpack_from("<HH", data, 0x2E)
    sections = [struct.unpack_from("<IIIIIIIIII", data, e_shoff + i * e_shentsize)
                for i in range(e_shnum)]
    # section header fields: name, type, flags, addr, offset, size, link, info, addralign, entsize

    offsets: set[int] = set()
    for sec in sections:
        if sec[1] != SHT_REL:
            continue
        target = sections[sec[7]] if sec[7] < len(sections) else None
        if target is None or not (target[2] & SHF_ALLOC):
            continue                    # relocations of debug or other non-loaded sections
        for k in range(sec[5] // 8):
            r_offset, r_info = struct.unpack_from("<II", data, sec[4] + 8 * k)
            kind = r_info & 0xFF
            if kind in (R_ARM_NONE, R_ARM_REL32) or kind in R_ARM_PC_RELATIVE:
                continue
            if kind not in (R_ARM_ABS32, R_ARM_TARGET1):
                sys.exit(f"{name}: relocation type {kind} at 0x{r_offset:08X} is not "
                         f"position independent (expected only R_ARM_ABS32)")
            if r_offset % 4 or r_offset + 4 > image_size:
                sys.exit(f"{name}: absolute address at 0x{r_offset:08X} is outside the image")
            offsets.add(r_offset)
    return sorted(offsets)


def linker_script(out_dir: pathlib.Path) -> pathlib.Path:
    template = (ROOT / "applets" / "applet.ld").read_text(encoding="utf-8")
    path = out_dir / "applet.ld"
    path.write_text(template.replace("@SIZE@", str(IMAGE_LIMIT)), encoding="utf-8")
    return path


def build(name: str, entry: pathlib.Path, cxx: str, out_dir: pathlib.Path) -> pathlib.Path:
    work = out_dir / name
    work.mkdir(parents=True, exist_ok=True)

    ld = linker_script(work)
    objects = []
    sources = [ROOT / f for f in RUNTIME_SOURCES] + applet_sources(name, entry)
    for src_path in sources:
        obj = work / (src_path.stem + ".o")
        if src_path.suffix == ".c":
            # The runtime must not have its loops turned back into memcpy/memset calls.
            cmd = [cxx, "-x", "c", "-std=gnu11", *COMMON_FLAGS,
                   "-fno-tree-loop-distribute-patterns", "-c", str(src_path), "-o", str(obj)]
        else:
            cmd = [cxx, *CXX_FLAGS, *COMMON_FLAGS, "-c", str(src_path), "-o", str(obj)]
        run(cmd)
        # ModuleLoader does not run .init_array; reject any dynamic C++ global constructor
        # at build time instead of shipping a silently zero-initialized object.
        obj_hdrs = subprocess.check_output([tool(cxx, "objdump"), "-h", str(obj)], text=True)
        for line in obj_hdrs.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1].startswith(".init_array") and int(parts[2], 16) > 0:
                sys.exit(f"{name}: {src_path.name} has dynamic global constructors ({parts[1]}). "
                         f"Initialize objects inside init() instead.")
        objects.append(str(obj))

    elf = work / f"{name}.elf"
    run([cxx, *COMMON_FLAGS, "-nostdlib", "-nostartfiles",
         f"-Wl,-T,{ld}", "-Wl,--gc-sections", "-Wl,--emit-relocs",
         f"-Wl,-Map,{work / (name + '.map')}",
         *objects, "-lgcc", "-o", str(elf)])

    objcopy = tool(cxx, "objcopy")
    nm = tool(cxx, "nm")
    image_path = work / f"{name}.bin"
    run([objcopy, "-O", "binary", str(elf), str(image_path)])
    image = image_path.read_bytes()

    syms = symbol_addresses(nm, elf, {"__applet_image_end", "__applet_bss_end"})
    image_size = syms["__applet_image_end"]
    mem_size = syms["__applet_bss_end"]
    if image_size != len(image):
        sys.exit(f"{name}: image is {len(image)} bytes, linker says {image_size}")
    if mem_size > IMAGE_LIMIT:
        sys.exit(f"{name}: needs {mem_size} bytes, applet RAM holds {IMAGE_LIMIT}")

    relocs = absolute_words(elf, image_size, name)
    reloc_bytes = b"".join(struct.pack("<I", off) for off in relocs)
    crc = zlib.crc32(image + reloc_bytes) & 0xFFFFFFFF

    header = struct.pack(
        HEADER_FMT,
        APPLET_MAGIC,
        APPLET_ABI,
        struct.calcsize(HEADER_FMT),
        len(relocs),
        image_size,
        mem_size,
        crc,
        name.encode("ascii").ljust(NAME_CAP, b"\0"),
        0, 0,
    )
    app = out_dir / f"{name}.app"
    app.write_bytes(header + image + reloc_bytes)
    manifest = entry.parent / "manifest.json"
    if manifest.is_file():
        import json as _json
        compact = _json.dumps(_json.loads(manifest.read_text(encoding="utf-8")),
                              separators=(",", ":"), ensure_ascii=False)
        (out_dir / f"{name}.json").write_text(compact, encoding="utf-8")
    print(f"{app}: {len(header) + len(image) + len(reloc_bytes)} bytes "
          f"(image {image_size}, memory {mem_size}, {len(relocs)} relocations)")
    return app


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("names", nargs="*",
                        help="applets to build (default: every applets/<name>/<name>_applet.cpp)")
    parser.add_argument("--cxx", default="arm-none-eabi-g++",
                        help="ARM GCC C++ driver (default: arm-none-eabi-g++ on PATH)")
    parser.add_argument("--out", default=str(ROOT / "build" / "apps"),
                        help="output folder (default: build/apps)")
    args = parser.parse_args()

    applets = discover()
    names = args.names or sorted(applets)
    unknown = [n for n in names if n not in applets]
    if unknown:
        parser.error(f"unknown applet: {', '.join(unknown)}")

    cxx = args.cxx if os.path.isabs(args.cxx) else (shutil.which(args.cxx) or args.cxx)
    out_dir = pathlib.Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    for name in names:
        build(name, applets[name], cxx, out_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
