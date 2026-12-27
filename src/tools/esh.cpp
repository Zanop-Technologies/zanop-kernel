// In-kernel .esh script interpreter (see esh.hpp).
//
// A small bash-flavoured script language for ECMXS shell scripts: statements
// run ECMXS commands (through the exec callback), and variables are declared
// with a typed `def(str|int|bool|null|array) name=content` statement.
//
// Implementation: the source is split into statements (newline or `;`
// outside quotes/comments), then executed by a recursive walker that matches
// the block words (if/then/elif/else/fi, for/do/done, while/do/done). Values
// live in fixed-size storage reset on every run; there is no heap.
#include "esh.hpp"
#include "../types.hpp"
#include "../fs/fs.hpp"
#include "../memory/allocator.hpp"

namespace KTools {
namespace {

PrintFn say = nullptr;      // output sink

// --- small helpers ------------------------------------------------------------

size_t slen(const char* s) { size_t n = 0; while (s[n]) ++n; return n; }
bool str_eq(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && a[i] == b[i]) ++i;
    return a[i] == b[i];
}
bool str_starts(const char* s, const char* prefix) {
    size_t i = 0;
    while (prefix[i]) { if (s[i] != prefix[i]) return false; ++i; }
    return true;
}
void copy_str(char* dst, const char* src, size_t cap) {
    size_t i = 0;
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; ++i; }
    dst[i] = 0;
}
void append_str(char* dst, size_t cap, const char* src) {
    size_t o = slen(dst);
    size_t i = 0;
    while (o + 1 < cap && src[i]) dst[o++] = src[i++];
    dst[o] = 0;
}
void append_char(char* dst, size_t cap, char c) {
    size_t o = slen(dst);
    if (o + 1 < cap) { dst[o++] = c; dst[o] = 0; }
}
void append_int(char* dst, size_t cap, long long x) {
    char d[24]; int n = 0;
    const bool neg = x < 0;
    unsigned long long u = neg ? 0ull - static_cast<unsigned long long>(x)
                               : static_cast<unsigned long long>(x);
    do { d[n++] = static_cast<char>('0' + u % 10); u /= 10; } while (u);
    size_t o = slen(dst);
    if (neg && o + 1 < cap) dst[o++] = '-';
    for (int i = n - 1; i >= 0 && o + 1 < cap; --i) dst[o++] = d[i];
    dst[o] = 0;
}
bool parse_ll(const char* s, long long& out) {
    while (*s == ' ' || *s == '\t') ++s;
    bool neg = false;
    if (*s == '-') { neg = true; ++s; }
    else if (*s == '+') ++s;
    if (*s < '0' || *s > '9') return false;
    long long v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); ++s; }
    while (*s == ' ' || *s == '\t') ++s;
    if (*s) return false;
    out = neg ? -v : v;
    return true;
}
bool is_space(char c) { return c == ' ' || c == '\t'; }
void trim(const char* src, char* dst, size_t cap) {
    size_t a = 0;
    while (src[a] && is_space(src[a])) ++a;
    size_t b = slen(src);
    while (b > a && is_space(src[b - 1])) --b;
    size_t n = b - a;
    if (n >= cap) n = cap - 1;
    for (size_t i = 0; i < n; ++i) dst[i] = src[a + i];
    dst[n] = 0;
}
void say_line(const char* s) { if (say) { say(s); say("\n"); } }


// --- variables ----------------------------------------------------------------

enum class VarType { Str, Int, Bool, Null, Array };
constexpr size_t VAR_NAME = 32;
constexpr size_t VAR_TEXT = 256;
constexpr size_t ARG_LEN = 256;
constexpr size_t ARG_MAX = 32;
constexpr size_t ARRAY_MAX = 32;
constexpr size_t VAR_MAX = 64;

struct Var {
    char name[VAR_NAME];
    VarType type;
    bool b;
    long long i;
    char text[VAR_TEXT];
    char items[ARRAY_MAX][ARG_LEN];
    size_t item_count;
};

