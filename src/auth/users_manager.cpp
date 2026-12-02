#include "users.hpp"
#include "users_manager.hpp"

struct UserSlot {

	users::User currentUser;
	bool isActive;
	bool isRetired;
	uint16_t generation;
};

namespace users {

	static UserSlot usersTable[MAX_USERS]{};

	static uint16_t nextUserId = 1;

	static const Storage* activeStorage = nullptr;

	static bool validRole(Roles role) {
		return role == Roles::USER || role == Roles::ADMIN || role == Roles::SUPERADMIN;
	}

	static bool validName(const char* name) {
		if (name == nullptr || name[0] == '\0')
			return false;
		const size_t length = strnlen(name, USER_NAME_CAPACITY);
		if (length == 0 || length >= USER_NAME_CAPACITY)
			return false;
		for (size_t index = 0; index < length; ++index) {
			const char character = name[index];
			const bool allowed = (character >= 'a' && character <= 'z') ||
				(character >= 'A' && character <= 'Z') ||
				(character >= '0' && character <= '9') ||
				character == '_' || character == '-';
			if (!allowed)
				return false;
		}
		return true;
	}

	static bool validHash(const char* hash) {
		if (hash == nullptr || hash[0] == '\0')
			return false;
		return strnlen(hash, USER_HASH_CAPACITY) < USER_HASH_CAPACITY;
	}

	static StorageRecord toRecord(const User& user) {
		StorageRecord record{};
		record.id = user.userId;
		strncpy(record.name, user.userName, sizeof(record.name));
		strncpy(record.hash, user.hashPassword, sizeof(record.hash));
		record.role = user.role;
		return record;
	}

	static bool persistSave(const User& user) {
		if (activeStorage == nullptr || activeStorage->save == nullptr)
			return true;
		return activeStorage->save(toRecord(user));
	}

	static bool persistRemove(uint16_t userId) {
		if (activeStorage == nullptr || activeStorage->remove == nullptr)
			return true;
		return activeStorage->remove(userId);
	}

	static bool recordMatchesSlot(const UserSlot& slot, const StorageRecord& record) {
		if (!slot.isActive)
			return false;
		return slot.currentUser.userId == record.id ||
			strcmp(slot.currentUser.userName, record.name) == 0;
	}

	void set_storage(const Storage* storage) {
		activeStorage = storage;
	}

	bool load_from_storage() {
		for (size_t index = 0; index < MAX_USERS; ++index) {
			usersTable[index] = UserSlot{};
		}
		nextUserId = 1;
		if (activeStorage == nullptr || activeStorage->load == nullptr)
			return true;
		StorageRecord records[MAX_USERS]{};
		size_t loaded = 0;
		if (!activeStorage->load(records, MAX_USERS, &loaded))
			return false;
		if (loaded > MAX_USERS)
			loaded = MAX_USERS;
		size_t used = 0;
		uint16_t maximumId = 0;
		for (size_t index = 0; index < loaded; ++index) {
			const StorageRecord& record = records[index];
			if (record.id == 0 || !validRole(record.role))
				continue;
			if (!validName(record.name))
				continue;
			if (strnlen(record.hash, USER_HASH_CAPACITY) >= USER_HASH_CAPACITY)
				continue;
			if (record.hash[0] == '\0')
				continue;
			bool duplicate = false;
			for (size_t other = 0; other < used; ++other) {
				if (recordMatchesSlot(usersTable[other], record)) {
					duplicate = true;
					break;
				}
			}
			if (duplicate)
				continue;
			UserSlot slot{};
			slot.currentUser.userId = record.id;
			strncpy(slot.currentUser.userName, record.name, sizeof(slot.currentUser.userName));
			strncpy(slot.currentUser.hashPassword, record.hash, sizeof(slot.currentUser.hashPassword));
			slot.currentUser.role = record.role;
			slot.isActive = true;
			slot.isRetired = false;
			slot.generation = 0;
			usersTable[used] = slot;
			++used;
			if (record.id > maximumId)
				maximumId = record.id;
		}
		if (maximumId == 0 || maximumId == 0xFFFF)
			nextUserId = maximumId == 0 ? 1 : 0;
		else
			nextUserId = static_cast<uint16_t>(maximumId + 1);
		return true;
	}

	bool persistAll() {
		for (size_t index = 0; index < MAX_USERS; ++index) {
			if (!usersTable[index].isActive)
				continue;
			if (!persistSave(usersTable[index].currentUser))
				return false;
		}
		return true;
	}

	bool countUsers(size_t& count) {
		count = 0;
		for (size_t index = 0; index < MAX_USERS; ++index) {
			if (usersTable[index].isActive)
				++count;
		}
		return true;
	}

	bool listUsers(User* output, size_t capacity, size_t& count) {
		count = 0;
		if (output == nullptr && capacity != 0)
			return false;
		for (size_t index = 0; index < MAX_USERS && count < capacity; ++index) {
			if (!usersTable[index].isActive)
				continue;
			output[count++] = usersTable[index].currentUser;
		}
		return true;
	}

