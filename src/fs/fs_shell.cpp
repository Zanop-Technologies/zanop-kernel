// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- filesystem commands of the ECMXS shell. See fs_shell.hpp.
//
// Built with FS_SHELL_TESTING (tests/fs/test_fs_shell.cpp) only the argument
// parsers are compiled: the commands themselves need the kernel (FS::).
#include "fs_shell.hpp"

#ifndef FS_SHELL_TESTING
#include "../types.hpp"
#include "fs.hpp"
#include "ext4_check.hpp"
#include "vfs.hpp"
#include "../drivers/ata.hpp"
#include "../drivers/sdhci.hpp"
#include "blockdev.hpp"
#endif

namespace fs_shell {

namespace {

constexpr unsigned long SD_DISK_BASE = 0x10000ul;

const char* const MAKEFS_USAGE = "usage: makefs --type <disk> | makefs -r <disk>   (disk: ata0, ata1, ...)";

const char* skip_spaces(const char* text) {
	while (*text == ' ') ++text;
	return text;
}

// True when `text` starts with the word `word` (followed by a space or the end).
bool word_is(const char* text, const char* word) {
	unsigned long i = 0;
	while (word[i] != '\0') {
		if (text[i] != word[i]) return false;
		++i;
	}
	return text[i] == ' ' || text[i] == '\0';
}

unsigned long word_length(const char* text) {
	unsigned long n = 0;
	while (text[n] != '\0' && text[n] != ' ') ++n;
	return n;
}

// "ataN" or "N" -> ATA index; "sdN" -> SD_DEVICE_BASE + card index.
bool parse_disk_word(const char* text, unsigned long length, unsigned long& disk) {
	unsigned long i = 0;
	if (length > 3 && text[0] == 'a' && text[1] == 't' && text[2] == 'a') i = 3;
	if (i == length) return false;
	unsigned long value = 0;
	for (; i < length; ++i) {
		if (text[i] < '0' || text[i] > '9') return false;
		const unsigned long digit = static_cast<unsigned long>(text[i] - '0');
		if (value > (255 - digit) / 10) return false;
		value = value * 10 + digit;
	}
	disk = value;
	return true;
}

// The trailing-space-free length of an argument.
unsigned long arg_length(const char* text) {
	unsigned long n = 0;
	while (text[n] != '\0') ++n;
	while (n != 0 && text[n - 1] == ' ') --n;
	return n;
}

} // namespace

bool parse_disk(const char* text, unsigned long& disk) {
	if (text == nullptr) return false;
	const unsigned long end = arg_length(text);
	unsigned long i = 0;
	unsigned long base = 0;
	if (end >= 3 && text[0] == 'a' && text[1] == 't' && text[2] == 'a') {
		i = 3;
	} else if (end >= 2 && text[0] == 's' && text[1] == 'd') {
		i = 2;
		base = SD_DISK_BASE;
	}
	if (i >= end) return false;
	unsigned long value = 0;
	for (; i < end; ++i) {
		if (text[i] < '0' || text[i] > '9') return false;
		const unsigned long digit = static_cast<unsigned long>(text[i] - '0');
		if (value > (64 - digit) / 10) return false;
		value = value * 10 + digit;
	}
	disk = base + value;
	return true;
}

const char* parse_makefs(const char* args, unsigned long& disk) {
	const char* rest = skip_spaces(args);
	if (word_is(rest, "-r")) {
		rest = skip_spaces(rest + 2);
	} else if (word_is(rest, "--type")) {
		rest = skip_spaces(rest + 6);
		// An optional type name: only ext4 can be made.
		if (word_is(rest, "ext4")) rest = skip_spaces(rest + 4);
		else if (word_is(rest, "ext2") || word_is(rest, "ext3") || word_is(rest, "fat") ||
		         word_is(rest, "fat16") || word_is(rest, "vfat"))
			return "makefs: only ext4 is supported";
	} else {
		return MAKEFS_USAGE;
	}
	const unsigned long length = word_length(rest);
	if (length == 0) return MAKEFS_USAGE;
	if (*skip_spaces(rest + length) != '\0') return MAKEFS_USAGE;   // trailing words
	if (!parse_disk_word(rest, length, disk)) return "makefs: unknown disk (use ata0, ata1, ...; see zdisk list)";
	return nullptr;
}

#ifndef FS_SHELL_TESTING
namespace {


constexpr uint64_t MIB = 1024ull * 1024ull;

struct Line {
	char text[200];
	size_t length = 0;

