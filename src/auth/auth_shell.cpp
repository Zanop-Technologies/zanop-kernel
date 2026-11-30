#include "auth_shell.hpp"
#include "auth.hpp"
#include "auth_types.hpp"

namespace auth_shell {

	struct Token {
		const char* start;
		size_t length;
	};

	static size_t tokenize(const char* line, Token* tokens, size_t maximum) {
		size_t count = 0;
		size_t position = 0;
		while (line[position] != '\0') {
			while (line[position] == ' ' || line[position] == '\t')
				++position;
			if (line[position] == '\0')
				break;
			const size_t start = position;
			while (line[position] != '\0' && line[position] != ' ' && line[position] != '\t')
				++position;
			if (count < maximum) {
				tokens[count].start = line + start;
				tokens[count].length = position - start;
				++count;
			}
		}
		return count;
	}

	static bool token_equals(const Token& token, const char* text) {
		const size_t length = strlen(text);
		if (token.length != length)
			return false;
		for (size_t index = 0; index < length; ++index) {
			if (token.start[index] != text[index])
				return false;
		}
		return true;
	}

	static bool copy_token(const Token& token, char* output, size_t capacity) {
		if (token.length + 1 > capacity)
			return false;
		memcpy(output, token.start, token.length);
		output[token.length] = '\0';
		return true;
	}

	static size_t append_text(char* buffer, size_t position, size_t capacity, const char* text) {
		const size_t length = strlen(text);
		if (position + length >= capacity)
			return capacity;
		memcpy(buffer + position, text, length);
		return position + length;
	}

	static size_t append_character(char* buffer, size_t position, size_t capacity, char character) {
		if (position + 1 >= capacity)
			return capacity;
		buffer[position] = character;
		return position + 1;
	}

