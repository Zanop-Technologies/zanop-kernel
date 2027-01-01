// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- shared package-management shell commands.
#include "sft_shell.hpp"
#include "../app_repos.hpp"

#ifndef SFT_SHELL_TESTING
#include "../fs/fs.hpp"
#endif

namespace sft_shell {
namespace {

const char* skip_spaces(const char* text) {
	while (*text == ' ' || *text == '\t') ++text;
	return text;
}

bool word_is(const char* text, const char* word) {
	unsigned i = 0;
	while (word[i] != '\0') {
		if (text[i] != word[i]) return false;
		++i;
	}
	return text[i] == '\0' || text[i] == ' ' || text[i] == '\t';
}

bool copy_word(const char*& text, char* out, unsigned capacity) {
	text = skip_spaces(text);
	unsigned n = 0;
	while (text[n] != '\0' && text[n] != ' ' && text[n] != '\t') ++n;
	if (n == 0 || n + 1 > capacity) return false;
	for (unsigned i = 0; i < n; ++i) out[i] = text[i];
	out[n] = '\0';
	text += n;
	return true;
}

bool valid_char(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
}

} // namespace

bool valid_package_name(const char* name) {
	if (name == nullptr || *name == '\0') return false;
	unsigned n = 0;
	while (name[n] != '\0') {
		if (!valid_char(name[n]) || n >= 47) return false;
		++n;
	}
	return true;
}

bool parse_check(const char* line, char* name, unsigned name_capacity) {
	if (line == nullptr) return false;
	line = skip_spaces(line);
	if (!word_is(line, "sft")) return false;
	line = skip_spaces(line + 3);
	if (!word_is(line, "check")) return false;
	line = skip_spaces(line + 5);
	if (!word_is(line, "pkg")) return false;
	line = skip_spaces(line + 3);
	if (*line == '\0') { if (name_capacity) name[0] = '\0'; return true; }
	return copy_word(line, name, name_capacity) && valid_package_name(name);
}

bool parse_install(const char* line, char* name, unsigned name_capacity) {
	if (line == nullptr) return false;
	line = skip_spaces(line);
	if (!word_is(line, "sft")) return false;
	line = skip_spaces(line + 3);
	if (!word_is(line, "install")) return false;
	line = skip_spaces(line + 7);
	if (!copy_word(line, name, name_capacity)) return false;
	line = skip_spaces(line);
	return valid_package_name(name) && (*line == '\0' || *line == ' ' || *line == '\t');
}

bool parse_remove(const char* line, bool& bulk, char* first_name,
                   unsigned name_capacity) {
	bulk = false;
	if (line == nullptr) return false;
	line = skip_spaces(line);
	if (!word_is(line, "sft")) return false;
	line = skip_spaces(line + 3);
	if (word_is(line, "-b") || word_is(line, "--bulk")) {
		bulk = true;
		line = skip_spaces(line + ((line[1] == '-') ? 6 : 2));
	}
	if (!word_is(line, "rm")) return false;
	line = skip_spaces(line + 2);
	return copy_word(line, first_name, name_capacity) &&
	       valid_package_name(first_name);
}

#ifndef SFT_SHELL_TESTING
namespace {

void marker_path(const char* name, char* out, unsigned capacity) {
	const char prefix[] = "/var/lib/sft/installed/";
	unsigned n = 0;
	for (; prefix[n] != '\0' && n + 1 < capacity; ++n) out[n] = prefix[n];
	for (unsigned i = 0; name[i] != '\0' && n + 1 < capacity; ++i) out[n++] = name[i];
	if (n + 5 < capacity) {
		out[n++] = '.'; out[n++] = 'p'; out[n++] = 'k'; out[n++] = 'g';
	}
	out[n] = '\0';
}

bool ensure_state_dirs(Emit emit) {
	if (!FS::is_directory("/var/lib")) {
		if (!FS::create_directory("/var/lib")) {
			emit("sft: cannot create /var/lib"); return false;
		}
	}
	if (!FS::is_directory("/var/lib/sft")) {
		if (!FS::create_directory("/var/lib/sft")) {
			emit("sft: cannot create package state"); return false;
		}
	}
	if (!FS::is_directory("/var/lib/sft/installed")) {
		if (!FS::create_directory("/var/lib/sft/installed")) {
			emit("sft: cannot create installed-package state"); return false;
		}
	}
	return true;
}

bool is_installed(const char* name) {
	char path[96];
	marker_path(name, path, sizeof(path));
	std::size_t size = 0;
	return FS::file_size(path, size);
}

bool package_remove(const char* name, Emit emit) {
	if (!valid_package_name(name)) {
		emit("sft: invalid package name"); return false;
	}
	if (!is_installed(name)) {
		emit("sft: package is not installed"); return false;
	}
	char path[96];
	marker_path(name, path, sizeof(path));
	if (!FS::remove_file(path)) {
		emit("sft: failed to remove package"); return false;
	}
	emit("sft: package removed");
	return true;
}

bool package_install(const char* name, Emit emit) {
	if (!valid_package_name(name)) {
		emit("sft: invalid package name"); return false;
	}
	if (!ensure_state_dirs(emit)) return false;
	const AppRepos::Config& repos = AppRepos::config();
	const char* repo = nullptr;
	for (int i = 0; i < repos.count; ++i) {
		if (repos.repos[i].enabled) { repo = repos.repos[i].url; break; }
	}
	if (repo == nullptr) {
		emit("sft: no enabled app repository"); return false;
	}
	char path[96];
	marker_path(name, path, sizeof(path));
	if (is_installed(name)) {
		emit("sft: package is already installed"); return false;
	}
	if (!FS::create_file(path, repo)) {
		emit("sft: failed to record package install"); return false;
	}
	emit("sft: package installed");
	return true;
}

} // namespace

Result run(const char* line, Emit emit) {
	if (line == nullptr || emit == nullptr) return {false, 0};
	const char* text = skip_spaces(line);
	if (!word_is(text, "sft")) return {false, 0};

	char name[48];
	bool bulk = false;
	if (parse_remove(text, bulk, name, sizeof(name))) {
		(void)bulk;
		bool ok = package_remove(name, emit);
		if (bulk) {
			const char* p = text;
			while (*p && *p != ' ') ++p;
			while (*p == ' ') ++p;
			while (word_is(p, "-b") || word_is(p, "--bulk")) {
				p = skip_spaces(p + (p[1] == '-' ? 6 : 2));
			}
			if (word_is(p, "rm")) p = skip_spaces(p + 2);
			char extra[48];
			while (copy_word(p, extra, sizeof(extra))) {
				p = skip_spaces(p);
				if (!valid_package_name(extra)) { emit("sft: invalid package name"); continue; }
				package_remove(extra, emit);
				while (*p && *p != ' ' && *p != '\t') ++p;
				p = skip_spaces(p);
			}
		}
		return {true, ok ? 0 : 1};
	}
	if (parse_install(text, name, sizeof(name))) {
		bool ok = package_install(name, emit);
		return {true, ok ? 0 : 1};
	}
	if (parse_check(text, name, sizeof(name))) {
		if (name[0] == '\0') {
			const AppRepos::Config& repos = AppRepos::config();
			for (int i = 0; i < repos.count; ++i) {
				if (!repos.repos[i].enabled) continue;
				emit(repos.repos[i].url);
			}
			if (repos.count == 0) emit("sft: no app repositories configured");
		} else if (is_installed(name)) {
			emit("sft: package is installed");
		} else {
			emit("sft: package is not installed");
		}
		return {true, 0};
	}
	emit("usage: sft install <package> | sft rm <package> | sft -b rm <package> ... | sft check pkg [package]");
	return {true, 1};
}
#else
Result run(const char* line, Emit emit) {
	(void)emit;
	if (line == nullptr) return {false, 0};
	return word_is(skip_spaces(line), "sft") ? Result{true, 0} : Result{false, 0};
}
#endif

} // namespace sft_shell