Var vars[VAR_MAX];
size_t var_count = 0;
EshExecFn run_cmd = nullptr;
void* run_ctx = nullptr;
int last_status = 0;
int pos_argc = 0;
const char* const* pos_argv = nullptr;

Var* find_var(const char* name) {
    for (size_t i = 0; i < var_count; ++i)
        if (str_eq(vars[i].name, name)) return &vars[i];
    return nullptr;
}

// Small integer expression evaluator for `def(int) x=<expr>` and $((...)):
// + - * / % with parentheses and unary +/-, operands are decimal integers
// or $name references. Returns false on a syntax error or division by zero.
struct Arith {
    const char* p;
    bool ok;
    void skip() { while (*p == ' ' || *p == '\t') ++p; }
    bool is_word(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_';
    }
    long long primary();
    long long unary();
    long long term();
    long long expr();
};

long long Arith::primary() {
    skip();
    if (*p == '(') { ++p; long long v = expr(); skip(); if (*p == ')') ++p; else ok = false; return v; }
    if (*p == '$') {
        ++p; skip();
        char name[32]; size_t n = 0;
        while (is_word(*p) && n + 1 < sizeof(name)) name[n++] = *p++;
        name[n] = 0;
        Var* v = find_var(name);
        if (v && v->type == VarType::Int) return v->i;
        long long x = 0; bool isx = false;
        if (v && v->type == VarType::Str) isx = parse_ll(v->text, x);
        if (isx) return x;
        ok = false; return 0;
    }
    if (*p >= '0' && *p <= '9') {
        long long v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); ++p; }
        return v;
    }
    ok = false; return 0;
}
long long Arith::unary() {
    skip();
    if (*p == '-') { ++p; return -unary(); }
    if (*p == '+') { ++p; return unary(); }
    return primary();
}
long long Arith::term() {
    long long v = unary();
    for (;;) {
        skip();
        if (*p == '*') { ++p; v *= unary(); }
        else if (*p == '/') { ++p; long long d = unary(); if (d == 0) { ok = false; return 0; } v /= d; }
        else if (*p == '%') { ++p; long long d = unary(); if (d == 0) { ok = false; return 0; } v %= d; }
        else break;
    }
    return v;
}
long long Arith::expr() {
    long long v = term();
    for (;;) {
        skip();
        if (*p == '+') { ++p; v += term(); }
        else if (*p == '-') { ++p; v -= term(); }
        else break;
    }
    return v;
}

bool eval_arith(const char* s, long long& out) {
    Arith a{s, true};
    const long long v = a.expr();
    a.skip();
    if (!a.ok || *a.p) return false;
    out = v;
    return true;
}

// --- expansion ----------------------------------------------------------------

void expand_var(const char* name, char* out, size_t cap) {
    if (str_eq(name, "?")) { append_int(out, cap, last_status); return; }
    if (str_eq(name, "#")) { append_int(out, cap, pos_argc); return; }
    if (str_eq(name, "@") || str_eq(name, "*")) {
        for (int i = 0; i < pos_argc; ++i) {
            if (i) append_char(out, cap, ' ');
            append_str(out, cap, pos_argv[i]);
        }
        return;
    }
    Var* v = find_var(name);
    if (!v) return;
    switch (v->type) {
    case VarType::Str:  append_str(out, cap, v->text); break;
    case VarType::Int:  append_int(out, cap, v->i); break;
    case VarType::Bool: append_str(out, cap, v->b ? "true" : "false"); break;
    case VarType::Null: break;
    case VarType::Array:
        for (size_t i = 0; i < v->item_count; ++i) {
            if (i) append_char(out, cap, ' ');
            append_str(out, cap, v->items[i]);
        }
        break;
    }
}

