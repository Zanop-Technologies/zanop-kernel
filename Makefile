CXX = clang++
AS = nasm
LD = ld

CXXFLAGS = --target=x86_64-elf -ffreestanding -nostdlib \
           -fno-exceptions -fno-rtti -fno-stack-protector \
           -mcmodel=large -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -O2 -no-pie -Isrc

# Sources that never depend on the graphical desktop stack.
BASE_SRCS = src/main.cpp \
       src/fs/bastion.cpp \
       src/drivers/vga.cpp \
       src/drivers/keyboard.cpp \
       src/drivers/mouse.cpp \
       src/drivers/ata.cpp \
       src/drivers/sdhci.cpp \
       src/drivers/serial.cpp \
       src/drivers/e1000.cpp \
       src/drivers/rtl8139.cpp \
       src/drivers/qca6174.cpp \
       src/arch/x86_64/timer.cpp \
       src/memory/vmem.cpp \
       src/process_vm.cpp \
       src/dynlink.cpp \
       src/compat/freebsd/compat.cpp \
       src/compat/freebsd/mbuf.cpp \
       src/compat/freebsd/ifnet.cpp \
       src/compat/freebsd/ifmedia.cpp \
       src/compat/freebsd/eventhandler.cpp \
       src/compat/freebsd/libkern.cpp \
       src/compat/freebsd/taskqueue.cpp \
       src/compat/freebsd/sysctl.cpp \
       src/compat/freebsd/sglist.cpp \
       src/compat/freebsd/device.cpp \
       src/compat/freebsd/arena.cpp \
       src/compat/freebsd/bus_dma.cpp \
       src/net/nic.cpp \
       src/net/nic_bus.cpp \
       src/net/freebsd_glue.cpp \
       src/net/freebsd_nic.cpp \
       src/arch/x86_64/pic.cpp \
       src/arch/x86_64/idt.cpp \
       src/arch/x86_64/mod.cpp \
       src/arch/x86_64/usermode.cpp \
       src/arch/x86_64/power.cpp \
       src/net/arp.cpp \
       src/net/net.cpp \
       src/net/aesgcm.cpp \
       src/net/wifi80211.cpp \
       src/net/wifi.cpp \
       src/net/icmp.cpp \
       src/net/udp.cpp \
       src/net/tcp.cpp \
       src/net/dhcp.cpp \
       src/net/dns.cpp \
       src/fs/fs.cpp \
       src/fs/vfs.cpp \
       src/fs/blockdev.cpp \
       src/fs/partition.cpp \
       src/fs/fatfs_vfs.cpp \
       src/fs/ext4_check.cpp \
       src/memory/allocator.cpp \
       src/memory/paging.cpp \
       src/process.cpp \
       src/signals.cpp \
       src/syscall.cpp \
       src/posix/posix.cpp \
       src/posix/kernel_backend.cpp \
       src/posix/libc_shims.cpp \
       src/terminal.cpp \
       src/framebuffer/framebuffer.cpp \
       src/framebuffer/multiboot.cpp \
       src/panic.cpp \
       src/shell/shell.cpp \
       src/no_gui/installer_text.cpp \
        \
        \
       src/apps/apps.cpp \
       src/app_repos.cpp \
       src/apps/clock.cpp \
       src/apps/calculator.cpp \
       src/apps/snake.cpp \
       src/apps/notes.cpp \
       src/auth/users_manager.cpp \
       src/auth/auth.cpp \
       src/auth/auth_entropy.cpp \
       src/auth/auth_identity.cpp \
       src/auth/auth_password.cpp \
       src/auth/auth_shell.cpp \
       src/fs/fs_shell.cpp \
       src/tools/kld.cpp \
       src/tools/kmake.cpp \
       src/tools/kpy.cpp \
       src/tools/esh.cpp \
       src/tools/tools_shell.cpp \
       src/tools/sft_shell.cpp \
       src/auth/auth_storage.cpp \
       src/auth/pbkdf2.cpp \
       src/auth/sha256.cpp \
       src/fs/fatfs/ff.c \
       src/fs/fatfs/ffunicode.c \
       src/fs/fatfs/diskio.cpp

# Distro branding: the kernel is distro-agnostic. Downstream rebuilds can
# rebrand the binary without editing sources, e.g.
#   make ZANOP_DISTRO_NAME="Forkix OS" ZANOP_KERNEL_NAME="forkix"
# Any distro can also ship its own kernel payload module: pass it via
# PAYLOAD_NAME (grub module2 tag) — see src/distro.hpp.
ZANOP_DISTRO_NAME ?= Zanop OS
ZANOP_KERNEL_NAME ?= zanop
ZANOP_KERNEL_RELEASE ?= 1.0.1
ZANOP_NODENAME ?= zanop
PAYLOAD_NAME ?= ZANOP_PAYLOAD
# Override on systems where the utility is named grub2-mkrescue:
#   make GRUB_MKRESCUE=grub2-mkrescue
GRUB_MKRESCUE ?= grub-mkrescue
GRUB_FONT ?= $(firstword $(wildcard /usr/share/grub/unicode.pf2 /usr/share/grub2/unicode.pf2 /boot/grub/fonts/unicode.pf2))
ifneq ($(strip $(GRUB_FONT)),)
GRUB_FONT_DEP = $(GRUB_FONT)
endif
CXXFLAGS += -DZANOP_DISTRO_NAME="\"$(ZANOP_DISTRO_NAME)\"" \
            -DZANOP_KERNEL_NAME="\"$(ZANOP_KERNEL_NAME)\"" \
            -DZANOP_KERNEL_RELEASE="\"$(ZANOP_KERNEL_RELEASE)\"" \
            -DZANOP_NODENAME="\"$(ZANOP_NODENAME)\""

# Server (no-gui) build only: no-op login_screen hooks, because the real
# login screen depends on the compositor/input stack which is not linked
# into the text-only zanop-server.iso.
#
# legacy_shell: the GUI Terminal app (apps_gui.cpp) needs the full ZDOS
# implementation (init/set_emit/run_command); the server build only calls
# legacy_shell::run(), which the shim routes to the in-kernel shell.
ifndef ZANOP_NO_GUI
BASE_SRCS += ../zanop-desktop-os/shell/src/legacy_shell.cpp
else
BASE_SRCS += src/no_gui/legacy_shell_shim.cpp \
       src/no_gui/login_screen_stub.cpp
endif

# GUI stack: desktop shell, graphical installer, compositor and input.
# Excluded (and ZANOP_NO_GUI defined) for `make no-gui`, which builds the
# text-only zanop-server.iso that boots straight into the ECMXS shell.
GUI_SRCS = src/compositor_surface.cpp \
       ../zanop-desktop-os/installer/src/installer.cpp \
       ../zanop-desktop-os/installer/src/vga_font.cpp \
       ../zanop-desktop-os/installer/src/gui.cpp \
       ../zanop-desktop-os/input/src/input.cpp \
       ../zanop-desktop-os/shell/src/mod.cpp \
       ../zanop-desktop-os/shell/src/desktop.cpp \
       ../zanop-desktop-os/shell/src/taskbar.cpp \
       ../zanop-desktop-os/shell/src/launcher.cpp \
       ../zanop-desktop-os/shell/src/apps_gui.cpp \
       ../zanop-desktop-os/login/src/login_screen.cpp \
       ../zanop-desktop-os/boot/src/boot.cpp \
       ../zanop-desktop-os/compositor/src/window.cpp \
       src/installer_installer.cpp

SRCS = $(BASE_SRCS)
KERNEL_BIN = kernel.bin
ISO_NAME = zanop.iso
OBJDIR = build/gui

