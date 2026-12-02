#include "auth_storage.hpp"
#include "../fs/fs.hpp"
#include "auth.hpp"
#include "auth_entropy.hpp"
#include "auth_password.hpp"
#include "users_manager.hpp"

namespace {

	constexpr char ACCOUNTS_DIRECTORY[] = "/system/accounts";
	constexpr size_t ACCOUNTS_PATH_CAPACITY = 96;
	constexpr size_t ACCOUNTS_FILE_CAPACITY = 256;

	bool ensure_accounts_directory() {
		if (!FS::is_directory(ACCOUNTS_DIRECTORY)) {
			if (!FS::create_directory(ACCOUNTS_DIRECTORY))
				return false;
		}
		FS::chmod(ACCOUNTS_DIRECTORY, 0700);
		return true;
	}

	size_t append_text(char* buffer, size_t position, size_t capacity, const char* text) {
		const size_t length = strlen(text);
		if (position + length >= capacity)
			return capacity;
		memcpy(buffer + position, text, length);
		return position + length;
	}

	size_t append_character(char* buffer, size_t position, size_t capacity, char character) {
		if (position + 1 >= capacity)
			return capacity;
		buffer[position] = character;
		return position + 1;
	}

	size_t append_decimal(char* buffer, size_t position, size_t capacity, uint32_t value) {
		char digits[10];
		size_t count = 0;
		if (value == 0) {
			digits[count++] = '0';
		} else {
			while (value != 0) {
				digits[count++] = static_cast<char>('0' + (value % 10));
				value /= 10;
			}
		}
		if (position + count >= capacity)
			return capacity;
		for (size_t index = 0; index < count; ++index) {
			buffer[position + index] = digits[count - 1 - index];
		}
		return position + count;
	}

	bool build_path(uint16_t id, char* output, size_t capacity) {
		size_t position = append_text(output, 0, capacity, ACCOUNTS_DIRECTORY);
		position = append_character(output, position, capacity, '/');
		position = append_decimal(output, position, capacity, id);
		position = append_text(output, position, capacity, ".usr");
		if (position >= capacity)
			return false;
		output[position] = '\0';
		return true;
	}

	bool ends_with_usr(const char* name) {
		const size_t length = strnlen(name, 48);
		if (length < 4)
			return false;
		// FatFs reports short names in upper case (8.3), so match ".usr"
		// case-insensitively or no account file is ever seen at boot.
		return name[length - 4] == '.' &&
			(name[length - 3] | 0x20) == 'u' &&
			(name[length - 2] | 0x20) == 's' &&
			(name[length - 1] | 0x20) == 'r';
	}

	bool line_matches(const char* line, size_t length, const char* prefix, size_t prefixLength) {
		if (length < prefixLength)
			return false;
		for (size_t index = 0; index < prefixLength; ++index) {
			if (line[index] != prefix[index])
				return false;
		}
		return true;
	}

	bool parse_uint16(const char* text, size_t length, uint16_t& value) {
		if (length == 0)
			return false;
		uint32_t parsed = 0;
		for (size_t index = 0; index < length; ++index) {
			if (text[index] < '0' || text[index] > '9')
				return false;
			parsed = parsed * 10 + static_cast<uint32_t>(text[index] - '0');
			if (parsed > 0xFFFFu)
				return false;
		}
		value = static_cast<uint16_t>(parsed);
		return true;
	}

	bool parse_record(const char* text, size_t length, users::StorageRecord& record) {
		users::StorageRecord parsed{};
		bool haveId = false;
		bool haveName = false;
		bool haveHash = false;
		bool haveRole = false;
		size_t position = 0;
		while (position < length) {
			size_t end = position;
			while (end < length && text[end] != '\n')
				++end;
			const size_t lineLength = end - position;
			const char* line = text + position;
			if (lineLength != 0) {
				if (line_matches(line, lineLength, "id=", 3)) {
					if (!parse_uint16(line + 3, lineLength - 3, parsed.id))
						return false;
					haveId = true;
				} else if (line_matches(line, lineLength, "name=", 5)) {
					const size_t nameLength = lineLength - 5;
					if (nameLength == 0 || nameLength >= users::USER_NAME_CAPACITY)
						return false;
					memcpy(parsed.name, line + 5, nameLength);
					parsed.name[nameLength] = '\0';
					haveName = true;
				} else if (line_matches(line, lineLength, "hash=", 5)) {
					const size_t hashLength = lineLength - 5;
					if (hashLength == 0 || hashLength >= users::USER_HASH_CAPACITY)
						return false;
					memcpy(parsed.hash, line + 5, hashLength);
					parsed.hash[hashLength] = '\0';
					haveHash = true;
				} else if (line_matches(line, lineLength, "role=", 5)) {
					if (lineLength != 6)
						return false;
					if (line[5] == '0') parsed.role = users::Roles::USER;
					else if (line[5] == '1') parsed.role = users::Roles::ADMIN;
					else if (line[5] == '2') parsed.role = users::Roles::SUPERADMIN;
					else return false;
					haveRole = true;
				} else {
					return false;
				}
			}
			position = end + 1;
		}
		if (!haveId || !haveName || !haveHash || !haveRole)
			return false;
		if (parsed.id == 0)
			return false;
		if (!auth::validate_stored_password(parsed.hash))
			return false;
		record = parsed;
		return true;
	}