// Expands $name, ${name}, ${name[n]}, $? and $# in `src` into `out`.
// Single quotes copy verbatim; double quotes are stripped and expand;
// backslash escapes the next character.
void expand(const char* src, char* out, size_t cap) {
    out[0] = 0;
    bool in_single = false;
    size_t i = 0;
    while (src[i]) {
        char c = src[i];
        if (in_single) {
            if (c == '\'') { in_single = false; ++i; continue; }
            append_char(out, cap, c); ++i; continue;
        }
        if (c == '\\' && src[i + 1]) { append_char(out, cap, src[i + 1]); i += 2; continue; }
        if (c == '\'') { in_single = true; ++i; continue; }
        if (c == '"') { ++i; continue; }
        if (c == '$' && src[i + 1] == '(' && src[i + 2] == '(') {
            // $((arithmetic))
            size_t j = i + 3;
            char inner[VAR_TEXT]; size_t t = 0;
            int depth = 0;
            while (src[j] && t + 1 < sizeof(inner)) {
                if (src[j] == '(') { ++depth; inner[t++] = src[j++]; continue; }
                if (src[j] == ')' && depth > 0) { --depth; inner[t++] = src[j++]; continue; }
                if (src[j] == ')' && src[j + 1] == ')') break;
                inner[t++] = src[j++];
            }
            inner[t] = 0;
            if (src[j] == ')' && src[j + 1] == ')') j += 2;
            char inner_exp[VAR_TEXT];
            expand(inner, inner_exp, sizeof(inner_exp));
            long long value = 0;
            if (eval_arith(inner_exp, value)) append_int(out, cap, value);
            else { say_line("esh: arithmetic error"); last_status = 1; }
            i = j;
            continue;
        }
        if (c == '$' && src[i + 1] == '{') {
            size_t j = i + 2;
            char name[VAR_NAME]; size_t n = 0;
            while (src[j] && src[j] != '}' && n + 1 < VAR_NAME) name[n++] = src[j++];
            name[n] = 0;
            if (src[j] != '}' || !n) { append_char(out, cap, c); ++i; continue; }
            char* br = nullptr;
            for (size_t k = 0; name[k]; ++k) if (name[k] == '[') { br = name + k; break; }
            if (br) {
                *br = 0;
                Var* v = find_var(name);
                long long idx = 0;
                char idx_text[16]; size_t t = 0;
                const char* q = br + 1;
                while (*q && *q != ']' && t + 1 < sizeof(idx_text)) idx_text[t++] = *q++;
                idx_text[t] = 0;
                if (v && v->type == VarType::Array && parse_ll(idx_text, idx) &&
                    idx >= 0 && static_cast<size_t>(idx) < v->item_count)
                    append_str(out, cap, v->items[idx]);
            } else {
                expand_var(name, out, cap);
            }
            i = j + 1;
            continue;
        }
        if (c == '$' && src[i + 1]) {
            if (src[i + 1] == '?') { expand_var("?", out, cap); i += 2; continue; }
            if (src[i + 1] == '#' || src[i + 1] == '@' || src[i + 1] == '*') {
                expand_var(src + i + 1, out, cap);
                i += 2; continue;
            }
            size_t j = i + 1;
            if ((src[j] >= 'A' && src[j] <= 'Z') || (src[j] >= 'a' && src[j] <= 'z') || src[j] == '_') {
                size_t start = j;
                while (src[j] && ((src[j] >= 'A' && src[j] <= 'Z') || (src[j] >= 'a' && src[j] <= 'z') ||
                                  (src[j] >= '0' && src[j] <= '9') || src[j] == '_')) ++j;
                char name[VAR_NAME];
                size_t len = j - start; if (len >= VAR_NAME) len = VAR_NAME - 1;
                for (size_t k = 0; k < len; ++k) name[k] = src[start + k];
                name[len] = 0;
                expand_var(name, out, cap);
                i = j; continue;
            }
        }
        append_char(out, cap, c); ++i;
    }
}

// --- statement splitting -------------------------------------------------------

struct Stmt {
    char text[VAR_TEXT];
};
constexpr size_t STMT_MAX = 512;
Stmt stmts[STMT_MAX];
size_t stmt_count = 0;
char source_copy[16384];

