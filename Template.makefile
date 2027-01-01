# ---------------------------------------------------------------------------
# Template.makefile -- starting Makefile for downstream distros that are NOT
# based on Zanop Desktop OS (ZDOS).
#
# The main Makefile assumes the sibling-folder layout used by upstream:
#
#     zanop-kernel/            <- this kernel
#     zanop-desktop-os/        <- ZDOS: desktop shell, graphical installer,
#                               login screen, compositor, input, boot art
#
# A distro that ships only this kernel (its own userland, or none yet) does
# not have ../zanop-desktop-os at all, so everything that references it is
# STRIPPED from this template:
#
#   * the whole GUI_SRCS block (desktop shell, graphical installer, login,
#     compositor window, input daemon, boot animation, installer_installer)
#   * src/installer_installer.cpp (kernel-local variant of the GUI installer)
#   * the legacy_shell.cpp import from ZDOS -- replaced by the in-kernel shim
#     src/no_gui/legacy_shell_shim.cpp, which routes legacy_shell::run() to
#     the ECMXS shell in src/shell/shell.cpp
#   * the ZDOS-only build/misc payloads that exist to ship ZDOS assets
#
# The no-gui / text-only split IS kept: this template builds ONE text-mode
# kernel + ISO by default (kernel.bin / zanop.iso), and `make no-gui` / `make
# run-server` still work because the GUI_SRCS block is an empty placeholder
# you can fill in (see "HOW TO ADD A GUI LATER").
#
# WHAT REMAINS works on its own: bootloader, drivers (VGA, keyboard, ATA,
# e1000 + the FreeBSD NIC ports), the Bastion filesystem, TCP/IP stack,
# POSIX layer, ECMXS text shell (with the `install` text-mode Setup screen),
# user programs, host tests, selftest and the disk helpers.
#
# HOW TO ADD A GUI LATER
# ----------------------
# The template ships a GUI placeholder (`GUI_SRCS`, empty) plus a working
# ZANOP_NO_GUI toggle. Everything is wired so that filling GUI_SRCS is all
# that is needed to get a two-variant build (GUI + text-only):
#
# 1. Pick a source layout. Either vendor ZDOS next to your kernel folder
#    (keep the sibling layout ../zanop-desktop-os) and copy the GUI_SRCS
#    list out of the main Makefile, or write your own compositor/login stack
#    under e.g. src/gui/ of your distro.
# 2. Your GUI sources must be freestanding C++ compiled with CXXFLAGS (no
#    libstdc++, no exceptions/RTTI), drawn through src/drivers/vga.cpp's
#    Writer::put_at() primitive or the framebuffer driver
#    (src/framebuffer/framebuffer.cpp). src/no_gui/installer_text.cpp is the
#    pure text version; src/installer_installer.cpp upstream is a worked GUI
#    example.
# 3. Add the paths to GUI_SRCS below (search for "GUI_SRCS =") and the
#    build picks them up for the GUI variant automatically:
#       - GUI build (default):      make        -> kernel.bin + zanop.iso
#       - text-only server build:   make no-gui -> kernel-server.bin +
#                                                  zanop-server.iso
#    Each variant has its own OBJDIR (build/kernel vs build/server) so
#    objects compiled with/without -DZANOP_NO_GUI never mix.
# 4. Replace the login/greeting stub: when a GUI is present, drop
#    ../zanop-kernel/src/no_gui/login_screen_stub.cpp from BASE_SRCS (it is
#    added under `ifdef ZANOP_NO_GUI` below) and link your real login screen
#    instead. The shell already calls login_screen::request_relogin() /
#    relogin_requested() / clear_relogin_request().
# 5. main.cpp already contains the branch points: look for
#    `#ifdef ZANOP_NO_GUI` and the `has_gfx` check -- a framebuffer-bearing
#    build launches the desktop instead of the text shell.
# 6. The ISO entry point is templated: isodir/boot/grub/grub.cfg.in (GUI,
#    with the Text Mode menu entry) vs grub-server.cfg.in (text-only). The
#    GRUB_CFG_TEMPLATE / TEXT_KERNEL_DEP variables below select them; when
#    the GUI variant is enabled the GUI ISO also ships kernel-text.bin (built
#    from the no-gui variant) so the Text Mode menu entry can boot it.
#
# HOW TO USE THIS TEMPLATE
# ------------------------
#   cp Template.makefile Makefile     # in your own kernel checkout
#   make                              # kernel.bin + zanop.iso (text mode)
#   make run                          # boot it in QEMU
#   make no-gui                       # text-only kernel-server.bin + zanop-server.iso
#   make run-server                   # boot the text-only ISO in QEMU
#
# Rename the ISO/kernel via the branding variables below, or from the make
# command line:
#   make ZANOP_DISTRO_NAME="Forkix OS" ZANOP_KERNEL_NAME="forkix"
# If your system names the GRUB ISO utility grub2-mkrescue, use:
#   make GRUB_MKRESCUE=grub2-mkrescue
# ---------------------------------------------------------------------------
CXX = clang++
AS = nasm
LD = ld

# Every kernel source lives one level up, in ../zanop-kernel.
ZK = ../zanop-kernel

CXXFLAGS = --target=x86_64-elf -ffreestanding -nostdlib \
           -fno-exceptions -fno-rtti -fno-stack-protector \
           -mcmodel=large -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -O2 -no-pie -I../zanop-kernel/src

