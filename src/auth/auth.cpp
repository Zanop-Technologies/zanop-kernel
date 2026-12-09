#include "../types.hpp"
#include "auth.hpp"
#include "auth_entropy.hpp"
#include "auth_password.hpp"
#include "users.hpp"
#include "users_manager.hpp"

namespace auth {

	static users::UserHandle currentUser{users::INVALID_SLOT, 0};

	static bool valid_name(const char* userName) {
		if (userName == nullptr || userName[0] == '\0')
			return false;
		const size_t length = strnlen(userName, users::USER_NAME_CAPACITY);
		if (length == 0 || length >= users::USER_NAME_CAPACITY)
			return false;
		for (size_t index = 0; index < length; ++index) {
			const char character = userName[index];
			const bool allowed = (character >= 'a' && character <= 'z') ||
				(character >= 'A' && character <= 'Z') ||
				(character >= '0' && character <= '9') ||
				character == '_' || character == '-';
			if (!allowed)
				return false;
		}
		return true;
	}

	static bool valid_password(const char* password) {
		if (password == nullptr)
			return false;
		const size_t length = strnlen(password, 128);
		return length >= 8 && length <= 127;
	}

	static bool valid_role(users::Roles role) {
		return role == users::Roles::USER || role == users::Roles::ADMIN ||
			role == users::Roles::SUPERADMIN;
	}

	static bool find_user(const char* userName, users::UserHandle& handle, users::User& output) {
		handle = users::getUserHandleByName(userName);
		return users::pullUser(handle, output);
	}

	static bool actor_can_manage(const users::User& actor, const users::User& target, bool allowSelf) {
		if (actor.role == users::Roles::SUPERADMIN)
			return true;
		if (actor.role == users::Roles::ADMIN)
			return target.role == users::Roles::USER && target.userId != actor.userId;
		if (actor.role == users::Roles::USER)
			return allowSelf && target.userId == actor.userId;
		return false;
	}

	static Status create_with_password(const char* userName, const char* password, users::Roles role) {
		if (users::getUserHandleByName(userName).slot != users::INVALID_SLOT)
			return Status::AlreadyExists;
		size_t count = 0;
		users::countUsers(count);
		if (count >= users::MAX_USERS)
			return Status::TableFull;
		char hash[users::USER_HASH_CAPACITY];
		if (!hash_password(password, hash, sizeof(hash)))
			return Status::InternalError;
		if (!users::createUser(userName, hash, role))
			return Status::StorageError;
		return Status::Ok;
	}

	static Status create_without_password(const char* userName, users::Roles role) {
		if (users::getUserHandleByName(userName).slot != users::INVALID_SLOT)
			return Status::AlreadyExists;
		size_t count = 0;
		users::countUsers(count);
		if (count >= users::MAX_USERS)
			return Status::TableFull;
		if (!users::createUser(userName, NO_PASSWORD_HASH, role))
			return Status::StorageError;
		return Status::Ok;
	}

	const char* status_text(Status status) {
		switch (status) {
			case Status::Ok: return "ok";
			case Status::InvalidInput: return "invalid input";
			case Status::AlreadyAuthenticated: return "already authenticated";
			case Status::NotAuthenticated: return "not authenticated";
			case Status::PermissionDenied: return "permission denied";
			case Status::AlreadyExists: return "already exists";
			case Status::NotFound: return "not found";
			case Status::TableFull: return "table full";
			case Status::StorageError: return "storage error";
			case Status::BadHash: return "bad hash";
			case Status::InternalError: return "internal error";
		}
		return "internal error";
	}

	void init(const users::Storage* storage) {
		users::set_storage(storage);
		users::load_from_storage();
		logout();
	}

	bool login(const char* userName, const char* password) {
		if (userName == nullptr || password == nullptr)
			return false;
		if (userName[0] == '\0')
			return false;
		if (isAuthenticated())
			return false;
		users::UserHandle handle = users::getUserHandleByName(userName);
		users::User loggedInUser{};
		if (!users::pullUser(handle, loggedInUser))
			return false;
		if (is_no_password(loggedInUser.hashPassword)) {
			// No password set: only an empty password signs in.
			if (password[0] != '\0')
				return false;
		} else if (password[0] == '\0' || !verify_password(password, loggedInUser.hashPassword)) {
			return false;
		}
		currentUser = handle;
		return true;
	}

	void logout() {
		currentUser = {users::INVALID_SLOT, 0};
	}