void add_stmt(const char* start, size_t len) {
    if (stmt_count >= STMT_MAX) return;
    char raw[VAR_TEXT];
    size_t n = len < VAR_TEXT - 1 ? len : VAR_TEXT - 1;
    for (size_t i = 0; i < n; ++i) raw[i] = start[i];
    raw[n] = 0;
    char text[VAR_TEXT];
    trim(raw, text, VAR_TEXT);
    if (!text[0]) return;
    // A block keyword may share a statement with the start of its body, e.g.
    // `then echo hi` or `do echo hi`; split the keyword off as its own
    // statement so the block matching sees it on its own.
    static const char* const keywords[] = {"then", "do", "else"};
    for (const char* kw : keywords) {
        size_t k = slen(kw);
        bool match = true;
        for (size_t i = 0; i < k; ++i) if (text[i] != kw[i]) { match = false; break; }
        if (match && is_space(text[k])) {
            copy_str(stmts[stmt_count].text, kw, VAR_TEXT);
            ++stmt_count;
            char rest[VAR_TEXT];
            trim(text + k + 1, rest, VAR_TEXT);
            if (rest[0] && stmt_count < STMT_MAX) {
                copy_str(stmts[stmt_count].text, rest, VAR_TEXT);
                ++stmt_count;
            }
            return;
        }
    }
    copy_str(stmts[stmt_count].text, text, VAR_TEXT);
    ++stmt_count;
}

void split_statements(const char* src) {
    stmt_count = 0;
    size_t len = slen(src);
    if (len >= sizeof(source_copy)) len = sizeof(source_copy) - 1;
    for (size_t i = 0; i < len; ++i) source_copy[i] = src[i];
    source_copy[len] = 0;

    const char* p = source_copy;
    const char* start = p;
    bool in_single = false, in_double = false;
    while (*p) {
        char c = *p;
        if (in_single) { if (c == '\'') in_single = false; ++p; continue; }
        if (c == '\\' && p[1]) { p += 2; continue; }
        if (c == '\'') { in_single = true; ++p; continue; }
        if (c == '"') { in_double = !in_double; ++p; continue; }
        if (c == '#' && !in_double) {
            // Comment: the statement ends before '#'; skip to the newline.
            add_stmt(start, static_cast<size_t>(p - start));
            while (*p && *p != '\n') ++p;
            if (*p == '\n') ++p;
            start = p;
            continue;
        }
        if (!in_double && (c == '\n' || c == ';')) {
            add_stmt(start, static_cast<size_t>(p - start));
            ++p;
            start = p;
            continue;
        }
        ++p;
    }
    add_stmt(start, static_cast<size_t>(p - start));
}

// --- words / statements ---------------------------------------------------------

// Splits `s` on whitespace into words (keeping quotes for later expansion).
// Each word is variable-expanded. Quotes are removed.
int split_words(const char* s, char out[][ARG_LEN], size_t max_words) {
    int n = 0;
    size_t i = 0;
    while (s[i]) {
        while (s[i] && is_space(s[i])) ++i;
        if (!s[i]) break;
        if (n >= static_cast<int>(max_words)) break;
        char raw[ARG_LEN]; size_t r = 0;
        bool in_single = false, in_double = false;
        while (s[i]) {
            char c = s[i];
            if (in_single) {
                if (c == '\'') in_single = false;
                else if (r + 1 < ARG_LEN) raw[r++] = c;
                ++i; continue;
            }
            if (c == '\\' && s[i + 1]) { if (r + 1 < ARG_LEN) raw[r++] = s[i + 1]; i += 2; continue; }
            if (c == '\'') { in_single = true; ++i; continue; }
            if (c == '"') { in_double = !in_double; ++i; continue; }
            if (!in_double && is_space(c)) break;
            if (r + 1 < ARG_LEN) raw[r++] = c;
            ++i;
        }
        raw[r] = 0;
        expand(raw, out[n], ARG_LEN);
        ++n;
    }
    return n;
}

