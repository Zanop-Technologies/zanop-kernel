// SPDX-License-Identifier: AGPL-3.0-or-later
// Host tests for the argument parsing of the ECMXS filesystem commands
// (src/fs/fs_shell.cpp). The commands themselves need the kernel (FS::), so
// the source is built with FS_SHELL_TESTING, which leaves only the parsers.
#define FS_SHELL_TESTING 1
#include "../../src/fs/fs_shell.cpp"

#include <cstdio>
#include <cstring>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", what);
    }
}

void accepts(const char* args, unsigned long want) {
    unsigned long disk = 999;
    const char* error = fs_shell::parse_makefs(args, disk);
    check(error == nullptr && disk == want, args);
}

void rejects(const char* args, const char* want_prefix) {
    unsigned long disk = 999;
    const char* error = fs_shell::parse_makefs(args, disk);
    check(error != nullptr && std::strncmp(error, want_prefix, std::strlen(want_prefix)) == 0, args);
}

void noop(const char*) {}

} // namespace

int main() {
    accepts(" --type ata0", 0);
    accepts(" --type ext4 ata1", 1);
    accepts(" -r ata0", 0);
    accepts(" -r 2", 2);
    accepts("   -r    ata3   ", 3);
    accepts(" --type 0", 0);

    rejects("", "usage:");
    rejects(" ata0", "usage:");                    // the flag is required
    rejects(" --type", "usage:");
    rejects(" -r", "usage:");
    rejects(" --type ext4", "usage:");
    rejects(" -r ata0 extra", "usage:");
    rejects(" --typo ata0", "usage:");
    rejects(" --type fat ata0", "makefs: only ext4");
    rejects(" --type ext2 ata0", "makefs: only ext4");
    rejects(" -r sda", "makefs: unknown disk");
    rejects(" -r ata", "makefs: unknown disk");
    rejects(" -r ata1x", "makefs: unknown disk");
    rejects(" -r 999", "makefs: unknown disk");

    check(fs_shell::run("makefs -r ata0", noop).handled, "run handles makefs");
    check(fs_shell::run("  makefs", noop).handled, "run handles bare makefs");
    check(!fs_shell::run("makefsx -r ata0", noop).handled, "run ignores makefsx");
    check(!fs_shell::run("con /", noop).handled, "run ignores other commands");
    check(fs_shell::run("fsinfo", noop).handled, "run handles fsinfo");
    check(fs_shell::run("mount ata0", noop).handled, "run handles mount");
    check(fs_shell::run("fcheck 1", noop).handled, "run handles fcheck");
    check(!fs_shell::run("mountx", noop).handled, "run ignores mountx");

    // The <disk> argument of mount and fcheck.
    unsigned long disk = 999;
    check(fs_shell::parse_disk("ata0", disk) && disk == 0, "parse_disk ata0");
    check(fs_shell::parse_disk("sd0", disk) && disk == 0x10000, "parse_disk sd0");
    check(fs_shell::parse_disk("sd3", disk) && disk == 0x10003, "parse_disk sd3");
    check(fs_shell::parse_disk("3 ", disk) && disk == 3, "parse_disk 3 with a trailing space");
    check(!fs_shell::parse_disk("ata", disk), "parse_disk rejects ata");
    check(!fs_shell::parse_disk("sda", disk), "parse_disk rejects sda");
    check(!fs_shell::parse_disk("sd", disk), "parse_disk rejects sd");
    check(!fs_shell::parse_disk("65", disk), "parse_disk rejects 65");
    check(!fs_shell::parse_disk(nullptr, disk), "parse_disk rejects nullptr");

    std::printf("test_fs_shell: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
