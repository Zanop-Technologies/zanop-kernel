# Zanop Kernel

Zanop is a freestanding x86-64 kernel prototype written in C++ and assembly. It is an independent, custom kernel — not a Linux kernel, and not built from Linux sources. It currently contains boot/interrupt support, keyboard and serial drivers, a small file system, VGA/framebuffer output, a shell with built-in apps and in-kernel Python/Java language runtimes, a POSIX compatibility layer, ring-3 `SYSCALL` support, preemptive multitasking with per-process address spaces, an ELF64 loader, and a statically linked musl C library.

## v1.0.0 highlights
- **Any display size and resolution:** `boot.asm` asks the bootloader for its preferred mode (0x0 dimensions in the Multiboot2 framebuffer request) instead of a fixed 800x600, and the framebuffer driver (`src/framebuffer/framebuffer.cpp`) accepts ANY granted mode -- 32/24/16/15 bpp and any dimensions (pitch padding respected, back buffer scaled to 64 MB covering 4K 32bpp). Pixels pack/unpack through the mode's real channel layout via `Framebuffer::unpack_pixel()`/`pack_pixel()`; see "Display modes" under Build.

- **Preemptive multitasking:** a round-robin scheduler with static priorities (`src/process.cpp`, `src/scheduler.asm`) runs each process on its own 16 KiB kernel stack and preempts it from the PIT timer (250 Hz IRQ0, `src/arch/x86_64/timer.*`) after a 4-tick quantum. `exit()`/`wait4()` turn processes into zombies that are reaped by the parent.
- **Per-process address spaces:** independent page tables (`src/memory/vmem.*`) clone the kernel PML4 (kernel slots shared, user slots deep-copied). User VAs live in a dedicated L4 slot so per-process 4 KiB pages never collide with the kernel's shared mappings; page-table and data pages come from dedicated static pools.
- **ELF64 loader:** `ProcessVM::load_elf()` (`src/process_vm.*`) validates and maps `PT_LOAD` segments, zero-fills `.bss`, and builds the Linux x86-64 process-start stack (argc/argv/envp/auxv). `execve` creates the address space, loads the image and spawns the process; `brk` grows the heap page by page.
- **User-space libc and libc++:** musl v1.2.6 is built as a static x86-64 library for Zanop's high-address ELF ABI, and LLVM libc++ 19.1.7 (with libc++abi and libunwind) is cross-built against it as static archives. The C17 smoke program uses standard headers, floating-point formatting/math, locales, wide characters, calendar conversion, and dynamic allocation; the C++17 smoke program (`user-programs/cpp-hello`) exercises containers, algorithms, streams, RTTI, and exception handling. Exceptions and RTTI are enabled in the runtime; thread support and the time-zone database remain disabled because the kernel does not provide those services yet. See [docs/sys/multitasking.md](docs/sys/multitasking.md).
- **Ring-3 and POSIX foundation:** a first kernel-side POSIX compatibility layer exposes Linux x86-64-style system-call numbers and ABI layouts, and GDT/TSS plus `SYSCALL`/ring-3 support lets kernel-loaded test programs run in user mode.
- **User-mode protection:** CPU exceptions in ring 3 return fault codes instead of silently triple-faulting; pointer arguments must remain inside the process's own user region, and kernel memory stays supervisor-only in every address space.
- **POSIX system calls:** file descriptors, file/directory operations, I/O, memory calls, process identity, signals/kill, exit, `uname`, `getuid` family, and several other Linux-style calls are available through `Syscall::posix_invoke()`.
- **User management MVP:** a bounded 32-user table provides user creation/removal, lookup by ID or name, roles, username updates, and hashed-password updates through generation-checked handles.
- **Boot & interrupts:** boot/interrupt support, keyboard and serial drivers, VGA/framebuffer output, and a shell with built-in apps.
- **Kernel services:** fixed-size process table, per-process kernel stacks, a fixed-region heap allocator with block reuse/coalescing, per-process page-table management, and a `Syscall::invoke()` C++ dispatcher.
- **Networking:** Intel E1000/e1000e drivers behind a NIC registry (`src/net/nic.*`), IPv4/ARP/DHCP/ICMP/UDP/TCP/DNS, and a FreeBSD network-driver compatibility layer (`src/compat/freebsd/`, see `docs/compat/freebsd_net.md`). The kernel is AGPL-3.0, but the compatibility layer is dual-licensed BSD-3-Clause, and a `BSD-drivers-exception` (`LICENSES/exempt/BSD-drivers-exception.txt`, shipped on the ISO) lets BSD-family driver sources be aggregated without changing the licensing of either side.
- **Filesystem:** FAT12/16/32 via a ported [FatFs](http://elm-chan.org/fsw/ff/) R0.16 (long file names enabled; exFAT disabled), with format selecting a compatible FAT variant for the target size; ext2/ext3/ext4 via the BSD-licensed lwext4 VFS driver. Btrfs is not implemented. File, directory, read/write, stat and free-space operations are exposed through the VFS (`src/fs/vfs.cpp`). The root directory is protected by [Bastion](docs/sys/bastion.md): after boot the volume trust gate makes the root undeletable and refuses re-format while it stays closed.

- **Terminal & signals:** keyboard/serial line input, Ctrl-C interruption, and registered signal callbacks (cooperative, current context only).
- **In-kernel language runtimes:** the shell can run programs without leaving the kernel — `py <script.py>` executes Python 3 source with a tree-walking interpreter (`src/tools/kpy.cpp`, a practical subset: numbers/strings/lists/dicts, f-strings and `str.format`, functions, control flow, exceptions (`try/except/else/finally`, `raise`), `import` of `.py` files from the script's directory or `/`, `sys.argv` and `sys.exit`, `os.listdir`/`os.getcwd`/`os.path.exists`, the `math` module, `time.time`/`time.sleep`, reading and writing files with `open()`; host-tested via `make test-kpy` and run at boot by `make selftest`). The interpreter is linked into the kernel and runs on its own 544 KiB stack, since the shell's stack is 16 KiB; it is the one kernel file built with SSE2, for its floats. A Java class-file interpreter (`src/tools/kjava.cpp`) is in the tree but is not built into the kernel yet, so `java <App.class>` only reports that. See [COMMANDLIST.md](COMMANDLIST.md). `kpy` stays a small scripting language; full Python is planned as a CPython port on musl, see [docs/compat/python.md](docs/compat/python.md).
- **GUI direction:** supports modified LXQt and Budgie desktop environments only, without standard upstream desktop-branding; the kernel is distro-agnostic and any downstream distro can rebrand it (see [Multi-distro branding](#multi-distro-branding)).
- **Not supported:** ZFS is not implemented (treat as an external filesystem); Linux Neovim binaries do not run (no dynamic linking, threads, or complete userspace environment).

## ECMXS command reference

The ECMXS project is in the sibling `zanop-ecxms` folder (repository name spelling: `zanop-ecxms`). Its documented command vocabulary includes:

| Command                                | Meaning                                                                                                               |
| -------------------------------------- | --------------------------------------------------------------------------------------------------------------------- |
| `chd <directory>`                      | Move into a directory.                                                                                                |
| `con`                                  | List directory contents.                                                                                              |
| `cre <file>` / `cre dir <directory>`   | Create a file or directory.                                                                                           |
| `del <file>` / `del --dir <directory>` | Remove a file or directory. (`rm` aliases are also documented.)                                                       |
| `lis app`                              | List installed apps; options include `--spef`, `--search`, `--mul`, and `--wd`.                                       |
| `curl --int <URL>` / `curl --dd <URL>` | Interact with or download from a URL; optional `--log` and `--sim` options are documented. `wget` shares these flags. |
| `frt -i -p <packets> <ip>`             | Ping-like networking command (`frt` means “Fart” in ECMXS).                                                           |
| `sy stat` / `sy tsk`                   | Computer stats and task manager; options include logging and ending tasks.                                            |
| `sft check pkg`                        | Check package information.                                                                                            |
| `sft install <package>`                | Install package state from an enabled app repository.                                                                 |
| `sft rm <package>`                     | Remove an installed package.                                                                                           |
| `sft -b rm <package> [package...]`     | Remove multiple packages in bulk.                                                                                      |
| `usr --adm --cre <username>`           | Create a user; `usr --adm --del <username> > /acc` deletes one.                                                       |
| `sdown`, `lg`, `lg --all`              | Shut down or log out.                                                                                                 |

These are ECMXS command-reference entries, not claims that the kernel's current built-in shell implements them. The ECMXS project describes its `.esh` shell as planned for later Zanop OS releases.

## Kernel services

- **Processes:** fixed-size process table, PID/state reporting, per-process kernel stacks, and a preemptive round-robin scheduler with static priorities (see [docs/sys/multitasking.md](docs/sys/multitasking.md)). The PIT timer drives preemption; `yield()` remains available for voluntary switches, and cooperative `Entry` callbacks still work through the old dispatcher.
- **Memory:** a fixed-region heap allocator with block reuse/coalescing; per-process address spaces with independent page tables (`src/memory/vmem.*`), ELF image/stack/heap regions (`src/process_vm.*`), and the program break. Kernel-image VAs convert to physical via the higher-half mapping; page-table and user pages come from dedicated static pools.
- **Filesystem:** [FatFs](http://elm-chan.org/fsw/ff/) R0.16, ported under `src/fs/fatfs/` with a Zanop-specific freestanding glue (`ffsys.h`) and a `diskio` driver that reads and writes through the VFS block-device layer. Formatting selects FAT12/16/32 according to device size; exFAT is disabled. Long file names are on (up to 255 characters, static work buffer); with no usable disk the volume is kept in an 8 MiB RAM disk (`DISKIO_RAM_DEVICE`) so saving and the folder tree still work, but nothing survives power off; permission metadata is cached in-memory, not stored on disk. FatFs is BSD-1-Clause licensed — see `build/misc/licenses/FATFS-BSD-1-Clause.txt`.

- **System-call-style APIs:** `Syscall::invoke()` remains the existing C++ kernel-internal dispatcher. `Syscall::posix_invoke()` dispatches Linux-style POSIX calls and returns results or `-errno`; the two APIs keep separate numbering.
- **Ring 3:** GDT/TSS setup, `SYSCALL` entry, ring-3 program entry, CPU exception stubs, and per-process user address spaces (ELF load base + stack + heap in a dedicated L4 slot). Programs run concurrently under the preemptive scheduler, each in its own address space. Static C++17 user programs are supported: LLVM libc++ 19.1.7, libc++abi, and libunwind are cross-built against musl (`make libcxx-libc`) and linked into `user-programs/cpp-hello`, which runs containers, algorithms, streams, RTTI and exception handling in ring 3. Thread support and the time-zone database are disabled (the kernel has no threads or TZ services yet).
- **Terminal and signals:** keyboard/serial line input, VGA/serial output, Ctrl-C interruption, and registered signal callbacks. Signal delivery is cooperative and limited to the currently executing kernel context.
- **User management:** `src/auth/users_manager.cpp` provides a 32-slot in-memory MVP. Users have numeric IDs, names, password hashes, roles, active/retired state, and generation-checked handles. It is not yet a persistent account system or a complete security boundary.
- **Neovim:** the kernel does not run Linux Neovim binaries. Neovim depends on userspace features that remain incomplete or absent (dynamic libraries, threads, full terminal capabilities).

## POSIX and ring-3 status

The POSIX layer is documented in [`docs/posix.md`](docs/posix.md). It includes Linux x86-64 system-call numbers and layouts, descriptor and open-file tables, file/directory operations, anonymous private mappings, process basics (`execve`, `wait4`, `brk`), and ring-3 `SYSCALL` entry. Host unit tests cover the core implementation (`make test-posix`), and `make selftest` boots a kernel containing ring-3 test programs plus the multitasking/ELF/libc smoke test (16 checks; see [docs/sys/multitasking.md](docs/sys/multitasking.md)).

Important limits include: no `fork` (processes are created only through `execve` or scheduler entry callbacks), threads, pipes, sockets, dynamic linking, or a complete POSIX clock implementation. User processes support anonymous private `mmap`/`munmap`; file-backed mappings and memory protection changes are not implemented. Musl provides the C library, while the available OS services remain limited by the kernel's incomplete POSIX syscall surface.

## Build

The Makefile uses `clang++`, NASM, and a linker for the `x86_64-elf` freestanding target; building the user-space C++ runtime (`make libcxx-libc`) additionally needs CMake and Ninja. Build `zanop.iso` for the themed GRUB menu with GUI and Text Mode entries; GUI mode keeps the detected display resolution, while Text Mode switches to VGA text output. `make no-gui` creates the standalone text-only server ISO. If your system names the GRUB ISO utility `grub2-mkrescue` instead of `grub-mkrescue`, build with `make GRUB_MKRESCUE=grub2-mkrescue`. The external desktop shell and GUI components are not included in the kernel repository.

A standalone 32-bit x86 (i386) kernel is available with `make i386-kernel`.
It is a Multiboot2 kernel with its own GDT, exception/IRQ IDT, remapped PIC,
and PIT tick display, built from `src/arch/i386/`. Use `make i386-kernel-iso`
to package it with GRUB and `make run-i386-kernel` to boot it in QEMU. This is
an isolated 32-bit bring-up kernel; the main kernel and its drivers remain
x86-64-only.

The in-kernel `ld` and `make` tools (`src/tools/kld.cpp`, `src/tools/kmake.cpp`)
are also built on the host from source with `make host-tools` (they used to be
committed as the prebuilt binaries `zk` and `test_kld` under
`build/test-tools/`), and `make test-tools` links the `samples/` objects with
the host build of the linker. The GNU license texts for the GNU Make / GNU
Binutils (GNU ld) tools these work-alike are kept under `LICENSES/gnu/`.

ECMXS shell scripts (`.esh`) are run with `run -s <script.esh>` (or
`run --script <script.esh>`) by the in-kernel `.esh` interpreter
(`src/tools/esh.cpp`). The script language is bash-flavoured: statements run
ECMXS commands, and variables are declared with a type:
`def(str|int|bool|null|array) name=content`. See the "ECMXS shell scripts (.esh)"
section of COMMANDLIST.md for the full syntax; `make test-esh` runs the
interpreter's host test cases.

### Display modes (any size and resolution)

The kernel no longer assumes a fixed display. At boot, `boot.asm` asks the
bootloader for its *preferred* resolution (Multiboot2 framebuffer request with
`0x0` dimensions) instead of the old hardcoded 800x600, so whatever the
hardware or VM picks is what the OS uses.

The framebuffer driver (`src/framebuffer/framebuffer.cpp`) then accepts ANY
mode the bootloader grants:

- **Any depth** -- 32/24/16/15 bpp all work. Pixels are packed and unpacked
  through the mode's real channel layout (positions/sizes from the Multiboot
  color-info fields), not a fixed RGB888 word. Exposed as
  `Framebuffer::bytes_per_pixel()`, `unpack_pixel()` and `pack_pixel()` for
  code that blends or tints raw pixels (boot logo fade, text italics).
- **Any resolution** -- 640x480 through 4K and beyond; the only validations
  are structural (1..4 bytes per pixel, pitch at least `width * bpp`, all
  three channels present, direct-RGB color type).
- **Pitch-safe** -- row padding larger than `width * bpp` is handled
  everywhere; every blit walks `info.pitch`.
- **Double buffering scales with the mode** -- the back buffer cap is 64 MB
  (covers 4K 2K at 32bpp incl. padding). Modes larger than that still work,
  just single-buffered.

Code that walks the framebuffer itself (pointer save/restore, fade effects)
should stride by `Framebuffer::bytes_per_pixel()` and decode words with
`unpack_pixel()` instead of assuming a fixed layout -- see
`boot/src/boot.cpp` for the pattern.

### Multi-distro branding

The kernel is distro-agnostic: **Zanop is its own kernel, not Linux** — POSIX-compatible, but an independent OS with its own identity. All user-visible branding (GRUB menu entry, boot splash banner, `uname` output, installer text) is driven by build-time variables in [`src/distro.hpp`](src/distro.hpp), so a downstream distro can rebrand the same kernel without forking the sources:

```sh
make ZANOP_DISTRO_NAME="Forkix OS" ZANOP_KERNEL_NAME=forkix \
     ZANOP_KERNEL_RELEASE=1.0 ZANOP_NODENAME=forkix-box \
     PAYLOAD_NAME=FORKIX_PAYLOAD
```

| Variable               | Default    | Used for                                   |
| ---------------------- | ---------- | ------------------------------------------ |
| `ZANOP_DISTRO_NAME`    | `Zanop OS` | GRUB menu entry, boot splash banner        |
| `ZANOP_KERNEL_NAME`    | `zanop`    | `uname` sysname / version string           |
| `ZANOP_KERNEL_RELEASE` | `0.0.9`    | `uname` release field                      |
| `ZANOP_NODENAME`       | `zanop`    | Default hostname reported by `uname`       |
| `PAYLOAD_NAME`         | `ZANOP_PAYLOAD` | Multiboot2 module tag for the payload |

Defaults preserve the upstream Zanop identity; no variable needs to be set for a normal build.

Run `make test-posix` for host POSIX unit tests, `make test-auth` for host auth unit tests, `make selftest` to build the ring-3/POSIX boot self-test, `make run-selftest` to build and launch that test with QEMU, or `make user-programs` to build the musl C17 and libc++ C++17 ring-3 samples (`user-programs/hello` and `user-programs/cpp-hello`, linked at the kernel's `USER_BASE`; `make libcxx-libc` builds the libc++ archives first). Ring-3 testing uses a sufficiently large QEMU RAM configuration, typically `-m 1024`.

## Filesystem

**ext4 is the default filesystem.** The kernel mounts ext2, ext3, or ext4 volumes via the BSD-licensed [lwext4 v1.0.0](https://github.com/gkostka/lwext4) library ported under `src/fs/ext4/`, with FAT12/16/32 via FatFs kept as the fallback when a volume is not ext4. Disks are GPT-partitioned with a ~10 GiB root.

### ext4 port (BSD-only, no GPLv2)

- **Imported upstream, byte-for-byte:** every lwext4 source/header under `src/fs/ext4/` keeps its original BSD-3-Clause notice; nothing was edited beyond what is listed below.
- **No GPLv2 code:** upstream `ext4_xattr.c` is GPLv2 and was **not** imported. Extended attributes come from `src/fs/ext4/zanop_ext4_xattr.c` instead (original to Zanop, AGPL-3.0, written from the on-disk format): `user.`, `trusted.` and `security.` attributes in the inode body and in an external block, with entry/block hashes, `metadata_csum` block checksums, and copy-on-write of blocks shared between inodes. The lwext4 API (`ext4_setxattr`/`getxattr`/`listxattr`/`removexattr`, plus `ext4_setxattr_flags`) calls into it, and the VFS exposes it as `VFS::getxattr`/`setxattr`/`listxattr`/`removexattr`. POSIX ACLs (`system.posix_acl_*`) and values stored in separate inodes (`ea_inode`) are not supported. For this, `ext4_fs.c` zeroes a newly allocated inode (so a reused inode inherits no attributes) and frees an inode's attribute block through that file (one reference less when shared), and `ext4_inode_get_file_acl()` in `ext4_inode.c` shifts the high half of the block number by 32 bits (it was 16). `ext4_mkfs.c`'s xattr-list field is typed `void*` for the same reason.
- **VFS driver:** `src/fs/ext4_vfs.cpp` (original to Zanop, AGPL-3.0) registers lwext4 with the VFS as the `ext4` filesystem (ext2/3/4 probe by superblock magic). It is built by default (`make EXT4=0` opts out) and looks for the volume at LBA 2048 of each ATA disk (`ataNe`). A disk that already carries a FAT volume at LBA 1 is mounted as FAT, never as ext4, and ext4 volumes are only accepted when the superblock geometry is plausible, not on the magic alone. The lwext4 sources are compiled as C++; the few edits that needs (casts, hoisted declarations, `PRI*` spacing, own-header includes, release of the mount-table entry on failed mounts in `ext4.c`, and two initialisers restored in `ext4_balloc.c` / `ext4_dir_idx.c` that the declaration hoisting had dropped) are marked in place. `ext4_journal.c` had been imported with its body repeated several times and was cut back to one copy. The formatter in `ext4_mkfs.c` was rewritten (still BSD-3-Clause, under the file's original notice): upstream's output failed `e2fsck` (stale journal and resize inodes, wrong free counts, no journal) and needed more heap than the kernel has.
- **Freestanding glue:** `src/fs/ext4/zanop_ext4_shim.h` (original to Zanop) is force-included before every lwext4 translation unit; it maps hosted C-library bits onto the kernel's freestanding types and disables `CONFIG_DEBUG_PRINTF`, `CONFIG_DEBUG_ASSERT`, `CONFIG_XATTR_ENABLE` (the upstream xattr code; see above), using the library's own errno/o-flags headers instead of `<errno.h>`/`<fcntl.h>`.
- **Licensing result:** the kernel stays AGPL-3.0; the lwext4 sources stay BSD-3-Clause under their own notices (same model as the `BSD-drivers-exception` for network drivers). No file was relicensed.
- **libc++ licensing:** LLVM libc++/libc++abi/libunwind 19.1.7 are Apache-2.0 WITH LLVM-exception (`LICENSES/third_party/LLVM-libcxx.txt`), and the bundled CMake bootstrap is Apache-2.0 (`LICENSES/third_party/APACHE-cmake.txt`). Their pinned source tarballs live under `third_party/llvm-libcxx/dist/` (checksummed by `SHA256SUMS`), so the build needs no network access. Nothing was relicensed; the kernel remains AGPL-3.0.

### Volume layout

- `zdisk init <disk> 10G` — GPT with a ~10 GiB root partition (type `8300`).
- `makefs --type/-r <disk>` — format a disk's ext4 volume (LBA 2048 on) with the in-kernel lwext4 mkfs. To prepare a disk on the host with `mke2fs` instead, see [docs/sys/ext4_volumes.md](docs/sys/ext4_volumes.md).
- `mount` / `umount` / `fsck` / `fsinfo` — day-to-day volume commands (see [COMMANDLIST.md](COMMANDLIST.md)).

### Bastion (root protection)

The root of the mounted volume is protected by [Bastion](docs/sys/bastion.md): after boot the trust gate makes the root undeletable and refuses re-format while it stays closed.

### FatFs (fallback, still shipped)

When no ext2/3/4 signature is found, the kernel mounts a FAT12/16/32 volume from the first ATA disk (sector 1 onward; sector 0 stays free) via [FatFs](http://elm-chan.org/fsw/ff/) R0.16 under `src/fs/fatfs/` — or an 8 MiB RAM disk when there is no usable disk at all. When this fallback is in use the mounted filesystem is genuine FAT, so a disk image can be inspected or prepared on the host:

**FS Preview:**
```text
/ # Root folder/
├── acc # Accounts
├── boot
├── binaries 
├── home/
│   └── YOUR_USER/
│       ├── Desktop
│       ├── Documents
│       ├── Downloads
│       ├── Music
│       ├── Pictures 
│       └── Videos
├── mount # Mounted Devices
├── misc # Misceallanuos Files
├── temp 
└── system/
    ├── bin    Commands
    ├── apps   Apps
    ├── icons
    ├── fonts
    └── engine Kernel
```

```sh
# Create a 64 MiB image with a FAT volume starting at sector 1.
qemu-img create -f raw disk.img 64M
echo '50' | mformat -i disk.img -h 16 -s 63 -t 64 ::   # or mkfs.vfat with an offset
```

Inside Zanop the shell's `con`, `cre`, `del`, `cat` and `write` commands operate on the mounted volume through the FS backend (ext4 when present, FatFs otherwise).

## Note for developers

<!-- DEV COMMENT: When anything in this README changes (new features, removed features, changed behaviour, updated build steps), bump the version number in the title and update this file in the same commit. -->

## Limitations

This prototype has not been verified on real hardware. The scheduler preempts only on the PIT quantum (no SMP, no real-time priorities), page-table/user-page pools are statically sized (process memory is bounded), and the ELF loader does not yet support dynamic interpreters, shared libraries, or relocations. `exit()`/`wait4()` have no signal delivery into ring 3. Btrfs is not implemented. The POSIX layer and user manager are early implementations and must not be treated as a complete security or account boundary.