// True when `s` is exactly the word `word` (spaces allowed after).
bool stmt_is(const char* s, const char* word) {
    size_t i = 0;
    while (word[i] && s[i] == word[i]) ++i;
    if (word[i]) return false;
    while (s[i] && is_space(s[i])) ++i;
    return s[i] == 0;
}
// True when `s` starts with `word` followed by a space/tab.
bool stmt_starts_word(const char* s, const char* word) {
    size_t i = 0;
    while (word[i] && s[i] == word[i]) ++i;
    if (word[i]) return false;
    return s[i] == 0 || is_space(s[i]);
}


// --- execution ------------------------------------------------------------------

enum class Flow { Normal, Break, Continue, Exit };
struct ExecResult { Flow flow = Flow::Normal; int exit_code = 0; };

void exec_simple(const char* stmt);
bool eval_cond(const char* cond);
void run_range(size_t begin, size_t end, ExecResult& result);

// True when the statement opens a nested block (if/for/while), false for the
// closers (fi/done).
bool is_block_open(const char* s) {
    return stmt_starts_word(s, "if") || stmt_starts_word(s, "for") ||
           stmt_starts_word(s, "while");
}
bool is_block_close(const char* s) {
    return stmt_is(s, "fi") || stmt_is(s, "done");
}

// Finds the first statement in [start, end) at nesting depth 0 that is exactly
// `word` (e.g. "then", "fi", "do", "done"); `end` when not found.
size_t find_top_level(size_t start, size_t end, const char* word) {
    int depth = 0;
    for (size_t i = start; i < end; ++i) {
        const char* s = stmts[i].text;
        if (depth == 0 && stmt_is(s, word)) return i;
        if (is_block_open(s)) ++depth;
        else if (is_block_close(s) && depth > 0) --depth;
    }
    return end;
}

// Finds the first statement in [start, end) at nesting depth 0 that is an
// elif/else branch delimiter; `end` when none.
size_t find_branch_delim(size_t start, size_t end) {
    int depth = 0;
    for (size_t i = start; i < end; ++i) {
        const char* s = stmts[i].text;
        if (depth == 0) {
            if (stmt_is(s, "else") || stmt_starts_word(s, "elif")) return i;
        }
        if (is_block_open(s)) ++depth;
        else if (is_block_close(s) && depth > 0) --depth;
    }
    return end;
}

// Evaluates a condition: `true`/`false`, a bool variable, a comparison
// (string =, ==, != and integer -eq...-ge), a file test (-f, -d) or a command
// (exit status 0 is true).
bool eval_cond(const char* cond) {
    char words[ARG_MAX][ARG_LEN];
    const int n = split_words(cond, words, ARG_MAX);
    if (n == 0) return false;
    if (n == 1) {
        if (str_eq(words[0], "true")) return true;
        if (str_eq(words[0], "false")) return false;
        Var* v = find_var(words[0]);
        if (v && v->type == VarType::Bool) return v->b;
        char cmd[VAR_TEXT];
        copy_str(cmd, words[0], sizeof(cmd));
        exec_simple(cmd);
        return last_status == 0;
    }
    if (n == 2 && words[0][0] == '-' && words[0][1] && !words[0][2]) {
        char path[VAR_TEXT];
        copy_str(path, words[1], sizeof(path));
        if (str_eq(words[0], "-f")) { size_t sz; return FS::file_size(path, sz); }
        if (str_eq(words[0], "-d")) return FS::is_directory(path);
    }
    if (n == 3) {
        const char* a = words[0];
        const char* op = words[1];
        const char* b = words[2];
        if (str_eq(op, "=") || str_eq(op, "==")) return str_eq(a, b);
        if (str_eq(op, "!=")) return !str_eq(a, b);
        long long x = 0, y = 0;
        if (parse_ll(a, x) && parse_ll(b, y)) {
            if (str_eq(op, "-eq")) return x == y;
            if (str_eq(op, "-ne")) return x != y;
            if (str_eq(op, "-lt")) return x < y;
            if (str_eq(op, "-le")) return x <= y;
            if (str_eq(op, "-gt")) return x > y;
            if (str_eq(op, "-ge")) return x >= y;
        }
    }
    return false;
}