	Line() { text[0] = '\0'; }
	Line& add(const char* s) {
		while (*s != '\0' && length + 1 < sizeof(text)) text[length++] = *s++;
		text[length] = '\0';
		return *this;
	}
	Line& num(uint64_t value) {
		char digits[24];
		size_t n = 0;
		do { digits[n++] = static_cast<char>('0' + value % 10); value /= 10; } while (value != 0);
		while (n != 0 && length + 1 < sizeof(text)) text[length++] = digits[--n];
		text[length] = '\0';
		return *this;
	}
	Line& num_signed(int value) {
		if (value < 0) { add("-"); return num(static_cast<uint64_t>(-static_cast<long long>(value))); }
		return num(static_cast<uint64_t>(value));
	}
	// Whole MiB, or KiB below 1 MiB.
	Line& size(uint64_t bytes) {
		if (bytes >= MIB) return num(bytes / MIB).add(" MiB");
		return num(bytes / 1024).add(" KiB");
	}
};

// True when `line` is `word` alone or `word` followed by a space; `rest`
// then points at the argument (spaces skipped).
bool command(const char* line, const char* word, const char*& rest) {
	size_t i = 0;
	while (word[i] != '\0') {
		if (line[i] != word[i]) return false;
		++i;
	}
	if (line[i] != '\0' && line[i] != ' ') return false;
	while (line[i] == ' ') ++i;
	rest = line + i;
	return true;
}


// "ext4 volume on ata0e (LBA 2048) failed to mount: <error> (lwext4 code N, <stage>)"
Line failure_line(const FS::Ext4MountFailure& failure) {
	Line line;
	line.add("ext4 volume on ").add(failure.device).add(" (LBA ").num(failure.start_lba)
	    .add(") failed to mount: ").add(failure.error).add(" (");
	if (failure.code != 0) line.add("lwext4 code ").num_signed(failure.code).add(", ");
	line.add(failure.stage).add(")");
	return line;
}

void fsinfo(Emit emit) {
	FS::RootStatus root;
	if (!FS::root_status(root)) {
		emit("root:    nothing is mounted");
	} else {
		Line line;
		line.add("root:    ").add(FS::root_type_name(root.type)).add(" on ").add(root.device);
		if (root.read_only) line.add(" (read-only)");
		emit(line.text);

		Line where;
		where.add("device:  ");
		if (root.type == FS::RootType::RamDisk) where.add("RAM disk");
		else if (root.disk >= FS::BlockDevices::SD_DEVICE_BASE) {
			where.add("sd").num(root.disk - FS::BlockDevices::SD_DEVICE_BASE);
		} else {
			where.add("ata").num(root.disk);
		}
		where.add(", volume starts at LBA ").num(root.start_lba).add(", ")
		     .num(root.sector_count).add(" sectors of ").num(root.sector_size).add(" bytes");
		emit(where.text);

		FS::VolumeUsage usage;
		if (FS::root_usage(usage)) {
			Line space;
			space.add("space:   ").size(usage.total_bytes).add(" total, ").size(usage.free_bytes).add(" free");
			emit(space.text);
			if (usage.has_blocks) {
				Line blocks;
				blocks.add("blocks:  ").num(usage.blocks_total).add(" of ").num(usage.block_size)
				      .add(" bytes, ").num(usage.blocks_free).add(" free (")
				      .num(usage.groups).add(" groups)");
				emit(blocks.text);
				Line inodes;
				inodes.add("inodes:  ").num(usage.inodes_total).add(", ").num(usage.inodes_free).add(" free");
				emit(inodes.text);
				Line extra;
				extra.add("journal: ").add(usage.journal ? "yes" : "no");
				if (usage.label[0] != '\0') extra.add("   label: ").add(usage.label);
				emit(extra.text);
			} else {
				emit("inodes:  none (FAT has no inode table)");
			}
		}
	}
	const FS::Ext4MountFailure& failure = FS::ext4_mount_failure();
	if (failure.present) {
		Line line;
		line.add("warning: ").add(failure_line(failure).text);
		emit(line.text);
	}
}

bool disk_argument(const char* name, const char* rest, unsigned long& disk, Emit emit) {
	if (rest[0] == '\0') {
		Line line;
		line.add("usage: ").add(name).add(" <disk>   (disks: ");
		const size_t ata_count = Drivers::ATA::device_count();
		const size_t sd_count = Drivers::SDHCI::device_count();
		if (ata_count == 0 && sd_count == 0) line.add("none found");
		for (size_t i = 0; i < ata_count; ++i) line.add(i == 0 ? "ata" : ", ata").num(i);
		for (size_t i = 0; i < sd_count; ++i) line.add(ata_count == 0 && i == 0 ? "sd" : ", sd").num(i);
		line.add(")");
		emit(line.text);
		return false;
	}
	if (!parse_disk(rest, disk)) {
		Line line;
		line.add(name).add(": '").add(rest).add("' is not a disk (try ata0 or sd0)");
		emit(line.text);
		return false;
	}
	const bool sd_disk = disk >= FS::BlockDevices::SD_DEVICE_BASE;
	const size_t disk_index = sd_disk ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk;
	const size_t count = sd_disk ? Drivers::SDHCI::device_count() : Drivers::ATA::device_count();
	if (disk_index >= count) {
		Line line;
		line.add(name).add(": there is no disk ").add(sd_disk ? "sd" : "ata").num(disk_index);
		emit(line.text);
		return false;
	}
	return true;
}

bool mount(const char* rest, Emit emit) {
	unsigned long disk = 0;
	if (!disk_argument("mount", rest, disk, emit)) return false;
	Line line;
	line.add("mount: ");
	switch (FS::mount_ext4(disk)) {
		case FS::MountResult::Ok: {
			FS::RootStatus root;
			const bool sd_disk = disk >= FS::BlockDevices::SD_DEVICE_BASE;
			line.add("ext4 volume of ").add(sd_disk ? "sd" : "ata")
			    .num(sd_disk ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk)
			    .add(" is now the root");
			if (FS::root_status(root)) line.add(" (").add(root.device).add(", LBA ").num(root.start_lba).add(")");
			emit(line.text);
			return true;
		}
		case FS::MountResult::AlreadyMounted:
			line.add("the ext4 volume of ")
			    .add(disk >= FS::BlockDevices::SD_DEVICE_BASE ? "sd" : "ata")
			    .num(disk >= FS::BlockDevices::SD_DEVICE_BASE
			         ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk)
			    .add(" is already the root");
			break;
		case FS::MountResult::NoDisk:
			line.add("there is no disk ")
			    .add(disk >= FS::BlockDevices::SD_DEVICE_BASE ? "sd" : "ata")
			    .num(disk >= FS::BlockDevices::SD_DEVICE_BASE
			         ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk);
			break;
		case FS::MountResult::NoExt4:
			line.add(disk >= FS::BlockDevices::SD_DEVICE_BASE ? "sd" : "ata")
			    .num(disk >= FS::BlockDevices::SD_DEVICE_BASE
			         ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk)
			    .add(" has no ext4 volume (no ext4 partition, nor one at LBA 2048)");
			break;
		case FS::MountResult::HoldsFat:
			line.add(disk >= FS::BlockDevices::SD_DEVICE_BASE ? "sd" : "ata")
			    .num(disk >= FS::BlockDevices::SD_DEVICE_BASE
			         ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk)
			    .add(" holds a FAT volume; not mounting ext4 over it");
			break;
		case FS::MountResult::Failed: {
			// The previous root is mounted again, unless that failed as well.
			FS::RootStatus root;
			const bool have_root = FS::root_status(root);
			line.add(failure_line(FS::ext4_mount_failure()).text)
			    .add(have_root ? "; the previous root is still mounted" : "; nothing is mounted at / now");
			emit(line.text);
			return !have_root;
		}
		case FS::MountResult::NotBuilt:
			line.add("this kernel was built without ext4 (EXT4=0)");
			break;
	}
	emit(line.text);
	return false;
}

Emit g_check_emit = nullptr;
void check_finding(const char* finding) {
	Line line;
	line.add("  ").add(finding);
	g_check_emit(line.text);
}

void fcheck(const char* rest, Emit emit) {
	unsigned long disk = 0;
	if (!disk_argument("fcheck", rest, disk, emit)) return;
	bool mounted = false;
	const int device = FS::ext4_device(disk, mounted);
	if (device < 0) {
		Line line;
		line.add("fcheck: ").add(disk >= FS::BlockDevices::SD_DEVICE_BASE ? "sd" : "ata")
		    .num(disk >= FS::BlockDevices::SD_DEVICE_BASE
		         ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk)
		    .add(" has no partition or LBA-2048 window that could hold an ext4 volume");
		emit(line.text);
		return;
	}
	Line head;
	const VFS::BlockDevice* volume = VFS::block_device(device);
	head.add("fcheck: ").add(disk >= FS::BlockDevices::SD_DEVICE_BASE ? "sd" : "ata")
	    .num(disk >= FS::BlockDevices::SD_DEVICE_BASE
	         ? disk - FS::BlockDevices::SD_DEVICE_BASE : disk)
	    .add(" ext4 volume on ").add(volume != nullptr ? volume->name : "?")
	    .add(" at LBA ").num(volume != nullptr ? volume->start_lba : 0)
	    .add(" (read-only check, nothing is repaired)");
	if (mounted) head.add("; mounted, so the superblock counters are not compared");
	emit(head.text);

	g_check_emit = emit;
	const FS::Ext4Check::Report report = FS::Ext4Check::check(device, check_finding, mounted);
	g_check_emit = nullptr;

	Line summary;
	summary.add("fcheck: ");
	if (!report.superblock_found) {
		summary.add("no ext4 volume found");
	} else if (report.errors == 0 && report.warnings == 0) {
		summary.add("clean: ").num(report.groups_checked).add(" groups, ").num(report.block_size)
		       .add("-byte blocks, checksums ").add(report.checksum);
	} else {
		summary.num(report.errors).add(report.errors == 1 ? " error, " : " errors, ")
		       .num(report.warnings).add(report.warnings == 1 ? " warning" : " warnings")
		       .add(" (").num(report.groups_checked).add(" of ").num(report.groups).add(" groups checked)");
	}
	emit(summary.text);
}


void makefs(const char* args, Emit emit) {
	unsigned long disk = 0;
	const char* error = parse_makefs(args, disk);
	if (error != nullptr) { emit(error); return; }
	Line start;
	start.add("makefs: writing a new ext4 volume to ata").num(disk).add(" (everything on it is erased)...");
	emit(start.text);
	if (!FS::format_ext4(disk)) {
		Line line;
		line.add("makefs: failed: ").add(FS::last_format_error());
		emit(line.text);
		return;
	}
	Line done;
	done.add("makefs: done. ata").num(disk);
	done.add(FS::format_ext4_mounted_root() ? " is mounted as the root (ext4)." : " is ready; mount it to use it.");
	emit(done.text);
}

} // namespace

Result run(const char* line, Emit emit) {
	Result result = {false, false};
	if (line == nullptr || emit == nullptr) return result;
	while (*line == ' ') ++line;
	const char* rest = nullptr;
	if (command(line, "fsinfo", rest)) {
		result.handled = true;
		fsinfo(emit);
	} else if (command(line, "mount", rest)) {
		result.handled = true;
		result.root_changed = mount(rest, emit);
	} else if (command(line, "fcheck", rest)) {
		result.handled = true;
		fcheck(rest, emit);
	} else if (command(line, "makefs", rest)) {
		result.handled = true;
		makefs(rest, emit);
		result.root_changed = FS::format_ext4_mounted_root();
	}
	return result;
}

void startup_notice(Emit emit) {
	if (emit == nullptr) return;
	const FS::Ext4MountFailure& failure = FS::ext4_mount_failure();
	if (!failure.present) return;
	// One line: "fs: ext4 on ata0e did not mount (i/o error, lwext4 code 5,
	// journal recovery); using the RAM disk. Type fsinfo."
	Line line;
	line.add("fs: ext4 on ").add(failure.device).add(" did not mount (").add(failure.error);
	if (failure.code != 0) line.add(", lwext4 code ").num_signed(failure.code);
	line.add(", ").add(failure.stage).add("); using ");
	FS::RootStatus root;
	if (!FS::root_status(root)) line.add("no root");
	else if (root.type == FS::RootType::RamDisk) line.add("the RAM disk");
	else line.add(FS::root_type_name(root.type)).add(" on ").add(root.device);
	line.add(". Type fsinfo.");
	emit(line.text);
}

#else
// Host build: only recognises the command words (see the file comment).
Result run(const char* line, Emit emit) {
	(void)emit;
	const char* text = skip_spaces(line);
	const bool ours = word_is(text, "makefs") || word_is(text, "fsinfo") || word_is(text, "mount") ||
	                  word_is(text, "fcheck");
	return {ours, false};
}
#endif

} // namespace fs_shell