	bool isAuthenticated() {
		users::User user{};
		return users::pullUser(currentUser, user);
	}

	users::UserHandle getCurrentUser() {
		if (isAuthenticated())
			return currentUser;
		users::UserHandle invalid{users::INVALID_SLOT, 0};
		return invalid;
	}

	bool user_count(size_t* count) {
		if (count == nullptr)
			return false;
		size_t total = 0;
		if (!users::countUsers(total))
			return false;
		*count = total;
		return true;
	}

	bool persist_accounts() {
		return users::persistAll();
	}

	bool current_user(users::User& output) {
		if (!isAuthenticated())
			return false;
		if (!users::pullUser(currentUser, output))
			return false;
		memset(output.hashPassword, 0, sizeof(output.hashPassword));
		return true;
	}

	users::Roles current_role() {
		users::User actor{};
		if (!current_user(actor))
			return users::Roles::USER;
		return actor.role;
	}

	bool has(Capability capability) {
		users::User actor{};
		if (!current_user(actor))
			return false;
		switch (actor.role) {
			case users::Roles::USER:
				return capability == Capability::ChangeOwnName ||
					capability == Capability::ChangeOwnPassword;
			case users::Roles::ADMIN:
				return capability == Capability::ViewUsers ||
					capability == Capability::ManageUsers ||
					capability == Capability::ChangeOwnName ||
					capability == Capability::ChangeOwnPassword;
			case users::Roles::SUPERADMIN:
				return true;
		}
		return false;
	}

	Status bootstrap(const char* userName, const char* password) {
		if (!valid_name(userName) || !valid_password(password))
			return Status::InvalidInput;
		size_t count = 0;
		users::countUsers(count);
		if (count != 0)
			return Status::AlreadyExists;
		char hash[users::USER_HASH_CAPACITY];
		if (!hash_password(password, hash, sizeof(hash)))
			return Status::InternalError;
		if (!users::createUser(userName, hash, users::Roles::SUPERADMIN))
			return Status::StorageError;
		return Status::Ok;
	}

	Status bootstrap_without_password(const char* userName) {
		if (!valid_name(userName))
			return Status::InvalidInput;
		size_t count = 0;
		users::countUsers(count);
		if (count != 0)
			return Status::AlreadyExists;
		return create_without_password(userName, users::Roles::SUPERADMIN);
	}