void do_def(const char* rest) {
    const char* p = rest;
    char type[16]; size_t t = 0;
    while (*p && *p != ')' && t + 1 < sizeof(type)) type[t++] = *p++;
    type[t] = 0;
    if (*p == ')') ++p;
    while (is_space(*p)) ++p;
    char name[VAR_NAME]; size_t n = 0;
    while (*p && *p != '=' && !is_space(*p) && n + 1 < VAR_NAME) name[n++] = *p++;
    name[n] = 0;
    while (is_space(*p)) ++p;
    if (*p != '=') { say_line("esh: def needs name=content"); last_status = 1; return; }
    ++p;
    while (is_space(*p)) ++p;
    char expanded[VAR_TEXT];
    expand(p, expanded, sizeof(expanded));
    trim(expanded, expanded, sizeof(expanded));

    VarType vt;
    if (str_eq(type, "str")) vt = VarType::Str;
    else if (str_eq(type, "int")) vt = VarType::Int;
    else if (str_eq(type, "bool")) vt = VarType::Bool;
    else if (str_eq(type, "null")) vt = VarType::Null;
    else if (str_eq(type, "array")) vt = VarType::Array;
    else { say_line("esh: unknown variable type"); last_status = 1; return; }

    Var* v = find_var(name);
    if (!v) {
        if (var_count >= VAR_MAX) { say_line("esh: too many variables"); last_status = 1; return; }
        v = &vars[var_count++];
        copy_str(v->name, name, VAR_NAME);
    }
    v->type = vt;
    v->b = false;
    v->i = 0;
    v->text[0] = 0;
    v->item_count = 0;

    switch (vt) {
    case VarType::Str:
        copy_str(v->text, expanded, VAR_TEXT);
        break;
    case VarType::Int: {
        long long x = 0;
        if (!eval_arith(expanded, x)) { say_line("esh: int value is not an integer expression"); last_status = 1; return; }
        v->i = x;
        break;
    }
    case VarType::Bool:
        if (str_eq(expanded, "true")) v->b = true;
        else if (str_eq(expanded, "false")) v->b = false;
        else { say_line("esh: bool value must be true or false"); last_status = 1; return; }
        break;
    case VarType::Null:
        if (expanded[0] && !str_eq(expanded, "null")) { say_line("esh: null value must be empty or null"); last_status = 1; return; }
        break;
    case VarType::Array: {
        const char* s = expanded;
        size_t end = slen(s);
        if (end >= 2 && ((s[0] == '(' && s[end - 1] == ')') || (s[0] == '[' && s[end - 1] == ']'))) {
            s += 1; end -= 2;
        }
        char tmp[VAR_TEXT]; size_t k = 0;
        for (size_t q = 0; q < end && k + 1 < sizeof(tmp); ++q) tmp[k++] = s[q];
        tmp[k] = 0;
        char items[ARG_MAX][ARG_LEN];
        int cnt = split_words(tmp, items, ARG_MAX);
        for (int q = 0; q < cnt && v->item_count < ARRAY_MAX; ++q) {
            copy_str(v->items[v->item_count], items[q], ARG_LEN);
            ++v->item_count;
        }
        break;
    }
    }
    last_status = 0;
}

void exec_simple(const char* stmt) {
    char trimmed[VAR_TEXT];
    trim(stmt, trimmed, sizeof(trimmed));
    if (!trimmed[0]) return;
    if (str_eq(trimmed, "true")) { last_status = 0; return; }
    if (str_eq(trimmed, "false")) { last_status = 1; return; }
    if (str_starts(trimmed, "def(")) { do_def(trimmed + 4); return; }
    char expanded[VAR_TEXT];
    expand(trimmed, expanded, sizeof(expanded));
    trim(expanded, expanded, sizeof(expanded));
    if (!expanded[0]) return;
    if (run_cmd) last_status = run_cmd(expanded, run_ctx);
    else last_status = 1;
}

