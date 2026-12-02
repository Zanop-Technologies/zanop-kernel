#pragma once
#include "../types.hpp"
#include "users.hpp"

namespace users {

	constexpr uint16_t MAX_USERS = 32;

	constexpr uint16_t INVALID_SLOT = 0xFFFF;

	struct StorageRecord {
		uint16_t id;
		char name[USER_NAME_CAPACITY];
		char hash[USER_HASH_CAPACITY];
		Roles role;
	};

	struct Storage {
		bool (*load)(StorageRecord*, size_t, size_t*);
		bool (*save)(const StorageRecord&);
		bool (*remove)(uint16_t);
	};

	void set_storage(const Storage* storage);

	bool load_from_storage();

	// Writes every active in-memory user through the attached storage. Used
	// after Setup formats a disk so accounts created on the live ISO persist.
	bool persistAll();

	bool countUsers(size_t& count);

	bool listUsers(User* output, size_t capacity, size_t& count);

	UserHandle getUserHandleById(uint16_t userId);

	UserHandle getUserHandleByName(const char* userName);

	bool pullUser(UserHandle handle, User& output);

	bool createUser(const char* userName, const char* hashPassword, Roles role = Roles::USER);

	bool dropUser(UserHandle handle);

	bool setUserRole(UserHandle handle, Roles role);

	bool setUserName(UserHandle handle, const char* userName);

	bool setUserHashPassword(UserHandle handle, const char* hashPassword);

}