# Sources that never depend on the graphical desktop stack. This is the full
# kernel minus every ../zanop-desktop-os import.
BASE_SRCS = ../zanop-kernel/src/main.cpp \
       ../zanop-kernel/src/fs/bastion.cpp \
       ../zanop-kernel/src/drivers/vga.cpp \
       ../zanop-kernel/src/drivers/keyboard.cpp \
       ../zanop-kernel/src/drivers/mouse.cpp \
       ../zanop-kernel/src/drivers/ata.cpp \
       ../zanop-kernel/src/drivers/sdhci.cpp \
       ../zanop-kernel/src/drivers/serial.cpp \
       ../zanop-kernel/src/drivers/e1000.cpp \
       ../zanop-kernel/src/drivers/rtl8139.cpp \
       ../zanop-kernel/src/drivers/qca6174.cpp \
       ../zanop-kernel/src/arch/x86_64/timer.cpp \
       ../zanop-kernel/src/memory/vmem.cpp \
       ../zanop-kernel/src/process_vm.cpp \
       ../zanop-kernel/src/dynlink.cpp \
       ../zanop-kernel/src/compat/freebsd/compat.cpp \
       ../zanop-kernel/src/compat/freebsd/mbuf.cpp \
       ../zanop-kernel/src/compat/freebsd/ifnet.cpp \
       ../zanop-kernel/src/compat/freebsd/ifmedia.cpp \
       ../zanop-kernel/src/compat/freebsd/eventhandler.cpp \
       ../zanop-kernel/src/compat/freebsd/libkern.cpp \
       ../zanop-kernel/src/compat/freebsd/taskqueue.cpp \
       ../zanop-kernel/src/compat/freebsd/sysctl.cpp \
       ../zanop-kernel/src/compat/freebsd/sglist.cpp \
       ../zanop-kernel/src/compat/freebsd/device.cpp \
       ../zanop-kernel/src/compat/freebsd/arena.cpp \
       ../zanop-kernel/src/compat/freebsd/bus_dma.cpp \
       ../zanop-kernel/src/net/nic.cpp \
       ../zanop-kernel/src/net/nic_bus.cpp \
       ../zanop-kernel/src/net/freebsd_glue.cpp \
       ../zanop-kernel/src/net/freebsd_nic.cpp \
       ../zanop-kernel/src/arch/x86_64/pic.cpp \
       ../zanop-kernel/src/arch/x86_64/idt.cpp \
       ../zanop-kernel/src/arch/x86_64/mod.cpp \
       ../zanop-kernel/src/arch/x86_64/usermode.cpp \
       ../zanop-kernel/src/arch/x86_64/power.cpp \
       ../zanop-kernel/src/net/arp.cpp \
       ../zanop-kernel/src/net/net.cpp \
       ../zanop-kernel/src/net/aesgcm.cpp \
       ../zanop-kernel/src/net/wifi80211.cpp \
       ../zanop-kernel/src/net/wifi.cpp \
       ../zanop-kernel/src/net/icmp.cpp \
       ../zanop-kernel/src/net/udp.cpp \
       ../zanop-kernel/src/net/tcp.cpp \
       ../zanop-kernel/src/net/dhcp.cpp \
       ../zanop-kernel/src/net/dns.cpp \
       ../zanop-kernel/src/fs/fs.cpp \
       ../zanop-kernel/src/fs/partition.cpp \
       ../zanop-kernel/src/fs/ext4_check.cpp \
       ../zanop-kernel/src/fs/vfs.cpp \
       ../zanop-kernel/src/fs/blockdev.cpp \
       ../zanop-kernel/src/fs/fatfs_vfs.cpp \
       ../zanop-kernel/src/memory/allocator.cpp \
       ../zanop-kernel/src/memory/paging.cpp \
       ../zanop-kernel/src/process.cpp \
       ../zanop-kernel/src/signals.cpp \
       ../zanop-kernel/src/syscall.cpp \
       ../zanop-kernel/src/posix/posix.cpp \
       ../zanop-kernel/src/posix/kernel_backend.cpp \
       ../zanop-kernel/src/posix/libc_shims.cpp \
       ../zanop-kernel/src/terminal.cpp \
       ../zanop-kernel/src/framebuffer/framebuffer.cpp \
       ../zanop-kernel/src/framebuffer/multiboot.cpp \
       ../zanop-kernel/src/panic.cpp \
       ../zanop-kernel/src/shell/shell.cpp \
       ../zanop-kernel/src/no_gui/installer_text.cpp \
       ../zanop-kernel/src/apps/apps.cpp \
       ../zanop-kernel/src/app_repos.cpp \
       ../zanop-kernel/src/apps/clock.cpp \
       ../zanop-kernel/src/apps/calculator.cpp \
       ../zanop-kernel/src/apps/snake.cpp \
       ../zanop-kernel/src/apps/notes.cpp \
       ../zanop-kernel/src/auth/users_manager.cpp \
       ../zanop-kernel/src/auth/auth.cpp \
       ../zanop-kernel/src/auth/auth_entropy.cpp \
       ../zanop-kernel/src/auth/auth_identity.cpp \
       ../zanop-kernel/src/auth/auth_password.cpp \
       ../zanop-kernel/src/auth/auth_shell.cpp \
       ../zanop-kernel/src/fs/fs_shell.cpp \
       ../zanop-kernel/src/tools/kld.cpp \
       ../zanop-kernel/src/tools/kmake.cpp \
       ../zanop-kernel/src/tools/kpy.cpp \
       ../zanop-kernel/src/tools/esh.cpp \
       ../zanop-kernel/src/tools/tools_shell.cpp \
       ../zanop-kernel/src/tools/sft_shell.cpp \
       ../zanop-kernel/src/auth/auth_storage.cpp \
       ../zanop-kernel/src/auth/pbkdf2.cpp \
       ../zanop-kernel/src/auth/sha256.cpp \
       ../zanop-kernel/src/fs/fatfs/ff.c \
       ../zanop-kernel/src/fs/fatfs/ffunicode.c \
       ../zanop-kernel/src/fs/fatfs/diskio.cpp \
       ../zanop-kernel/src/no_gui/legacy_shell_shim.cpp

# NOTE: the upstream BASE_SRCS ends with
#     ../zanop-desktop-os/shell/src/legacy_shell.cpp
# That file is part of ZDOS and is NOT available here. Instead this template
# links ../zanop-kernel/src/no_gui/legacy_shell_shim.cpp, which provides the
# legacy_shell::run() entry point that ../zanop-kernel/src/main.cpp falls back to, backed by
# the in-kernel ECMXS shell. If your distro has its own login/greeting
# screen, replace the shim's body (or the fallback in ../zanop-kernel/src/main.cpp) with it.

# Distro branding: the kernel is distro-agnostic. Rename your distro here or
# on the make command line without touching sources, e.g.
#   make ZANOP_DISTRO_NAME="Forkix OS" ZANOP_KERNEL_NAME="forkix"
# Any distro can also ship its own kernel payload module: pass it via
# PAYLOAD_NAME (grub module2 tag) -- see ../zanop-kernel/src/distro.hpp.
ZANOP_DISTRO_NAME ?= Zanop OS
ZANOP_KERNEL_NAME ?= zanop
ZANOP_KERNEL_RELEASE ?= 1.0.1
ZANOP_NODENAME ?= zanop
PAYLOAD_NAME ?= ZANOP_PAYLOAD
GRUB_MKRESCUE ?= grub-mkrescue
GRUB_FONT ?= $(firstword $(wildcard /usr/share/grub/unicode.pf2 /usr/share/grub2/unicode.pf2 /boot/grub/fonts/unicode.pf2))
ifneq ($(strip $(GRUB_FONT)),)
GRUB_FONT_DEP = $(GRUB_FONT)
endif

CXXFLAGS += -DZANOP_DISTRO_NAME="\"$(ZANOP_DISTRO_NAME)\"" \
            -DZANOP_KERNEL_NAME="\"$(ZANOP_KERNEL_NAME)\"" \
            -DZANOP_KERNEL_RELEASE="\"$(ZANOP_KERNEL_RELEASE)\"" \
            -DZANOP_NODENAME="\"$(ZANOP_NODENAME)\""

# GUI sources: add your own compositor / desktop / graphical installer /
# login-screen sources here to get the GUI variant (see "HOW TO ADD A GUI
# LATER" at the top of this file). Empty by default, so the default build is
# the text-mode kernel; `make no-gui` builds the same thing in its own
# object directory. When this list is non-empty the build switches to a
# two-variant layout like the upstream Makefile: `make` -> kernel.bin +
# zanop.iso (GUI), `make no-gui` -> kernel-server.bin + zanop-server.iso.
GUI_SRCS =

# The login-screen hooks shell.cpp calls. The text-only (no-gui) build links
# the no-op stub; a GUI build links its own login screen instead (add the
# file to GUI_SRCS and it will be linked when ZANOP_NO_GUI is not set).
ifdef ZANOP_NO_GUI
BASE_SRCS += ../zanop-kernel/src/no_gui/login_screen_stub.cpp
endif

SRCS = $(BASE_SRCS)

