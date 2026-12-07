#include "auth/auth.hpp"
#include "auth/auth_entropy.hpp"
#include "auth/auth_identity.hpp"
#include "auth/auth_password.hpp"
#include "auth/auth_shell.hpp"
#include "auth/auth_types.hpp"
#include "auth/pbkdf2.hpp"
#include "auth/sha256.hpp"
#include "auth/users.hpp"
#include "auth/users_manager.hpp"

extern "C" int printf(const char* format, ...);

static int checks = 0;
static int failures = 0;

#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

static users::StorageRecord records[64];
static size_t recordCount = 0;
static bool failSave = false;
static bool failRemove = false;

static bool storageLoad(users::StorageRecord* output, size_t capacity, size_t* count) {
	if (output == nullptr || count == nullptr)
		return false;
	const size_t copied = recordCount < capacity ? recordCount : capacity;
	for (size_t index = 0; index < copied; ++index)
		output[index] = records[index];
	*count = copied;
	return true;
}

static bool storageSave(const users::StorageRecord& record) {
	if (failSave)
		return false;
	for (size_t index = 0; index < recordCount; ++index) {
		if (records[index].id == record.id) {
			records[index] = record;
			return true;
		}
	}
	if (recordCount >= 64)
		return false;
	records[recordCount++] = record;
	return true;
}

static bool storageRemove(uint16_t id) {
	if (failRemove)
		return false;
	for (size_t index = 0; index < recordCount; ++index) {
		if (records[index].id != id)
			continue;
		for (size_t other = index; other + 1 < recordCount; ++other)
			records[other] = records[other + 1];
		--recordCount;
		return true;
	}
	return false;
}

static const users::Storage storage = {storageLoad, storageSave, storageRemove};

static void fixedSalt(uint8_t* output, size_t length) {
	for (size_t index = 0; index < length; ++index)
		output[index] = static_cast<uint8_t>((index * 37u + 11u) & 0xFFu);
}

static void resetState(bool failWrites, bool failDeletes) {
	recordCount = 0;
	failSave = failWrites;
	failRemove = failDeletes;
	auth::set_salt_source(fixedSalt);
	auth::init(&storage);
}

static void resetState() {
	resetState(false, false);
}

static bool bytesEqual(const uint8_t* data, const char* hex, size_t length) {
	for (size_t index = 0; index < length; ++index) {
		uint8_t high = 0;
		uint8_t low = 0;
		const char first = hex[index * 2];
		const char second = hex[index * 2 + 1];
		if (first >= '0' && first <= '9') high = static_cast<uint8_t>(first - '0');
		else if (first >= 'a' && first <= 'f') high = static_cast<uint8_t>(first - 'a' + 10);
		else return false;
		if (second >= '0' && second <= '9') low = static_cast<uint8_t>(second - '0');
		else if (second >= 'a' && second <= 'f') low = static_cast<uint8_t>(second - 'a' + 10);
		else return false;
		if (data[index] != static_cast<uint8_t>((high << 4) | low))
			return false;
	}
	return true;
}

static bool sameText(const char* left, const char* right, size_t length) {
	for (size_t index = 0; index < length; ++index) {
		if (left[index] != right[index])
			return false;
	}
	return true;
}

static bool startsWith(const char* text, const char* prefix) {
	const size_t length = strlen(prefix);
	if (strnlen(text, length) != length)
		return false;
	return sameText(text, prefix, length);
}

static const char* findText(const char* text, const char* needle) {
	const size_t textLength = strlen(text);
	const size_t needleLength = strlen(needle);
	if (needleLength == 0 || needleLength > textLength)
		return nullptr;
	for (size_t index = 0; index + needleLength <= textLength; ++index) {
		if (sameText(text + index, needle, needleLength))
			return text + index;
	}
	return nullptr;
}

static bool containsText(const char* text, const char* needle) {
	return findText(text, needle) != nullptr;
}