# ext4 is the DEFAULT filesystem. The VFS driver src/fs/ext4_vfs.cpp is the
# only code that talks to lwext4. FAT12/16/32 (FatFs) stays as the fallback for disks
# that already carry a FAT volume at LBA 1 and for the RAM disk.
# Opt out with:  make EXT4=0 ...   Then ZANOP_EXT4_ENABLED stays 0 (see
# src/fs/fs.cpp) and none of src/fs/ext4/ is compiled.
EXT4 ?= 1
ifneq ($(EXT4),0)
# ext4 (default filesystem) + ext2/3 read-compat via the BSD-licensed
# lwext4 v1.0.0 port under src/fs/ext4/. Compiles as C++ against the
# freestanding shim (zanop_ext4_shim.h), which is force-included before
# every lwext4 translation unit. Defines ZANOP_EXT4_ENABLED so the
# FS::init() mount path in src/fs/fs.cpp actually tries the ext4 window.
EXT4_DIR = src/fs/ext4
EXT4_LIB = ext4 ext4_balloc ext4_bcache ext4_bitmap ext4_block_group \
           ext4_blockdev ext4_crc32 ext4_debug ext4_dir ext4_dir_idx \
           ext4_extent ext4_fs ext4_hash ext4_ialloc ext4_inode \
           ext4_journal ext4_mbr ext4_mkfs ext4_super ext4_trans \
           zanop_ext4_xattr
EXT4_SRCS = $(patsubst %,$(EXT4_DIR)/%.c,$(EXT4_LIB))
EXT4_SHIM_DIR = src/fs/ext4
EXT4_CXXFLAGS = $(CXXFLAGS) -x c++ -include $(EXT4_SHIM_DIR)/zanop_ext4_shim.h \
                -I$(EXT4_DIR) -DZANOP_EXT4_ENABLED=1

$(OBJDIR)/src/src/fs/ext4/%.o: $(EXT4_DIR)/%.c
	@mkdir -p $(@D)
	$(CXX) $(EXT4_CXXFLAGS) -c $< -o $@

SRCS += $(EXT4_SRCS) src/fs/ext4_vfs.cpp src/fs/ext4/zanop_ext4_shim.cpp
CXXFLAGS += -DZANOP_EXT4_ENABLED=1
endif

ifndef ZANOP_NO_GUI
SRCS += $(GUI_SRCS)
else
CXXFLAGS += -DZANOP_NO_GUI
KERNEL_BIN = kernel-server.bin
ISO_NAME = zanop-server.iso
OBJDIR = build/server
endif

ifndef ZANOP_NO_GUI
TEXT_KERNEL_DEP = kernel-server.bin
GRUB_CFG_TEMPLATE = isodir/boot/grub/grub.cfg.in
else
GRUB_CFG_TEMPLATE = isodir/boot/grub/grub-server.cfg.in
endif

# ext4 (BSD-licensed lwext4 v1.0.0, no GPLv2 code imported -- see README.md).
# Compiled as C++ against the freestanding shim, which is force-included
# before every lwext4 translation unit.
# TEMPORARILY EXCLUDED: the lwext4 sources stay in src/fs/ext4/ but are not
# built; re-enable by adding the EXT4_SRCS expansion back to BASE_SRCS and
# restoring the .c build rule near the end of this file.
# EXT4_DIR = src/fs/ext4
# EXT4_LIB = ext4 ext4_balloc ext4_bcache ext4_bitmap ext4_block_group \
#            ext4_blockdev ext4_crc32 ext4_debug ext4_dir ext4_dir_idx \
#            ext4_extent ext4_fs ext4_hash ext4_ialloc ext4_inode \
#            ext4_journal ext4_mbr ext4_mkfs ext4_partition ext4_super ext4_trans
# EXT4_SRCS = $(patsubst %,$(EXT4_DIR)/%.c,$(EXT4_LIB))

# Object files mirror the source tree under $(OBJDIR), so each build
# variant keeps its own compiled objects.
# src/foo/bar.cpp -> $(OBJDIR)/src/foo/bar.o
# ../pkg/a/b.cpp  -> $(OBJDIR)/src/external/pkg/a/b.o (the "../" is
# rewritten to "external/" so nothing escapes the object directory).
# NOTE: the Wobblydoodle OFL file is spelled WOBBLLYDOODLE (three Ls) on
# disk and in git -- matching the name here is what makes the ISO target
# resolvable.
MISC = build/misc/AUTHORS \
       build/misc/CHANGELOG \
       build/misc/LICENSE.txt \
       build/misc/README \
       build/misc/licenses/BSD-drivers-exception.txt \
       build/misc/licenses/CC-BY-SA.txt \
       build/misc/licenses/WOBBLLYDOODLE-OFL.txt

build/misc/licenses/BSD-drivers-exception.txt: LICENSES/exempt/BSD-drivers-exception.txt
	cp $< $@

# Documentation shipped on the ISO under build/misc/docs/.
# DOC_SRCS is the source set; the $(ISO_NAME) target depends on the
# build/misc/docs stamp below, which rsync-copies the tree whenever a
# doc changes. Add new files under docs/ to DOC_SRCS.
DOC_SRCS = docs/LICENSE \
       docs/sys/bastion.md \
       docs/sys/ext4_volumes.md \
       docs/net/arp.md \
       docs/net/dhcp.md \
       docs/net/dns.md \
       docs/net/icmp.md \
       docs/net/supported_drivers.md \
       docs/net/tcp.md \
       docs/compat/freebsd_net.md \
       docs/compat/python.md \
       docs/sys/multitasking.md \
       docs/sys/posix.md \
       docs/sys/supported_usb_drivers.md \
       docs/sys/sd_card_support.md

DOC_STAMP = build/misc/docs/.synced
$(DOC_STAMP): $(DOC_SRCS)
	@mkdir -p build/misc/docs
	cp -f $(DOC_SRCS) build/misc/docs/
	@touch $@

MISC += $(DOC_STAMP)

# `make selftest` builds a kernel that runs the POSIX/ring-3 self-test at boot.
ifdef ZANOP_SELFTEST
CXXFLAGS += -DZANOP_SELFTEST
SRCS += src/posix/selftest.cpp src/posix/process_test.cpp
SELFTEST_OBJS = user_programs.o hello_elf.o cpp_hello_elf.o
endif

# Object files mirror the source tree under $(OBJDIR), so each build
# variant keeps its own compiled objects.
# src/foo/bar.cpp -> $(OBJDIR)/src/foo/bar.o
# ../pkg/a/b.cpp  -> $(OBJDIR)/src/external/pkg/a/b.o (the "../" is
# rewritten to "external/" so nothing escapes the object directory).

# C++ sources first, then C sources (FatFs) with the same path mapping.
OBJS = $(patsubst %.cpp,$(OBJDIR)/src/%.o,$(subst ../,external/,$(filter %.cpp,$(SRCS))))
OBJS += $(patsubst %.c,$(OBJDIR)/src/%.o,$(filter %.c,$(SRCS)))
OBJS += $(OBJDIR)/boot.o $(OBJDIR)/usermode_asm.o $(OBJDIR)/scheduler_asm.o \
        $(OBJDIR)/timer_asm.o $(patsubst %,$(OBJDIR)/%,$(SELFTEST_OBJS))

all: $(KERNEL_BIN)