// Accumulates the condition text: the remainder of the keyword statement plus
// any following statements up to `then_i`.
void collect_condition(const char* first_word_stmt, size_t after_index, size_t then_i,
                       char* out, size_t cap) {
    out[0] = 0;
    const char* rest = first_word_stmt;
    while (*rest && !is_space(*rest)) ++rest;   // skip the keyword
    while (is_space(*rest)) ++rest;
    copy_str(out, rest, cap);
    for (size_t q = after_index; q < then_i; ++q) {
        if (out[0]) append_char(out, cap, ' ');
        append_str(out, cap, stmts[q].text);
    }
}

// Executes an `if` block starting at statement index i. Returns the index just
// past the matching `fi`.
size_t run_if(size_t i, size_t end, ExecResult& result) {
    // Find the `then` that opens the first branch.
    size_t then_i = find_top_level(i + 1, end, "then");
    if (then_i >= end) { say_line("esh: if without then"); return end; }
    size_t fi_i = find_top_level(then_i + 1, end, "fi");
    if (fi_i >= end) { say_line("esh: if without fi"); return end; }

    char cond[VAR_TEXT];
    collect_condition(stmts[i].text, i + 1, then_i, cond, sizeof(cond));

    // Walk the branches between the first `then` and `fi`.
    size_t branch_start = then_i + 1;
    bool taken = false;
    while (true) {
        size_t delim = find_branch_delim(branch_start, fi_i);
        if (!taken && eval_cond(cond)) {
            run_range(branch_start, delim, result);
            if (result.flow != Flow::Normal) return fi_i + 1;
            taken = true;
        }
        if (delim >= fi_i) break;
        // At a delimiter: elif or else.
        const char* d = stmts[delim].text;
        if (stmt_is(d, "else")) {
            size_t else_end = find_branch_delim(delim + 1, fi_i);
            if (!taken) {
                run_range(delim + 1, fi_i, result);
                if (result.flow != Flow::Normal) return fi_i + 1;
            }
            (void)else_end;
            break;
        }
        // elif: find its `then`
        size_t elif_then = find_top_level(delim + 1, fi_i, "then");
        if (elif_then >= fi_i) { say_line("esh: elif without then"); break; }
        collect_condition(d, delim + 1, elif_then, cond, sizeof(cond));
        branch_start = elif_then + 1;
    }
    return fi_i + 1;
}

// Executes a `for var in words; do ... done` at statement index i. Returns the
// index past `done`.
size_t run_for(size_t i, size_t end, ExecResult& result) {
    char words[ARG_MAX][ARG_LEN];
    const int n = split_words(stmts[i].text, words, ARG_MAX);
    if (n < 4 || !str_eq(words[2], "in")) {
        say_line("esh: for needs: for var in words...; do ... done");
        return i + 1;
    }
    char var_name[VAR_NAME];
    copy_str(var_name, words[1], sizeof(var_name));
    size_t do_i = find_top_level(i + 1, end, "do");
    if (do_i >= end) { say_line("esh: for without do"); return end; }
    size_t done_i = find_top_level(do_i + 1, end, "done");
    if (done_i >= end) { say_line("esh: for without done"); return end; }

    // The expanded value words may contain spaces (e.g. from an array or a
    // scalar holding several words), so split the whole rest on whitespace.
    char rest[VAR_TEXT]; rest[0] = 0;
    for (int q = 3; q < n; ++q) {
        if (rest[0]) append_char(rest, sizeof(rest), ' ');
        append_str(rest, sizeof(rest), words[q]);
    }
    char items[ARG_MAX][ARG_LEN];
    const int item_count = split_words(rest, items, ARG_MAX);

    for (int q = 0; q < item_count; ++q) {
        Var* v = find_var(var_name);
        if (!v) {
            if (var_count >= VAR_MAX) { say_line("esh: too many variables"); break; }
            v = &vars[var_count++];
            copy_str(v->name, var_name, VAR_NAME);
        }
        v->type = VarType::Str;
        copy_str(v->text, items[q], VAR_TEXT);
        v->item_count = 0; v->i = 0; v->b = false;
        ExecResult inner;
        run_range(do_i + 1, done_i, inner);
        if (inner.flow == Flow::Exit) { result = inner; break; }
        if (inner.flow == Flow::Break) break;
    }
    (void)var_name;
    return done_i + 1;
}

