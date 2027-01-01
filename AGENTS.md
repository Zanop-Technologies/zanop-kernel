# Guide for AI Agents

## Before you write
- Explore the contents of this repository
- Do not commit to main, create a branch for PR requests
- When the user explicitly asks to commit to main, commit directly to main (no branch) and sign off with `git -s`
- Do not assume, if something is wrong, check the code, rewrite, recompile
- Do not add UNIX commands but implement commands in COMMANDLIST.md
- Signoff your commits using `git -sm "COMMIT TEXT"`
- Do not include GPLv2 code or other incompatible licenses with the GNU AGPLv3, and only include permissive licenses and write your own code, you can either make an exception for them in `LICENSES/exempt` with a SPDX identifier OR merge them and keep the original notice using a SPDX identifier in the specific file
- If it is a source file (.c/.cpp) add it to Makefile and Template.makefile

## What has been completed
- [x] Bootloader
- [x] Drivers (Keyboard, Mouse, VGA, e1000, QCA6174 WiFi — see `docs/net/qca6174.md`, etc...)
- [x] QEMU Testing & Virtualbox Testing
- [x] Memory and GDT
- [x] Shell & User Interface
- [x] Filesystem & Drivers
- [x] lwext4 integrated, ext4 is the default filesystem (`EXT4=0` opts out)
- [x] User Space & System Calls

## What has not been completed
- Completing the POSIX layer 
- Dynamic ELF support (interpreter, relocations, shared libraries); static ELF64 executables load and run from the shell (`docs/sys/multitasking.md`)
- Full 32-bit x86 (i386) kernel support; a standalone Multiboot2 i386 kernel with its own GDT, exception/IRQ IDT, remapped PIC and PIT tick lives in `src/arch/i386/` (`make i386-kernel`), but the main kernel and drivers remain x86-64-only
- SATA and IDE Support
- HDMI, DVI, DP support for monitors
- USB 1.0, 1.1, 2.0 support
- QCA6174 firmware download / HTC-WMI handshake against real hardware and the WPA2 4-way handshake (`docs/net/qca6174.md`)
- Porting F2FS, BTRFS, OpenZFS, XFS, ext2 and 3

<!--  AUDIT YOUR CHANGES BELOW -->