# ---------------------------------------------------------------------------
# Upstream FreeBSD NIC drivers (src/drivers/freebsd/), compiled UNMODIFIED.
#
# The .c files keep their upstream content byte-for-byte (see
# src/drivers/freebsd/README.txt); the compat layer in src/compat/freebsd/
# plus the include shims in src/compat/freebsd/include satisfy every
# <sys/...> and <net/...> header they use. The
# drivers land in the kernel through DRIVER_MODULE() -> freebsd::driver_
# register() -> src/net/freebsd_glue.cpp -> nic_bus_probe(); no upstream
# file is edited for the port.
#
# Enable a driver by dropping its upstream source in src/drivers/freebsd/
# and listing it in FBSD_DRIVERS below; the driver's own id table drives
# PCI matching. The upstream objects link only when the sources exist.
# ---------------------------------------------------------------------------
FBSD_DIR = src/drivers/freebsd
FBSD_DRIVERS = $(patsubst $(FBSD_DIR)/%.c,%,$(wildcard $(FBSD_DIR)/if_em.c $(FBSD_DIR)/if_igb.c $(FBSD_DIR)/if_lem.c))
FBSD_INTLIB = e1000_api e1000_80003es2lan e1000_82540 e1000_82541 \
              e1000_82542 e1000_82543 e1000_82571 e1000_82575 e1000_i210 \
              e1000_ich8lan e1000_mac e1000_manage e1000_mbx e1000_nvm \
              e1000_phy e1000_vf e1000_osdep

# if_em.c and if_igb.c are plain C that rely on implicit void*/enum
# conversions, which clang++ rejects and has no switch to relax. g++
# -fpermissive accepts the unmodified upstream files (zero errors), so these
# objects are built with it. FBSD_GXXFLAGS mirror CXXFLAGS (freestanding, no
# PIC/red zone/SSE).
FBSD_GXX ?= g++
FBSD_GXXFLAGS = -std=gnu++17 -fpermissive -w -x c++ -ffreestanding -fno-exceptions \
                -fno-rtti -fno-stack-protector -fno-pic -fno-pie -mcmodel=large \
                -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -O2 -Isrc \
                -D__FreeBSD_version=1104000 -Isrc/compat/freebsd/include -I$(FBSD_DIR)

FBSD_DRIVER_DEPS = $(wildcard $(FBSD_DIR)/*.h src/compat/freebsd/*.hpp \
                   src/compat/freebsd/include/*.h src/compat/freebsd/include/*/*.h)

$(OBJDIR)/src/fbsd/if_%.o: $(FBSD_DIR)/if_%.c $(FBSD_DRIVER_DEPS)
	@mkdir -p $(@D)
	$(FBSD_GXX) $(FBSD_GXXFLAGS) -c $< -o $@

# virtio (dev/virtio/): upstream layout is kept, so <dev/virtio/virtio.h> and
# friends resolve through -I$(FBSD_DIR). virtio.c builds as is. virtqueue.c
# declares `struct vq_desc_extra` inside `struct virtqueue`, which C++ scopes
# differently, so it is built from a generated copy in which that one nested
# definition becomes a use of the global struct in virtqueue_cxx.h (identical
# layout). The file in the tree is never edited.
FBSD_VIRTIO_OBJS = virtio virtqueue
FBSD_VIRTIO_PCI_OBJS = $(patsubst $(FBSD_DIR)/dev/virtio/pci/%.c,%,$(wildcard $(FBSD_DIR)/dev/virtio/pci/virtio_pci.c))
VIRTIO_DIR = $(FBSD_DIR)/dev/virtio

$(OBJDIR)/src/fbsd/dev/virtio/virtio.o: $(VIRTIO_DIR)/virtio.c $(FBSD_DRIVER_DEPS) $(wildcard $(VIRTIO_DIR)/*.h)
	@mkdir -p $(@D)
	$(FBSD_GXX) $(FBSD_GXXFLAGS) -c $< -o $@

$(OBJDIR)/src/fbsd/dev/virtio/virtqueue.c: $(VIRTIO_DIR)/virtqueue.c
	@mkdir -p $(@D)
	awk '/^\tstruct vq_desc_extra \{$$/ { skip = 1; print "\tstruct vq_desc_extra vq_descx[0];"; next } \
		skip && /^\t\} vq_descx\[0\];$$/ { skip = 0; next } !skip' $< > $@
	@grep -q 'struct vq_desc_extra vq_descx\[0\];' $@ || { echo "virtqueue.c layout changed: update the hoist in the Makefile"; rm -f $@; exit 1; }

$(OBJDIR)/src/fbsd/dev/virtio/virtqueue.o: $(OBJDIR)/src/fbsd/dev/virtio/virtqueue.c $(FBSD_DRIVER_DEPS) $(wildcard $(VIRTIO_DIR)/*.h)
	$(FBSD_GXX) $(FBSD_GXXFLAGS) -include src/compat/freebsd/include/virtqueue_cxx.h -c $< -o $@

$(OBJDIR)/src/fbsd/dev/virtio/pci/%.o: $(VIRTIO_DIR)/pci/%.c $(FBSD_DRIVER_DEPS) $(wildcard $(VIRTIO_DIR)/*.h $(VIRTIO_DIR)/pci/*.h)
	@mkdir -p $(@D)
	$(FBSD_GXX) $(FBSD_GXXFLAGS) -c $< -o $@

# if_vtnet.c is built as is, with vtnet_cxx.h force-included: it renames the
# `class` struct member (a C++ keyword) after the compat headers are read and
# drops the virtio_mmio registration, which has no transport here.
FBSD_VTNET_OBJS = $(patsubst $(VIRTIO_DIR)/network/%.c,%,$(wildcard $(VIRTIO_DIR)/network/if_vtnet.c))

$(OBJDIR)/src/fbsd/dev/virtio/network/%.o: $(VIRTIO_DIR)/network/%.c $(FBSD_DRIVER_DEPS) $(wildcard $(VIRTIO_DIR)/*.h $(VIRTIO_DIR)/network/*.h)
	@mkdir -p $(@D)
	$(FBSD_GXX) $(FBSD_GXXFLAGS) -include src/compat/freebsd/include/vtnet_cxx.h -c $< -o $@

OBJS += $(patsubst %,$(OBJDIR)/src/fbsd/dev/virtio/%.o,$(FBSD_VIRTIO_OBJS))
OBJS += $(patsubst %,$(OBJDIR)/src/fbsd/dev/virtio/network/%.o,$(FBSD_VTNET_OBJS))
OBJS += $(patsubst %,$(OBJDIR)/src/fbsd/dev/virtio/pci/%.o,$(FBSD_VIRTIO_PCI_OBJS))

# The Intel shared code (e1000_*.c) is C that also compiles as C++ with the
# include shims in src/compat/freebsd/include. Only e1000_82542.c needs the
# force-included operator from e1000_cxx.h (an enum compound assignment).
FBSD_SHIM = src/compat/freebsd/include
FBSD_CXXFLAGS = $(CXXFLAGS) -x c++ -D__FreeBSD_version=1104000 -I$(FBSD_SHIM) -I$(FBSD_DIR) -Wno-write-strings

$(OBJDIR)/src/fbsd/e1000_82542.o: $(FBSD_DIR)/e1000_82542.c $(wildcard $(FBSD_DIR)/e1000_*.h) $(wildcard $(FBSD_SHIM)/*.h $(FBSD_SHIM)/*/*.h)
	@mkdir -p $(@D)
	$(CXX) $(FBSD_CXXFLAGS) -include $(FBSD_SHIM)/e1000_cxx.h -c $< -o $@

$(OBJDIR)/src/fbsd/e1000_%.o: $(FBSD_DIR)/e1000_%.c $(wildcard $(FBSD_DIR)/e1000_*.h) $(wildcard $(FBSD_SHIM)/*.h $(FBSD_SHIM)/*/*.h)
	@mkdir -p $(@D)
	$(CXX) $(FBSD_CXXFLAGS) -c $< -o $@