	Status create_user_without_password(const char* userName, users::Roles role) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName) || !valid_role(role))
			return Status::InvalidInput;
		users::User actor{};
		current_user(actor);
		if (actor.role == users::Roles::USER)
			return Status::PermissionDenied;
		if (actor.role == users::Roles::ADMIN && role != users::Roles::USER)
			return Status::PermissionDenied;
		return create_without_password(userName, role);
	}

	Status create_user(const char* userName, const char* password, users::Roles role) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName) || !valid_password(password) || !valid_role(role))
			return Status::InvalidInput;
		users::User actor{};
		current_user(actor);
		if (actor.role == users::Roles::USER)
			return Status::PermissionDenied;
		if (actor.role == users::Roles::ADMIN && role != users::Roles::USER)
			return Status::PermissionDenied;
		return create_with_password(userName, password, role);
	}

	Status create_user_generated(const char* userName, users::Roles role,
		char* passwordOutput, size_t capacity) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName) || !valid_role(role) || passwordOutput == nullptr ||
			capacity < GENERATED_PASSWORD_SIZE + 1)
			return Status::InvalidInput;
		users::User actor{};
		current_user(actor);
		if (actor.role == users::Roles::USER)
			return Status::PermissionDenied;
		if (actor.role == users::Roles::ADMIN && role != users::Roles::USER)
			return Status::PermissionDenied;
		static const char ALPHABET[] =
			"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
		uint8_t randomBytes[GENERATED_PASSWORD_SIZE];
		fill_salt(randomBytes, sizeof(randomBytes));
		for (size_t index = 0; index < GENERATED_PASSWORD_SIZE; ++index) {
			passwordOutput[index] = ALPHABET[randomBytes[index] % 62u];
		}
		passwordOutput[GENERATED_PASSWORD_SIZE] = '\0';
		char generated[GENERATED_PASSWORD_SIZE + 1];
		strcpy_s(generated, passwordOutput, sizeof(generated));
		const Status result = create_with_password(userName, generated, role);
		if (result != Status::Ok)
			passwordOutput[0] = '\0';
		return result;
	}

	Status delete_user(const char* userName) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName))
			return Status::InvalidInput;
		users::UserHandle handle{};
		users::User target{};
		if (!find_user(userName, handle, target))
			return Status::NotFound;
		users::User actor{};
		current_user(actor);
		if (!actor_can_manage(actor, target, false))
			return Status::PermissionDenied;
		if (!users::dropUser(handle))
			return Status::StorageError;
		return Status::Ok;
	}

	Status rename_user(const char* userName, const char* newName) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName) || !valid_name(newName))
			return Status::InvalidInput;
		users::UserHandle handle{};
		users::User target{};
		if (!find_user(userName, handle, target))
			return Status::NotFound;
		users::User actor{};
		current_user(actor);
		if (!actor_can_manage(actor, target, true))
			return Status::PermissionDenied;
		users::UserHandle existing = users::getUserHandleByName(newName);
		if (existing.slot != users::INVALID_SLOT &&
			(existing.slot != handle.slot || existing.generation != handle.generation))
			return Status::AlreadyExists;
		if (strcmp(userName, newName) == 0)
			return Status::Ok;
		if (!users::setUserName(handle, newName))
			return Status::StorageError;
		return Status::Ok;
	}

	Status set_password(const char* userName, const char* password) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName) || !valid_password(password))
			return Status::InvalidInput;
		users::UserHandle handle{};
		users::User target{};
		if (!find_user(userName, handle, target))
			return Status::NotFound;
		users::User actor{};
		current_user(actor);
		if (!actor_can_manage(actor, target, true))
			return Status::PermissionDenied;
		char hash[users::USER_HASH_CAPACITY];
		if (!hash_password(password, hash, sizeof(hash)))
			return Status::InternalError;
		if (!users::setUserHashPassword(handle, hash))
			return Status::StorageError;
		return Status::Ok;
	}

	Status set_role(const char* userName, users::Roles role) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName) || !valid_role(role))
			return Status::InvalidInput;
		users::UserHandle handle{};
		users::User target{};
		if (!find_user(userName, handle, target))
			return Status::NotFound;
		users::User actor{};
		current_user(actor);
		if (actor.role == users::Roles::SUPERADMIN) {
			if (!users::setUserRole(handle, role))
				return Status::StorageError;
			return Status::Ok;
		}
		if (actor.role == users::Roles::ADMIN) {
			if (target.role != users::Roles::USER || role != users::Roles::USER)
				return Status::PermissionDenied;
			if (!users::setUserRole(handle, role))
				return Status::StorageError;
			return Status::Ok;
		}
		return Status::PermissionDenied;
	}

	Status list_users(users::User* output, size_t capacity, size_t* count) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (count == nullptr || (output == nullptr && capacity != 0))
			return Status::InvalidInput;
		if (!has(Capability::ViewUsers))
			return Status::PermissionDenied;
		size_t written = 0;
		if (!users::listUsers(output, capacity, written))
			return Status::InternalError;
		for (size_t index = 0; index < written; ++index)
			memset(output[index].hashPassword, 0, sizeof(output[index].hashPassword));
		*count = written;
		return Status::Ok;
	}

	Status user_info(const char* userName, users::User& output) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName))
			return Status::InvalidInput;
		users::UserHandle handle{};
		users::User target{};
		if (!find_user(userName, handle, target))
			return Status::NotFound;
		users::User actor{};
		current_user(actor);
		if (actor.role == users::Roles::USER && actor.userId != target.userId)
			return Status::PermissionDenied;
		output = target;
		memset(output.hashPassword, 0, sizeof(output.hashPassword));
		return Status::Ok;
	}

	Status change_my_name(const char* userName) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_name(userName))
			return Status::InvalidInput;
		users::User actor{};
		current_user(actor);
		if (strcmp(actor.userName, userName) == 0)
			return Status::Ok;
		users::UserHandle existing = users::getUserHandleByName(userName);
		if (existing.slot != users::INVALID_SLOT)
			return Status::AlreadyExists;
		if (!users::setUserName(currentUser, userName))
			return Status::StorageError;
		return Status::Ok;
	}

	Status change_my_password(const char* password) {
		if (!isAuthenticated())
			return Status::NotAuthenticated;
		if (!valid_password(password))
			return Status::InvalidInput;
		char hash[users::USER_HASH_CAPACITY];
		if (!hash_password(password, hash, sizeof(hash)))
			return Status::InternalError;
		if (!users::setUserHashPassword(currentUser, hash))
			return Status::StorageError;
		return Status::Ok;
	}
}