static void test_sha256_and_pbkdf2() {
	uint8_t digest[auth::SHA256_DIGEST_SIZE];
	auth::sha256(reinterpret_cast<const uint8_t*>("abc"), 3, digest);
	CHECK(bytesEqual(digest, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32));

	uint8_t derived[auth::PBKDF2_DIGEST_SIZE];
	auth::pbkdf2_hmac_sha256(reinterpret_cast<const uint8_t*>("password"), 8,
		reinterpret_cast<const uint8_t*>("salt"), 4, 1, derived, sizeof(derived));
	CHECK(bytesEqual(derived, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b", 32));

	auth::pbkdf2_hmac_sha256(reinterpret_cast<const uint8_t*>("password"), 8,
		reinterpret_cast<const uint8_t*>("salt"), 4, 2, derived, sizeof(derived));
	CHECK(bytesEqual(derived, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43", 32));

	uint8_t keyed[auth::SHA256_DIGEST_SIZE];
	auth::hmac_sha256(reinterpret_cast<const uint8_t*>("key"), 3,
		reinterpret_cast<const uint8_t*>("The quick brown fox jumps over the lazy dog"), 43, keyed);
	CHECK(bytesEqual(keyed, "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8", 32));
}

static void test_hash_format() {
	resetState();
	char hash[users::USER_HASH_CAPACITY];
	CHECK(auth::hash_password("password", hash, sizeof(hash)));
	CHECK(strlen(hash) == 110);
	CHECK(startsWith(hash, "$znop$100000$"));
	CHECK(hash[45] == '$');
	bool lowercaseHex = true;
	for (size_t index = 13; index < 110; ++index) {
		if (index == 45)
			continue;
		const char character = hash[index];
		const bool valid = (character >= '0' && character <= '9') ||
			(character >= 'a' && character <= 'f');
		if (!valid)
			lowercaseHex = false;
	}
	CHECK(lowercaseHex);
	CHECK(auth::verify_password("password", hash));
	CHECK(!auth::verify_password("Password", hash));
	CHECK(!auth::verify_password("password", "$znop$100000$00"));
	CHECK(auth::validate_stored_password(hash));
}

static void test_bootstrap_and_login() {
	resetState();
	CHECK(auth::bootstrap("bad name", "rootpass") == auth::Status::InvalidInput);
	CHECK(auth::bootstrap("root", "short") == auth::Status::InvalidInput);
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	size_t count = 0;
	CHECK(auth::user_count(&count));
	CHECK(count == 1);
	CHECK(!auth::isAuthenticated());
	CHECK(auth::current_uid() == 0);
	CHECK(auth::current_gid() == 0);
	CHECK(!auth::login("root", "wrong"));
	CHECK(!auth::isAuthenticated());
	CHECK(auth::login("root", "rootpass"));
	users::User user{};
	CHECK(auth::current_user(user));
	CHECK(strcmp(user.userName, "root") == 0);
	CHECK(user.role == users::Roles::SUPERADMIN);
	CHECK(user.hashPassword[0] == '\0');
	CHECK(auth::current_uid() == user.userId);
	CHECK(auth::current_gid() == 2);
	CHECK(auth::bootstrap("other", "password") == auth::Status::AlreadyExists);
	CHECK(!auth::login("root", "rootpass"));
}

static void test_roles_and_crud() {
	resetState();
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	CHECK(auth::login("root", "rootpass"));
	CHECK(auth::create_user("admin1", "adminpass", users::Roles::ADMIN) == auth::Status::Ok);
	CHECK(auth::create_user("bad name", "alicepass", users::Roles::USER) == auth::Status::InvalidInput);
	CHECK(auth::create_user("alice", "short", users::Roles::USER) == auth::Status::InvalidInput);
	CHECK(auth::create_user("alice", "alicepass", users::Roles::USER) == auth::Status::Ok);
	CHECK(auth::create_user("alice", "otherpass", users::Roles::USER) == auth::Status::AlreadyExists);
	size_t count = 0;
	CHECK(auth::user_count(&count));
	CHECK(count == 3);
	users::User listed[users::MAX_USERS];
	size_t listedCount = 0;
	CHECK(auth::list_users(listed, users::MAX_USERS, &listedCount) == auth::Status::Ok);
	CHECK(listedCount == 3);
	CHECK(listed[0].hashPassword[0] == '\0');
	CHECK(auth::user_info("alice", listed[0]) == auth::Status::Ok);
	CHECK(listed[0].role == users::Roles::USER);
	CHECK(listed[0].hashPassword[0] == '\0');
	CHECK(auth::rename_user("alice", "alice2") == auth::Status::Ok);
	CHECK(auth::user_info("alice", listed[0]) == auth::Status::NotFound);
	CHECK(auth::set_password("admin1", "newadmin") == auth::Status::Ok);
	CHECK(auth::set_role("admin1", users::Roles::USER) == auth::Status::Ok);
	CHECK(auth::delete_user("alice2") == auth::Status::Ok);
	auth::logout();
	CHECK(auth::login("admin1", "newadmin"));
	CHECK(auth::current_role() == users::Roles::USER);
	CHECK(auth::has(auth::Capability::ChangeOwnName));
	CHECK(!auth::has(auth::Capability::ViewUsers));
	CHECK(auth::has(auth::Capability::ChangeOwnPassword));
	CHECK(!auth::has(auth::Capability::ManageUsers));
	CHECK(!auth::has(auth::Capability::ManageAdmins));
	users::User info{};
	CHECK(auth::user_info("admin1", info) == auth::Status::Ok);
	CHECK(auth::user_info("root", info) == auth::Status::PermissionDenied);
	CHECK(auth::list_users(listed, users::MAX_USERS, &listedCount) == auth::Status::PermissionDenied);
	CHECK(auth::create_user("bob", "bobbypass", users::Roles::USER) == auth::Status::PermissionDenied);
	CHECK(auth::delete_user("admin1") == auth::Status::PermissionDenied);
	CHECK(auth::change_my_name("renamed") == auth::Status::Ok);
	CHECK(auth::change_my_password("renamedpw") == auth::Status::Ok);
	auth::logout();
	CHECK(!auth::login("admin1", "newadmin"));
	CHECK(auth::login("renamed", "renamedpw"));
	CHECK(auth::current_uid() != 0);
}

static void test_admin_rules() {
	resetState();
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	CHECK(auth::login("root", "rootpass"));
	CHECK(auth::create_user("admin1", "adminpass", users::Roles::ADMIN) == auth::Status::Ok);
	CHECK(auth::create_user("alice", "alicepass", users::Roles::USER) == auth::Status::Ok);
	auth::logout();
	CHECK(auth::login("admin1", "adminpass"));
	CHECK(auth::has(auth::Capability::ViewUsers));
	CHECK(auth::has(auth::Capability::ManageUsers));
	CHECK(!auth::has(auth::Capability::ManageAdmins));
	CHECK(auth::create_user("bob", "bobbypass", users::Roles::USER) == auth::Status::Ok);
	CHECK(auth::create_user("admin2", "password", users::Roles::ADMIN) == auth::Status::PermissionDenied);
	CHECK(auth::create_user("super2", "password", users::Roles::SUPERADMIN) == auth::Status::PermissionDenied);
	CHECK(auth::delete_user("root") == auth::Status::PermissionDenied);
	CHECK(auth::rename_user("root", "wrongpass") == auth::Status::PermissionDenied);
	CHECK(auth::set_password("root", "wrongpass") == auth::Status::PermissionDenied);
	CHECK(auth::set_role("bob", users::Roles::ADMIN) == auth::Status::PermissionDenied);
	CHECK(auth::delete_user("bob") == auth::Status::Ok);
}

static void test_persistence() {
	resetState();
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	CHECK(auth::login("root", "rootpass"));
	CHECK(auth::create_user("alice", "alicepass", users::Roles::USER) == auth::Status::Ok);
	CHECK(auth::create_user("bob", "bobbypass", users::Roles::USER) == auth::Status::Ok);
	CHECK(recordCount == 3);
	CHECK(auth::delete_user("alice") == auth::Status::Ok);
	CHECK(recordCount == 2);
	auth::logout();
	auth::init(&storage);
	size_t count = 0;
	CHECK(auth::user_count(&count));
	CHECK(count == 2);
	CHECK(!auth::login("alice", "alicepass"));
	CHECK(auth::login("bob", "bobbypass"));
	users::User user{};
	CHECK(auth::current_user(user));
	CHECK(strcmp(user.userName, "bob") == 0);
	CHECK(auth::current_role() == users::Roles::USER);
	auth::logout();
	CHECK(auth::login("root", "rootpass"));
	CHECK(auth::current_role() == users::Roles::SUPERADMIN);
}

static void test_storage_failure_rollback() {
	resetState(false, false);
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	CHECK(auth::login("root", "rootpass"));
	size_t before = 0;
	CHECK(auth::user_count(&before));
	failSave = true;
	CHECK(auth::create_user("carol", "carolpass", users::Roles::USER) == auth::Status::StorageError);
	size_t after = 0;
	CHECK(auth::user_count(&after));
	CHECK(after == before);
	CHECK(users::getUserHandleByName("carol").slot == users::INVALID_SLOT);
	failSave = false;
	failRemove = true;
	CHECK(auth::delete_user("root") == auth::Status::StorageError);
	CHECK(auth::isAuthenticated());
	failRemove = false;
}

static void test_generated_password() {
	resetState();
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	CHECK(auth::login("root", "rootpass"));
	char password[auth::GENERATED_PASSWORD_SIZE + 1];
	CHECK(auth::create_user_generated("gen", users::Roles::USER, password, sizeof(password)) == auth::Status::Ok);
	CHECK(strlen(password) == auth::GENERATED_PASSWORD_SIZE);
	bool printable = true;
	for (size_t index = 0; index < auth::GENERATED_PASSWORD_SIZE; ++index) {
		const unsigned char character = static_cast<unsigned char>(password[index]);
		if (character < 0x21u || character > 0x7Eu)
			printable = false;
	}
	CHECK(printable);
	char small[auth::GENERATED_PASSWORD_SIZE];
	CHECK(auth::create_user_generated("gen2", users::Roles::USER, small, sizeof(small)) == auth::Status::InvalidInput);
	failSave = false;
	auth::logout();
	CHECK(auth::login("gen", password));
	CHECK(auth::current_role() == users::Roles::USER);
}

static char emitted[512];
static size_t emittedLength = 0;

static void capture(const char* text) {
	const size_t length = strlen(text);
	for (size_t index = 0; index < length && emittedLength + 1 < sizeof(emitted); ++index)
		emitted[emittedLength++] = text[index];
	emitted[emittedLength] = '\0';
}

static void clearEmitted() {
	emittedLength = 0;
	emitted[0] = '\0';
}

static void test_shell() {
	resetState();
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	CHECK(auth::login("root", "rootpass"));

	clearEmitted();
	auth_shell::Result result = auth_shell::run("usr --adm --cre --pas bob bobbypass", capture);
	CHECK(result.handled);
	CHECK(!result.logout_requested);
	CHECK(containsText(emitted, "created bob"));
	auth::logout();
	CHECK(auth::login("bob", "bobbypass"));
	auth::logout();
	CHECK(auth::login("root", "rootpass"));

	clearEmitted();
	result = auth_shell::run("usr --adm --cre carol", capture);
	CHECK(result.handled);
	CHECK(containsText(emitted, "password="));
	const char* passwordStart = findText(emitted, "password=");
	CHECK(passwordStart != nullptr);
	char generated[auth::GENERATED_PASSWORD_SIZE + 1] = {};
	if (passwordStart != nullptr) {
		passwordStart += 9;
		for (size_t index = 0; index < auth::GENERATED_PASSWORD_SIZE; ++index)
			generated[index] = passwordStart[index];
		generated[auth::GENERATED_PASSWORD_SIZE] = '\0';
	}
	CHECK(strlen(generated) == auth::GENERATED_PASSWORD_SIZE);
	auth::logout();
	CHECK(auth::login("carol", generated));
	auth::logout();

	CHECK(auth::login("root", "rootpass"));
	clearEmitted();
	result = auth_shell::run("usr --sy --info carol", capture);
	CHECK(result.handled);
	CHECK(containsText(emitted, "name=carol"));
	CHECK(containsText(emitted, "role=USER"));

	clearEmitted();
	result = auth_shell::run("usr --adm --del carol > /acc", capture);
	CHECK(result.handled);
	CHECK(containsText(emitted, "deleted carol"));
	users::User info{};
	CHECK(auth::user_info("carol", info) == auth::Status::NotFound);

	clearEmitted();
	result = auth_shell::run("lg --all", capture);
	CHECK(result.handled);
	CHECK(result.logout_requested);
	CHECK(!auth::isAuthenticated());

	clearEmitted();
	result = auth_shell::run("unknown command", capture);
	CHECK(!result.handled);
	CHECK(emitted[0] == '\0');
}

static void test_persist_accounts() {
	// Accounts created before a volume exists live in RAM only; attaching
	// storage and flushing must write them so the next boot can load them.
	recordCount = 0;
	failSave = false;
	failRemove = false;
	auth::set_salt_source(fixedSalt);
	auth::init(nullptr);
	CHECK(auth::bootstrap("root", "rootpass") == auth::Status::Ok);
	CHECK(recordCount == 0);
	CHECK(auth::isAuthenticated() == false);
	users::set_storage(&storage);
	CHECK(auth::persist_accounts());
	CHECK(recordCount == 1);
	auth::init(&storage);
	size_t count = 0;
	CHECK(auth::user_count(&count));
	CHECK(count == 1);
	CHECK(auth::login("root", "rootpass"));
	auth::logout();
}

static void test_no_password_accounts() {
	resetState();
	CHECK(auth::bootstrap_without_password("boss") == auth::Status::Ok);
	CHECK(auth::bootstrap_without_password("other") == auth::Status::AlreadyExists);
	CHECK(!auth::login("boss", "anything"));     // only an empty password signs in
	CHECK(auth::login("boss", ""));
	CHECK(auth::current_role() == users::Roles::SUPERADMIN);
	CHECK(auth::create_user_without_password("guest", users::Roles::USER) == auth::Status::Ok);
	CHECK(auth::create_user("sam", "longenough", users::Roles::USER) == auth::Status::Ok);
	auth::logout();
	CHECK(auth::login("guest", ""));
	CHECK(auth::create_user_without_password("x", users::Roles::USER) == auth::Status::PermissionDenied);
	auth::logout();
	CHECK(!auth::login("sam", ""));              // accounts with a password still need it
	CHECK(auth::login("sam", "longenough"));
	auth::logout();
	CHECK(!auth::login("nobody", ""));
	CHECK(auth::validate_stored_password(auth::NO_PASSWORD_HASH));
	CHECK(!auth::verify_password("", auth::NO_PASSWORD_HASH));
}

int main() {
	test_no_password_accounts();
	test_sha256_and_pbkdf2();
	test_hash_format();
	test_bootstrap_and_login();
	test_roles_and_crud();
	test_admin_rules();
	test_persistence();
	test_persist_accounts();
	test_storage_failure_rollback();
	test_generated_password();
	test_shell();
	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