# --- build variants ---------------------------------------------------------
# Two variants, each in its own OBJDIR so objects compiled with/without
# -DZANOP_NO_GUI never mix:
#   * default: `make`
#       GUI_SRCS non-empty -> GUI build (kernel.bin, zanop.iso, build/kernel)
#       GUI_SRCS empty     -> text build (same as the server variant, since
#                             there is nothing graphical to toggle)
#   * text-only server build: `make no-gui` (sets ZANOP_NO_GUI=1)
#       KERNEL_BIN = kernel-server.bin, ISO_NAME = zanop-server.iso,
#       OBJDIR = build/server
# `make run-server` boots the text-only ISO; `make run` boots the default one.
KERNEL_BIN = kernel.bin
ISO_NAME = zanop.iso
OBJDIR = build/kernel
GRUB_CFG_TEMPLATE = isodir/boot/grub/grub-server.cfg.in

ifndef ZANOP_NO_GUI
ifneq ($(strip $(GUI_SRCS)),)
# GUI variant: link the distro's GUI sources and use the GUI GRUB menu.
SRCS += $(GUI_SRCS)
GRUB_CFG_TEMPLATE = isodir/boot/grub/grub.cfg.in
else
# No GUI sources yet: build the text-only kernel in the default variant.
CXXFLAGS += -DZANOP_NO_GUI
endif
else
# Text-only server variant: no GUI sources, ZANOP_NO_GUI defined.
CXXFLAGS += -DZANOP_NO_GUI
KERNEL_BIN = kernel-server.bin
ISO_NAME = zanop-server.iso
OBJDIR = build/server
endif

# ext4 is the DEFAULT filesystem (BSD-licensed lwext4 v1.0.0, no GPLv2 code
# imported -- see README.md). The VFS driver ../zanop-kernel/src/fs/ext4_vfs.cpp is
# the only code that talks to lwext4; it compiles as C++ against the
# freestanding shim, which is force-included before every lwext4 translation
# unit. Opt out with:  make EXT4=0 ...
EXT4 ?= 1
ifneq ($(EXT4),0)
EXT4_DIR = ../zanop-kernel/src/fs/ext4
EXT4_LIB = ext4 ext4_balloc ext4_bcache ext4_bitmap ext4_block_group \
           ext4_blockdev ext4_crc32 ext4_debug ext4_dir ext4_dir_idx \
           ext4_extent ext4_fs ext4_hash ext4_ialloc ext4_inode \
           ext4_journal ext4_mbr ext4_mkfs ext4_super ext4_trans \
           zanop_ext4_xattr
EXT4_SRCS = $(patsubst %,$(EXT4_DIR)/%.c,$(EXT4_LIB))
EXT4_CXXFLAGS = $(CXXFLAGS) -x c++ -include $(EXT4_DIR)/zanop_ext4_shim.h \
                -I$(EXT4_DIR) -DZANOP_EXT4_ENABLED=1
$(OBJDIR)/src/external/zanop-kernel/src/fs/ext4/%.o: $(EXT4_DIR)/%.c
	@mkdir -p $(@D)
	$(CXX) $(EXT4_CXXFLAGS) -c $< -o $@
SRCS += $(EXT4_SRCS) ../zanop-kernel/src/fs/ext4_vfs.cpp ../zanop-kernel/src/fs/ext4/zanop_ext4_shim.cpp
CXXFLAGS += -DZANOP_EXT4_ENABLED=1
endif

# Object files mirror the source tree under $(OBJDIR)/src/external/, so
# rebuilds never mix objects compiled with different flags.
#   ../zanop-kernel/src/foo/bar.cpp -> $(OBJDIR)/src/external/zanop-kernel/src/foo/bar.o

# ISO extras: LICENSE + docs shipped beside the kernel. Strip or extend this
# list to whatever your distro wants on the image.
DOC_SRCS = ../zanop-kernel/docs/LICENSE \
       ../zanop-kernel/docs/sys/bastion.md \
       ../zanop-kernel/docs/sys/ext4_volumes.md \
       ../zanop-kernel/docs/sys/multitasking.md \
       ../zanop-kernel/docs/sys/posix.md \
       ../zanop-kernel/docs/sys/sd_card_support.md \
       ../zanop-kernel/docs/sys/supported_usb_drivers.md \
       ../zanop-kernel/docs/net/arp.md \
       ../zanop-kernel/docs/net/dhcp.md \
       ../zanop-kernel/docs/net/dns.md \
       ../zanop-kernel/docs/net/icmp.md \
       ../zanop-kernel/docs/net/supported_drivers.md \
       ../zanop-kernel/docs/net/tcp.md \
       ../zanop-kernel/docs/compat/freebsd_net.md \
       ../zanop-kernel/docs/compat/python.md

DOC_STAMP = build/misc/docs/.synced
$(DOC_STAMP): $(DOC_SRCS)
	@mkdir -p build/misc/docs
	cp -f $(DOC_SRCS) build/misc/docs/
	@touch $@

# `make selftest` builds a kernel that runs the POSIX/ring-3 self-test at boot.
ifdef ZANOP_SELFTEST
CXXFLAGS += -DZANOP_SELFTEST
SRCS += ../zanop-kernel/src/posix/selftest.cpp ../zanop-kernel/src/posix/process_test.cpp
SELFTEST_OBJS = user_programs.o hello_elf.o cpp_hello_elf.o
endif

# C++ sources first, then C sources (FatFs) with the same path mapping.
OBJS = $(patsubst %.cpp,$(OBJDIR)/src/external/%.o,$(subst ../,,$(filter %.cpp,$(SRCS))))
OBJS += $(patsubst %.c,$(OBJDIR)/src/external/%.o,$(subst ../,,$(filter %.c,$(SRCS))))
OBJS += $(OBJDIR)/boot.o $(OBJDIR)/usermode_asm.o $(OBJDIR)/scheduler_asm.o \
        $(OBJDIR)/timer_asm.o $(patsubst %,$(OBJDIR)/%,$(SELFTEST_OBJS))

all: $(KERNEL_BIN)

# ---------------------------------------------------------------------------
# Upstream FreeBSD NIC drivers (../zanop-kernel/src/drivers/freebsd/), compiled UNMODIFIED.
#
# The .c files keep their upstream content byte-for-byte (see
# ../zanop-kernel/src/drivers/freebsd/README.txt); the compat layer in ../zanop-kernel/src/compat/freebsd/
# plus the include shims (if_em_zanop.h / if_igb_zanop.h, forced in with
# -include) satisfy every <sys/...> and <net/...> header they use. The
# drivers land in the kernel through DRIVER_MODULE() -> freebsd::driver_
# register() -> ../zanop-kernel/src/net/freebsd_glue.cpp -> nic_bus_probe(); no upstream
# file is edited for the port.
#
# Enable a driver by dropping its upstream source in ../zanop-kernel/src/drivers/freebsd/
# and listing it in FBSD_DRIVERS below; the driver's own id table drives
# PCI matching. The upstream objects link only when the sources exist.
# ---------------------------------------------------------------------------
FBSD_DIR = ../zanop-kernel/src/drivers/freebsd
FBSD_DRIVERS = $(patsubst $(FBSD_DIR)/%.c,%,$(wildcard $(FBSD_DIR)/if_em.c $(FBSD_DIR)/if_igb.c))
FBSD_INTLIB = e1000_api e1000_80003es2lan e1000_82540 e1000_82541 \
              e1000_82542 e1000_82543 e1000_82571 e1000_82575 e1000_i210 \
              e1000_ich8lan e1000_mac e1000_manage e1000_mbx e1000_nvm \
              e1000_phy e1000_vf e1000_osdep

