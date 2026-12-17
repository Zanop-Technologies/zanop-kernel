// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- filesystem commands of the ECMXS shell (COMMANDLIST.md, "Disk &
// filesystem"), shared by the in-kernel shell (src/shell/shell.cpp) and the
// Zanop Desktop OS legacy shell, the same way auth_shell is.
//
//   makefs --type <disk>        format the disk's ext4 volume (LBA 2048 on)
//   makefs --type ext4 <disk>   the same, naming the type (ext4 is the only one)
//   makefs -r <disk>            the same
//
// <disk> is "ataN" (as `zdisk list` prints it) or just "N".
#pragma once

namespace fs_shell {

struct Result {
	bool handled;   // the line was a filesystem command (successful or not)
};

// `emit` writes text as is: every line it is given ends in its own "\n".
Result run(const char* line, void (*emit)(const char*));

// Parses the arguments of `makefs` (the text after the command word). On
// success stores the ATA disk index and returns nullptr; otherwise returns the
// message to show. No side effects, so it is unit-testable on the host.
const char* parse_makefs(const char* args, unsigned long& disk);

} // namespace fs_shell