	bool createUser(const char* userName, const char* hashPassword, Roles role) {

		if (nextUserId == 0 || nextUserId == 0xFFFF)
			return false;
		if (!validName(userName) || !validHash(hashPassword) || !validRole(role))
			return false;
		uint16_t freeSlot = INVALID_SLOT;
		for (uint16_t index = 0; index < MAX_USERS; ++index) {
			if (usersTable[index].isActive) {
				if (strcmp(usersTable[index].currentUser.userName, userName) == 0)
					return false;
			}
			else if (!usersTable[index].isRetired && freeSlot == INVALID_SLOT) {
				freeSlot = index;
			}
		}
		if (freeSlot == INVALID_SLOT)
			return false;
		UserSlot previous = usersTable[freeSlot];
		users::User user{};
		user.userId = nextUserId;
		if (strcpy_s(user.userName, userName, sizeof(user.userName)) == nullptr)
			return false;
		if (strcpy_s(user.hashPassword, hashPassword, sizeof(user.hashPassword)) == nullptr)
			return false;
		user.role = role;
		usersTable[freeSlot].currentUser = user;
		usersTable[freeSlot].isActive = true;
		if (!persistSave(user)) {
			usersTable[freeSlot] = previous;
			return false;
		}
		nextUserId++;
		return true;
	}

	bool dropUser(UserHandle handle) {
		if (handle.slot >= MAX_USERS)
			return false;
		if (!usersTable[handle.slot].isActive)
			return false;
		if (usersTable[handle.slot].generation != handle.generation)
			return false;
		UserSlot previous = usersTable[handle.slot];
		const uint16_t removedId = usersTable[handle.slot].currentUser.userId;
		usersTable[handle.slot].currentUser = {};
		usersTable[handle.slot].isActive = false;
		if (usersTable[handle.slot].generation < 0xFFFF)
			usersTable[handle.slot].generation++;
		else
			usersTable[handle.slot].isRetired = true;
		if (!persistRemove(removedId)) {
			usersTable[handle.slot] = previous;
			return false;
		}
		return true;
	}

	UserHandle getUserHandleById(uint16_t userId) {
		UserHandle invalidHandle{};
		invalidHandle.slot = INVALID_SLOT;
		for (uint16_t index = 0; index < MAX_USERS; ++index) {
			if (!usersTable[index].isActive)
				continue;
			if (usersTable[index].currentUser.userId == userId) {
				UserHandle uHandle;
				uHandle.slot = index;
				uHandle.generation = usersTable[index].generation;
				return uHandle;
			}
		}
		return invalidHandle;
	}

	UserHandle getUserHandleByName(const char* userName) {
		UserHandle invalidHandle{};
		invalidHandle.slot = INVALID_SLOT;
		if (userName == nullptr || userName[0] == '\0')
			return invalidHandle;
		for (uint16_t index = 0; index < MAX_USERS; ++index) {
			if (!usersTable[index].isActive)
				continue;
			if (strcmp(usersTable[index].currentUser.userName, userName) == 0) {
				UserHandle uHandle;
				uHandle.slot = index;
				uHandle.generation = usersTable[index].generation;
				return uHandle;
			}
		}
		return invalidHandle;
	}

	bool pullUser(UserHandle handle, User& output) {
		if (handle.slot >= MAX_USERS)
			return false;
		if (!usersTable[handle.slot].isActive)
			return false;
		if (usersTable[handle.slot].generation != handle.generation)
			return false;
		output = usersTable[handle.slot].currentUser;
		return true;
	}

	bool setUserRole(UserHandle handle, Roles role) {
		if (handle.slot >= MAX_USERS)
			return false;
		if (!usersTable[handle.slot].isActive)
			return false;
		if (handle.generation != usersTable[handle.slot].generation)
			return false;
		if (!validRole(role))
			return false;
		UserSlot previous = usersTable[handle.slot];
		usersTable[handle.slot].currentUser.role = role;
		if (!persistSave(usersTable[handle.slot].currentUser)) {
			usersTable[handle.slot] = previous;
			return false;
		}
		return true;
	}

	bool setUserName(UserHandle handle, const char* userName) {
		if (handle.slot >= MAX_USERS)
			return false;
		if (!validName(userName))
			return false;
		if (!usersTable[handle.slot].isActive)
			return false;
		if (handle.generation != usersTable[handle.slot].generation)
			return false;
		for (uint16_t index = 0; index < MAX_USERS; ++index) {
			if (index == handle.slot || !usersTable[index].isActive)
				continue;
			if (strcmp(userName, usersTable[index].currentUser.userName) == 0)
				return false;
		}
		UserSlot previous = usersTable[handle.slot];
		if (strcpy_s(usersTable[handle.slot].currentUser.userName, userName,
			sizeof(usersTable[handle.slot].currentUser.userName)) == nullptr) {
			return false;
		}
		if (!persistSave(usersTable[handle.slot].currentUser)) {
			usersTable[handle.slot] = previous;
			return false;
		}
		return true;
	}

	bool setUserHashPassword(UserHandle handle, const char* hashPassword) {
		if (handle.slot >= MAX_USERS)
			return false;
		if (!validHash(hashPassword))
			return false;
		if (!usersTable[handle.slot].isActive)
			return false;
		if (handle.generation != usersTable[handle.slot].generation)
			return false;
		UserSlot previous = usersTable[handle.slot];
		if (strcpy_s(usersTable[handle.slot].currentUser.hashPassword, hashPassword,
			sizeof(usersTable[handle.slot].currentUser.hashPassword)) == nullptr) {
			return false;
		}
		if (!persistSave(usersTable[handle.slot].currentUser)) {
			usersTable[handle.slot] = previous;
			return false;
		}
		return true;
	}
}