# The shared code links whenever its sources are present. The if_em/if_igb
# drivers (which need much more of the compat layer) are added on top once
# their sources are dropped into src/drivers/freebsd/.
ifneq ($(wildcard $(FBSD_DIR)/e1000_api.c),)
OBJS += $(patsubst %,$(OBJDIR)/src/fbsd/%.o,$(FBSD_INTLIB))
endif
ifneq ($(strip $(FBSD_DRIVERS)),)
OBJS += $(patsubst %,$(OBJDIR)/src/fbsd/%.o,$(FBSD_DRIVERS))
endif

$(OBJDIR)/boot.o: src/arch/x86_64/boot.asm | $(OBJDIR)
	$(AS) -f elf64 $(if $(ZANOP_NO_GUI),-DZANOP_NO_GUI) $< -o $@

$(OBJDIR)/usermode_asm.o: src/arch/x86_64/usermode.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/scheduler_asm.o: src/scheduler.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/timer_asm.o: src/arch/x86_64/timer.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

# Static musl build for the kernel's high-address ELF ABI.
MUSL_BUILD_DIR = obj/musl-zanop
MUSL_CONFIG = $(MUSL_BUILD_DIR)/config.mak
MUSL_CC = clang --target=x86_64-linux-musl

$(MUSL_CONFIG):
	@mkdir -p $(MUSL_BUILD_DIR)
	cd $(MUSL_BUILD_DIR) && sh ../../third_party/musl/configure \
		--target=x86_64-linux-musl --disable-shared --disable-wrapper \
		'CC=clang --target=x86_64-linux-musl' AR=ar RANLIB=ranlib \
		'CFLAGS=-mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie'
	rm -f $(MUSL_BUILD_DIR)/Makefile
	cp third_party/musl/Makefile $(MUSL_BUILD_DIR)/Makefile

.PHONY: musl-libc
# The GUI and server kernel builds run as parallel sub-makes that share this
# tree; serialize them so two `ar` runs never write lib/libc.a at once.
musl-libc: $(MUSL_CONFIG)
	@if command -v flock >/dev/null 2>&1; then \
		flock $(MUSL_BUILD_DIR)/.build.lock $(MAKE) -C $(MUSL_BUILD_DIR) AR=ar RANLIB=ranlib; \
	else \
		$(MAKE) -C $(MUSL_BUILD_DIR) AR=ar RANLIB=ranlib; \
	fi

# Static libc++ and its C++ ABI/unwind runtimes, cross-built for musl.
LIBCXX_VERSION = 19.1.7
LIBCXX_DIST_DIR = third_party/llvm-libcxx/dist
LIBCXX_SOURCE_DIR = obj/libcxx-zanop/source
LIBCXX_BUILD_DIR = obj/libcxx-zanop
LIBCXX_SOURCE_STAMP = $(LIBCXX_SOURCE_DIR)/.source-ready
LIBCXX_CONFIG = $(LIBCXX_BUILD_DIR)/build.ninja
LIBCXX_BUILD_STAMP = $(LIBCXX_BUILD_DIR)/.built
CLANG_RESOURCE_INCLUDE = $(shell clang -print-resource-dir)/include
LIBCXX_MUSL_INCLUDES = $(CURDIR)/$(MUSL_BUILD_DIR)/obj/include;$(CURDIR)/third_party/musl/arch/x86_64;$(CURDIR)/third_party/musl/arch/generic;$(CURDIR)/third_party/musl/include;$(CLANG_RESOURCE_INCLUDE)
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

$(LIBCXX_CONFIG): $(LIBCXX_SOURCE_STAMP) third_party/llvm-libcxx/zanop/CMakeLists.txt \
		third_party/llvm-libcxx/zanop/cmake/Modules/MacroEnsureOutOfSourceBuild.cmake | musl-libc
	cmake -S third_party/llvm-libcxx/zanop -B $(LIBCXX_BUILD_DIR) -G Ninja \
		$(LIBCXX_CMAKE_FLAGS)

$(LIBCXX_BUILD_STAMP): $(LIBCXX_CONFIG)
	cmake --build $(LIBCXX_BUILD_DIR) --target cxx_static cxxabi_static unwind_static --parallel 8
	touch $@

.PHONY: libcxx-libc
libcxx-libc: $(LIBCXX_BUILD_STAMP)

$(OBJDIR)/libc/musl_smoke.o: src/libc/musl_smoke.c | $(OBJDIR) musl-libc
	@mkdir -p $(@D)
	$(MUSL_CC) -std=c17 -O2 -mcmodel=large -mno-red-zone -fno-stack-protector \
		-fno-pic -fno-pie -I$(MUSL_BUILD_DIR)/obj/include \
		-Ithird_party/musl/arch/x86_64 -Ithird_party/musl/arch/generic \
		-Ithird_party/musl/include -c $< -o $@

user-programs/hello: $(OBJDIR)/libc/musl_smoke.o src/user_link.ld musl-libc
	@mkdir -p $(@D)
	$(MUSL_CC) -nostdlib -static -mcmodel=large -mno-red-zone -fno-pic -fno-pie \
		-Wl,-T,src/user_link.ld -Wl,--build-id=none \
		$(MUSL_BUILD_DIR)/lib/crt1.o $(MUSL_BUILD_DIR)/lib/crti.o $< \
		$(MUSL_BUILD_DIR)/lib/libc.a -lgcc $(MUSL_BUILD_DIR)/lib/crtn.o -o $@

$(OBJDIR)/libc/libcxx_smoke.o: src/libc/libcxx_smoke.cpp | $(OBJDIR) libcxx-libc
	@mkdir -p $(@D)
	clang++ --target=x86_64-linux-musl -std=c++17 -O2 -nostdinc \
		-mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie \
		-I$(LIBCXX_BUILD_DIR)/include/c++/v1 \
		-I$(LIBCXX_SOURCE_DIR)/libcxxabi/include \
		-isystem $(MUSL_BUILD_DIR)/obj/include \
		-isystem third_party/musl/arch/x86_64 \
		-isystem third_party/musl/arch/generic \
		-isystem third_party/musl/include \
		-isystem $(CLANG_RESOURCE_INCLUDE) -c $< -o $@

$(OBJDIR)/libc/cxx_runtime.o: src/libc/cxx_runtime.cpp | $(OBJDIR)
	@mkdir -p $(@D)
	clang++ --target=x86_64-linux-musl -std=c++17 -O2 -nostdinc \
		-mcmodel=large -mno-red-zone -fno-stack-protector -fno-pic -fno-pie \
		-c $< -o $@

user-programs/cpp-hello: $(OBJDIR)/libc/libcxx_smoke.o $(OBJDIR)/libc/cxx_runtime.o src/user_link.ld libcxx-libc musl-libc
	@mkdir -p $(@D)
	$(MUSL_CC) -nostdlib -static -mcmodel=large -mno-red-zone -fno-pic -fno-pie \
		-Wl,-T,src/user_link.ld -Wl,--build-id=none \
		$(MUSL_BUILD_DIR)/lib/crt1.o $(MUSL_BUILD_DIR)/lib/crti.o \
		$< $(OBJDIR)/libc/cxx_runtime.o \
		-Wl,--start-group \
		$(LIBCXX_BUILD_DIR)/lib/libc++.a \
		$(LIBCXX_BUILD_DIR)/lib/libc++abi.a \
		$(LIBCXX_BUILD_DIR)/lib/libunwind.a \
		$(MUSL_BUILD_DIR)/lib/libc.a -lgcc \
		-Wl,--end-group $(MUSL_BUILD_DIR)/lib/crtn.o -o $@

