// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- filesystem commands of the ECMXS shell. See fs_shell.hpp.
#include "fs_shell.hpp"

#ifndef FS_SHELL_TESTING
#include "fs.hpp"
#endif

namespace fs_shell {

namespace {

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

// "ataN" or "N" -> N. False for anything else.
bool parse_disk(const char* text, unsigned long length, unsigned long& disk) {
	unsigned long i = 0;
	if (length > 3 && text[0] == 'a' && text[1] == 't' && text[2] == 'a') i = 3;
	if (i == length) return false;
	unsigned long value = 0;
	for (; i < length; ++i) {
		if (text[i] < '0' || text[i] > '9') return false;
		value = value * 10 + static_cast<unsigned long>(text[i] - '0');
		if (value > 255) return false;
	}
	disk = value;
	return true;
}

#ifndef FS_SHELL_TESTING
void number(void (*emit)(const char*), unsigned long value) {
	char digits[24];
	unsigned long n = 0;
	do { digits[n++] = static_cast<char>('0' + value % 10); value /= 10; } while (value != 0);
	char text[24];
	unsigned long k = 0;
	while (n != 0) text[k++] = digits[--n];
	text[k] = '\0';
	emit(text);
}

void makefs(const char* args, void (*emit)(const char*)) {
	unsigned long disk = 0;
	const char* error = parse_makefs(args, disk);
	if (error != nullptr) { emit(error); emit("\n"); return; }
	emit("makefs: writing a new ext4 volume to ata"); number(emit, disk); emit(" (everything on it is erased)...\n");
	if (!FS::format_ext4(disk)) {
		emit("makefs: failed: "); emit(FS::last_format_error()); emit("\n");
		return;
	}
	emit("makefs: done. ata"); number(emit, disk);
	if (FS::format_ext4_mounted_root()) emit(" is mounted as the root (ext4).\n");
	else emit(" is ready; mount it to use it.\n");
}
#endif

} // namespace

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
	if (!parse_disk(rest, length, disk)) return "makefs: unknown disk (use ata0, ata1, ...; see zdisk list)";
	return nullptr;
}

Result run(const char* line, void (*emit)(const char*)) {
	const char* text = skip_spaces(line);
	if (word_is(text, "makefs")) {
#ifndef FS_SHELL_TESTING
		makefs(text + 6, emit);
#else
		(void)emit;
#endif
		return {true};
	}
	return {false};
}

} // namespace fs_shell