# if_em.c is plain C that relies on implicit void* and enum conversions, which
# clang++ rejects and has no switch to relax. g++ -fpermissive accepts the
# unmodified upstream file (zero errors), so this one object is built with
# it. FBSD_GXX flags mirror CXXFLAGS (freestanding, no PIC/red zone/SSE).
FBSD_GXX ?= g++
FBSD_GXXFLAGS = -std=gnu++17 -fpermissive -w -x c++ -ffreestanding -fno-exceptions \
                -fno-rtti -fno-stack-protector -fno-pic -fno-pie -mcmodel=large \
                -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -O2 -I../zanop-kernel/src \
                -D__FreeBSD_version=1104000 -I../zanop-kernel/src/compat/freebsd/include -I$(FBSD_DIR)

$(OBJDIR)/src/fbsd/if_em.o: $(FBSD_DIR)/if_em.c $(wildcard $(FBSD_DIR)/*.h) $(wildcard ../zanop-kernel/src/compat/freebsd/*.hpp ../zanop-kernel/src/compat/freebsd/include/*.h ../zanop-kernel/src/compat/freebsd/include/*/*.h)
	@mkdir -p $(@D)
	$(FBSD_GXX) $(FBSD_GXXFLAGS) -c $< -o $@

$(OBJDIR)/src/fbsd/if_igb.o: $(FBSD_DIR)/if_igb.c $(wildcard $(FBSD_DIR)/*.h)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -x c++ -include $(FBSD_DIR)/if_igb_zanop.h -I$(FBSD_DIR) \
		-c $< -o $@

# The Intel shared code (e1000_*.c) is C that also compiles as C++ with the
# include shims in ../zanop-kernel/src/compat/freebsd/include. Only e1000_82542.c needs the
# force-included operator from e1000_cxx.h (an enum compound assignment).
FBSD_SHIM = ../zanop-kernel/src/compat/freebsd/include
FBSD_CXXFLAGS = $(CXXFLAGS) -x c++ -D__FreeBSD_version=1104000 -I$(FBSD_SHIM) -I$(FBSD_DIR) -Wno-write-strings

$(OBJDIR)/src/fbsd/e1000_82542.o: $(FBSD_DIR)/e1000_82542.c $(wildcard $(FBSD_DIR)/e1000_*.h) $(wildcard $(FBSD_SHIM)/*.h $(FBSD_SHIM)/*/*.h)
	@mkdir -p $(@D)
	$(CXX) $(FBSD_CXXFLAGS) -include $(FBSD_SHIM)/e1000_cxx.h -c $< -o $@

$(OBJDIR)/src/fbsd/e1000_%.o: $(FBSD_DIR)/e1000_%.c $(wildcard $(FBSD_DIR)/e1000_*.h) $(wildcard $(FBSD_SHIM)/*.h $(FBSD_SHIM)/*/*.h)
	@mkdir -p $(@D)
	$(CXX) $(FBSD_CXXFLAGS) -c $< -o $@

# The shared code links whenever its sources are present. The if_em/if_igb
# drivers (which need much more of the compat layer) are added on top once
# their sources are dropped into ../zanop-kernel/src/drivers/freebsd/.
ifneq ($(wildcard $(FBSD_DIR)/e1000_api.c),)
OBJS += $(patsubst %,$(OBJDIR)/src/fbsd/%.o,$(FBSD_INTLIB))
endif
ifneq ($(strip $(FBSD_DRIVERS)),)
OBJS += $(patsubst %,$(OBJDIR)/src/fbsd/%.o,$(FBSD_DRIVERS))
endif

$(OBJDIR)/boot.o: ../zanop-kernel/src/arch/x86_64/boot.asm | $(OBJDIR)
	$(AS) -f elf64 -DZANOP_NO_GUI $< -o $@

$(OBJDIR)/usermode_asm.o: ../zanop-kernel/src/arch/x86_64/usermode.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/scheduler_asm.o: ../zanop-kernel/src/scheduler.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/timer_asm.o: ../zanop-kernel/src/arch/x86_64/timer.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

# Static musl build for the kernel's high-address ELF ABI.
MUSL_BUILD_DIR = obj/musl-zanop
MUSL_CONFIG = $(MUSL_BUILD_DIR)/config.mak
MUSL_CC = clang --target=x86_64-linux-musl

$(MUSL_CONFIG):
	@mkdir -p $(MUSL_BUILD_DIR)
	cd $(MUSL_BUILD_DIR) && sh ../../../zanop-kernel/third_party/musl/configure \
		--target=x86_64-linux-musl --disable-shared --disable-wrapper \
		'CC=clang --target=x86_64-linux-musl' AR=ar RANLIB=ranlib \
		'CFLAGS=-mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie'
	cp ../zanop-kernel/third_party/musl/Makefile $(MUSL_BUILD_DIR)/Makefile

.PHONY: musl-libc
musl-libc: $(MUSL_CONFIG)
	$(MAKE) -C $(MUSL_BUILD_DIR) AR=ar RANLIB=ranlib

# Static libc++ and its C++ ABI/unwind runtimes, cross-built for musl.
LIBCXX_VERSION = 19.1.7
LIBCXX_DIST_DIR = ../zanop-kernel/third_party/llvm-libcxx/dist
LIBCXX_SOURCE_DIR = obj/libcxx-zanop/source
LIBCXX_BUILD_DIR = obj/libcxx-zanop
LIBCXX_SOURCE_STAMP = $(LIBCXX_SOURCE_DIR)/.source-ready
LIBCXX_CONFIG = $(LIBCXX_BUILD_DIR)/build.ninja
LIBCXX_BUILD_STAMP = $(LIBCXX_BUILD_DIR)/.built
CLANG_RESOURCE_INCLUDE = $(shell clang -print-resource-dir)/include
LIBCXX_MUSL_INCLUDES = $(CURDIR)/$(MUSL_BUILD_DIR)/obj/include;$(CURDIR)/../zanop-kernel/third_party/musl/arch/x86_64;$(CURDIR)/../zanop-kernel/third_party/musl/arch/generic;$(CURDIR)/../zanop-kernel/third_party/musl/include;$(CLANG_RESOURCE_INCLUDE)
LIBCXX_CMAKE_FLAGS = \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_SYSTEM_NAME=Linux \
	-DCMAKE_SYSTEM_PROCESSOR=x86_64 \
	-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
	-DCMAKE_C_COMPILER=clang \
	-DCMAKE_C_COMPILER_TARGET=x86_64-linux-musl \
	-DCMAKE_CXX_COMPILER=clang++ \
	-DCMAKE_CXX_COMPILER_TARGET=x86_64-linux-musl \
	-DCMAKE_ASM_COMPILER=clang \
	-DCMAKE_ASM_COMPILER_TARGET=x86_64-linux-musl \
	-DCMAKE_POSITION_INDEPENDENT_CODE=OFF \
	-DCMAKE_C_STANDARD_INCLUDE_DIRECTORIES="$(LIBCXX_MUSL_INCLUDES)" \
	-DCMAKE_CXX_STANDARD_INCLUDE_DIRECTORIES="$(LIBCXX_MUSL_INCLUDES)" \
	-DCMAKE_C_FLAGS="-nostdinc -mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie" \
	-DCMAKE_CXX_FLAGS="-nostdinc -mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie" \
	-DLIBCXX_CXX_ABI=libcxxabi \
	-DLIBCXX_HAS_MUSL_LIBC=ON \
	-DLIBCXX_HAS_PTHREAD_API=OFF \
	-DLIBCXX_ENABLE_SHARED=OFF \
	-DLIBCXX_ENABLE_STATIC=ON \
	-DLIBCXX_ENABLE_THREADS=OFF \
	-DLIBCXX_ENABLE_MONOTONIC_CLOCK=OFF \
	-DLIBCXX_ENABLE_TIME_ZONE_DATABASE=OFF \
	-DLIBCXX_ENABLE_EXCEPTIONS=ON \
	-DLIBCXX_ENABLE_RTTI=ON \
	-DLIBCXX_ENABLE_ASSERTIONS=OFF \
	-DLIBCXXABI_USE_LLVM_UNWINDER=ON \
	-DLIBCXXABI_ENABLE_SHARED=OFF \
	-DLIBCXXABI_ENABLE_STATIC=ON \
	-DLIBCXXABI_ENABLE_THREADS=OFF \
	-DLIBCXXABI_ENABLE_EXCEPTIONS=ON \
	-DLIBUNWIND_ENABLE_SHARED=OFF \
	-DLIBUNWIND_ENABLE_STATIC=ON \
	-DLIBUNWIND_ENABLE_THREADS=OFF \
	-DLIBCXXABI_INCLUDE_TESTS=OFF \
	-DLIBCXX_INCLUDE_TESTS=OFF \
	-DLIBCXX_INCLUDE_BENCHMARKS=OFF \
	-DLIBUNWIND_INCLUDE_TESTS=OFF \
	-DZANOP_LIBCXX_SOURCE_ROOT="$(CURDIR)/$(LIBCXX_SOURCE_DIR)"