	bool storage_load(users::StorageRecord* records, size_t capacity, size_t* count) {
		if (records == nullptr || count == nullptr)
			return false;
		*count = 0;
		// First boot from the live ISO has no writable volume mounted yet
		// (the installer has not run). Accounts created in that state are
		// session-only; the desktop persists them once Setup formats a disk.
		if (!FS::is_mounted())
			return true;
		if (!ensure_accounts_directory())
			return false;
		const size_t total = FS::directory_entry_count(ACCOUNTS_DIRECTORY);
		for (size_t index = 0; index < total; ++index) {
			FS::DirectoryEntry entry{};
			if (!FS::directory_entry(ACCOUNTS_DIRECTORY, index, entry))
				continue;
			if (entry.is_directory || !ends_with_usr(entry.name))
				continue;
			if (*count >= capacity)
				break;
			char path[ACCOUNTS_PATH_CAPACITY];
			size_t position = append_text(path, 0, sizeof(path), ACCOUNTS_DIRECTORY);
			position = append_character(path, position, sizeof(path), '/');
			position = append_text(path, position, sizeof(path), entry.name);
			if (position >= sizeof(path))
				continue;
			path[position] = '\0';
			size_t fileSize = 0;
			if (!FS::file_size(path, fileSize))
				continue;
			if (fileSize == 0 || fileSize >= ACCOUNTS_FILE_CAPACITY)
				continue;
			const char* content = FS::read_file(path);
			if (content == nullptr)
				continue;
			const size_t bytesRead = strnlen(content, ACCOUNTS_FILE_CAPACITY - 1);
			users::StorageRecord record{};
			if (!parse_record(content, bytesRead, record))
				continue;
			records[*count] = record;
			++*count;
		}
		return true;
	}

	bool storage_save(const users::StorageRecord& record) {
		// No mounted volume: keep the account in RAM instead of failing with
		// a storage error. This is what lets first-run account setup work on
		// the live ISO before the target disk is formatted.
		if (!FS::is_mounted())
			return true;
		if (!ensure_accounts_directory())
			return false;
		char path[ACCOUNTS_PATH_CAPACITY];
		if (!build_path(record.id, path, sizeof(path)))
			return false;
		char buffer[ACCOUNTS_FILE_CAPACITY];
		size_t position = 0;
		position = append_text(buffer, position, sizeof(buffer), "id=");
		position = append_decimal(buffer, position, sizeof(buffer), record.id);
		position = append_character(buffer, position, sizeof(buffer), '\n');
		position = append_text(buffer, position, sizeof(buffer), "name=");
		position = append_text(buffer, position, sizeof(buffer), record.name);
		position = append_character(buffer, position, sizeof(buffer), '\n');
		position = append_text(buffer, position, sizeof(buffer), "hash=");
		position = append_text(buffer, position, sizeof(buffer), record.hash);
		position = append_character(buffer, position, sizeof(buffer), '\n');
		position = append_text(buffer, position, sizeof(buffer), "role=");
		const char roleDigit = record.role == users::Roles::ADMIN ? '1' :
			(record.role == users::Roles::SUPERADMIN ? '2' : '0');
		position = append_character(buffer, position, sizeof(buffer), roleDigit);
		position = append_character(buffer, position, sizeof(buffer), '\n');
		if (position >= sizeof(buffer))
			return false;
		buffer[position] = '\0';
		bool saved = false;
		if (FS::is_mounted())
			saved = FS::write_file(path, reinterpret_cast<const uint8_t*>(buffer), position);
		else
			saved = FS::create_file(path, buffer);
		if (!saved)
			return false;
		FS::chmod(path, 0600);
		return true;
	}

	bool storage_remove(uint16_t id) {
		// Nothing was written for a session-only account, so removal is a
		// no-op success rather than a storage error.
		if (!FS::is_mounted())
			return true;
		char path[ACCOUNTS_PATH_CAPACITY];
		if (!build_path(id, path, sizeof(path)))
			return false;
		size_t fileSize = 0;
		if (!FS::file_size(path, fileSize))
			return true;
		if (FS::remove_file_force(path))
			return true;
		if (!FS::is_mounted())
			return false;
		return FS::write_file(path, nullptr, 0);
	}

	const users::Storage KERNEL_STORAGE = {
		storage_load,
		storage_save,
		storage_remove
	};

}

namespace auth {

	void init_kernel() {
		install_kernel_entropy_source();
		users::set_storage(&KERNEL_STORAGE);
		users::load_from_storage();
		logout();
	}

}
