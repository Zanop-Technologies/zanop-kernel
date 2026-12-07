#pragma once

#include "../types.hpp"
#include "users.hpp"
#include "users_manager.hpp"

namespace auth {

	enum class Status {
		Ok,
		InvalidInput,
		AlreadyAuthenticated,
		NotAuthenticated,
		PermissionDenied,
		AlreadyExists,
		NotFound,
		TableFull,
		StorageError,
		BadHash,
		InternalError
	};

	enum class Capability {
		ViewUsers,
		ManageUsers,
		ManageAdmins,
		ChangeOwnName,
		ChangeOwnPassword
	};

	const char* status_text(Status status);

	bool login(const char* userName, const char* password);

	void logout();

	bool isAuthenticated();

	users::UserHandle getCurrentUser();

	void init(const users::Storage* storage = nullptr);

	void init_kernel();

	bool user_count(size_t* count);

	// Flush the in-memory account table to the attached storage. Returns true
	// when there are no accounts or when every record was written.
	bool persist_accounts();

	bool has(Capability capability);

	users::Roles current_role();

	bool current_user(users::User& output);

	Status bootstrap(const char* userName, const char* password);

	// Accounts with no password: they sign in with an empty password.
	Status bootstrap_without_password(const char* userName);

	Status create_user_without_password(const char* userName,
		users::Roles role = users::Roles::USER);

	Status create_user(const char* userName, const char* password,
		users::Roles role = users::Roles::USER);

	Status create_user_generated(const char* userName, users::Roles role,
		char* passwordOutput, size_t capacity);

	Status delete_user(const char* userName);

	Status rename_user(const char* userName, const char* newName);

	Status set_password(const char* userName, const char* password);

	Status set_role(const char* userName, users::Roles role);

	Status list_users(users::User* output, size_t capacity, size_t* count);

	Status user_info(const char* userName, users::User& output);

	Status change_my_name(const char* userName);

	Status change_my_password(const char* password);
}