user-programs: user-programs/hello user-programs/cpp-hello

$(OBJDIR)/user_programs.o: src/posix/user_programs.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/hello_elf.o: src/posix/hello_elf.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

$(OBJDIR)/cpp_hello_elf.o: src/posix/cpp_hello_elf.asm | $(OBJDIR)
	$(AS) -f elf64 $< -o $@

# Regenerates the embedded-ELF blob when the user program changes.
src/posix/hello_elf.asm: user-programs/hello
	python3 tools/embed_elf.py $< $@

src/posix/cpp_hello_elf.asm: user-programs/cpp-hello
	python3 tools/embed_elf.py $< $@

$(OBJDIR)/src/external/%.o: ../%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJDIR)/src/src/%.o: src/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# kpy (the `py` command) computes with doubles, which the kernel's SSE-less
# flags cannot compile, so this one file is built with SSE2. That is safe
# here: boot.asm enables SSE, the scheduler saves and restores the FPU/SSE
# state on every switch, and no interrupt handler touches it. -mstackrealign
# keeps its aligned SSE spills correct whatever alignment the caller had.
KPY_CXXFLAGS = $(filter-out -mno-sse -mno-sse2,$(CXXFLAGS)) -msse2 -mstackrealign
$(OBJDIR)/src/src/tools/kpy.o: src/tools/kpy.cpp src/tools/kpy.hpp src/tools/kguard.hpp
	@mkdir -p $(@D)
	$(CXX) $(KPY_CXXFLAGS) -c $< -o $@

# FatFs: upstream C, compiled as C++ (same compiler, static linkage) so
# it links against the kernel without a separate C toolchain.
$(OBJDIR)/src/src/%.o: src/%.c
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -x c++ -c $< -o $@

# FatFs configuration changes alter the APIs emitted by ff.c (including
# f_mkfs), so rebuild it when the port configuration changes.
$(OBJDIR)/src/src/fs/fatfs/ff.o: src/fs/fatfs/ffconf.h src/fs/fatfs/ff.h src/fs/fatfs/ffsys.h

# lwext4 (BSD-3-Clause, v1.0.0): the ext4 implementation. TEMPORARILY
# EXCLUDED from the build -- compile issues in ext4_balloc.c are still being
# worked out; the sources stay in src/fs/ext4/ and come back when re-enabled
# (see README.md). To re-enable, restore the EXT4_OBJS build rules below.
#
# EXT4_SRCS = ext4 ext4_balloc ext4_bcache ext4_bitmap ext4_block_group \
#             ext4_blockdev ext4_crc32 ext4_debug ext4_dir ext4_dir_idx \
#             ext4_extent ext4_fs ext4_hash ext4_ialloc ext4_inode ext4_mbr \
#             ext4_mkfs ext4_partition ext4_super ext4_trans
# EXT4_OBJS = $(patsubst %,$(OBJDIR)/src/src/fs/ext4/%.o,$(EXT4_SRCS))
#
# $(OBJDIR)/src/src/fs/ext4/%.o: src/fs/ext4/%.c
# 	@mkdir -p $(@D)
# 	$(CXX) $(CXXFLAGS) -x c++ -include src/fs/ext4/zanop_ext4_shim.h \
# 		-Isrc/fs/ext4 -Isrc/fs/ext4/misc -c $< -o $@
#
# OBJS += $(EXT4_OBJS)

$(OBJDIR):
	mkdir -p $@

$(KERNEL_BIN): $(OBJS) src/arch/x86_64/linker.ld
	$(LD) -T src/arch/x86_64/linker.ld -o $@ $(OBJS)

# 32-bit x86 (i386) kernel: a standalone Multiboot2 kernel with its own GDT,
# exception/IRQ IDT, remapped PIC and PIT tick. The main kernel and its drivers
# still require x86-64.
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

$(I386_DIR)/kernel-boot.o: src/arch/i386/boot.asm
	@mkdir -p $(@D)
	$(AS) -f elf32 $< -o $@

$(I386_DIR)/kernel.o: src/arch/i386/kernel.cpp src/arch/i386/idt.hpp \
		src/arch/i386/pic.hpp src/arch/i386/timer.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/idt.o: src/arch/i386/idt.cpp src/arch/i386/idt.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/pic.o: src/arch/i386/pic.cpp src/arch/i386/pic.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/timer.o: src/arch/i386/timer.cpp src/arch/i386/timer.hpp \
		src/arch/i386/pic.hpp
	@mkdir -p $(@D)
	$(CXX) $(I386_CXXFLAGS) -c $< -o $@

$(I386_DIR)/timer-entry.o: src/arch/i386/timer.asm
	@mkdir -p $(@D)
	$(AS) -f elf32 $< -o $@

$(I386_DIR)/exceptions.o: src/arch/i386/exceptions.asm
	@mkdir -p $(@D)
	$(AS) -f elf32 $< -o $@

$(I386_KERNEL_ELF): $(I386_KERNEL_OBJS) src/arch/i386/kernel.ld
	$(LD) -m elf_i386 -T src/arch/i386/kernel.ld -o $@ $(I386_KERNEL_OBJS)

.PHONY: i386-kernel i386-kernel-iso run-i386-kernel
i386-kernel: $(I386_KERNEL_ELF)

$(I386_KERNEL_ISO): $(I386_KERNEL_ELF) src/arch/i386/grub-kernel.cfg
	mkdir -p $(I386_DIR)/kernel-iso/boot/grub
	cp $(I386_KERNEL_ELF) $(I386_DIR)/kernel-iso/boot/zanop-i386-kernel.elf
	cp src/arch/i386/grub-kernel.cfg $(I386_DIR)/kernel-iso/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o $@ $(I386_DIR)/kernel-iso

i386-kernel-iso: $(I386_KERNEL_ISO)

run-i386-kernel: $(I386_KERNEL_ISO)
	qemu-system-i386 -cdrom $(I386_KERNEL_ISO)

clean:
	rm -rf $(OBJDIR) build/server build/i386 build/test-tools kernel.bin kernel-server.bin tests/posix/test_posix tests/posix/test_elf_loader tests/auth/test_auth tests/net/test_ipv4_addr tests/net/test_e1000_core tests/net/test_mbuf tests/net/test_dma tests/net/test_ifnet tests/net/test_device tests/calculator/test_calculator tests/mouse/test_mouse_packet tests/fs/test_file_io tests/memory/test_allocator tests/fs/test_partition tests/fs/test_fs_shell tests/fs/test_fatfs_format tests/py/test_kpy tests/esh/test_esh tests/tools/test_kld_host

$(ISO_NAME): $(KERNEL_BIN) $(TEXT_KERNEL_DEP) $(GRUB_CFG_TEMPLATE) isodir/boot/grub/themes/zanop/theme.txt $(GRUB_FONT_DEP) $(MISC)
	cp $(KERNEL_BIN) isodir/boot/kernel.bin
ifndef ZANOP_NO_GUI
	cp kernel-server.bin isodir/boot/kernel-text.bin
	md5sum isodir/boot/kernel-text.bin > isodir/TEXT_KERNEL.md5
endif
	cp -r build/misc/. isodir/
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

# Keep the text kernel's object tree and flags isolated from the GUI build.
ifndef ZANOP_NO_GUI
.PHONY: FORCE_SERVER_KERNEL
FORCE_SERVER_KERNEL:

# Build the shared musl/libc++ trees once here, before the sub-make starts,
# so the two builds never configure or archive them concurrently.
kernel-server.bin: FORCE_SERVER_KERNEL | musl-libc libcxx-libc
	+$(MAKE) ZANOP_NO_GUI=1 kernel-server.bin
endif

# Text-only server build: no desktop, no graphical installer; boots into
# the ECMXS text shell. `make no-gui` produces zanop-server.iso.
# Builds run in a separate object directory (build/server) so GUI and
# no-GUI objects never mix -- switching targets never leaves stale
# objects compiled with the wrong -DZANOP_NO_GUI flag.
no-gui:
	$(MAKE) ZANOP_NO_GUI=1 zanop-server.iso

run-server: ZANOP_NO_GUI=1
run-server: zanop-server.iso
	qemu-system-x86_64 -cdrom zanop-server.iso

run: $(ISO_NAME)
	qemu-system-x86_64 -cdrom $(ISO_NAME)

# Host-side unit tests for the portable POSIX core (no kernel, no QEMU).
HOSTCXX ?= g++

tests/posix/test_posix: tests/posix/test_posix.cpp src/posix/posix.cpp src/posix/posix.hpp src/posix/posix_types.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-Isrc tests/posix/test_posix.cpp src/posix/posix.cpp -o $@

test-posix: tests/posix/test_posix
	./tests/posix/test_posix

# ELF64 loader (src/process_vm.cpp) over simulated page tables. It compiles
# against the freestanding types.hpp, so it is built apart from the hosted test.
build/test/elf/process_vm.o: src/process_vm.cpp src/process_vm.hpp src/memory/vmem.hpp src/types.hpp
	@mkdir -p $(@D)
	$(HOSTCXX) -std=gnu++17 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -g \
		-Isrc -c $< -o $@

tests/posix/test_elf_loader: tests/posix/test_elf_loader.cpp build/test/elf/process_vm.o
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g $^ -o $@

test-elf: tests/posix/test_elf_loader
	./tests/posix/test_elf_loader

tests/auth/test_auth: tests/auth/test_auth.cpp src/auth/auth.cpp src/auth/auth.hpp \
		src/auth/auth_entropy.cpp src/auth/auth_entropy.hpp src/auth/auth_identity.cpp \
		src/auth/auth_identity.hpp src/auth/auth_password.cpp src/auth/auth_password.hpp \
		src/auth/auth_shell.cpp src/auth/auth_shell.hpp src/auth/auth_types.hpp \
		src/auth/pbkdf2.cpp src/auth/pbkdf2.hpp src/auth/sha256.cpp src/auth/sha256.hpp \
		src/auth/users.hpp src/auth/users_manager.cpp src/auth/users_manager.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-Isrc tests/auth/test_auth.cpp src/auth/auth.cpp src/auth/auth_entropy.cpp \
		src/auth/auth_identity.cpp src/auth/auth_password.cpp src/auth/auth_shell.cpp \
		src/auth/pbkdf2.cpp src/auth/sha256.cpp src/auth/users_manager.cpp -o $@

test-auth: tests/auth/test_auth
	./tests/auth/test_auth

tests/fs/test_vfs: tests/fs/test_vfs.cpp src/fs/vfs.cpp src/fs/vfs.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-DVFS_TESTING -Isrc tests/fs/test_vfs.cpp src/fs/vfs.cpp -o $@

test-vfs: tests/fs/test_vfs
	./tests/fs/test_vfs

