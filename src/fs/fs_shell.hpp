// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- the filesystem commands of the ECMXS shell (COMMANDLIST.md,
// "File Management"), shared by every shell that ships: the kernel's own
// src/shell/shell.cpp and zanop-desktop-os's shell/src/legacy_shell.cpp, the
// same way auth_shell is.
//
//   fsinfo                      root filesystem type, device, LBA, size, blocks,
//                               inodes, and the reason an ext4 volume did not
//                               mount, if one did not
//   mount <disk>                mount the ext4 volume of a disk at "/"
//   fcheck <disk>               read-only consistency check of a disk's ext4 volume
//   makefs --type <disk>        format the disk as ext4 (LBA 2048 on)
//   makefs --type ext4 <disk>   the same, naming the type (ext4 is the only one)
//   makefs -r <disk>            the same
//
// <disk> is "ataN" (as `zdisk list` prints it) or just "N". Output goes
// through the caller's line sink, one call per line, without a newline.
#pragma once

namespace fs_shell {

using Emit = void (*)(const char* line);

struct Result {
	bool handled;        // the line was one of these commands (successful or not)
	bool root_changed;   // "/" is a different volume now: reset the working directory
};

// Runs `line` when it is one of the commands above.
Result run(const char* line, Emit emit);

// One line for the shell's start-up banner when something about the root
// filesystem needs the user's attention (an ext4 volume that did not mount);
// prints nothing otherwise.
void startup_notice(Emit emit);

// "ata0" / "0" -> 0 (trailing spaces allowed). False for anything else.
bool parse_disk(const char* text, unsigned long& disk);

// Parses the arguments of `makefs` (the text after the command word). On
// success stores the ATA disk index and returns nullptr; otherwise returns the
// message to show. No side effects, so it is unit-testable on the host.
const char* parse_makefs(const char* args, unsigned long& disk);

} // namespace fs_shell