$(LIBCXX_SOURCE_STAMP): $(LIBCXX_DIST_DIR)/libcxx-$(LIBCXX_VERSION).src.tar.xz \
		$(LIBCXX_DIST_DIR)/libcxxabi-$(LIBCXX_VERSION).src.tar.xz \
		$(LIBCXX_DIST_DIR)/libunwind-$(LIBCXX_VERSION).src.tar.xz \
		$(LIBCXX_DIST_DIR)/cmake-$(LIBCXX_VERSION).src.tar.xz \
		$(LIBCXX_DIST_DIR)/runtimes-$(LIBCXX_VERSION).src.tar.xz
	cd $(LIBCXX_DIST_DIR) && sha256sum --check SHA256SUMS
	@mkdir -p $(@D)
	tar -xf $(LIBCXX_DIST_DIR)/libcxx-$(LIBCXX_VERSION).src.tar.xz -C $(@D) --exclude='*/test' --exclude='*/test/*'
	tar -xf $(LIBCXX_DIST_DIR)/libcxxabi-$(LIBCXX_VERSION).src.tar.xz -C $(@D) --exclude='*/test' --exclude='*/test/*'
	tar -xf $(LIBCXX_DIST_DIR)/libunwind-$(LIBCXX_VERSION).src.tar.xz -C $(@D) --exclude='*/test' --exclude='*/test/*'
	tar -xf $(LIBCXX_DIST_DIR)/cmake-$(LIBCXX_VERSION).src.tar.xz -C $(@D)
	tar -xf $(LIBCXX_DIST_DIR)/runtimes-$(LIBCXX_VERSION).src.tar.xz -C $(@D)
	mv $(@D)/libcxx-$(LIBCXX_VERSION).src $(@D)/libcxx
	mv $(@D)/libcxxabi-$(LIBCXX_VERSION).src $(@D)/libcxxabi
	mv $(@D)/libunwind-$(LIBCXX_VERSION).src $(@D)/libunwind
	mv $(@D)/cmake-$(LIBCXX_VERSION).src $(@D)/cmake
	mv $(@D)/runtimes-$(LIBCXX_VERSION).src $(@D)/runtimes
	touch $@

$(LIBCXX_CONFIG): $(LIBCXX_SOURCE_STAMP) ../zanop-kernel/third_party/llvm-libcxx/zanop/CMakeLists.txt \
		../zanop-kernel/third_party/llvm-libcxx/zanop/cmake/Modules/MacroEnsureOutOfSourceBuild.cmake | musl-libc
	cmake -S ../zanop-kernel/third_party/llvm-libcxx/zanop -B $(LIBCXX_BUILD_DIR) -G Ninja \
		$(LIBCXX_CMAKE_FLAGS)

$(LIBCXX_BUILD_STAMP): $(LIBCXX_CONFIG)
	cmake --build $(LIBCXX_BUILD_DIR) --target cxx_static cxxabi_static unwind_static --parallel 8
	touch $@

.PHONY: libcxx-libc
libcxx-libc: $(LIBCXX_BUILD_STAMP)

$(OBJDIR)/libc/musl_smoke.o: ../zanop-kernel/src/libc/musl_smoke.c | $(OBJDIR) musl-libc
	@mkdir -p $(@D)
	$(MUSL_CC) -std=c17 -O2 -mcmodel=large -mno-red-zone -fno-stack-protector \
		-fno-pic -fno-pie -I$(MUSL_BUILD_DIR)/obj/include \
		-I$(ZK)/third_party/musl/arch/x86_64 -I$(ZK)/third_party/musl/arch/generic \
		-I$(ZK)/third_party/musl/include -c $< -o $@

user-programs/hello: $(OBJDIR)/libc/musl_smoke.o ../zanop-kernel/src/user_link.ld musl-libc
	@mkdir -p $(@D)
	$(MUSL_CC) -nostdlib -static -mcmodel=large -mno-red-zone -fno-pic -fno-pie \
		-Wl,-T,../zanop-kernel/src/user_link.ld -Wl,--build-id=none \
		$(MUSL_BUILD_DIR)/lib/crt1.o $(MUSL_BUILD_DIR)/lib/crti.o $< \
		$(MUSL_BUILD_DIR)/lib/libc.a -lgcc $(MUSL_BUILD_DIR)/lib/crtn.o -o $@

$(OBJDIR)/libc/libcxx_smoke.o: ../zanop-kernel/src/libc/libcxx_smoke.cpp | $(OBJDIR) libcxx-libc
	@mkdir -p $(@D)
	clang++ --target=x86_64-linux-musl -std=c++17 -O2 -nostdinc \
		-mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie \
		-I$(LIBCXX_BUILD_DIR)/include/c++/v1 \
		-I$(LIBCXX_SOURCE_DIR)/libcxxabi/include \
		-isystem $(MUSL_BUILD_DIR)/obj/include \
		-isystem ../zanop-kernel/third_party/musl/arch/x86_64 \
		-isystem ../zanop-kernel/third_party/musl/arch/generic \
		-isystem ../zanop-kernel/third_party/musl/include \
		-isystem $(CLANG_RESOURCE_INCLUDE) -c $< -o $@

$(OBJDIR)/libc/cxx_runtime.o: ../zanop-kernel/src/libc/cxx_runtime.cpp | $(OBJDIR)
	@mkdir -p $(@D)
	clang++ --target=x86_64-linux-musl -std=c++17 -O2 -nostdinc \
		-mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie \
		-c $< -o $@

