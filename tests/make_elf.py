#!/usr/bin/env python3
"""Write a little-endian ELF whose dynamic segment names one library.

argv: class(1|2) machine needed runpath output [extra-nul-string]
machine is e_machine (arm 40, arm64 183, x86 3, x86_64 62, riscv64 243).
The load segment's virtual addresses match file offsets, which is all the
generator's ELF reader needs.
"""

import struct
import sys


def main() -> None:
    elf_class = int(sys.argv[1])
    machine = int(sys.argv[2])
    needed = sys.argv[3].encode() + b"\0"
    runpath = sys.argv[4].encode() + b"\0"
    output = sys.argv[5]
    extra = sys.argv[6].encode() + b"\0" if len(sys.argv) > 6 else b""
    if elf_class not in (1, 2):
        raise SystemExit("class must be 1 or 2")

    ehsize = 64 if elf_class == 2 else 52
    phsize = 56 if elf_class == 2 else 32
    dynent = 16 if elf_class == 2 else 8
    phoff = ehsize
    dynoff = phoff + 2 * phsize
    dynsz = 6 * dynent
    stroff = dynoff + dynsz
    strtab = b"\0" + needed + runpath + extra
    filesz = stroff + len(strtab)

    def u16(value: int) -> bytes:
        return struct.pack("<H", value)

    def u32(value: int) -> bytes:
        return struct.pack("<I", value)

    def u64(value: int) -> bytes:
        return struct.pack("<Q", value)

    ident = bytes([0x7F, ord("E"), ord("L"), ord("F"), elf_class, 1, 1, 0]) + bytes(8)
    if elf_class == 2:
        ehdr = b"".join(
            [
                ident,
                u16(3),
                u16(machine),
                u32(1),
                u64(0),
                u64(phoff),
                u64(0),
                u32(0),
                u16(ehsize),
                u16(phsize),
                u16(2),
                u16(0),
                u16(0),
                u16(0),
            ]
        )
    else:
        ehdr = b"".join(
            [
                ident,
                u16(3),
                u16(machine),
                u32(1),
                u32(0),
                u32(phoff),
                u32(0),
                u32(0),
                u16(ehsize),
                u16(phsize),
                u16(2),
                u16(0),
                u16(0),
                u16(0),
            ]
        )
    if len(ehdr) != ehsize:
        raise SystemExit(f"ehdr {len(ehdr)} != {ehsize}")

    def phdr(ptype: int, offset: int, size: int, flags: int) -> bytes:
        if elf_class == 2:
            return b"".join(
                [
                    u32(ptype),
                    u32(flags),
                    u64(offset),
                    u64(offset),
                    u64(offset),
                    u64(size),
                    u64(size),
                    u64(0x1000),
                ]
            )
        return b"".join(
            [
                u32(ptype),
                u32(offset),
                u32(offset),
                u32(offset),
                u32(size),
                u32(size),
                u32(flags),
                u32(0x1000),
            ]
        )

    dynamic = b"".join(
        [
            (u64(1) + u64(1)) if elf_class == 2 else (u32(1) + u32(1)),
            (u64(5) + u64(stroff)) if elf_class == 2 else (u32(5) + u32(stroff)),
            (u64(10) + u64(len(strtab))) if elf_class == 2 else (u32(10) + u32(len(strtab))),
            (u64(29) + u64(1 + len(needed))) if elf_class == 2 else (u32(29) + u32(1 + len(needed))),
            (u64(0) + u64(0)) if elf_class == 2 else (u32(0) + u32(0)),
            (u64(0) + u64(0)) if elf_class == 2 else (u32(0) + u32(0)),
        ]
    )
    if len(dynamic) != dynsz:
        raise SystemExit(f"dynamic {len(dynamic)} != {dynsz}")
    blob = ehdr + phdr(1, 0, filesz, 5) + phdr(2, dynoff, dynsz, 6) + dynamic + strtab
    if len(blob) != filesz:
        raise SystemExit(f"file {len(blob)} != {filesz}")
    with open(output, "wb") as out:
        out.write(blob)


if __name__ == "__main__":
    main()