// Executes a `while cond; do ... done` at statement index i. Returns the index
// past `done`.
size_t run_while(size_t i, size_t end, ExecResult& result) {
    size_t do_i = find_top_level(i + 1, end, "do");
    if (do_i >= end) { say_line("esh: while without do"); return end; }
    size_t done_i = find_top_level(do_i + 1, end, "done");
    if (done_i >= end) { say_line("esh: while without done"); return end; }

    char cond[VAR_TEXT];
    collect_condition(stmts[i].text, i + 1, do_i, cond, sizeof(cond));
    int guard = 0;
    while (eval_cond(cond)) {
        if (++guard > 100000) { say_line("esh: while loop limit"); break; }
        ExecResult inner;
        run_range(do_i + 1, done_i, inner);
        if (inner.flow == Flow::Exit) { result = inner; break; }
        if (inner.flow == Flow::Break) break;
    }
    return done_i + 1;
}

// Executes statements [begin, end). Handles nested blocks.
void run_range(size_t begin, size_t end, ExecResult& result) {
    size_t i = begin;
    while (i < end && result.flow == Flow::Normal) {
        const char* s = stmts[i].text;

        if (stmt_is(s, "break")) { result.flow = Flow::Break; return; }
        if (stmt_is(s, "continue")) { result.flow = Flow::Continue; return; }
        if (stmt_is(s, "exit") || stmt_starts_word(s, "exit")) {
            char w[ARG_MAX][ARG_LEN];
            int n = split_words(s, w, ARG_MAX);
            long long code = last_status;
            if (n >= 2) parse_ll(w[1], code);
            result.flow = Flow::Exit;
            result.exit_code = static_cast<int>(code);
            return;
        }
        if (stmt_starts_word(s, "if")) { i = run_if(i, end, result); continue; }
        if (stmt_starts_word(s, "for")) { i = run_for(i, end, result); continue; }
        if (stmt_starts_word(s, "while")) { i = run_while(i, end, result); continue; }

        exec_simple(s);
        ++i;
    }
}

} // namespace

int esh_run_source(const char* source, PrintFn out, EshExecFn exec, void* ctx) {
    say = out;
    run_cmd = exec;
    run_ctx = ctx;
    var_count = 0;
    last_status = 0;
    split_statements(source);
    ExecResult result;
    run_range(0, stmt_count, result);
    if (result.flow == Flow::Exit) return result.exit_code;
    return last_status;
}

int esh_main(int argc, const char* const* argv, PrintFn out, EshExecFn exec,
             void* ctx, const char* cwd) {
    if (argc < 2) { if (out) { out("usage: run -s <script.esh> [args...]"); out("\n"); } return 2; }
    char path[64];
    if (argv[1][0] == '/' || !cwd) copy_str(path, argv[1], sizeof(path));
    else {
        size_t c = slen(cwd);
        if (c >= sizeof(path)) c = sizeof(path) - 1;
        for (size_t i = 0; i < c; ++i) path[i] = cwd[i];
        path[c] = 0;
        if (c > 1) append_char(path, sizeof(path), '/');
        append_str(path, sizeof(path), argv[1]);
    }
    size_t size = 0;
    if (!FS::file_size(path, size) || size == 0) {
        if (out) { out("run -s: cannot read script: "); out(path); out("\n"); }
        return 1;
    }
    char* buf = static_cast<char*>(Memory::allocate(size + 1, 1));
    if (!buf) { if (out) { out("run -s: out of memory"); out("\n"); } return 1; }
    size_t got = 0;
    if (!FS::read_file(path, reinterpret_cast<uint8_t*>(buf), size, got)) {
        Memory::deallocate(buf);
        if (out) { out("run -s: read failed"); out("\n"); }
        return 1;
    }
    buf[got] = 0;
    pos_argc = argc - 2;
    pos_argv = argv + 2;
    const int rc = esh_run_source(buf, out, exec, ctx);
    Memory::deallocate(buf);
    return rc;
}

} // namespace KTools
