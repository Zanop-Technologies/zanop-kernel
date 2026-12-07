#!/usr/bin/env python3
"""Embeds a user-program ELF as an assembly data blob.

Used by the Makefile to turn user-programs/<name> into
src/posix/<name>_elf.asm so the boot self-test can run it through the
in-kernel ELF loader without a disk.
"""
import sys


def main() -> None:
    if len(sys.argv) != 3:
        print("usage: embed_elf.py <elf> <out.asm>", file=sys.stderr)
        sys.exit(1)
    data = open(sys.argv[1], "rb").read()
    name = sys.argv[2].rsplit("/", 1)[-1].replace(".asm", "").replace("_elf", "")
    with open(sys.argv[2], "w") as f:
        f.write(f"; {sys.argv[1]} embedded for the boot self-test (generated\n")
        f.write("; by tools/embed_elf.py; do not edit).\n")
        f.write("global %s_elf_start, %s_elf_end\n" % (name, name))
        f.write("section .rodata\nalign 8\n%s_elf_start:\n" % name)
        for i in range(0, len(data), 16):
            f.write("    db " + ",".join("0x%02x" % b for b in data[i:i + 16]) + "\n")
        f.write("%s_elf_end:\n" % name)


if __name__ == "__main__":
    main()