user-programs/cpp-hello: $(OBJDIR)/libc/libcxx_smoke.o $(OBJDIR)/libc/cxx_runtime.o ../zanop-kernel/src/user_link.ld libcxx-libc musl-libc
	@mkdir -p $(@D)
	$(MUSL_CC) -nostdlib -static -mcmodel=large -mno-red-zone -fno-pic -fno-pie \
		-Wl,-T,../zanop-kernel/src/user_link.ld -Wl,--build-id=none \
		$(MUSL_BUILD_DIR)/lib/crt1.o $(MUSL_BUILD_DIR)/lib/crti.o \
		$< $(OBJDIR)/libc/cxx_runtime.o \
		-Wl,--start-group \
		$(LIBCXX_BUILD_DIR)/lib/libc++.a \
		$(LIBCXX_BUILD_DIR)/lib/libc++abi.a \
		$(LIBCXX_BUILD_DIR)/lib/libunwind.a \
		$(MUSL_BUILD_DIR)/lib/libc.a -lgcc \
		-Wl,--end-group $(MUSL_BUILD_DIR)/lib/crtn.o -o $@

user-programs: user-programs/hello user-programs/cpp-hello

$(OBJDIR)/user_programs.o: ../zanop-kernel/src/posix/user_programs.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/hello_elf.o: ../zanop-kernel/src/posix/hello_elf.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/cpp_hello_elf.o: ../zanop-kernel/src/posix/cpp_hello_elf.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

# Regenerates the embedded-ELF blob when the user program changes.
../zanop-kernel/src/posix/hello_elf.asm: user-programs/hello
	python3 ../zanop-kernel/tools/embed_elf.py $< $@

../zanop-kernel/src/posix/cpp_hello_elf.asm: user-programs/cpp-hello
	python3 ../zanop-kernel/tools/embed_elf.py $< $@

$(OBJDIR)/src/external/zanop-kernel/src/%.o: $(ZK)/src/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# kpy (the `py` command) computes with doubles, which the kernel's SSE-less
# flags cannot compile, so this one file is built with SSE2. That is safe
# here: boot.asm enables SSE, the scheduler saves and restores the FPU/SSE
# state on every switch, and no interrupt handler touches it. -mstackrealign
# keeps its aligned SSE spills correct whatever alignment the caller had.
KPY_CXXFLAGS = $(filter-out -mno-sse -mno-sse2,$(CXXFLAGS)) -msse2 -mstackrealign
$(OBJDIR)/src/external/zanop-kernel/src/tools/kpy.o: $(ZK)/src/tools/kpy.cpp $(ZK)/src/tools/kpy.hpp $(ZK)/src/tools/kguard.hpp
	@mkdir -p $(@D)
	$(CXX) $(KPY_CXXFLAGS) -c $< -o $@

# FatFs: upstream C, compiled as C++ (same compiler, static linkage) so
# it links against the kernel without a separate C toolchain.
$(OBJDIR)/src/external/zanop-kernel/src/%.o: $(ZK)/src/%.c
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -x c++ -c $< -o $@

# lwext4 (BSD-3-Clause, v1.0.0): the ext4 implementation. The .c build rule
# lives with the EXT4 block near the top of this file.

$(OBJDIR):
	mkdir -p $@

$(KERNEL_BIN): $(OBJS) ../zanop-kernel/src/arch/x86_64/linker.ld
	$(LD) -T ../zanop-kernel/src/arch/x86_64/linker.ld -o $@ $(OBJS)

clean:
	rm -rf $(OBJDIR) build/i386 build/test-tools kernel.bin kernel-server.bin tests/esh/test_esh

# Build the bootable ISO. The GRUB config is templated with your distro name
# and payload tag, so a rebrand needs no grub edits. GRUB_CFG_TEMPLATE selects
# grub.cfg.in (GUI, with the Text Mode menu entry) vs grub-server.cfg.in
# (text-only), see the build-variants block above.
$(ISO_NAME): $(KERNEL_BIN) $(TEXT_KERNEL_DEP) $(GRUB_CFG_TEMPLATE) isodir/boot/grub/themes/zanop/theme.txt $(GRUB_FONT_DEP) $(DOC_STAMP)
	cp $(KERNEL_BIN) isodir/boot/kernel.bin
ifndef ZANOP_NO_GUI
ifneq ($(strip $(GUI_SRCS)),)
	cp kernel-server.bin isodir/boot/kernel-text.bin
	md5sum isodir/boot/kernel-text.bin > isodir/TEXT_KERNEL.md5
endif
endif
	cp -f $(DOC_SRCS) isodir/docs/ 2>/dev/null || mkdir -p isodir/docs && cp -f $(DOC_SRCS) isodir/docs/
ifneq ($(strip $(GRUB_FONT)),)
	mkdir -p isodir/boot/grub/fonts
	cp $(GRUB_FONT) isodir/boot/grub/fonts/unicode.pf2
endif
	md5sum isodir/boot/kernel.bin > isodir/KERNEL.md5
	sed -e 's/@DISTRO_NAME@/$(ZANOP_DISTRO_NAME)/' \
	    -e 's/@PAYLOAD_NAME@/$(PAYLOAD_NAME)/' $(GRUB_CFG_TEMPLATE) > isodir/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o $(ISO_NAME) isodir
	md5sum $(ISO_NAME) > $(ISO_NAME).md5

# `make run` boots the default (GUI when GUI_SRCS is filled in, otherwise
# text-mode) ISO; `make run-server` boots the text-only server ISO.
run: $(ISO_NAME)
	qemu-system-x86_64 -cdrom $(ISO_NAME)

# Text-only server build. Two forms, mirroring the main Makefile:
#   make no-gui      -> builds zanop-server.iso (sets ZANOP_NO_GUI=1)
#   make run-server  -> same, then boots it in QEMU
# when GUI_SRCS is filled in the GUI ISO also needs kernel-server.bin for its
# Text Mode menu entry; the rule below builds it through a sub-make.
ifndef ZANOP_NO_GUI
ifneq ($(strip $(GUI_SRCS)),)
TEXT_KERNEL_DEP = kernel-server.bin
.PHONY: FORCE_SERVER_KERNEL
FORCE_SERVER_KERNEL:
kernel-server.bin: FORCE_SERVER_KERNEL
	+$(MAKE) ZANOP_NO_GUI=1 kernel-server.bin
endif
endif

no-gui:
	$(MAKE) ZANOP_NO_GUI=1 zanop-server.iso

run-server: ZANOP_NO_GUI=1
run-server: zanop-server.iso
	qemu-system-x86_64 -cdrom zanop-server.iso

# Host-side unit tests for the portable POSIX core (no kernel, no QEMU).
HOSTCXX ?= g++

tests/posix/test_posix: tests/posix/test_posix.cpp ../zanop-kernel/src/posix/posix.cpp ../zanop-kernel/src/posix/posix.hpp ../zanop-kernel/src/posix/posix_types.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
		-I../zanop-kernel/src tests/posix/test_posix.cpp ../zanop-kernel/src/posix/posix.cpp -o $@

test-posix: tests/posix/test_posix
	./tests/posix/test_posix

# ELF64 loader (src/process_vm.cpp) over simulated page tables. It compiles
# against the freestanding types.hpp, so it is built apart from the hosted test.
build/test/elf/process_vm.o: ../zanop-kernel/src/process_vm.cpp ../zanop-kernel/src/process_vm.hpp ../zanop-kernel/src/memory/vmem.hpp ../zanop-kernel/src/types.hpp
	@mkdir -p $(@D)
	$(HOSTCXX) -std=gnu++17 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -g \
		-I../zanop-kernel/src -c $< -o $@

tests/posix/test_elf_loader: tests/posix/test_elf_loader.cpp build/test/elf/process_vm.o
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g $^ -o $@