	static size_t append_decimal(char* buffer, size_t position, size_t capacity, uint32_t value) {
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

	static void emit_status(void (*emit)(const char*), auth::Status status) {
		if (emit == nullptr)
			return;
		char message[64];
		size_t position = append_text(message, 0, sizeof(message), "error: ");
		position = append_text(message, position, sizeof(message), auth::status_text(status));
		position = append_character(message, position, sizeof(message), '\n');
		if (position >= sizeof(message))
			position = sizeof(message) - 1;
		message[position] = '\0';
		emit(message);
	}

	static void emit_created(void (*emit)(const char*), const char* userName) {
		if (emit == nullptr)
			return;
		char message[80];
		size_t position = append_text(message, 0, sizeof(message), "created ");
		position = append_text(message, position, sizeof(message), userName);
		position = append_character(message, position, sizeof(message), '\n');
		if (position >= sizeof(message))
			position = sizeof(message) - 1;
		message[position] = '\0';
		emit(message);
	}

	static void emit_generated(void (*emit)(const char*), const char* userName, const char* password) {
		if (emit == nullptr)
			return;
		char message[96];
		size_t position = append_text(message, 0, sizeof(message), "created ");
		position = append_text(message, position, sizeof(message), userName);
		position = append_text(message, position, sizeof(message), " password=");
		position = append_text(message, position, sizeof(message), password);
		position = append_character(message, position, sizeof(message), '\n');
		if (position >= sizeof(message))
			position = sizeof(message) - 1;
		message[position] = '\0';
		emit(message);
	}

	static void emit_deleted(void (*emit)(const char*), const char* userName) {
		if (emit == nullptr)
			return;
		char message[80];
		size_t position = append_text(message, 0, sizeof(message), "deleted ");
		position = append_text(message, position, sizeof(message), userName);
		position = append_character(message, position, sizeof(message), '\n');
		if (position >= sizeof(message))
			position = sizeof(message) - 1;
		message[position] = '\0';
		emit(message);
	}

	static void emit_info(void (*emit)(const char*), const users::User& user) {
		if (emit == nullptr)
			return;
		char message[96];
		size_t position = append_text(message, 0, sizeof(message), "id=");
		position = append_decimal(message, position, sizeof(message), user.userId);
		position = append_text(message, position, sizeof(message), " name=");
		position = append_text(message, position, sizeof(message), user.userName);
		position = append_text(message, position, sizeof(message), " role=");
		const char* role = user.role == users::Roles::ADMIN ? "ADMIN" :
			(user.role == users::Roles::SUPERADMIN ? "SUPERADMIN" : "USER");
		position = append_text(message, position, sizeof(message), role);
		position = append_character(message, position, sizeof(message), '\n');
		if (position >= sizeof(message))
			position = sizeof(message) - 1;
		message[position] = '\0';
		emit(message);
	}

	static void emit_logout(void (*emit)(const char*)) {
		if (emit == nullptr)
			return;
		emit("logged out\n");
	}

	Result run(const char* line, void (*emit)(const char*)) {
		Result result{false, false};
		if (line == nullptr)
			return result;
		Token tokens[8];
		const size_t count = tokenize(line, tokens, 8);
		if (count == 0)
			return result;

		if (token_equals(tokens[0], "lg")) {
			result.handled = true;
			if (count == 1 || (count == 2 && token_equals(tokens[1], "--all"))) {
				auth::logout();
				result.logout_requested = true;
				emit_logout(emit);
			} else {
				emit_status(emit, auth::Status::InvalidInput);
			}
			return result;
		}

		if (!token_equals(tokens[0], "usr"))
			return result;
		result.handled = true;
		if (count < 3) {
			emit_status(emit, auth::Status::InvalidInput);
			return result;
		}

		if (token_equals(tokens[1], "--adm")) {
			if (token_equals(tokens[2], "--cre")) {
				char userName[64];
				if (count > 3 && token_equals(tokens[3], "--pas")) {
					char password[256];
					if (count != 6 || !copy_token(tokens[4], userName, sizeof(userName)) ||
						!copy_token(tokens[5], password, sizeof(password))) {
						emit_status(emit, auth::Status::InvalidInput);
						return result;
					}
					const auth::Status status = auth::create_user(userName, password, users::Roles::USER);
					if (status == auth::Status::Ok)
						emit_created(emit, userName);
					else
						emit_status(emit, status);
				} else {
					if (count != 4 || !copy_token(tokens[3], userName, sizeof(userName))) {
						emit_status(emit, auth::Status::InvalidInput);
						return result;
					}
					char generated[auth::GENERATED_PASSWORD_SIZE + 1];
					const auth::Status status = auth::create_user_generated(userName,
						users::Roles::USER, generated, sizeof(generated));
					if (status == auth::Status::Ok)
						emit_generated(emit, userName, generated);
					else
						emit_status(emit, status);
				}
				return result;
			}
			if (token_equals(tokens[2], "--del")) {
				char userName[64];
				if (count < 4 || !copy_token(tokens[3], userName, sizeof(userName))) {
					emit_status(emit, auth::Status::InvalidInput);
					return result;
				}
				if (count > 4) {
					if (count != 6 || !token_equals(tokens[4], ">") ||
						!token_equals(tokens[5], "/acc")) {
						emit_status(emit, auth::Status::InvalidInput);
						return result;
					}
				}
				const auth::Status status = auth::delete_user(userName);
				if (status == auth::Status::Ok)
					emit_deleted(emit, userName);
				else
					emit_status(emit, status);
				return result;
			}
			emit_status(emit, auth::Status::InvalidInput);
			return result;
		}

		if (token_equals(tokens[1], "--sy")) {
			if (token_equals(tokens[2], "--info")) {
				char userName[64];
				if (count != 4 || !copy_token(tokens[3], userName, sizeof(userName))) {
					emit_status(emit, auth::Status::InvalidInput);
					return result;
				}
				users::User user{};
				const auth::Status status = auth::user_info(userName, user);
				if (status == auth::Status::Ok)
					emit_info(emit, user);
				else
					emit_status(emit, status);
				return result;
			}
			emit_status(emit, auth::Status::InvalidInput);
			return result;
		}

		emit_status(emit, auth::Status::InvalidInput);
		return result;
	}

}