# FatFs format selection against sparse in-memory block devices.
FAT_HOSTCXX ?= clang++
tests/fs/test_fatfs_format: tests/fs/test_fatfs_format.cpp src/fs/fatfs_vfs.cpp \
		src/fs/fatfs/diskio.cpp src/fs/fatfs/ff.c src/fs/fatfs/ffunicode.c src/fs/fatfs/ffconf.h \
		src/fs/fatfs/ff.h src/fs/fatfs/ffsys.h src/fs/vfs.cpp src/fs/vfs.hpp
	$(FAT_HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-Isrc -DVFS_TESTING -x c++ tests/fs/test_fatfs_format.cpp \
		src/fs/fatfs_vfs.cpp src/fs/fatfs/diskio.cpp src/fs/fatfs/ff.c src/fs/fatfs/ffunicode.c \
		src/fs/vfs.cpp -o $@

test-fatfs: tests/fs/test_fatfs_format
	./tests/fs/test_fatfs_format

# Kernel heap tests: src/memory/allocator.cpp (-DMEMORY_TESTING: runs over a
# host buffer, no paging) and the Multiboot2 lookup that bounds heap growth.
# Both compile against the freestanding types.hpp, so they are built apart
# from the hosted test file.
MEMORY_TEST_DIR = build/test/memory
MEMORY_TEST_FLAGS = -std=gnu++17 -ffreestanding -fno-exceptions -fno-rtti -g \
                    -DMEMORY_TESTING -Isrc

$(MEMORY_TEST_DIR)/allocator.o: src/memory/allocator.cpp src/memory/allocator.hpp src/types.hpp
	@mkdir -p $(@D)
	$(HOSTCXX) $(MEMORY_TEST_FLAGS) -c $< -o $@

$(MEMORY_TEST_DIR)/multiboot.o: src/framebuffer/multiboot.cpp src/framebuffer/multiboot.hpp src/types.hpp
	@mkdir -p $(@D)
	$(HOSTCXX) $(MEMORY_TEST_FLAGS) -c $< -o $@

tests/memory/test_allocator: tests/memory/test_allocator.cpp $(MEMORY_TEST_DIR)/allocator.o $(MEMORY_TEST_DIR)/multiboot.o
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		$< $(MEMORY_TEST_DIR)/allocator.o $(MEMORY_TEST_DIR)/multiboot.o -o $@

test-memory: tests/memory/test_allocator
	./tests/memory/test_allocator

# MBR/GPT partition table parser (src/fs/partition.cpp) against in-memory disks.
tests/fs/test_partition: tests/fs/test_partition.cpp src/fs/partition.cpp src/fs/partition.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-Isrc tests/fs/test_partition.cpp src/fs/partition.cpp -o $@

test-partition: tests/fs/test_partition
	./tests/fs/test_partition

# ext4 driver tests: lwext4 + src/fs/ext4_vfs.cpp are built with the kernel's
# freestanding shim (clang; the sources are C compiled as C++), the test itself
# is hosted. Everything runs against an in-memory disk under ASan.
EXT4_HOSTCXX ?= clang++
EXT4_TEST_DIR = build/test/ext4
EXT4_TEST_SRCS = $(wildcard src/fs/ext4/*.c)
EXT4_TEST_OBJS = $(patsubst src/fs/ext4/%.c,$(EXT4_TEST_DIR)/%.o,$(EXT4_TEST_SRCS)) \
                 $(EXT4_TEST_DIR)/ext4_vfs.o $(EXT4_TEST_DIR)/zanop_ext4_shim.o \
                 $(EXT4_TEST_DIR)/ext4_test_support.o $(EXT4_TEST_DIR)/vfs.o \
                 $(EXT4_TEST_DIR)/ext4_check.o
EXT4_TEST_FLAGS = -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector -std=gnu++17 -g \
                  -Isrc -DZANOP_EXT4_ENABLED=1 -w \
                  -Dmalloc=zt_malloc -Dfree=zt_free -Dcalloc=zt_calloc -Drealloc=zt_realloc -Dabort=zt_abort
# The -D renames keep the shim's own allocator (which calls back into the
# test's Memory::allocate) from replacing the host malloc/free.

$(EXT4_TEST_DIR)/%.o: src/fs/ext4/%.c
	@mkdir -p $(@D)
	$(EXT4_HOSTCXX) $(EXT4_TEST_FLAGS) -x c++ -include src/fs/ext4/zanop_ext4_shim.h \
		-Isrc/fs/ext4 -c $< -o $@

$(EXT4_TEST_DIR)/ext4_vfs.o: src/fs/ext4_vfs.cpp src/fs/ext4_vfs.hpp src/fs/vfs.hpp
	@mkdir -p $(@D)
	$(EXT4_HOSTCXX) $(EXT4_TEST_FLAGS) -c $< -o $@

$(EXT4_TEST_DIR)/ext4_check.o: src/fs/ext4_check.cpp src/fs/ext4_check.hpp src/fs/vfs.hpp
	@mkdir -p $(@D)
	$(EXT4_HOSTCXX) $(EXT4_TEST_FLAGS) -c $< -o $@

$(EXT4_TEST_DIR)/zanop_ext4_shim.o: src/fs/ext4/zanop_ext4_shim.cpp src/fs/ext4/zanop_ext4_shim.h
	@mkdir -p $(@D)
	$(EXT4_HOSTCXX) $(EXT4_TEST_FLAGS) -c $< -o $@

$(EXT4_TEST_DIR)/ext4_test_support.o: tests/fs/ext4_test_support.cpp
	@mkdir -p $(@D)
	$(EXT4_HOSTCXX) $(EXT4_TEST_FLAGS) -c $< -o $@

$(EXT4_TEST_DIR)/vfs.o: src/fs/vfs.cpp src/fs/vfs.hpp
	@mkdir -p $(@D)
	$(EXT4_HOSTCXX) $(EXT4_TEST_FLAGS) -DVFS_TESTING -c $< -o $@

tests/fs/test_ext4: tests/fs/test_ext4.cpp $(EXT4_TEST_OBJS)
	$(EXT4_HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-Isrc tests/fs/test_ext4.cpp $(EXT4_TEST_OBJS) -o $@

# The journal crash sweep needs mke2fs and e2fsck; without e2fsprogs it is
# skipped (tools/ci-ext4-interop.sh runs it again with 1 KiB blocks).
test-ext4: tests/fs/test_ext4
	./tests/fs/test_ext4
	@if command -v mke2fs >/dev/null && command -v e2fsck >/dev/null; then \
		tools/ext4-journal-crash.sh 4096; \
	else \
		echo "test-ext4: mke2fs/e2fsck not found, journal crash sweep skipped"; \
	fi

tests/net/test_ipv4_addr: tests/net/test_ipv4_addr.cpp src/net/ipv4_addr.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-Isrc tests/net/test_ipv4_addr.cpp -o $@

# The unmodified FreeBSD Intel shared code, built with the kernel's include
# shims and run against a fake register file (no QEMU needed).
E1000_HOST_FLAGS = -std=gnu++17 -fno-exceptions -fno-rtti -D__FreeBSD_version=1104000 \
	-Isrc/compat/freebsd/include -Isrc/drivers/freebsd -Isrc -Wno-everything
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
tests/net/test_mbuf: tests/net/test_mbuf.cpp src/compat/freebsd/mbuf.cpp src/compat/freebsd/mbuf.hpp
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-Isrc/compat/freebsd tests/net/test_mbuf.cpp src/compat/freebsd/mbuf.cpp -o $@

# The DMA side of the compat layer (arena, virtual->physical, busdma), on the
# host with a 1 MiB arena.
tests/net/test_dma: tests/net/test_dma.cpp src/compat/freebsd/arena.cpp src/compat/freebsd/bus_dma.cpp \
		src/compat/freebsd/mbuf.cpp $(wildcard src/compat/freebsd/*.hpp)
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-DZANOP_ARENA_BYTES=1048576 -Isrc/compat/freebsd tests/net/test_dma.cpp \
		src/compat/freebsd/arena.cpp src/compat/freebsd/bus_dma.cpp src/compat/freebsd/mbuf.cpp -o $@

# The interface layer: ifnet, ifmedia, send queue, event handlers, taskqueues,
# sysctl, buf_ring and the bounded printf, on the host.
IFNET_SRCS = src/compat/freebsd/ifnet.cpp src/compat/freebsd/ifmedia.cpp \
	src/compat/freebsd/eventhandler.cpp src/compat/freebsd/taskqueue.cpp \
	src/compat/freebsd/libkern.cpp src/compat/freebsd/sysctl.cpp src/compat/freebsd/mbuf.cpp
tests/net/test_device: tests/net/test_device.cpp src/compat/freebsd/device.cpp src/compat/freebsd/sysctl.cpp \
		src/compat/freebsd/libkern.cpp $(wildcard src/compat/freebsd/*.hpp)
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-Isrc/compat/freebsd tests/net/test_device.cpp src/compat/freebsd/device.cpp \
		src/compat/freebsd/sysctl.cpp src/compat/freebsd/libkern.cpp -o $@

tests/net/test_ifnet: tests/net/test_ifnet.cpp $(IFNET_SRCS) $(wildcard src/compat/freebsd/*.hpp)
	$(HOSTCXX) -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
		-Isrc/compat/freebsd tests/net/test_ifnet.cpp $(IFNET_SRCS) -o $@

# Host test for the unmodified virtqueue.c against a simulated device ring.
VIRTQUEUE_GEN = build/test/virtqueue_gen.c
$(VIRTQUEUE_GEN): $(FBSD_DIR)/dev/virtio/virtqueue.c
	@mkdir -p $(@D)
	awk '/^\tstruct vq_desc_extra \{$$/ { skip = 1; print "\tstruct vq_desc_extra vq_descx[0];"; next } \
		skip && /^\t\} vq_descx\[0\];$$/ { skip = 0; next } !skip' $< > $@

tests/net/test_virtqueue: tests/net/test_virtqueue.cpp $(VIRTQUEUE_GEN) src/compat/freebsd/device.cpp \
		src/compat/freebsd/sysctl.cpp src/compat/freebsd/libkern.cpp src/compat/freebsd/sglist.cpp \
		$(wildcard src/compat/freebsd/*.hpp $(FBSD_SHIM)/*.h $(FBSD_SHIM)/*/*.h $(FBSD_DIR)/dev/virtio/*.h)
	$(HOSTCXX) -std=gnu++17 -fpermissive -w -fno-exceptions -fno-rtti -D__FreeBSD_version=1104000 \
		-Isrc/compat/freebsd -I$(FBSD_SHIM) -I$(FBSD_DIR) -Isrc \
		-c -x c++ $(VIRTQUEUE_GEN) -include $(FBSD_SHIM)/virtqueue_cxx.h -o build/test/virtqueue_gen.o
	$(HOSTCXX) -std=gnu++17 -fpermissive -w -fno-exceptions -fno-rtti -D__FreeBSD_version=1104000 \
		-Isrc/compat/freebsd -I$(FBSD_SHIM) -I$(FBSD_DIR) -Isrc tests/net/test_virtqueue.cpp \
		build/test/virtqueue_gen.o src/compat/freebsd/device.cpp src/compat/freebsd/sysctl.cpp \
		src/compat/freebsd/libkern.cpp src/compat/freebsd/sglist.cpp -o $@

tests/net/test_p256: tests/net/test_p256.cpp src/net/p256.cpp src/net/p256.hpp
	$(HOSTCXX) -std=gnu++17 -Wall -Wextra -Werror -g \
		-Isrc tests/net/test_p256.cpp src/net/p256.cpp -o $@

tests/net/test_p256_reduce: tests/net/test_p256_reduce.cpp src/net/p256.cpp src/net/p256.hpp
	$(HOSTCXX) -std=gnu++17 -Wall -Wextra -Werror -g \
		-Isrc tests/net/test_p256_reduce.cpp -o $@

# AES-128-GCM (src/net/aesgcm.cpp) against FIPS-197 and NIST SP 800-38D vectors.
tests/net/test_aesgcm: tests/net/test_aesgcm.cpp src/net/aesgcm.cpp src/net/aesgcm.hpp
	$(HOSTCXX) -std=gnu++17 -Wall -Wextra -Werror -g -O2 \
		-Isrc tests/net/test_aesgcm.cpp src/net/aesgcm.cpp -o $@

# QCA6174 driver host pieces (PCI decode, firmware parse, CE/HTC/WMI).
tests/net/test_qca6174: tests/net/test_qca6174.cpp src/drivers/qca6174.cpp src/drivers/qca6174.hpp
	$(HOSTCXX) -std=gnu++17 -Wall -Wextra -g -Isrc \
		tests/net/test_qca6174.cpp src/drivers/qca6174.cpp -o $@

# 802.11 frame layer + WiFi control layer (CCMP/PMK, scan cache, bridge).
tests/net/test_wifi80211: tests/net/test_wifi80211.cpp src/net/wifi80211.cpp \
		src/net/wifi80211.hpp src/net/wifi.cpp src/net/wifi.hpp src/net/aesgcm.cpp \
		src/net/aesgcm.hpp src/drivers/qca6174.cpp src/drivers/qca6174.hpp src/net/nic.hpp
	$(HOSTCXX) -std=gnu++17 -Wall -Wextra -g -Isrc \
		tests/net/test_wifi80211.cpp src/net/wifi80211.cpp src/net/aesgcm.cpp \
		src/net/wifi.cpp src/drivers/qca6174.cpp -o $@

# Header-only host unit tests.
UNIT_TESTS = tests/calculator/test_calculator tests/mouse/test_mouse_packet tests/fs/test_file_io \
             tests/fs/test_fs_shell

$(UNIT_TESTS): %: %.cpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Isrc $< -o $@

tests/fs/test_fs_shell: src/fs/fs_shell.cpp src/fs/fs_shell.hpp

test-unit: $(UNIT_TESTS)
	@for t in $(UNIT_TESTS); do ./$$t || exit 1; done

test: test-posix test-elf test-auth test-vfs test-fatfs test-memory test-partition test-ext4 test-net test-kpy test-esh test-tools test-unit test-app-repos test-sft-shell

# App repository configuration (src/app_repos.cpp): defaults, parsing, the
# refused unrelated repo, and the distro-copyable config template.
tests/test_app_repos: tests/test_app_repos.cpp src/app_repos.cpp src/app_repos.hpp src/fs/fs.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -g -Isrc tests/test_app_repos.cpp src/app_repos.cpp -o $@

test-app-repos: tests/test_app_repos
	./tests/test_app_repos

tests/test_sft_shell: tests/test_sft_shell.cpp src/tools/sft_shell.cpp src/tools/sft_shell.hpp
	$(HOSTCXX) -DSFT_SHELL_TESTING -std=c++17 -Wall -Wextra -g -Isrc tests/test_sft_shell.cpp src/tools/sft_shell.cpp -o $@

test-sft-shell: tests/test_sft_shell
	./tests/test_sft_shell

# kpy (src/tools/kpy.cpp, the `py` command): the interpreter is built unmodified
# against host stand-ins for FS/Memory/Terminal, then every tests/py/cases/*.py
# script is run and its output compared with the matching .out file.
tests/py/test_kpy: tests/py/test_kpy.cpp src/tools/kpy.cpp src/tools/kpy.hpp src/tools/kguard.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Werror -g \
		-Isrc tests/py/test_kpy.cpp src/tools/kpy.cpp -o $@

test-kpy: tests/py/test_kpy
	./tests/py/test_kpy tests/py/cases

# .esh script interpreter (src/tools/esh.cpp): linked unmodified against host
# stand-ins for FS/Memory, and every tests/esh/cases/*.esh is run and its
# output compared with the matching .out file.
tests/esh/test_esh: tests/esh/test_esh.cpp src/tools/esh.cpp src/tools/esh.hpp
	$(HOSTCXX) -std=c++17 -Wall -Wextra -g -Isrc tests/esh/test_esh.cpp src/tools/esh.cpp -o $@

test-esh: tests/esh/test_esh
	./tests/esh/test_esh tests/esh/cases

# In-kernel ld (src/tools/kld.cpp) and make (src/tools/kmake.cpp) built on the
# host against tests/tools/test_kld_host.cpp. The prebuilt host binaries that
# used to be committed under build/test-tools/ (zk = make, test_kld = ld) are
# now built from these sources. GNU license texts: LICENSES/gnu/.
HOST_TOOLS = build/test-tools/zk build/test-tools/test_kld

build/test-tools/zk build/test-tools/test_kld: tests/tools/test_kld_host.cpp \
		src/tools/kld.cpp src/tools/kld.hpp src/tools/kmake.cpp src/tools/kmake.hpp \
		src/types.hpp
	@mkdir -p $(@D)
	$(HOSTCXX) -std=c++17 -Wall -Wextra -Wno-unused-function -g -Isrc \
		tests/tools/test_kld_host.cpp src/tools/kld.cpp src/tools/kmake.cpp -o $@

host-tools: $(HOST_TOOLS)

# Assemble the samples/ objects with nasm, link them through the host build of
# the in-kernel linker, and check that a valid ELF64 ET_EXEC came out.
SAMPLES_OUT = build/test-tools/samples

test-tools: $(HOST_TOOLS)
	@mkdir -p $(SAMPLES_OUT)
	$(AS) -f elf64 samples/prog.asm -o $(SAMPLES_OUT)/prog.o
	$(AS) -f elf64 samples/util.asm -o $(SAMPLES_OUT)/util.o
	cd $(SAMPLES_OUT) && $(CURDIR)/build/test-tools/test_kld prog prog.o util.o; \
		rc=$$?; [ $$rc -eq 0 ] || [ $$rc -gt 128 ] || exit $$rc
	@python3 -c "import sys; d=open('$(SAMPLES_OUT)/linked_prog','rb').read(); \
		sys.exit(0 if d[:4]==b'\\x7fELF' and d[4]==2 and d[16:18]==b'\\x02\\x00' else 1)"
	@echo "test-tools: host ld/make build and link OK"

test-net: tests/net/test_ipv4_addr tests/net/test_e1000_core tests/net/test_mbuf tests/net/test_dma tests/net/test_ifnet tests/net/test_device tests/net/test_virtqueue tests/net/test_p256 tests/net/test_p256_reduce tests/net/test_aesgcm tests/net/test_qca6174 tests/net/test_wifi80211
	./tests/net/test_ipv4_addr
	./tests/net/test_p256
	./tests/net/test_p256_reduce
	./tests/net/test_aesgcm
	./tests/net/test_qca6174
	./tests/net/test_wifi80211
	./tests/net/test_e1000_core
	./tests/net/test_mbuf
	./tests/net/test_dma
	./tests/net/test_ifnet
	./tests/net/test_device
	./tests/net/test_virtqueue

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

# Attestation blob for the Bastion volume gate (docs/sys/bastion.md).
# Writes build-machine-derived constants next to the ISO; the kernel image
# encodes the matching half at link time.
attest:
	python3 tools/attest.py

.PHONY: all clean run run-server no-gui test test-posix test-elf test-auth test-vfs test-fatfs test-memory test-ext4 test-net test-kpy test-esh test-tools test-unit selftest run-selftest user-programs attest mkfs-ext4-image host-tools