test-elf: tests/posix/test_elf_loader
	./tests/posix/test_elf_loader

tests/auth/test_auth: tests/auth/test_auth.cpp ../zanop-kernel/src/auth/auth.cpp ../zanop-kernel/src/auth/auth.hpp \
		../zanop-kernel/src/auth/auth_entropy.cpp ../zanop-kernel/src/auth/auth_entropy.hpp ../zanop-kernel/src/auth/auth_identity.cpp \
		../zanop-kernel/src/auth/auth_identity.hpp ../zanop-kernel/src/auth/auth_password.cpp ../zanop-kernel/src/auth/auth_password.hpp \
		../zanop-kernel/src/auth/auth_shell.cpp ../zanop-kernel/src/auth/auth_shell.hpp ../zanop-kernel/src/auth/auth_types.hpp \
		../zanop-kernel/src/auth/pbkdf2.cpp ../zanop-kernel/src/auth/pbkdf2.hpp ../zanop-kernel/src/auth/sha256.cpp ../zanop-kernel/src/auth/sha256.hpp \
		../zanop-kernel/src/auth/users.hpp ../zanop-kernel/src/auth/users_manager.cpp ../zanop-kernel/src/auth/users_manager.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
		-I../zanop-kernel/src tests/auth/test_auth.cpp ../zanop-kernel/src/auth/auth.cpp ../zanop-kernel/src/auth/auth_entropy.cpp \
		../zanop-kernel/src/auth/auth_identity.cpp ../zanop-kernel/src/auth/auth_password.cpp ../zanop-kernel/src/auth/auth_shell.cpp \
		../zanop-kernel/src/auth/pbkdf2.cpp ../zanop-kernel/src/auth/sha256.cpp ../zanop-kernel/src/auth/users_manager.cpp -o $@

test-auth: tests/auth/test_auth
	./tests/auth/test_auth

tests/net/test_ipv4_addr: tests/net/test_ipv4_addr.cpp ../zanop-kernel/src/net/ipv4_addr.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
		-I../zanop-kernel/src tests/net/test_ipv4_addr.cpp -o $@

# The unmodified FreeBSD Intel shared code, built with the kernel's include
# shims and run against a fake register file (no QEMU needed).
E1000_HOST_FLAGS = -std=gnu++17 -fno-exceptions -fno-rtti -D__FreeBSD_version=1104000 \
	-I../zanop-kernel/src/compat/freebsd/include -I../zanop-kernel/src/drivers/freebsd -I../zanop-kernel/src -Wno-everything
E1000_CORE_SRCS = $(addprefix $(FBSD_DIR)/,$(addsuffix .c,$(FBSD_INTLIB)))

