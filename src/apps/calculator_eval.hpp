#pragma once

namespace Calculator {
inline bool evaluate(const char* expression, int& result) {
    constexpr long long max_value = __INT_MAX__;
    constexpr long long min_value = -max_value - 1;
    const char* cursor = expression;
    auto parse = [&cursor](long long& value) {
        if (*cursor < '0' || *cursor > '9') return false;
        value = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            value = value * 10 + (*cursor++ - '0');
            if (value > __INT_MAX__) return false;
        }
        return true;
    };
    long long left, right;
    if (!parse(left)) return false;
    const char op = *cursor++;
    if (op != '+' && op != '-' && op != '*' && op != '/') return false;
    if (!parse(right) || *cursor != '\0') return false;
    switch (op) {
        case '+': left += right; break;
        case '-': left -= right; break;
        case '*': left *= right; break;
        case '/':
            if (right == 0) return false;
            left /= right;
            break;
    }
    if (left < min_value || left > max_value) return false;
    result = static_cast<int>(left);
    return true;
}
}
