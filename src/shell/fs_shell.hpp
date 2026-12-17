// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- the filesystem commands of the ECMXS shell (COMMANDLIST.md,
// "File Management"), shared by every shell that ships: the kernel's own
// src/shell/shell.cpp and zanop-desktop-os's shell/src/legacy_shell.cpp.
//
//   fsinfo          root filesystem type, device, LBA, size, blocks, inodes,
//                   and the reason an ext4 volume did not mount, if one did not
//   mount <disk>    mount the ext4 volume of a disk (ata0, ata1, ...) at "/"
//   fcheck <disk>   read-only consistency check of a disk's ext4 volume
//
// Like auth_shell, output goes through the caller's line sink.
#pragma once

#include "../types.hpp"

namespace fs_shell {

using Emit = void (*)(const char* line);

struct Result {
	bool handled;        // the line was one of these commands
	bool root_changed;   // "/" is a different volume now: reset the working directory
};

// Runs `line` when it is one of the commands above.
Result run(const char* line, Emit emit);

// One line for the shell's start-up banner when something about the root
// filesystem needs the user's attention (an ext4 volume that did not mount);
// prints nothing otherwise.
void startup_notice(Emit emit);

// "ata0" / "0" -> 0. False for anything else.
bool parse_disk(const char* text, size_t& disk);

} // namespace fs_shell