tests/net/test_e1000_core: tests/net/test_e1000_core.cpp $(E1000_CORE_SRCS) $(wildcard $(FBSD_DIR)/e1000_*.h) $(wildcard $(FBSD_SHIM)/*.h $(FBSD_SHIM)/*/*.h)
	@mkdir -p build/host-e1000
	@for f in $(E1000_CORE_SRCS); do \
		b=$$(basename $$f .c); extra=; \
		[ $$b = e1000_82542 ] && extra="-include $(FBSD_SHIM)/e1000_cxx.h"; \
		$(HOSTCXX) -x c++ $(E1000_HOST_FLAGS) -ffreestanding $$extra -c $$f -o build/host-e1000/$$b.o || exit 1; \
	done
	$(HOSTCXX) $(E1000_HOST_FLAGS) tests/net/test_e1000_core.cpp build/host-e1000/*.o -o $@

# The FreeBSD-style mbuf of the compat layer, on the host.
tests/net/test_mbuf: tests/net/test_mbuf.cpp ../zanop-kernel/src/compat/freebsd/mbuf.cpp ../zanop-kernel/src/compat/freebsd/mbuf.hpp
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-I../zanop-kernel/src/compat/freebsd tests/net/test_mbuf.cpp ../zanop-kernel/src/compat/freebsd/mbuf.cpp -o $@

# The DMA side of the compat layer (arena, virtual->physical, busdma), on the
# host with a 1 MiB arena.
tests/net/test_dma: tests/net/test_dma.cpp ../zanop-kernel/src/compat/freebsd/arena.cpp ../zanop-kernel/src/compat/freebsd/bus_dma.cpp \
		../zanop-kernel/src/compat/freebsd/mbuf.cpp $(wildcard ../zanop-kernel/src/compat/freebsd/*.hpp)
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-DZANOP_ARENA_BYTES=1048576 -I../zanop-kernel/src/compat/freebsd tests/net/test_dma.cpp \
		../zanop-kernel/src/compat/freebsd/arena.cpp ../zanop-kernel/src/compat/freebsd/bus_dma.cpp ../zanop-kernel/src/compat/freebsd/mbuf.cpp -o $@

# The interface layer: ifnet, ifmedia, send queue, event handlers, taskqueues,
# sysctl, buf_ring and the bounded printf, on the host.
IFNET_SRCS = ../zanop-kernel/src/compat/freebsd/ifnet.cpp ../zanop-kernel/src/compat/freebsd/ifmedia.cpp \
	../zanop-kernel/src/compat/freebsd/eventhandler.cpp ../zanop-kernel/src/compat/freebsd/taskqueue.cpp \
	../zanop-kernel/src/compat/freebsd/libkern.cpp ../zanop-kernel/src/compat/freebsd/sysctl.cpp ../zanop-kernel/src/compat/freebsd/mbuf.cpp
tests/net/test_device: tests/net/test_device.cpp ../zanop-kernel/src/compat/freebsd/device.cpp ../zanop-kernel/src/compat/freebsd/sysctl.cpp \
		../zanop-kernel/src/compat/freebsd/libkern.cpp $(wildcard ../zanop-kernel/src/compat/freebsd/*.hpp)
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-I../zanop-kernel/src/compat/freebsd tests/net/test_device.cpp ../zanop-kernel/src/compat/freebsd/device.cpp \
		../zanop-kernel/src/compat/freebsd/sysctl.cpp ../zanop-kernel/src/compat/freebsd/libkern.cpp -o $@

tests/net/test_ifnet: tests/net/test_ifnet.cpp $(IFNET_SRCS) $(wildcard ../zanop-kernel/src/compat/freebsd/*.hpp)
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-I../zanop-kernel/src/compat/freebsd tests/net/test_ifnet.cpp $(IFNET_SRCS) -o $@

test-net: tests/net/test_ipv4_addr tests/net/test_e1000_core tests/net/test_mbuf tests/net/test_dma tests/net/test_ifnet tests/net/test_device
	./tests/net/test_ipv4_addr
	./tests/net/test_e1000_core
	./tests/net/test_mbuf
	./tests/net/test_dma
	./tests/net/test_ifnet
	./tests/net/test_device

# .esh script interpreter (../zanop-kernel/src/tools/esh.cpp): linked unmodified
# against host stand-ins for FS/Memory, and every tests/esh/cases/*.esh is run
# and its output compared with the matching .out file.
tests/esh/test_esh: tests/esh/test_esh.cpp ../zanop-kernel/src/tools/esh.cpp ../zanop-kernel/src/tools/esh.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -g -I../zanop-kernel/src tests/esh/test_esh.cpp ../zanop-kernel/src/tools/esh.cpp -o $@

test-esh: tests/esh/test_esh
	./tests/esh/test_esh tests/esh/cases

# In-kernel ld (../zanop-kernel/src/tools/kld.cpp) and make
# (../zanop-kernel/src/tools/kmake.cpp) built on the host against
# tests/tools/test_kld_host.cpp. The prebuilt host binaries that used to be
# committed under build/test-tools/ (zk = make, test_kld = ld) are now built
# from these sources. GNU license texts: ../zanop-kernel/LICENSES/gnu/.
HOST_TOOLS = build/test-tools/zk build/test-tools/test_kld

build/test-tools/zk build/test-tools/test_kld: tests/tools/test_kld_host.cpp \
		../zanop-kernel/src/tools/kld.cpp ../zanop-kernel/src/tools/kld.hpp \
		../zanop-kernel/src/tools/kmake.cpp ../zanop-kernel/src/tools/kmake.hpp \
		../zanop-kernel/src/types.hpp
	@mkdir -p $(@D)
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Wno-unused-function -g -I../zanop-kernel/src \
		tests/tools/test_kld_host.cpp ../zanop-kernel/src/tools/kld.cpp \
		../zanop-kernel/src/tools/kmake.cpp -o $@

host-tools: $(HOST_TOOLS)

# Assemble the samples/ objects with nasm, link them through the host build of
# the in-kernel linker, and check that a valid ELF64 ET_EXEC came out.
SAMPLES_OUT = build/test-tools/samples

test-tools: $(HOST_TOOLS)
	@mkdir -p $(SAMPLES_OUT)
	$(AS) -f elf64 ../zanop-kernel/samples/prog.asm -o $(SAMPLES_OUT)/prog.o
	$(AS) -f elf64 ../zanop-kernel/samples/util.asm -o $(SAMPLES_OUT)/util.o
	cd $(SAMPLES_OUT) && $(CURDIR)/build/test-tools/test_kld prog prog.o util.o; \
		rc=$$?; [ $$rc -eq 0 ] || [ $$rc -gt 128 ] || exit $$rc
	@python3 -c "import sys; d=open('$(SAMPLES_OUT)/linked_prog','rb').read(); \
		sys.exit(0 if d[:4]==b'\\x7fELF' and d[4]==2 and d[16:18]==b'\\x02\\x00' else 1)"
	@echo "test-tools: host ld/make build and link OK"

# Boot self-test: kernel-mode syscalls against a real disk, then ring-3 programs.
# Needs QEMU and 1 GiB of RAM. Output appears on the serial console (this terminal).
# Run `make clean` afterwards to go back to a normal build.
SELFTEST_DISK ?= selftest-disk.img

selftest:
	$(MAKE) clean
	$(MAKE) ZANOP_SELFTEST=1 $(ISO_NAME)

run-selftest: selftest
	qemu-img create -f raw $(SELFTEST_DISK) 64M
	qemu-system-x86_64 -cdrom $(ISO_NAME) -drive file=$(SELFTEST_DISK),format=raw,if=ide \
		-boot d -m 1024 -serial stdio

# ---------------------------------------------------------------------------
# ext4 / disk helpers (host side). The in-kernel filesystem is ext4 by
# default (see README.md, "ext4 as the default filesystem"); these targets
# prepare matching disk images for QEMU runs.
# ---------------------------------------------------------------------------

# 10 GiB QEMU disk with a single root partition (GPT).
EXT4_DISK ?= zanop-disk.img

mkfs-ext4-image:
	qemu-img create -f raw $(EXT4_DISK) 10G
	printf 'label: gpt\nstart=2048, type=8300\n' | sfdisk $(EXT4_DISK)
	mke2fs -F -t ext4 -E offset=1048576 $(EXT4_DISK) $$((10 * 1024 * 1024 - 2048))k

# ---------------------------------------------------------------------------
# 32-bit x86 (i386) kernel: a standalone Multiboot2 kernel with its own GDT,
# exception/IRQ IDT, remapped PIC and PIT tick. The main kernel and its drivers
# still require x86-64.
# ---------------------------------------------------------------------------
I386_DIR = build/i386
I386_CXXFLAGS = --target=i386-elf -m32 -std=c++17 -ffreestanding \
	-fno-exceptions -fno-rtti -fno-stack-protector -fno-pic -fno-pie \
	-mno-sse -mno-sse2 -mno-mmx -O2 -Wall -Wextra -Werror

I386_KERNEL_ELF = $(I386_DIR)/zanop-i386-kernel.elf
I386_KERNEL_ISO = $(I386_DIR)/zanop-i386-kernel.iso
I386_KERNEL_OBJS = $(I386_DIR)/kernel-boot.o \
	$(I386_DIR)/kernel.o $(I386_DIR)/idt.o \
	$(I386_DIR)/pic.o $(I386_DIR)/timer.o \
	$(I386_DIR)/timer-entry.o $(I386_DIR)/exceptions.o

$(I386_DIR)/kernel-boot.o: ../zanop-kernel/src/arch/i386/boot.asm
	@mkdir -p $(@D)
	$(AS) -f elf32 $< -o $@

$(I386_DIR)/kernel.o: ../zanop-kernel/src/arch/i386/kernel.cpp ../zanop-kernel/src/arch/i386/idt.hpp \
		../zanop-kernel/src/arch/i386/pic.hpp ../zanop-kernel/src/arch/i386/timer.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/idt.o: ../zanop-kernel/src/arch/i386/idt.cpp ../zanop-kernel/src/arch/i386/idt.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/pic.o: ../zanop-kernel/src/arch/i386/pic.cpp ../zanop-kernel/src/arch/i386/pic.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/timer.o: ../zanop-kernel/src/arch/i386/timer.cpp ../zanop-kernel/src/arch/i386/timer.hpp \
		../zanop-kernel/src/arch/i386/pic.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/timer-entry.o: ../zanop-kernel/src/arch/i386/timer.asm
	@mkdir -p $(@D)
	$(AS) -f elf32 $< -o $@

$(I386_DIR)/exceptions.o: ../zanop-kernel/src/arch/i386/exceptions.asm
	@mkdir -p $(@D)
	$(AS) -f elf32 $< -o $@

$(I386_KERNEL_ELF): $(I386_KERNEL_OBJS) ../zanop-kernel/src/arch/i386/kernel.ld
	$(LD) -m elf_i386 -T ../zanop-kernel/src/arch/i386/kernel.ld -o $@ $(I386_KERNEL_OBJS)

.PHONY: i386-kernel i386-kernel-iso run-i386-kernel
i386-kernel: $(I386_KERNEL_ELF)

$(I386_KERNEL_ISO): $(I386_KERNEL_ELF) ../zanop-kernel/src/arch/i386/grub-kernel.cfg
	mkdir -p $(I386_DIR)/kernel-iso/boot/grub
	cp $(I386_KERNEL_ELF) $(I386_DIR)/kernel-iso/boot/zanop-i386-kernel.elf
	cp ../zanop-kernel/src/arch/i386/grub-kernel.cfg $(I386_DIR)/kernel-iso/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o $@ $(I386_DIR)/kernel-iso

i386-kernel-iso: $(I386_KERNEL_ISO)

run-i386-kernel: $(I386_KERNEL_ISO)
	qemu-system-i386 -cdrom $(I386_KERNEL_ISO)

.PHONY: all clean run run-server no-gui test-posix test-elf test-auth test-net test-kpy test-esh test-tools test-unit selftest run-selftest user-programs mkfs-ext4-image i386-kernel i386-kernel-iso run-i386-kernel host-tools
