// In-kernel Python compatibility layer (see kpy.hpp).
//
// A tree-walking interpreter over a Memory::allocate-backed heap: tokenizer
// (with INDENT/DEDENT), recursive-descent parser, and evaluator for a
// practical Python 3 subset. Strings live in a bump arena and lists in a
// fixed pool; everything is reset per run. Control flow (break/continue/
// return) travels through a Flow out-parameter. Python exceptions -- raised by
// the interpreter itself or by `raise` -- are recorded in `pending` and leave
// through guard_escape() (kguard.hpp; the kernel has no C++ exceptions). A
// `try` statement runs its suites under guard_run() and matches what escaped
// against its `except` clauses.
#include "kpy.hpp"
#include "kguard.hpp"
#include "../types.hpp"
#include "../fs/fs.hpp"
#include "../memory/allocator.hpp"
#include "../terminal.hpp"
#include "../arch/x86_64/timer.hpp"

namespace KTools {
namespace {

// --- small helpers ------------------------------------------------------------

size_t slen(const char* s) { size_t n = 0; while (s[n]) ++n; return n; }

PrintFn say = nullptr;   // console output, set by py_main
bool str_eq(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && a[i] == b[i]) ++i;
    return a[i] == b[i];
}
int str_cmp(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && a[i] == b[i]) ++i;
    return static_cast<int>(static_cast<unsigned char>(a[i])) -
           static_cast<int>(static_cast<unsigned char>(b[i]));
}
void copy_str(char* dst, const char* src, size_t cap) {
    size_t i = 0;
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; ++i; }
    dst[i] = 0;
}
long long parse_ll(const char* s) {
    long long r = 0; bool neg = s[0] == '-';
    for (size_t i = neg ? 1 : 0; s[i] >= '0' && s[i] <= '9'; ++i) r = r * 10 + (s[i] - '0');
    return neg ? -r : r;
}

void append_num(long long x, char* out, size_t cap) {
    char d[24]; int n = 0;
    const bool neg = x < 0;
    unsigned long long u = neg ? 0ull - static_cast<unsigned long long>(x)
                               : static_cast<unsigned long long>(x);
    do { d[n++] = static_cast<char>('0' + u % 10); u /= 10; } while (u);
    size_t o = slen(out);
    if (neg && o + 1 < cap) out[o++] = '-';
    for (int i = n - 1; i >= 0 && o + 1 < cap; --i) out[o++] = d[i];
    out[o] = 0;
}

long long floor_div(long long a, long long b) {
    long long q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}
double floor_d(double x) {
    // From 2^52 on every double is whole; this also passes nan and inf through.
    if (!(x > -4503599627370496.0 && x < 4503599627370496.0)) return x;
    long long t = static_cast<long long>(x);
    double d = static_cast<double>(t);
    return d > x ? d - 1.0 : d;
}

// Decimal text ("12", "-3.25", ".5") to double; no exponents.
double parse_double(const char* s) {
    bool neg = *s == '-';
    if (neg || *s == '+') ++s;
    double r = 0;
    while (*s >= '0' && *s <= '9') r = r * 10 + (*s++ - '0');
    if (*s == '.') {
        ++s;
        double scale = 0.1;
        while (*s >= '0' && *s <= '9') { r += (*s++ - '0') * scale; scale /= 10; }
    }
    return neg ? -r : r;
}

// --- value model ---------------------------------------------------------------

enum Type { NIL, BOOL, INT, FLOAT, STR, LIST, FUNC, DICT, EXC, EXCTYPE, CLASS, INSTANCE, BOUND, SUPER, MODULE, NATIVEFN, FILEOBJ };

constexpr size_t MAX_LOCALS = 128;   // names in one scope; a module's functions and classes count too
constexpr size_t MAX_NODES = 4096;
constexpr size_t MAX_TOKENS = 8192;
constexpr size_t MAX_STR = 2048;
constexpr size_t MAX_LISTS = 64;
constexpr size_t MAX_LIST_ITEMS = 256;
constexpr size_t MAX_DICTS = 32;
constexpr size_t MAX_DICT_ITEMS = 128;
constexpr size_t MAX_FUNCS = 64;     // over the script and everything it imports
constexpr size_t MAX_DEPTH = 24;
constexpr size_t MAX_PARAMS = 8;
constexpr size_t MAX_CLASSES = 16;
constexpr size_t MAX_FILE_MODULES = 8;   // .py files imported in one run
constexpr size_t MAX_METHODS = 24;
constexpr size_t MAX_CLASS_ATTRS = 16;
constexpr size_t MAX_INSTANCES = 64;
constexpr size_t MAX_ATTRS = 16;
constexpr size_t MAX_ATTR_NAME = 40;
constexpr size_t MAX_KW = 16;   // keywords in one call (explicit plus `**d` spread)

struct Value {
    Type type = NIL;
    union {
        bool b;
        long long i;
        double d;
        size_t s;    // STR: arena offset; LIST/DICT/INSTANCE: pool id; FUNC: function id; CLASS: class id; MODULE: see import_module
    } v = {0};
};

Value nil() { return Value(); }
Value mkint(long long i) { Value v; v.type = INT; v.v.i = i; return v; }
Value mkfloat(double d) { Value v; v.type = FLOAT; v.v.d = d; return v; }
Value mkbool(bool b) { Value v; v.type = BOOL; v.v.b = b; return v; }
Value mkfunc(size_t id) { Value v; v.type = FUNC; v.v.s = id; return v; }
Value mkclass(size_t id) { Value v; v.type = CLASS; v.v.s = id; return v; }
Value mkinstance(size_t id) { Value v; v.type = INSTANCE; v.v.s = id; return v; }
// BOUND (obj.method) and SUPER (super()) pack an instance id in the high half
// of v.i; BOUND keeps the function id in the low half, SUPER the id of the
// class its lookups start from, plus one (0 = no such class). FILEOBJ (open())
// keeps the serial of its open() in the high half and its files[] slot in the low.
Value mkpacked(Type t, size_t inst, size_t low) {
    Value v; v.type = t; v.v.i = static_cast<long long>(inst) << 32 | static_cast<long long>(low); return v;
}
size_t packed_inst(const Value& v) { return static_cast<size_t>(v.v.i >> 32); }
size_t packed_low(const Value& v) { return static_cast<size_t>(v.v.i & 0xffffffffll); }

struct ListSlot {
    Value items[MAX_LIST_ITEMS];
    size_t count = 0;
    bool used = false;
};
ListSlot lists[MAX_LISTS];

// Dicts keep entries in insertion order (keys[i] pairs with vals[i]); deleting
// shifts later entries down so the order of the survivors is preserved.
struct DictSlot {
    Value keys[MAX_DICT_ITEMS];
    Value vals[MAX_DICT_ITEMS];
    size_t count = 0;
    bool used = false;
};
DictSlot dicts[MAX_DICTS];

// Classes: registered at parse time (one per `class` statement); the
// statement itself resolves the base class and stores class attributes when it
// runs. Methods are funcs[] entries whose `owner` is the class id.
struct ClassDef {
    char name[64];
    const char* module;   // name of the module that defines it
    char base_name[64];   // "" = no base
    int base;             // class id, -1 = none (set when the statement runs)
    struct { char name[64]; size_t fid; } methods[MAX_METHODS];
    size_t method_count;
    struct { char name[MAX_ATTR_NAME]; Value val; } attrs[MAX_CLASS_ATTRS];
    size_t attr_count;
};
ClassDef classes[MAX_CLASSES];
size_t class_count = 0;

struct InstSlot {
    size_t cls = 0;
    struct { char name[MAX_ATTR_NAME]; Value val; } attrs[MAX_ATTRS];
    size_t count = 0;
    bool used = false;
};
InstSlot instances[MAX_INSTANCES];

// String arena (bump allocator, reset per run).
constexpr size_t ARENA_BYTES = 192 * 1024;
uint8_t* arena = nullptr;
size_t arena_at = 0;

size_t arena_alloc(size_t n) {
    if (arena_at + n > ARENA_BYTES) return static_cast<size_t>(-1);
    const size_t at = arena_at;
    arena_at += n;
    return at;
}
char* arena_ptr(size_t off) { return reinterpret_cast<char*>(arena + off); }

Value mkstr(const char* s, size_t n) {
    Value v;
    const size_t off = arena_alloc(n + 1);
    if (off == static_cast<size_t>(-1)) return v;   // NIL on arena exhaustion
    v.type = STR;
    char* p = arena_ptr(off);
    for (size_t i = 0; i < n; ++i) p[i] = s[i];
    p[n] = 0;
    v.v.s = off;
    return v;
}

const char* str_of(const Value& v) { return arena_ptr(v.v.s); }

// --- exception types ---------------------------------------------------------------
//
// The builtin exception classes. `catches` is the set of types an
// `except <name>` clause accepts: the type itself plus its subclasses.

enum ExcType {
    E_EXCEPTION, E_VALUE, E_TYPE, E_INDEX, E_KEY, E_ZERODIV, E_NAME, E_ATTR,
    E_RUNTIME, E_MEMORY, E_LOOKUP, E_ARITH, E_OVERFLOW, E_IMPORT, E_MODNOTFOUND,
    E_OSERROR, E_FILENOTFOUND, E_NOTADIR, E_ISADIR, E_UNSUPPORTED,
    E_SYNTAX, E_SYSEXIT, E_SYSEXIT_STR, E_COUNT
};
constexpr unsigned ebit(ExcType t) { return 1u << t; }
constexpr unsigned CATCH_ALL = (1u << E_COUNT) - 1;   // bare `except:`

// SystemExit is two types under one name, so that the kind of its argument
// survives being caught, bound and raised again: E_SYSEXIT carries an exit
// status (its message is the decimal status, "" for 0) and E_SYSEXIT_STR a
// text to print before leaving with status 1. Like Python's, it is not an
// Exception: only `except SystemExit` and a bare `except:` catch it.
constexpr unsigned EXIT_BITS = ebit(E_SYSEXIT) | ebit(E_SYSEXIT_STR);

struct ExcInfo { const char* name; unsigned catches; };
constexpr ExcInfo EXC_TYPES[E_COUNT] = {
    {"Exception", CATCH_ALL & ~EXIT_BITS},
    {"ValueError", ebit(E_VALUE) | ebit(E_UNSUPPORTED)},
    {"TypeError", ebit(E_TYPE)},
    {"IndexError", ebit(E_INDEX)},
    {"KeyError", ebit(E_KEY)},
    {"ZeroDivisionError", ebit(E_ZERODIV)},
    {"NameError", ebit(E_NAME)},
    {"AttributeError", ebit(E_ATTR)},
    {"RuntimeError", ebit(E_RUNTIME)},
    {"MemoryError", ebit(E_MEMORY)},
    {"LookupError", ebit(E_LOOKUP) | ebit(E_INDEX) | ebit(E_KEY)},
    {"ArithmeticError", ebit(E_ARITH) | ebit(E_ZERODIV) | ebit(E_OVERFLOW)},
    {"OverflowError", ebit(E_OVERFLOW)},
    {"ImportError", ebit(E_IMPORT) | ebit(E_MODNOTFOUND)},
    {"ModuleNotFoundError", ebit(E_MODNOTFOUND)},
    {"OSError", ebit(E_OSERROR) | ebit(E_FILENOTFOUND) | ebit(E_NOTADIR) | ebit(E_ISADIR) | ebit(E_UNSUPPORTED)},
    {"FileNotFoundError", ebit(E_FILENOTFOUND)},
    {"NotADirectoryError", ebit(E_NOTADIR)},
    {"IsADirectoryError", ebit(E_ISADIR)},
    // Reading a file opened for writing, or the reverse. As in Python it is
    // both an OSError and a ValueError; the dotted name keeps it from being
    // named in an `except` clause, since kpy has no io module.
    {"io.UnsupportedOperation", ebit(E_UNSUPPORTED)},
    // Raised for an imported file that does not parse; the script itself is
    // parsed before anything runs, so its own syntax errors are not exceptions.
    {"SyntaxError", ebit(E_SYNTAX)},
    {"SystemExit", EXIT_BITS},
    {"SystemExit", EXIT_BITS},
};

int exc_by_name(const char* name) {
    for (int i = 0; i < E_COUNT; ++i) if (str_eq(EXC_TYPES[i].name, name)) return i;
    return -1;
}

// An exception instance packs its type and message into v.i: the type in the
// high half, and in the low half the message's arena offset + 1 (0 = no message).
Value mkexctype(ExcType t) { Value v; v.type = EXCTYPE; v.v.i = t; return v; }
Value mkexc(ExcType t, const char* msg) {
    Value v;
    v.type = EXC;
    v.v.i = static_cast<long long>(t) << 32;
    if (msg[0]) {
        const Value m = mkstr(msg, slen(msg));
        if (m.type == STR) v.v.i |= static_cast<long long>(m.v.s) + 1;
    }
    return v;
}
ExcType exc_type(const Value& v) { return static_cast<ExcType>(v.v.i >> 32); }
const char* exc_msg(const Value& v) {
    const size_t low = static_cast<size_t>(v.v.i & 0xffffffffll);
    return low ? arena_ptr(low - 1) : "";
}
ListSlot* list_of(const Value& v) { return &lists[v.v.s]; }
DictSlot* dict_of(const Value& v) { return &dicts[v.v.s]; }
InstSlot* inst_of(const Value& v) { return &instances[v.v.s]; }

// --- tokenizer -------------------------------------------------------------------

struct Token {
    enum Kind { END, NUM, FLOATN, STR, NAME, OP, NEWLINE, INDENT, DEDENT, KW } kind;
    char text[80];
    long long num;
};

Token tokens[MAX_TOKENS];
size_t token_count = 0;
size_t token_pos = 0;

constexpr const char* const KEYWORDS[] = {
    "if", "elif", "else", "while", "for", "in", "def", "class", "lambda", "return",
    "break", "continue", "pass", "del", "import", "try", "except", "finally", "raise", "as", "and", "or", "not", "True", "False", "None",
    nullptr
};

bool is_keyword(const char* s) {
    for (int i = 0; KEYWORDS[i]; ++i) if (str_eq(s, KEYWORDS[i])) return true;
    return false;
}

const char* lex_error = nullptr;   // set when lexing fails for a reason worth naming

bool push_tok(Token::Kind k, const char* text, long long num = 0) {
    if (token_count >= MAX_TOKENS) return false;
    Token& t = tokens[token_count++];
    t.kind = k;
    t.num = num;
    const size_t n = slen(text);
    copy_str(t.text, text, n > 78 ? 79 : n + 1);
    return true;
}

bool lex(const char* src, size_t srclen, bool inl);
bool lex_fstring_body(const char* s, size_t n);

// Lexes the inside of an expression embedded in an f-string: same tokens as
// normal code, but no indentation, no NEWLINE/END, and the stream is appended.
bool lex(const char* src, size_t srclen, bool inl) {
    if (!inl) { token_count = 0; token_pos = 0; lex_error = nullptr; }
    size_t i = 0;
    int indents[32];
    int level = 0;
    indents[0] = 0;
    bool line_start = !inl;

    auto push = [&](Token::Kind k, const char* text, long long num = 0) {
        return push_tok(k, text, num);
    };

    while (i < srclen) {
        if (line_start) {
            int col = 0;
            while (i < srclen && (src[i] == ' ' || src[i] == '\t')) {
                col += src[i] == '\t' ? 8 : 1;
                ++i;
            }
            if (i >= srclen) break;
            if (src[i] == '\n' || src[i] == '#') {
                while (i < srclen && src[i] != '\n') ++i;
                if (i < srclen) ++i;
                continue;
            }
            line_start = false;
            if (col > indents[level]) {
                if (level < 31) indents[++level] = col;
                if (!push(Token::INDENT, "")) return false;
            } else {
                while (col < indents[level]) {
                    --level;
                    if (!push(Token::DEDENT, "")) return false;
                }
            }
        }
        const char c = src[i];
        if (c == '\n' && inl) { ++i; continue; }
        if (c == '\n') {
            if (!push(Token::NEWLINE, "")) return false;
            ++i;
            line_start = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') { ++i; continue; }
        if (c == '#') { while (i < srclen && src[i] != '\n') ++i; continue; }
        if (c == '"' || c == '\'') {
            ++i;
            char s[MAX_STR];
            size_t n = 0;
            while (i < srclen && src[i] != c) {
                if (src[i] == '\\' && i + 1 < srclen) {
                    const char e = src[i + 1];
                    s[n < MAX_STR - 1 ? n++ : n] = e == 'n' ? '\n' : e == 't' ? '\t' : e;
                    i += 2;
                } else if (n < MAX_STR - 1) s[n++] = src[i++];
                else ++i;
            }
            if (i < srclen) ++i;   // closing quote
            s[n] = 0;
            if (!push(Token::STR, s)) return false;
            continue;
        }
        if ((c >= '0' && c <= '9') ||
            (c == '.' && i + 1 < srclen && src[i + 1] >= '0' && src[i + 1] <= '9')) {
            bool isf = false;
            char s[64]; size_t n = 0;
            while (i < srclen && ((src[i] >= '0' && src[i] <= '9') || src[i] == '.' || src[i] == '_')) {
                if (src[i] == '.') isf = true;
                if (src[i] != '_' && n < 40) s[n++] = src[i];
                ++i;
            }
            s[n] = 0;

            if (!push(isf ? Token::FLOATN : Token::NUM, s, isf ? 0 : parse_ll(s))) return false;
            continue;
        }
        if ((c == 'f' || c == 'F') && i + 1 < srclen && (src[i + 1] == '"' || src[i + 1] == '\'')) {
            const char q = src[i + 1];
            size_t j = i + 2;
            while (j < srclen && src[j] != q && src[j] != '\n') j += (src[j] == '\\' && j + 1 < srclen) ? 2 : 1;
            if (j >= srclen || src[j] != q) { lex_error = "unterminated f-string"; return false; }
            if (!lex_fstring_body(src + i + 2, j - (i + 2))) {
                if (!lex_error) lex_error = "bad f-string";
                return false;
            }
            i = j + 1;
            continue;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
            char s[64]; size_t n = 0;
            while (i < srclen && (((src[i] >= 'a' && src[i] <= 'z') ||
                                   (src[i] >= 'A' && src[i] <= 'Z') ||
                                   (src[i] >= '0' && src[i] <= '9') || src[i] == '_'))) {
                if (n < 62) s[n++] = src[i];
                ++i;
            }
            s[n] = 0;
            if (!push(is_keyword(s) ? Token::KW : Token::NAME, s)) return false;
            continue;
        }
        const char pair[3] = {c, i + 1 < srclen ? src[i + 1] : '\0', 0};
        const char* two[] = {"**", "//", "==", "!=", "<=", ">=", nullptr};
        bool matched = false;
        for (int k = 0; two[k]; ++k)
            if (pair[0] == two[k][0] && pair[1] == two[k][1]) { matched = true; break; }
        if (matched) {
            if (!push(Token::OP, pair)) return false;
            i += 2;
            continue;
        }
        if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%' ||
            c == '<' || c == '>' || c == '=' || c == '(' || c == ')' ||
            c == '[' || c == ']' || c == ',' || c == ':' ||
            c == '{' || c == '}' || c == '.') {
            const char one[2] = {c, 0};
            if (!push(Token::OP, one)) return false;
            ++i;
            continue;
        }
        return false;   // unsupported character
    }
    if (inl) return true;
    if (token_count == 0 || tokens[token_count - 1].kind != Token::NEWLINE) {
        if (!push(Token::NEWLINE, "")) return false;
    }
    while (level > 0) { --level; if (!push(Token::DEDENT, "")) return false; }
    if (!push(Token::END, "")) return false;
    return true;
}

bool tokenize(const char* src, size_t srclen) { return lex(src, srclen, false); }

// f"..." is desugared at lex time into ("lit" + __fmt(expr, spec, conv) + ...),
// so the parser and evaluator need no f-string support of their own. `s` is the
// raw text between the quotes. Literal text is chunked to fit a token.
bool lex_fstring_body(const char* s, size_t n) {
    if (!push_tok(Token::OP, "(")) return false;
    bool first = true;
    auto sep = [&]() { bool ok = first || push_tok(Token::OP, "+"); first = false; return ok; };
    char lit[72];
    size_t ln = 0;
    auto flush = [&]() {
        if (!ln) return true;
        lit[ln] = 0;
        ln = 0;
        return sep() && push_tok(Token::STR, lit);
    };
    auto add = [&](char ch) { lit[ln++] = ch; return ln < 70 ? true : flush(); };

    size_t i = 0;
    while (i < n) {
        const char c = s[i];
        if (c == '{' && i + 1 < n && s[i + 1] == '{') { if (!add('{')) return false; i += 2; continue; }
        if (c == '}') {
            if (i + 1 < n && s[i + 1] == '}') { if (!add('}')) return false; i += 2; continue; }
            lex_error = "single '}' in f-string";
            return false;
        }
        if (c == '\\' && i + 1 < n) {
            const char e = s[i + 1];
            if (!add(e == 'n' ? '\n' : e == 't' ? '\t' : e)) return false;
            i += 2;
            continue;
        }
        if (c != '{') { if (!add(c)) return false; ++i; continue; }

        // {expr[!conv][:spec]} -- find the matching '}' (nesting and quotes aware).
        if (!flush()) return false;
        size_t k = i + 1;
        int depth = 0;
        char qc = 0;
        for (; k < n; ++k) {
            const char ch = s[k];
            if (qc) { if (ch == qc) qc = 0; continue; }
            if (ch == '\'' || ch == '"') qc = ch;
            else if (ch == '(' || ch == '[' || ch == '{') ++depth;
            else if (ch == '}' && depth == 0) break;
            else if (ch == ')' || ch == ']' || ch == '}') --depth;
        }
        if (k >= n) { lex_error = "unterminated '{' in f-string"; return false; }

        const size_t fs = i + 1;
        size_t e = fs;               // end of expression
        depth = 0;
        qc = 0;
        for (; e < k; ++e) {
            const char ch = s[e];
            if (qc) { if (ch == qc) qc = 0; continue; }
            if (ch == '\'' || ch == '"') qc = ch;
            else if (ch == '(' || ch == '[' || ch == '{') ++depth;
            else if (ch == ')' || ch == ']' || ch == '}') --depth;
            else if (depth == 0 && ch == ':') break;
            else if (depth == 0 && ch == '!' && !(e + 1 < k && s[e + 1] == '=')) break;
        }
        if (e == fs) { lex_error = "empty expression in f-string"; return false; }
        char conv[2] = {0, 0};
        size_t sp = e;
        if (e < k && s[e] == '!') {
            if (e + 1 >= k || (s[e + 1] != 'r' && s[e + 1] != 's' && s[e + 1] != 'a')) {
                lex_error = "bad f-string conversion";
                return false;
            }
            conv[0] = s[e + 1];
            sp = e + 2;
            if (sp < k && s[sp] != ':') { lex_error = "bad f-string conversion"; return false; }
        }
        const bool has_spec = sp < k && s[sp] == ':';

        if (!sep() || !push_tok(Token::NAME, "__fmt") || !push_tok(Token::OP, "(") ||
            !push_tok(Token::OP, "(") || !lex(s + fs, e - fs, true) || !push_tok(Token::OP, ")") ||
            !push_tok(Token::OP, ","))
            return false;
        if (!has_spec) {
            if (!push_tok(Token::STR, "")) return false;
        } else {
            const char* sb = s + sp + 1;
            const size_t sl = k - (sp + 1);
            bool nested = false;
            for (size_t q = 0; q < sl; ++q) if (sb[q] == '{') nested = true;
            if (nested) { if (!lex_fstring_body(sb, sl)) return false; }
            else {
                if (sl > 70) { lex_error = "f-string format spec too long"; return false; }
                char buf[72];
                for (size_t q = 0; q < sl; ++q) buf[q] = sb[q];
                buf[sl] = 0;
                if (!push_tok(Token::STR, buf)) return false;
            }
        }
        if (!push_tok(Token::OP, ",") || !push_tok(Token::STR, conv) || !push_tok(Token::OP, ")"))
            return false;
        i = k + 1;
    }
    if (!flush()) return false;
    if (first && !push_tok(Token::STR, "")) return false;
    return push_tok(Token::OP, ")");
}

// --- AST ---------------------------------------------------------------------------

struct Node {
    enum Kind {
        BLOCK, LINK, NUM, FLOATN, STRLIT, NAME, BOOL, NONE, LISTLIT, INDEX, CALL,
        BINOP, UNOP, ASSIGN, SETITEM, DEL, DICTLIT, ATTR, IF, WHILE, FOR, DEF, RETURN, BREAK, CONTINUE, PASS, COMPARE,
        TRY, EXCEPT, RAISE, LAMBDA, CLASSDEF, SETATTR, IMPORT, FROMIMPORT
    } kind;
    long long num;
    char text[80];
    int a, b, c, d;   // no initialisers: the kernel runs no static constructors; new_node() sets them
    char op;
};

Node nodes[MAX_NODES];
size_t node_count = 0;

[[noreturn]] void syntax_fail(const char* msg);

int new_node(Node::Kind k) {
    if (node_count >= MAX_NODES) syntax_fail("program too large");
    Node& n = nodes[node_count];
    n.kind = k;
    n.num = 0;
    n.text[0] = 0;
    n.a = n.b = n.c = n.d = -1;
    n.op = 0;
    return static_cast<int>(node_count++);
}

// The variables of a module or of a running function.
struct Scope {
    char names[MAX_LOCALS][64];
    Value vals[MAX_LOCALS];
    size_t count = 0;
};

// The module being parsed: its globals, and its name for messages.
Scope* parse_globals = nullptr;
const char* parse_module = "__main__";

struct FuncDef {
    char name[64];
    Scope* globals;   // of the module that defines it; where its free names are looked up
    int body;
    char params[MAX_PARAMS][64];
    size_t param_count;
    // Default values: defaults[i] is the expression node of parameter i's
    // default (-1 = required). The expressions are evaluated once, each time
    // the `def` statement runs, into default_vals; defaults_ready says so.
    int defaults[MAX_PARAMS];
    Value default_vals[MAX_PARAMS];
    size_t required_count;   // leading parameters without a default
    bool defaults_ready;
    // `**name` parameter: unmatched keywords are collected into a dict that is
    // bound to kwname, in the local slot right after the named parameters.
    bool has_kwargs;
    char kwname[64];
    // `*name` parameter: positional arguments beyond the named parameters are
    // collected into a list (kpy has no tuples) bound to vaname, in the local
    // slot right after the named parameters (before the **kwargs slot).
    bool has_varargs;
    char vaname[64];
    int owner;   // class id for a method, -1 otherwise
};
FuncDef funcs[MAX_FUNCS];
size_t func_count = 0;

// A failure that abandons the current run: a syntax error from the parser, or
// a raised Python exception. msg is "" when there is none; otherwise it is a
// string literal or lives in the arena, so it outlives the escape.
struct RunError { ExcType type; const char* msg; };
RunError pending = {E_EXCEPTION, ""};
bool pending_is_syntax = false;

[[noreturn]] void syntax_fail(const char* msg) {
    pending = {E_EXCEPTION, msg};
    pending_is_syntax = true;
    guard_escape();
}
[[noreturn]] void fail(ExcType type, const char* msg) {
    pending = {type, msg};
    pending_is_syntax = false;
    guard_escape();
}
[[noreturn]] void runtime_fail(const char* msg) { fail(E_RUNTIME, msg); }

// The parser and evaluator recurse with the script's nesting, so every
// recursive entry point checks how far the stack has grown since py_main and
// fails cleanly instead of running off the end of it. 0 = not yet set.
uintptr_t stack_floor = 0;
bool stack_exhausted() {
    return reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) < stack_floor;
}

const Token& tok(size_t off = 0) { return tokens[token_pos + off]; }
bool at(Token::Kind k, const char* text = nullptr) {
    const Token& t = tok();
    return t.kind == k && (!text || str_eq(t.text, text));
}
bool at_kw(const char* w) { return at(Token::KW, w); }
bool at_op(const char* o) { return at(Token::OP, o); }
void expect(bool ok, const char* msg) {
    if (!ok) syntax_fail(msg);
}

int parse_expr();
int parse_stmt();
int parse_block();

int parse_primary() {
    if (at(Token::NUM))    { const int n = new_node(Node::NUM);    nodes[n].num = tok().num; ++token_pos; return n; }
    if (at(Token::FLOATN)) { const int n = new_node(Node::FLOATN); nodes[n].num = 0; /* parsed at eval */ copy_str(nodes[n].text, tok().text, sizeof(nodes[n].text)); ++token_pos; return n; }
    if (at(Token::STR))    { const int n = new_node(Node::STRLIT); copy_str(nodes[n].text, tok().text, sizeof(nodes[n].text)); ++token_pos; return n; }
    if (at_kw("True"))  { ++token_pos; const int n = new_node(Node::BOOL); nodes[n].num = 1; return n; }
    if (at_kw("False")) { ++token_pos; const int n = new_node(Node::BOOL); nodes[n].num = 0; return n; }
    if (at_kw("None"))  { ++token_pos; return new_node(Node::NONE); }
    if (at(Token::NAME)) {
        const int n = new_node(Node::NAME);
        copy_str(nodes[n].text, tok().text, sizeof(nodes[n].text));
        ++token_pos;
        return n;
    }
    if (at_op("[")) {
        ++token_pos;
        const int l = new_node(Node::LISTLIT);
        int tail = -1;
        if (!at_op("]")) {
            while (true) {
                const int e = parse_expr();
                const int link = new_node(Node::LINK);
                nodes[link].a = e;
                if (tail < 0) nodes[l].a = link; else nodes[tail].c = link;
                tail = link;
                if (at_op(",")) { ++token_pos; if (at_op("]")) break; continue; }
                break;
            }
        }
        expect(at_op("]"), "expected ']'");
        ++token_pos;
        return l;
    }
    if (at_op("{")) {   // {k: v, ...}; entries are LINKs with key in .a, value in .b
        ++token_pos;
        const int dn = new_node(Node::DICTLIT);
        int tail = -1;
        while (!at_op("}")) {
            const int k = parse_expr();
            expect(at_op(":"), "expected ':' in dict literal");
            ++token_pos;
            const int v = parse_expr();
            const int link = new_node(Node::LINK);
            nodes[link].a = k;
            nodes[link].b = v;
            if (tail < 0) nodes[dn].a = link; else nodes[tail].c = link;
            tail = link;
            if (at_op(",")) { ++token_pos; continue; }
            break;
        }
        expect(at_op("}"), "expected '}'");
        ++token_pos;
        return dn;
    }
    if (at_op("(")) {
        ++token_pos;
        const int e = parse_expr();
        expect(at_op(")"), "expected ')'");
        ++token_pos;
        return e;
    }
    syntax_fail("unexpected token");
}

int parse_atom() {
    int n = parse_primary();
    while (true) {
        if (at_op("(")) {
            ++token_pos;
            const int c = new_node(Node::CALL);
            nodes[c].a = n;
            int tail = -1;
            bool seen_keyword = false;
            bool seen_dstar = false;   // after `**d`, only more keywords may follow
            if (!at_op(")")) {
                while (true) {
                    // `name=expr` is a keyword argument: the LINK node carries
                    // the name in .text (empty for a positional argument).
                    // `**expr` spreads a dict into keywords: the LINK has
                    // .num = 1 and an empty name. `*expr` spreads a list into
                    // positional arguments: .num = 2.
                    char kw[sizeof(nodes[0].text)];
                    kw[0] = 0;
                    int spread = 0;
                    if (at_op("**")) {
                        ++token_pos;
                        spread = 1;
                        seen_keyword = true;
                        seen_dstar = true;
                    } else if (at_op("*")) {
                        expect(!seen_dstar, "iterable argument unpacking follows keyword argument unpacking");
                        ++token_pos;
                        spread = 2;
                    } else if (at(Token::NAME) && tok(1).kind == Token::OP && str_eq(tok(1).text, "=")) {
                        copy_str(kw, tok().text, sizeof(kw));
                        token_pos += 2;
                        seen_keyword = true;
                    } else {
                        expect(!seen_keyword, "positional argument follows keyword argument");
                    }
                    const int arg = parse_expr();
                    const int link = new_node(Node::LINK);
                    if (link < 0) syntax_fail("program too large");
                    copy_str(nodes[link].text, kw, sizeof(nodes[link].text));
                    nodes[link].num = spread;
                    nodes[link].a = arg;
                    if (tail < 0) nodes[c].b = link; else nodes[tail].c = link;
                    tail = link;
                    if (at_op(",")) { ++token_pos; continue; }
                    break;
                }
            }
            expect(at_op(")"), "expected ')'");
            ++token_pos;
            n = c;
            continue;
        }
        if (at_op(".")) {
            ++token_pos;
            expect(at(Token::NAME), "expected attribute name after '.'");
            const int at_n = new_node(Node::ATTR);
            nodes[at_n].a = n;
            copy_str(nodes[at_n].text, tok().text, sizeof(nodes[at_n].text));
            ++token_pos;
            n = at_n;
            continue;
        }
        if (at_op("[")) {
            ++token_pos;
            const int ix = new_node(Node::INDEX);
            nodes[ix].a = n;
            // x[i] indexes; x[lo:hi] (either bound optional) slices, with
            // lo in .b, hi in .c and .num set to 1.
            if (at_op(":")) {
                nodes[ix].num = 1;
            } else {
                nodes[ix].b = parse_expr();
            }
            if (at_op(":")) {
                nodes[ix].num = 1;
                ++token_pos;
                if (!at_op("]")) nodes[ix].c = parse_expr();
            }
            expect(at_op("]"), "expected ']'");
            ++token_pos;
            n = ix;
            continue;
        }
        break;
    }
    return n;
}

int parse_unary() {
    if (stack_exhausted()) syntax_fail("expression nested too deeply");
    if (at_op("-")) {
        ++token_pos;
        const int e = parse_unary();
        const int n = new_node(Node::UNOP);
        nodes[n].op = '-';
        nodes[n].a = e;
        return n;
    }
    if (at_kw("not")) {
        ++token_pos;
        const int e = parse_unary();
        const int n = new_node(Node::UNOP);
        nodes[n].op = 'N';
        nodes[n].a = e;
        return n;
    }
    return parse_atom();
}

int parse_mul() {
    int left = parse_unary();
    while (at_op("*") || at_op("/") || at_op("//") || at_op("%")) {
        const char op = tok().text[0] == '/' && tok().text[1] == '/' ? 'D' : tok().text[0];
        ++token_pos;
        const int right = parse_unary();
        const int n = new_node(Node::BINOP);
        nodes[n].op = op;
        nodes[n].a = left;
        nodes[n].b = right;
        left = n;
    }
    return left;
}

int parse_add() {
    int left = parse_mul();
    while (at_op("+") || at_op("-")) {
        const char op = tok().text[0];
        ++token_pos;
        const int right = parse_mul();
        const int n = new_node(Node::BINOP);
        nodes[n].op = op;
        nodes[n].a = left;
        nodes[n].b = right;
        left = n;
    }
    return left;
}

int parse_cmp() {
    int left = parse_add();
    while (true) {
        if (at_kw("in") || (at_kw("not") && tok(1).kind == Token::KW && str_eq(tok(1).text, "in"))) {
            const bool neg = at_kw("not");
            token_pos += neg ? 2 : 1;
            const int right = parse_add();
            const int n = new_node(Node::COMPARE);
            nodes[n].op = neg ? 'O' : 'I';
            nodes[n].a = left;
            nodes[n].b = right;
            left = n;
            continue;
        }
        if (!(at_op("<") || at_op(">") || at_op("==") || at_op("!=") || at_op("<=") || at_op(">="))) break;
        const char* t = tok().text;
        const char op = t[0] == '=' ? '=' : t[0] == '!' ? '!'
                      : t[0] == '<' ? (t[1] ? 'L' : '<')
                      : t[0] == '>' ? (t[1] ? 'G' : '>') : '?';
        ++token_pos;
        const int right = parse_add();
        const int n = new_node(Node::COMPARE);
        nodes[n].op = op;
        nodes[n].a = left;
        nodes[n].b = right;
        left = n;
    }
    return left;
}

int parse_and() {
    int left = parse_cmp();
    while (at_kw("and")) {
        ++token_pos;
        const int right = parse_cmp();
        const int n = new_node(Node::BINOP);
        nodes[n].op = '&';
        nodes[n].a = left;
        nodes[n].b = right;
        left = n;
    }
    return left;
}

int parse_or() {
    int left = parse_and();
    while (at_kw("or")) {
        ++token_pos;
        const int right = parse_and();
        const int n = new_node(Node::BINOP);
        nodes[n].op = '|';
        nodes[n].a = left;
        nodes[n].b = right;
        left = n;
    }
    return left;
}

// Parses a parameter list (names with optional `= default`) into fd, up to
// but not including the closing token. Shared by `def` and `lambda`.
void parse_params(FuncDef& fd) {
    size_t count = 0;
    bool seen_default = false;
    fd.has_kwargs = false;
    fd.kwname[0] = 0;
    fd.has_varargs = false;
    fd.vaname[0] = 0;
    while (at(Token::NAME)) {
        expect(count < MAX_PARAMS, "too many parameters");
        for (size_t i = 0; i < count; ++i)
            expect(!str_eq(fd.params[i], tok().text), "duplicate parameter name");
        copy_str(fd.params[count], tok().text, sizeof(fd.params[0]));
        ++token_pos;
        fd.defaults[count] = -1;
        if (at_op("=")) {
            ++token_pos;
            fd.defaults[count] = parse_expr();
            seen_default = true;
        } else {
            expect(!seen_default, "non-default parameter follows default parameter");
            ++fd.required_count;
        }
        ++count;
        if (at_op(",")) { ++token_pos; continue; }
        break;
    }
    fd.param_count = count;
    // `*name` collects the extra positional arguments. It must be the last
    // parameter, apart from an optional `**name` (keyword-only parameters
    // after it are not supported).
    if (at_op("*")) {
        ++token_pos;
        expect(at(Token::NAME), "expected parameter name after '*'");
        for (size_t i = 0; i < count; ++i)
            expect(!str_eq(fd.params[i], tok().text), "duplicate parameter name");
        copy_str(fd.vaname, tok().text, sizeof(fd.vaname));
        fd.has_varargs = true;
        ++token_pos;
        if (at_op(",")) {
            ++token_pos;
            expect(!at(Token::NAME) && !at_op("*"), "'*' parameter must be last");
        }
    }
    // `**name` comes last, and only once.
    if (at_op("**")) {
        ++token_pos;
        expect(at(Token::NAME), "expected parameter name after '**'");
        for (size_t i = 0; i < count; ++i)
            expect(!str_eq(fd.params[i], tok().text), "duplicate parameter name");
        expect(!(fd.has_varargs && str_eq(fd.vaname, tok().text)), "duplicate parameter name");
        copy_str(fd.kwname, tok().text, sizeof(fd.kwname));
        fd.has_kwargs = true;
        ++token_pos;
        if (at_op(",")) {
            ++token_pos;
            expect(!at(Token::NAME) && !at_op("*") && !at_op("**"), "'**' parameter must be last");
        }
    }
}

// lambda params: body -- an anonymous function whose body returns the
// expression. It takes its funcs[] slot now, at parse time.
int parse_lambda() {
    ++token_pos;   // 'lambda'
    const size_t fid = func_count;
    expect(fid < MAX_FUNCS, "too many functions");
    ++func_count;
    FuncDef& fd = funcs[fid];
    copy_str(fd.name, "<lambda>", sizeof(fd.name));
    fd.owner = -1;
    fd.globals = parse_globals;
    fd.body = -1;
    fd.param_count = 0;
    fd.required_count = 0;
    fd.defaults_ready = false;
    parse_params(fd);
    expect(at_op(":"), "expected ':' after lambda parameters");
    ++token_pos;
    const int e = parse_expr();
    const int ret = new_node(Node::RETURN);
    const int link = new_node(Node::LINK);
    const int blk = new_node(Node::BLOCK);
    expect(ret >= 0 && link >= 0 && blk >= 0, "program too large");
    nodes[ret].a = e;
    nodes[link].a = ret;
    nodes[blk].a = link;
    fd.body = blk;
    const int n = new_node(Node::LAMBDA);
    nodes[n].num = static_cast<long long>(fid);
    return n;
}

int parse_expr() {
    if (stack_exhausted()) syntax_fail("expression nested too deeply");
    if (at_kw("lambda")) return parse_lambda();
    return parse_or();
}

int parse_simple_stmt() {
    if (at(Token::NAME) && tok(1).kind == Token::OP && str_eq(tok(1).text, "=")) {
        const int n = new_node(Node::ASSIGN);
        copy_str(nodes[n].text, tok().text, sizeof(nodes[n].text));
        token_pos += 2;
        nodes[n].a = parse_expr();
        return n;
    }
    const int e = parse_expr();
    if (at_op("=") && nodes[e].kind == Node::ATTR) {   // obj.name = value
        ++token_pos;
        const int n = new_node(Node::SETATTR);
        nodes[n].a = nodes[e].a;
        copy_str(nodes[n].text, nodes[e].text, sizeof(nodes[n].text));
        nodes[n].c = parse_expr();
        return n;
    }
    if (at_op("=")) {   // target[key] = value
        expect(nodes[e].kind == Node::INDEX && nodes[e].num == 0, "cannot assign to this expression");
        ++token_pos;
        const int n = new_node(Node::SETITEM);
        nodes[n].a = nodes[e].a;
        nodes[n].b = nodes[e].b;
        nodes[n].c = parse_expr();
        return n;
    }
    return e;
}

// After a suite ends, NEWLINE/DEDENT handling.
void skip_after_suite() {
    // parse_block() already consumed the suite's own DEDENT; consuming one
    // more here would close the enclosing block early.
    if (at(Token::NEWLINE)) ++token_pos;
}

int cur_class = -1;   // class whose body is being parsed, -1 outside one

// Dotted module name (`a` or `a.b`) into out; returns whether it had a dot.
bool parse_module_name(char* out, size_t cap) {
    expect(at(Token::NAME), "expected module name");
    copy_str(out, tok().text, cap);
    ++token_pos;
    bool dotted = false;
    while (at_op(".")) {
        ++token_pos;
        expect(at(Token::NAME), "expected module name after '.'");
        const size_t o = slen(out);
        expect(o + slen(tok().text) + 2 < cap, "module name too long");
        out[o] = '.';
        copy_str(out + o + 1, tok().text, cap - o - 1);
        ++token_pos;
        dotted = true;
    }
    return dotted;
}

// Optional `as name`: returns a NAME node carrying the alias, or -1.
int parse_alias() {
    if (!at_kw("as")) return -1;
    ++token_pos;
    expect(at(Token::NAME), "expected name after 'as'");
    const int a = new_node(Node::NAME);
    if (a < 0) syntax_fail("program too large");
    copy_str(nodes[a].text, tok().text, sizeof(nodes[a].text));
    ++token_pos;
    return a;
}

// import m [as n][, m2 [as n2]]: IMPORT with LINKs in .a (module in .text,
// alias NAME node in .b). m may be dotted (`import os.path`).
int parse_import() {
    ++token_pos;
    const int n = new_node(Node::IMPORT);
    int tail = -1;
    while (true) {
        const int link = new_node(Node::LINK);
        if (n < 0 || link < 0) syntax_fail("program too large");
        parse_module_name(nodes[link].text, sizeof(nodes[link].text));
        nodes[link].b = parse_alias();
        if (tail < 0) nodes[n].a = link; else nodes[tail].c = link;
        tail = link;
        if (at_op(",")) { ++token_pos; continue; }
        break;
    }
    return n;
}

// from m import a [as b], c | *: FROMIMPORT with the module in .text and the
// names as LINKs in .a (name in .text, alias NAME node in .b).
int parse_from_import() {
    ++token_pos;
    const int n = new_node(Node::FROMIMPORT);
    if (n < 0) syntax_fail("program too large");
    parse_module_name(nodes[n].text, sizeof(nodes[n].text));
    expect(at_kw("import"), "expected 'import'");
    ++token_pos;
    int tail = -1;
    while (true) {
        const int link = new_node(Node::LINK);
        if (link < 0) syntax_fail("program too large");
        if (at_op("*")) {
            ++token_pos;
            copy_str(nodes[link].text, "*", sizeof(nodes[link].text));
        } else {
            expect(at(Token::NAME), "expected name to import");
            copy_str(nodes[link].text, tok().text, sizeof(nodes[link].text));
            ++token_pos;
            nodes[link].b = parse_alias();
        }
        if (tail < 0) nodes[n].a = link; else nodes[tail].c = link;
        tail = link;
        if (at_op(",")) { ++token_pos; continue; }
        break;
    }
    return n;
}

int parse_stmt() {
    if (stack_exhausted()) syntax_fail("statements nested too deeply");
    if (at_kw("if") || at_kw("elif")) {   // an elif chains as a nested if
        ++token_pos;
        const int n = new_node(Node::IF);
        nodes[n].a = parse_expr();
        expect(at_op(":"), "expected ':' after if");
        ++token_pos;
        nodes[n].b = parse_block();
        if (at_kw("elif")) {
            nodes[n].d = parse_stmt();      // elif chains as a nested IF
        } else if (at_kw("else")) {
            ++token_pos;
            expect(at_op(":"), "expected ':' after else");
            ++token_pos;
            nodes[n].d = parse_block();
        } else {
            skip_after_suite();
        }
        return n;
    }
    if (at_kw("while")) {
        ++token_pos;
        const int n = new_node(Node::WHILE);
        nodes[n].a = parse_expr();
        expect(at_op(":"), "expected ':' after while");
        ++token_pos;
        nodes[n].b = parse_block();
        skip_after_suite();
        return n;
    }
    if (at_kw("for")) {
        ++token_pos;
        const int n = new_node(Node::FOR);
        expect(at(Token::NAME), "expected loop variable");
        copy_str(nodes[n].text, tok().text, sizeof(nodes[n].text));
        ++token_pos;
        expect(at_kw("in"), "expected 'in' in for");
        ++token_pos;
        nodes[n].a = parse_expr();
        expect(at_op(":"), "expected ':' after for");
        ++token_pos;
        nodes[n].b = parse_block();
        skip_after_suite();
        return n;
    }
    if (at_kw("def")) {
        ++token_pos;
        expect(at(Token::NAME), "expected function name");
        const size_t fid = func_count;
        expect(fid < MAX_FUNCS, "too many functions");
        ++func_count;   // claimed now, so a def nested in the body gets its own slot
        FuncDef& fd = funcs[fid];
        copy_str(fd.name, tok().text, sizeof(fd.name));
        fd.body = -1;
        fd.param_count = 0;
        fd.required_count = 0;
        fd.defaults_ready = false;
        fd.owner = cur_class;
        fd.globals = parse_globals;
        if (cur_class >= 0) {   // a method: reachable only through its class
            ClassDef& cd = classes[cur_class];
            expect(cd.method_count < MAX_METHODS, "too many methods in class");
            copy_str(cd.methods[cd.method_count].name, fd.name, sizeof(cd.methods[0].name));
            cd.methods[cd.method_count].fid = fid;
            ++cd.method_count;
        }
        ++token_pos;
        expect(at_op("("), "expected '('");
        ++token_pos;
        parse_params(fd);
        expect(at_op(")"), "expected ')'");
        ++token_pos;
        expect(at_op(":"), "expected ':' after def");
        ++token_pos;
        const int saved_class = cur_class;
        cur_class = -1;   // a def inside a method body is an ordinary function
        fd.body = parse_block();
        cur_class = saved_class;
        skip_after_suite();
        // DEF node only marks the point of definition; lookup uses funcs[]
        const int n = new_node(Node::DEF);
        nodes[n].num = static_cast<long long>(fid);
        return n;
    }
    if (at_kw("class")) {   // class Name[(Base)]: methods and simple attributes
        ++token_pos;
        expect(cur_class < 0, "nested classes are not supported");
        expect(at(Token::NAME), "expected class name");
        const size_t cid = class_count;
        expect(cid < MAX_CLASSES, "too many classes");
        ++class_count;
        ClassDef& cd = classes[cid];
        copy_str(cd.name, tok().text, sizeof(cd.name));
        cd.module = parse_module;
        cd.base_name[0] = 0;
        cd.base = -1;
        cd.method_count = 0;
        cd.attr_count = 0;
        ++token_pos;
        if (at_op("(")) {
            ++token_pos;
            if (at(Token::NAME)) {
                copy_str(cd.base_name, tok().text, sizeof(cd.base_name));
                ++token_pos;
            }
            expect(at_op(")"), "only a single base class is supported");
            ++token_pos;
        }
        expect(at_op(":"), "expected ':' after class");
        ++token_pos;
        cur_class = static_cast<int>(cid);
        const int body = parse_block();
        cur_class = -1;
        skip_after_suite();
        for (int link = nodes[body].a; link >= 0; link = nodes[link].c) {
            const Node::Kind k = nodes[nodes[link].a].kind;
            expect(k == Node::DEF || k == Node::ASSIGN || k == Node::PASS || k == Node::STRLIT,
                   "only def and name = value are allowed in a class body");
        }
        const int n = new_node(Node::CLASSDEF);
        nodes[n].num = static_cast<long long>(cid);
        nodes[n].a = body;
        return n;
    }
    if (at_kw("return")) {
        ++token_pos;
        const int n = new_node(Node::RETURN);
        if (!at(Token::NEWLINE) && !at(Token::END) && !at(Token::DEDENT))
            nodes[n].a = parse_expr();
        return n;
    }
    if (at_kw("try")) {
        // TRY: body in .a, EXCEPT chain in .b (linked through .c), else suite
        // in .c, finally suite in .d. Each EXCEPT keeps the set of types it
        // accepts in .num, the `as` name in .text and its suite in .b.
        ++token_pos;
        const int n = new_node(Node::TRY);
        expect(at_op(":"), "expected ':' after try");
        ++token_pos;
        nodes[n].a = parse_block();
        int tail = -1;
        while (at_kw("except")) {
            ++token_pos;
            const int h = new_node(Node::EXCEPT);
            nodes[h].num = CATCH_ALL;   // bare `except:`
            if (!at_op(":")) {
                const bool group = at_op("(");
                if (group) ++token_pos;
                nodes[h].num = 0;
                while (true) {
                    expect(at(Token::NAME), "expected exception type after except");
                    const int t = exc_by_name(tok().text);
                    expect(t >= 0, "unknown exception type");
                    nodes[h].num |= EXC_TYPES[t].catches;
                    ++token_pos;
                    if (group && at_op(",")) { ++token_pos; continue; }
                    break;
                }
                if (group) { expect(at_op(")"), "expected ')'"); ++token_pos; }
                if (at_kw("as")) {
                    ++token_pos;
                    expect(at(Token::NAME), "expected name after 'as'");
                    copy_str(nodes[h].text, tok().text, sizeof(nodes[h].text));
                    ++token_pos;
                }
            }
            expect(at_op(":"), "expected ':' after except");
            ++token_pos;
            nodes[h].b = parse_block();
            if (tail < 0) nodes[n].b = h; else nodes[tail].c = h;
            tail = h;
        }
        if (tail >= 0 && at_kw("else")) {
            ++token_pos;
            expect(at_op(":"), "expected ':' after else");
            ++token_pos;
            nodes[n].c = parse_block();
        }
        if (at_kw("finally")) {
            ++token_pos;
            expect(at_op(":"), "expected ':' after finally");
            ++token_pos;
            nodes[n].d = parse_block();
        }
        expect(tail >= 0 || nodes[n].d >= 0, "expected 'except' or 'finally' after try");
        skip_after_suite();
        return n;
    }
    if (at_kw("raise")) {   // raise / raise X / raise X(...) [from Y]
        ++token_pos;
        const int n = new_node(Node::RAISE);
        if (!at(Token::NEWLINE) && !at(Token::END) && !at(Token::DEDENT)) {
            nodes[n].a = parse_expr();
            if (at(Token::NAME, "from")) { ++token_pos; parse_expr(); }   // cause is not kept
        }
        return n;
    }
    if (at_kw("import")) return parse_import();
    if (at(Token::NAME, "from") && tok(1).kind == Token::NAME) return parse_from_import();
    if (at_kw("break"))    { ++token_pos; return new_node(Node::BREAK); }
    if (at_kw("continue")) { ++token_pos; return new_node(Node::CONTINUE); }
    if (at_kw("pass"))     { ++token_pos; return new_node(Node::PASS); }
    if (at_kw("del")) {
        ++token_pos;
        const int target = parse_expr();
        expect(nodes[target].kind == Node::INDEX && nodes[target].num == 0, "del needs target[key]");
        const int n = new_node(Node::DEL);
        nodes[n].a = nodes[target].a;
        nodes[n].b = nodes[target].b;
        return n;
    }
    return parse_simple_stmt();
}

int parse_block() {
    expect(at(Token::NEWLINE), "expected newline before block");
    ++token_pos;
    expect(at(Token::INDENT), "expected an indented block");
    ++token_pos;
    const int b = new_node(Node::BLOCK);
    int tail = -1;
    while (!at(Token::DEDENT) && !at(Token::END)) {
        const int s = parse_stmt();
        if (at(Token::NEWLINE)) ++token_pos;
        const int link = new_node(Node::LINK);
        nodes[link].a = s;
        if (tail < 0) nodes[b].a = link; else nodes[tail].c = link;
        tail = link;
    }
    if (at(Token::DEDENT)) ++token_pos;
    return b;
}

int parse_program() {
    const int b = new_node(Node::BLOCK);
    int tail = -1;
    while (!at(Token::END)) {
        if (at(Token::NEWLINE)) { ++token_pos; continue; }
        if (at(Token::DEDENT)) { ++token_pos; continue; }
        const int s = parse_stmt();
        if (at(Token::NEWLINE)) ++token_pos;
        const int link = new_node(Node::LINK);
        nodes[link].a = s;
        if (tail < 0) nodes[b].a = link; else nodes[tail].c = link;
        tail = link;
    }
    return b;
}

// --- evaluation ------------------------------------------------------------------------

enum Flow : int;
void stmt_exec(int n, Flow& flow);

// frames[0] holds the script's own globals. An imported module keeps its
// globals in its FileModule, where they outlive the import; the frame its body
// runs in only points there and has no names of its own.
// All members start as zero, so that the array stays out of the kernel image;
// whoever enters a frame sets them.
struct Frame : Scope {
    int kw_dict = 0;   // pool id of this call's **kwargs dict, -1 if none
    int va_list = 0;   // pool id of this call's *args list, -1 if none
    int fid = 0;       // function running in this frame, -1 for a module body
    Scope* globals = nullptr;   // of the module whose code runs in this frame
};
Frame frames[MAX_DEPTH];
size_t depth = 0;

// Positional arguments beyond a callee's named parameters wait here, not on
// the C stack, until bind_args moves them into its *args list. Calls whose
// arguments are still being evaluated nest, so it is a stack; extra_sp is
// reset by unwind_to when an exception abandons pending calls.
constexpr size_t EXTRA_STACK = 1024;
Value extra_vals[EXTRA_STACK];
size_t extra_sp = 0;

enum Flow : int { FLOW_NONE = 0, FLOW_BREAK = 1, FLOW_CONTINUE = 2, FLOW_RETURN = 3 };
Value ret_slot;

// The exception being handled by the innermost running `except` suite, for a
// bare `raise`.
RunError cur_exc = {E_EXCEPTION, ""};
bool handling = false;

bool truthy(const Value& v) {
    switch (v.type) {
    case NIL: return false;
    case BOOL: return v.v.b;
    case INT: return v.v.i != 0;
    case FLOAT: return v.v.d != 0;
    case STR: return str_of(v)[0] != 0;
    case LIST: return list_of(v)->count != 0;
    case DICT: return dict_of(v)->count != 0;
    default: return true;
    }
}

// Where the running code binds its names.
Scope& cur_scope() {
    Frame& f = frames[depth];
    return f.fid < 0 ? *f.globals : f;
}

bool scope_get(const Scope& s, const char* name, Value& out) {
    for (size_t i = 0; i < s.count; ++i)
        if (str_eq(s.names[i], name)) { out = s.vals[i]; return true; }
    return false;
}
void scope_set(Scope& s, const char* name, const Value& v) {
    for (size_t i = 0; i < s.count; ++i)
        if (str_eq(s.names[i], name)) { s.vals[i] = v; return; }
    if (s.count >= MAX_LOCALS) fail(E_MEMORY, "too many variables");
    copy_str(s.names[s.count], name, sizeof(s.names[0]));
    s.vals[s.count] = v;
    ++s.count;
}

// A function sees its own names, then the globals of the module it is from.
bool lookup(const char* name, Value& out) {
    return scope_get(cur_scope(), name, out) || scope_get(*frames[depth].globals, name, out);
}
void bind(const char* name, const Value& v) { scope_set(cur_scope(), name, v); }

// A function of the running module by name, or -1. Reaches the ones whose
// `def` has not run yet and those nested in another function.
int find_function(const char* name) {
    for (size_t i = 0; i < func_count; ++i)
        if (funcs[i].owner < 0 && funcs[i].globals == frames[depth].globals && str_eq(funcs[i].name, name))
            return static_cast<int>(i);
    return -1;
}

// --- native modules -----------------------------------------------------------------
//
// Built-in modules are compiled in and listed in NATIVE_MODULES; `import m`
// and `from m import x` look there first, then for a file m.py. A module is a table of attributes,
// each either a native function (called with the evaluated positional
// arguments) or a getter that produces a constant when it is looked up. To add
// a module, write its table and add one row to NATIVE_MODULES.

typedef Value (*NativeFn)(const Value* args, int argc);
typedef Value (*NativeGetter)();
struct NativeAttr { const char* name; NativeFn fn; NativeGetter get; };
struct NativeModule { const char* name; const NativeAttr* attrs; size_t count; };

// _native_test: exercises the registry (functions, constants, arity errors).
Value test_answer() { return mkint(42); }
Value test_name() { return mkstr("native", 6); }
Value test_add(const Value* a, int argc) {
    if (argc != 2) fail(E_TYPE, "add() takes exactly 2 arguments");
    if (a[0].type != INT || a[1].type != INT) fail(E_TYPE, "add() needs integers");
    return mkint(a[0].v.i + a[1].v.i);
}
constexpr NativeAttr TEST_ATTRS[] = {
    {"answer", nullptr, test_answer},
    {"name", nullptr, test_name},
    {"add", test_add, nullptr},
};

// sys: argv and exit().
void to_text(const Value& v, char* out, size_t cap);
Value new_list_value();

// The command line from the script path on, as py_main received it.
const char* const* script_argv = nullptr;
int script_argc = 0;
Value sys_argv_list;   // built on first use, then the same list every time

Value sys_argv() {
    if (sys_argv_list.type != LIST) {
        const Value l = new_list_value();
        ListSlot& ls = lists[l.v.s];
        for (int i = 0; i < script_argc && ls.count < MAX_LIST_ITEMS; ++i) {
            const Value s = mkstr(script_argv[i], slen(script_argv[i]));
            if (s.type != STR) { ls.used = false; fail(E_MEMORY, "out of memory"); }
            ls.items[ls.count++] = s;
        }
        sys_argv_list = l;
    }
    return sys_argv_list;
}

// The SystemExit for exit(arg) / SystemExit(arg): None or nothing is status 0,
// an integer is the status, anything else is printed and the status is 1.
Value make_sysexit(bool has_arg, const Value& arg) {
    if (!has_arg || arg.type == NIL) return mkexc(E_SYSEXIT, "");
    char m[MAX_STR];
    ExcType t = E_SYSEXIT;
    if (arg.type == INT || arg.type == BOOL) {
        to_text(mkint(arg.type == BOOL ? (arg.v.b ? 1 : 0) : arg.v.i), m, sizeof(m));
    } else {
        t = E_SYSEXIT_STR;
        to_text(arg, m, sizeof(m));
    }
    const Value e = mkexc(t, m);
    if (m[0] && !exc_msg(e)[0]) fail(E_MEMORY, "out of memory");   // the status must not be lost
    return e;
}

Value sys_exit(const Value* a, int argc) {
    if (argc > 1) fail(E_TYPE, "exit() takes at most one argument");
    const Value e = make_sysexit(argc == 1, argc == 1 ? a[0] : Value());
    fail(exc_type(e), exc_msg(e));
}
constexpr NativeAttr SYS_ATTRS[] = {
    {"argv", nullptr, sys_argv},
    {"exit", sys_exit, nullptr},
};

// os: listdir, getcwd and the os.path submodule, on the kernel filesystem.
[[noreturn]] void fail_with(ExcType type, const char* pre, const char* mid, const char* post);
Value import_module(const char* name);

// The directory relative paths start from: the shell's, given to py_set_cwd
// before the run. Always absolute and normalized.
constexpr size_t MAX_PATH = 256;
char work_dir[MAX_PATH] = "/";

// `path` as an absolute path with "//", "." and ".." collapsed, relative ones
// taken from work_dir. False when it is empty or does not fit.
bool abs_path(const char* path, char* out, size_t cap) {
    if (!path[0] || cap < 2) return false;
    size_t o = 0;
    for (int part = path[0] == '/' ? 1 : 0; part < 2; ++part) {
        const char* p = part == 0 ? work_dir : path;
        while (*p) {
            while (*p == '/') ++p;
            size_t n = 0;
            while (p[n] && p[n] != '/') ++n;
            if (n == 2 && p[0] == '.' && p[1] == '.') {
                while (o > 0 && out[--o] != '/') {}
            } else if (n != 0 && !(n == 1 && p[0] == '.')) {
                if (o + n + 2 > cap) return false;
                out[o++] = '/';
                for (size_t i = 0; i < n; ++i) out[o++] = p[i];
            }
            p += n;
        }
    }
    if (o == 0) out[o++] = '/';
    out[o] = 0;
    return true;
}

const char* path_arg(const Value& v, const char* who) {
    if (v.type != STR) fail_with(E_TYPE, who, "() path must be a string", "");
    return str_of(v);
}

bool path_exists(const char* abs) {
    size_t size = 0;
    return FS::is_directory(abs) || FS::file_size(abs, size);
}

Value os_getcwd(const Value*, int argc) {
    if (argc != 0) fail(E_TYPE, "getcwd() takes no arguments");
    const Value s = mkstr(work_dir, slen(work_dir));
    if (s.type != STR) fail(E_MEMORY, "out of memory");
    return s;
}

// os.listdir([path]): the names in a directory, in the filesystem's order.
Value os_listdir(const Value* a, int argc) {
    if (argc > 1) fail(E_TYPE, "listdir() takes at most one argument");
    const char* path = argc == 1 ? path_arg(a[0], "listdir") : ".";
    char abs[MAX_PATH];
    if (!abs_path(path, abs, sizeof(abs)) || !path_exists(abs))
        fail_with(E_FILENOTFOUND, "[Errno 2] No such file or directory: '", path, "'");
    if (!FS::is_directory(abs))
        fail_with(E_NOTADIR, "[Errno 20] Not a directory: '", path, "'");
    const size_t count = FS::directory_entry_count(abs);
    const Value l = new_list_value();
    ListSlot& ls = lists[l.v.s];
    for (size_t i = 0; i < count; ++i) {
        FS::DirectoryEntry entry;
        if (!FS::directory_entry(abs, i, entry)) break;
        if (str_eq(entry.name, ".") || str_eq(entry.name, "..")) continue;
        const Value s = ls.count < MAX_LIST_ITEMS ? mkstr(entry.name, slen(entry.name)) : nil();
        if (s.type != STR) {
            ls.used = false;
            fail(E_MEMORY, ls.count < MAX_LIST_ITEMS ? "out of memory" : "directory has too many entries");
        }
        ls.items[ls.count++] = s;
    }
    return l;
}

Value os_path() { return import_module("os.path"); }

Value os_path_exists(const Value* a, int argc) {
    if (argc != 1) fail(E_TYPE, "exists() takes exactly 1 argument");
    char abs[MAX_PATH];
    return mkbool(abs_path(path_arg(a[0], "exists"), abs, sizeof(abs)) && path_exists(abs));
}

constexpr NativeAttr OS_ATTRS[] = {
    {"listdir", os_listdir, nullptr},
    {"getcwd", os_getcwd, nullptr},
    {"path", nullptr, os_path},
};
constexpr NativeAttr OS_PATH_ATTRS[] = {
    {"exists", os_path_exists, nullptr},
};

// An int, bool or float argument of the native function `who` as a double.
double real_number(const Value& v, const char* who) {
    if (v.type == FLOAT) return v.v.d;
    if (v.type == INT) return static_cast<double>(v.v.i);
    if (v.type == BOOL) return v.v.b ? 1 : 0;
    fail_with(E_TYPE, who, "() argument must be a real number", "");
}
Value int_value(const Value& v) { return mkint(v.type == BOOL ? (v.v.b ? 1 : 0) : v.v.i); }

// A float cut to an int; ints have 64 bits, so not every float fits.
Value float_to_int(double d) {
    if (d != d) fail(E_VALUE, "cannot convert float NaN to integer");
    if (d >= 9223372036854775808.0 || d < -9223372036854775808.0)
        fail(E_OVERFLOW, d - d != 0 ? "cannot convert float infinity to integer" : "float too large for a 64-bit integer");
    return mkint(static_cast<long long>(d));
}

// math: float functions in plain C++, since the kernel links no libm. They are
// good to a few units in the last place (pow() to about 12 digits when the
// result is huge or tiny); results that are whole or exact
// (sqrt(16), pow(10, 3), log10(1000), atan2(0, -1)) come out exact.
constexpr double M_PI_ = 3.141592653589793, M_E_ = 2.718281828459045;
constexpr double LN2_HI = 0.6931471803691238, LN2_LO = 1.9082149292705877e-10;   // ln 2; HI has 32 bits
constexpr double M_INF = __builtin_inf();

bool is_nan(double x) { return x != x; }
bool is_inf(double x) { return x == M_INF || x == -M_INF; }
uint64_t double_bits(double x) { uint64_t u; __builtin_memcpy(&u, &x, sizeof(u)); return u; }
double bits_double(uint64_t u) { double x; __builtin_memcpy(&x, &u, sizeof(x)); return x; }
bool sign_bit(double x) { return double_bits(x) >> 63; }
double m_fabs(double x) { return bits_double(double_bits(x) & ~(1ull << 63)); }

// x * 2^n.
double scale2(double x, int n) {
    while (n > 1023) { x *= bits_double(2046ull << 52); n -= 1023; if (is_inf(x) || x == 0) return x; }
    while (n < -1022) { x *= bits_double(1ull << 52); n += 1022; if (x == 0) return x; }
    return x * bits_double(static_cast<uint64_t>(n + 1023) << 52);
}

// Finite x > 0 as m * 2^e with m in [1, 2).
double split2(double x, int& e) {
    e = 0;
    if (x < bits_double(1ull << 52)) { x *= 18014398509481984.0; e = -54; }   // subnormal
    const uint64_t u = double_bits(x);
    e += static_cast<int>(u >> 52) - 1023;
    return bits_double((u & 0xfffffffffffffull) | 1023ull << 52);
}
// The same with m in [sqrt(1/2), sqrt(2)), so that log(m) is small.
double split2_centred(double x, int& e) {
    double m = split2(x, e);
    if (m > 1.4142135623730951) { m /= 2; ++e; }
    return m;
}

double m_sqrt(double x) {
#if defined(__x86_64__)
    __asm__("sqrtsd %1, %0" : "=x"(x) : "x"(x));
    return x;
#else
    return __builtin_sqrt(x);   // hosted test builds on other machines
#endif
}

double m_exp(double x) {
    if (is_nan(x)) return x;
    if (x > 709.8) return M_INF;
    if (x < -745.2) return 0;
    const double k = floor_d(x / LN2_HI + 0.5);
    const double r = (x - k * LN2_HI) - k * LN2_LO;   // |r| <= ln(2)/2
    double s = 1;
    for (int i = 14; i >= 1; --i) s = 1 + r * s / i;
    return scale2(s, static_cast<int>(k));
}

// log(m) for m near 1: 2 atanh((m-1)/(m+1)).
double log_centred(double m) {
    const double s = (m - 1) / (m + 1), z = s * s;
    double t = 0;
    for (int i = 25; i >= 3; i -= 2) t = z * (1.0 / i + t);
    return 2 * s + 2 * s * t;
}
// The logarithms take x > 0 (or nan).
double m_log(double x) {
    if (is_nan(x) || is_inf(x)) return x;
    int e;
    const double m = split2_centred(x, e);
    return e * LN2_HI + (log_centred(m) + e * LN2_LO);
}
double m_log2(double x) {
    if (is_nan(x) || is_inf(x)) return x;
    int e;
    const double m = split2_centred(x, e);
    return e + log_centred(m) * 1.4426950408889634;
}
double m_log10(double x) {
    if (is_nan(x) || is_inf(x)) return x;
    const double r = m_log(x) * 0.4342944819032518;
    const double n = floor_d(r + 0.5);
    if (n >= 1 && n <= 22) {   // the powers of ten a double holds exactly
        double p = 1;
        for (int i = 0; i < static_cast<int>(n); ++i) p *= 10;
        if (p == x) return n;
    }
    return r;
}

// hi + lo = a * b exactly (Dekker), for operands far from overflow.
double two_product(double a, double b, double& lo) {
    const double ta = a * 134217729.0, ah = ta - (ta - a), al = a - ah;
    const double tb = b * 134217729.0, bh = tb - (tb - b), bl = b - bh;
    const double p = a * b;
    lo = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
    return p;
}
// (ah + al) *= (bh + bl), in twice the working precision.
void pair_mul(double& ah, double& al, double bh, double bl) {
    double lo;
    const double p = two_product(ah, bh, lo);
    lo += ah * bl + al * bh;
    ah = p + lo;
    al = lo - (ah - p);
}

// x**y as C's pow() defines it. The caller rules out the domain errors:
// 0 to a negative power, and a negative number to a fractional one.
double m_pow(double x, double y) {
    if (y == 0 || x == 1) return 1;
    if (is_nan(x) || is_nan(y)) return x + y;
    const double ax = m_fabs(x);
    const bool whole = floor_d(y) == y;
    const bool odd = whole && m_fabs(y) < 9007199254740992.0 && (static_cast<long long>(y) & 1);
    const double sign = odd && sign_bit(x) ? -1 : 1;
    if (is_inf(y)) return ax == 1 ? 1 : (ax > 1) == (y > 0) ? M_INF : 0;
    if (ax == 0 || is_inf(ax)) return sign * ((ax == 0) == (y > 0) ? 0 : M_INF);
    if (ax == 1) return sign;
    int e;
    const double m = split2_centred(ax, e);
    if (whole && m_fabs(y) <= 1024) {   // repeated squaring; exact results stay exact
        double rh = 1, rl = 0, bh = m, bl = 0;
        for (int n = static_cast<int>(m_fabs(y)); n; n >>= 1) {
            if (n & 1) pair_mul(rh, rl, bh, bl);
            if (n > 1) pair_mul(bh, bl, bh, bl);
        }
        if (y < 0) {   // 1 / (rh + rl)
            double lo;
            const double q = 1 / rh, p = two_product(q, rh, lo);
            rh = q + q * ((1 - p) - lo - q * rl);
        }
        return sign * scale2(rh, e * static_cast<int>(y));
    }
    const double size = y * m_log(ax);
    if (size > 710) return sign * M_INF;
    if (size < -746) return sign * 0.0;
    const double z = y * e, n = floor_d(z + 0.5);   // 2^z * m^y, z = n + fraction
    const double t = (z - n) * (LN2_HI + LN2_LO) + y * log_centred(m);
    return sign * scale2(m_exp(t), static_cast<int>(n));
}

// 2/pi in binary, enough of it for the largest double.
constexpr uint32_t TWO_OVER_PI[] = {
    0xA2F9836E, 0x4E441529, 0xFC2757D1, 0xF534DDC0, 0xDB629599, 0x3C439041,
    0xFE5163AB, 0xDEBBC561, 0xB7246E3A, 0x424DD2E0, 0x06492EEA, 0x09D1921C,
    0xFE1DEB1C, 0xB129A73E, 0xE88235F5, 0x2EBB4484, 0xE99C7026, 0xB45F7E41,
    0x3991D639, 0x835339F4, 0x9C845F8B, 0xBDF9283B, 0x1FF897FF, 0xDE05980F,
    0xEF2F118B, 0x5A0A6D1F, 0x6D367ECF, 0x27CB09B7, 0x4F463F66, 0x9E5FEA2D,
    0x7527BAC7, 0xEBE5F17B, 0x3D0739F7, 0x8A5292EA, 0x6BFB5FB1, 0x1F8D5D08,
    0x56033046, 0xFC7B6BAB,
};
// 32 bits of 2/pi, the first one worth 2^-(at + 1); zeros in front of the point.
uint32_t two_over_pi_bits(int at) {
    const int word = at >= 0 ? at / 32 : -((31 - at) / 32), shift = at - word * 32;
    auto get = [](int i) -> uint32_t {
        return i >= 0 && i < static_cast<int>(sizeof(TWO_OVER_PI) / sizeof(TWO_OVER_PI[0])) ? TWO_OVER_PI[i] : 0;
    };
    return shift ? get(word) << shift | get(word + 1) >> (32 - shift) : get(word);
}

// Finite x as quadrant * pi/2 + r with |r| <= pi/4; returns the quadrant mod 4.
// x = M * 2^E is multiplied by the 192 bits of 2/pi that matter: those above
// only add multiples of 4 to the product, those below are lost in rounding
// (Payne and Hanek's method), so large arguments are as good as small ones.
int reduce_angle(double x, double& r) {
    const double ax = m_fabs(x);
    if (ax <= M_PI_ / 4) { r = x; return 0; }
    const uint64_t u = double_bits(ax);
    const int e = static_cast<int>(u >> 52) - 1075;
    const uint64_t mant = (u & 0xfffffffffffffull) | 1ull << 52;
    uint32_t p[6] = {};   // the product mod 4, most significant word first, 2 integer bits
    for (int part = 0; part < 2; ++part) {
        const uint64_t factor = part ? mant >> 32 : mant & 0xffffffffull;
        uint64_t carry = 0;
        for (int i = 5; i >= part; --i) {
            carry += factor * two_over_pi_bits(e - 2 + 32 * i) + p[i - part];
            p[i - part] = static_cast<uint32_t>(carry);
            carry >>= 32;
        }
    }
    int quadrant = static_cast<int>(p[0] >> 30);
    for (int i = 0; i < 6; ++i) p[i] = p[i] << 2 | (i < 5 ? p[i + 1] >> 30 : 0);
    const bool above = p[0] >> 31;   // nearer to the next quadrant: count back from it
    if (above) {
        ++quadrant;
        uint64_t carry = 1;
        for (int i = 5; i >= 0; --i) { carry += static_cast<uint32_t>(~p[i]); p[i] = static_cast<uint32_t>(carry); carry >>= 32; }
    }
    double f = 0;
    for (int i = 5; i >= 0; --i) f = (f + p[i]) / 4294967296.0;
    r = f * (M_PI_ / 2);
    if (above) r = -r;
    if (x < 0) { r = -r; quadrant = -quadrant; }
    return quadrant & 3;
}
double sin_small(double r) {
    const double z = r * r;
    double t = 0;
    for (int i = 18; i >= 2; i -= 2) t = -z / (i * (i + 1)) * (1 + t);
    return r + r * t;
}
double cos_small(double r) {
    const double z = r * r;
    double t = 0;
    for (int i = 19; i >= 3; i -= 2) t = -z / (i * (i + 1)) * (1 + t);
    return 1 - (z / 2 + z / 2 * t);
}
// These three take a finite x.
double sin_quadrant(double r, int q) {
    const double v = q & 1 ? cos_small(r) : sin_small(r);
    return q & 2 ? -v : v;
}
double m_sin(double x) { double r; const int q = reduce_angle(x, r); return sin_quadrant(r, q); }
double m_cos(double x) { double r; const int q = reduce_angle(x, r); return sin_quadrant(r, q + 1); }
double m_tan(double x) {
    double r;
    const int q = reduce_angle(x, r);
    return q & 1 ? -cos_small(r) / sin_small(r) : sin_small(r) / cos_small(r);
}

double m_atan(double x) {
    if (is_nan(x)) return x;
    if (x < 0) return -m_atan(-x);
    if (x > 1) return M_PI_ / 2 - m_atan(1 / x);
    if (x > 0.4142135623730951) return M_PI_ / 4 + m_atan((x - 1) / (x + 1));
    const double z = x * x;
    double t = 0;
    for (int i = 45; i >= 3; i -= 2) t = -z * (1.0 / i + t);
    return x + x * t;
}
double m_atan2(double y, double x) {
    if (is_nan(x) || is_nan(y)) return x + y;
    const double ay = m_fabs(y), ax = m_fabs(x);
    double t;
    if (ay == 0) t = 0;
    else if (is_inf(ay) && is_inf(ax)) t = M_PI_ / 4;
    else t = ay > ax ? M_PI_ / 2 - m_atan(ax / ay) : m_atan(ay / ax);
    if (sign_bit(x)) t = M_PI_ - t;
    return sign_bit(y) ? -t : t;
}

// Remainder of x / y with the sign of x, exact; x finite, y not 0.
double m_fmod(double x, double y) {
    const double ax = m_fabs(x), ay = m_fabs(y);
    if (is_nan(y)) return y;
    if (ax < ay) return x;
    int ex, ey;
    uint64_t r = static_cast<uint64_t>(split2(ax, ex) * 4503599627370496.0);
    const uint64_t d = static_cast<uint64_t>(split2(ay, ey) * 4503599627370496.0);
    for (int i = ex - ey; i > 0; --i) r = (r % d) << 1;
    const double v = scale2(static_cast<double>(r % d), ey - 52);
    return sign_bit(x) ? -v : v;
}

// Checks a native function's argument count and that they are all numbers.
void math_args(const char* name, const Value* a, int argc, int want, double* out) {
    if (argc != want) fail_with(E_TYPE, name, want == 1 ? "() takes exactly 1 argument" : "() takes exactly 2 arguments", "");
    for (int i = 0; i < argc; ++i) out[i] = real_number(a[i], name);
}
double math_arg(const char* name, const Value* a, int argc) {
    double x;
    math_args(name, a, argc, 1, &x);
    return x;
}
[[noreturn]] void math_domain() { fail(E_VALUE, "math domain error"); }
double math_finite(double x) { if (is_inf(x)) math_domain(); return x; }   // sin(inf) and the like
double math_positive(double x) { if (x <= 0) math_domain(); return x; }
// An infinite result from finite arguments is an error, as in Python.
Value math_range(double r, bool finite_args) {
    if (is_inf(r) && finite_args) fail(E_OVERFLOW, "math range error");
    return mkfloat(r);
}

// floor, ceil and trunc give an int, and leave one alone.
Value math_floor(const Value* a, int n) {
    const double x = math_arg("floor", a, n);
    return a[0].type == FLOAT ? float_to_int(floor_d(x)) : int_value(a[0]);
}
Value math_ceil(const Value* a, int n) {
    const double x = math_arg("ceil", a, n);
    return a[0].type == FLOAT ? float_to_int(-floor_d(-x)) : int_value(a[0]);
}
Value math_trunc(const Value* a, int n) {
    const double x = math_arg("trunc", a, n);
    return a[0].type == FLOAT ? float_to_int(x) : int_value(a[0]);
}
Value math_sqrt(const Value* a, int n) {
    const double x = math_arg("sqrt", a, n);
    if (x < 0) math_domain();
    return mkfloat(m_sqrt(x));
}
Value math_fabs(const Value* a, int n) { return mkfloat(m_fabs(math_arg("fabs", a, n))); }
Value math_exp(const Value* a, int n) {
    const double x = math_arg("exp", a, n);
    return math_range(m_exp(x), !is_inf(x));
}
Value math_log(const Value* a, int n) {   // log(x[, base])
    if (n != 1 && n != 2) fail(E_TYPE, "log() takes 1 or 2 arguments");
    double v[2];
    math_args("log", a, n, n, v);
    const double x = m_log(math_positive(v[0]));
    if (n == 1) return mkfloat(x);
    const double base = m_log(math_positive(v[1]));
    if (base == 0) fail(E_ZERODIV, "division by zero");
    return mkfloat(x / base);
}
Value math_log2(const Value* a, int n) { return mkfloat(m_log2(math_positive(math_arg("log2", a, n)))); }
Value math_log10(const Value* a, int n) { return mkfloat(m_log10(math_positive(math_arg("log10", a, n)))); }
Value math_pow(const Value* a, int n) {
    double v[2];
    math_args("pow", a, n, 2, v);
    const bool finite = !is_inf(v[0]) && !is_inf(v[1]);
    if (finite && ((v[0] == 0 && v[1] < 0) || (v[0] < 0 && floor_d(v[1]) != v[1] && !is_nan(v[1])))) math_domain();
    return math_range(m_pow(v[0], v[1]), finite);
}
Value math_fmod(const Value* a, int n) {
    double v[2];
    math_args("fmod", a, n, 2, v);
    if (is_nan(v[0])) return mkfloat(v[0]);
    if (is_inf(v[0]) || v[1] == 0) math_domain();
    return mkfloat(m_fmod(v[0], v[1]));
}
Value math_hypot(const Value* a, int n) {
    double v[2];
    math_args("hypot", a, n, 2, v);
    const double x = m_fabs(v[0]), y = m_fabs(v[1]);
    if (is_inf(x) || is_inf(y)) return mkfloat(M_INF);
    if (is_nan(x) || is_nan(y)) return mkfloat(x + y);
    if (x == 0 && y == 0) return mkfloat(0);
    int e;
    split2(x > y ? x : y, e);   // scaled so that the squares cannot overflow
    const double sx = scale2(x, -e), sy = scale2(y, -e);
    return math_range(scale2(m_sqrt(sx * sx + sy * sy), e), true);
}
Value math_sin(const Value* a, int n) { return mkfloat(m_sin(math_finite(math_arg("sin", a, n)))); }
Value math_cos(const Value* a, int n) { return mkfloat(m_cos(math_finite(math_arg("cos", a, n)))); }
Value math_tan(const Value* a, int n) { return mkfloat(m_tan(math_finite(math_arg("tan", a, n)))); }
Value math_asin(const Value* a, int n) {
    const double x = math_arg("asin", a, n);
    if (x < -1 || x > 1) math_domain();
    return mkfloat(m_atan2(x, m_sqrt((1 - x) * (1 + x))));
}
Value math_acos(const Value* a, int n) {
    const double x = math_arg("acos", a, n);
    if (x < -1 || x > 1) math_domain();
    return mkfloat(2 * m_atan2(m_sqrt(1 - x), m_sqrt(1 + x)));
}
Value math_atan(const Value* a, int n) { return mkfloat(m_atan(math_arg("atan", a, n))); }
Value math_atan2(const Value* a, int n) {
    double v[2];
    math_args("atan2", a, n, 2, v);
    return mkfloat(m_atan2(v[0], v[1]));
}
Value math_degrees(const Value* a, int n) { return mkfloat(math_arg("degrees", a, n) * (180 / M_PI_)); }
Value math_radians(const Value* a, int n) { return mkfloat(math_arg("radians", a, n) * (M_PI_ / 180)); }
Value math_isnan(const Value* a, int n) { return mkbool(is_nan(math_arg("isnan", a, n))); }
Value math_isinf(const Value* a, int n) { return mkbool(is_inf(math_arg("isinf", a, n))); }
Value math_isfinite(const Value* a, int n) {
    const double x = math_arg("isfinite", a, n);
    return mkbool(!is_nan(x) && !is_inf(x));
}
Value math_pi() { return mkfloat(M_PI_); }
Value math_e() { return mkfloat(M_E_); }
Value math_tau() { return mkfloat(2 * M_PI_); }
Value math_inf() { return mkfloat(M_INF); }
Value math_nan() { return mkfloat(__builtin_nan("")); }

constexpr NativeAttr MATH_ATTRS[] = {
    {"pi", nullptr, math_pi},
    {"e", nullptr, math_e},
    {"tau", nullptr, math_tau},
    {"inf", nullptr, math_inf},
    {"nan", nullptr, math_nan},
    {"floor", math_floor, nullptr},
    {"ceil", math_ceil, nullptr},
    {"trunc", math_trunc, nullptr},
    {"sqrt", math_sqrt, nullptr},
    {"fabs", math_fabs, nullptr},
    {"exp", math_exp, nullptr},
    {"log", math_log, nullptr},
    {"log2", math_log2, nullptr},
    {"log10", math_log10, nullptr},
    {"pow", math_pow, nullptr},
    {"fmod", math_fmod, nullptr},
    {"hypot", math_hypot, nullptr},
    {"sin", math_sin, nullptr},
    {"cos", math_cos, nullptr},
    {"tan", math_tan, nullptr},
    {"asin", math_asin, nullptr},
    {"acos", math_acos, nullptr},
    {"atan", math_atan, nullptr},
    {"atan2", math_atan2, nullptr},
    {"degrees", math_degrees, nullptr},
    {"radians", math_radians, nullptr},
    {"isnan", math_isnan, nullptr},
    {"isinf", math_isinf, nullptr},
    {"isfinite", math_isfinite, nullptr},
};

// time: time() and sleep(), on the kernel timer.

// The wall clock is read once per run, at the first time.time(); from there
// on the timer counts, so differences between two calls have its resolution
// and the clock never jumps inside a script.
bool clock_started = false;   // reset by py_main
double clock_base = 0;        // seconds since 1970 at clock_ticks
uint64_t clock_ticks = 0;

Value time_time(const Value*, int argc) {
    if (argc != 0) fail(E_TYPE, "time() takes no arguments");
    if (!clock_started) {
        clock_base = static_cast<double>(Arch::Timer::unix_time());
        clock_ticks = Arch::Timer::ticks();
        clock_started = true;
    }
    return mkfloat(clock_base + static_cast<double>(Arch::Timer::ticks() - clock_ticks) / Arch::Timer::frequency());
}

Value time_sleep(const Value* a, int argc) {
    if (argc != 1) fail(E_TYPE, "sleep() takes exactly 1 argument");
    const double seconds = real_number(a[0], "sleep");
    if (is_nan(seconds)) fail(E_VALUE, "Invalid value NaN (not a number)");
    if (seconds < 0) fail(E_VALUE, "sleep length must be non-negative");
    if (seconds > 1e12) fail(E_OVERFLOW, "sleep length is too large");
    if (seconds == 0) return nil();
    // Rounded up, plus one because the current tick is already partly over:
    // never shorter than asked for.
    const double count = -floor_d(-seconds * Arch::Timer::frequency()) + 1;
    Arch::Timer::wait_until(Arch::Timer::ticks() + static_cast<uint64_t>(count));
    return nil();
}

constexpr NativeAttr TIME_ATTRS[] = {
    {"time", time_time, nullptr},
    {"sleep", time_sleep, nullptr},
};

// A submodule is a row of its own under its dotted name ("os.path"), reached
// through a getter on its package.
constexpr NativeModule NATIVE_MODULES[] = {
    {"_native_test", TEST_ATTRS, sizeof(TEST_ATTRS) / sizeof(TEST_ATTRS[0])},
    {"sys", SYS_ATTRS, sizeof(SYS_ATTRS) / sizeof(SYS_ATTRS[0])},
    {"os", OS_ATTRS, sizeof(OS_ATTRS) / sizeof(OS_ATTRS[0])},
    {"os.path", OS_PATH_ATTRS, sizeof(OS_PATH_ATTRS) / sizeof(OS_PATH_ATTRS[0])},
    {"math", MATH_ATTRS, sizeof(MATH_ATTRS) / sizeof(MATH_ATTRS[0])},
    {"time", TIME_ATTRS, sizeof(TIME_ATTRS) / sizeof(TIME_ATTRS[0])},
};
constexpr size_t NATIVE_MODULE_COUNT = sizeof(NATIVE_MODULES) / sizeof(NATIVE_MODULES[0]);

// --- file modules ------------------------------------------------------------------
//
// `import name` of a module that is not built in runs name.py, once per run:
// the module table keeps it, and later imports get the same module. An entry is
// made before the file's body runs, so modules that import each other find the
// unfinished one instead of looping. A module whose body raised is forgotten
// and may be imported again, but keeps its slot: functions and classes it
// handed out before still refer to its globals.
struct FileModule {
    enum State { LOADING, READY, FAILED } state;
    char name[80];
    char path[MAX_PATH];
    Scope globals;
};
FileModule modules[MAX_FILE_MODULES];
size_t module_count = 0;
char script_dir[MAX_PATH] = "";   // the script's path up to and including its last '/'

// A MODULE value holds an index into NATIVE_MODULES or, from
// NATIVE_MODULE_COUNT on, into modules[].
FileModule* file_module(const Value& v) {
    return v.v.s < NATIVE_MODULE_COUNT ? nullptr : &modules[v.v.s - NATIVE_MODULE_COUNT];
}
const char* module_name(const Value& v) {
    const FileModule* m = file_module(v);
    return m ? m->name : NATIVE_MODULES[v.v.s].name;
}

// --- file objects ------------------------------------------------------------------
//
// open(path, mode) hands out a FILEOBJ: a slot in files[] plus the serial that
// slot was given when it was opened. close() frees the slot for the next
// open(), so a handle whose serial no longer matches is a closed file. The
// filesystem reads and writes whole files (FS::read_file / FS::write_file):
// a file open for reading is loaded by open(), and one open for writing
// collects its text in memory until flush(), close() or the end of the run
// writes it out.

[[noreturn]] void attr_fail(const char* owner, const char* name);

constexpr size_t MAX_FILES = 8;   // open at the same time
struct FileSlot {
    bool open;
    bool dirty;       // written to since the last flush
    char mode;        // 'r', 'w' or 'a'
    unsigned serial;
    char path[MAX_PATH];   // absolute
    uint8_t* data;    // from Memory::allocate; nullptr while there is no text
    size_t size, cap;
    size_t pos;       // next byte to read
};
FileSlot files[MAX_FILES];
unsigned file_serial = 0;
constexpr const char* FILE_TYPE_NAME = "_io.TextIOWrapper";

// The open file behind a handle, or nullptr once it has been closed.
FileSlot* file_of(const Value& v) {
    FileSlot& f = files[packed_low(v)];
    return f.open && f.serial == packed_inst(v) ? &f : nullptr;
}
FileSlot& live_file(const Value& v) {
    FileSlot* f = file_of(v);
    if (!f) fail(E_VALUE, "I/O operation on closed file.");
    return *f;
}
void need_readable(const FileSlot& f) {
    if (f.mode != 'r') fail(E_UNSUPPORTED, "not readable");
}

// Writes out what write() collected. False when the filesystem refused.
bool file_flush(FileSlot& f) {
    if (f.mode == 'r' || !f.dirty) return true;
    static const uint8_t none = 0;
    if (!FS::write_file(f.path, f.data ? f.data : &none, f.size)) return false;
    f.dirty = false;
    return true;
}
void file_release(FileSlot& f) {
    if (f.data) Memory::deallocate(f.data);
    f.data = nullptr;
    f.open = false;
}

// close(): writes out and frees the slot. Closing a closed file does nothing.
void file_close(const Value& v) {
    FileSlot* f = file_of(v);
    if (!f) return;
    const bool written = file_flush(*f);
    file_release(*f);
    if (!written) fail_with(E_OSERROR, "cannot write '", f->path, "'");   // the path outlives the slot's use
}

// End of the run: whatever the script left open is written out and closed.
bool close_all_files() {
    bool ok = true;
    for (FileSlot& f : files) {
        if (!f.open) continue;
        if (!file_flush(f)) {
            say("py: cannot write '");
            say(f.path);
            say("'\n");
            ok = false;
        }
        file_release(f);
    }
    return ok;
}

// open(path[, mode]): mode is 'r' (the default), 'w' or 'a', optionally with
// a 't'. Like Python, 'w' empties the file and 'w'/'a' create a missing one
// right away, so a path that cannot be written fails here and not at close().
Value file_open(const Value* a, int argc) {
    if (argc < 1 || argc > 2) fail(E_TYPE, "open() takes one or two arguments");
    const char* path = path_arg(a[0], "open");
    const char* m = "r";
    if (argc == 2) {
        if (a[1].type != STR) fail(E_TYPE, "open() mode must be a string");
        m = str_of(a[1]);
    }
    char mode = 0;
    bool bad = !m[0], unsupported = false, text = false;
    for (size_t i = 0; m[i]; ++i) {
        const char c = m[i];
        if ((c == 'r' || c == 'w' || c == 'a') && !mode) mode = c;
        else if (c == 't' && !text) text = true;
        else if (c == 'b' || c == '+' || c == 'x') unsupported = true;   // Python has them, kpy does not
        else bad = true;
    }
    if (bad || (!mode && !unsupported)) fail_with(E_VALUE, "invalid mode: '", m, "'");
    if (unsupported) fail_with(E_VALUE, "unsupported mode: '", m, "'");

    size_t id = 0;
    while (id < MAX_FILES && files[id].open) ++id;
    if (id == MAX_FILES) fail_with(E_OSERROR, "[Errno 24] Too many open files: '", path, "'");
    FileSlot& f = files[id];

    const bool fits = abs_path(path, f.path, sizeof(f.path));
    if (fits && FS::is_directory(f.path)) fail_with(E_ISADIR, "[Errno 21] Is a directory: '", path, "'");
    size_t size = 0;
    const bool exists = fits && FS::file_size(f.path, size);
    if (!fits || (mode == 'r' && !exists))
        fail_with(E_FILENOTFOUND, "[Errno 2] No such file or directory: '", path, "'");
    if (!exists) {   // a new file needs a directory to be created in
        char parent[MAX_PATH];
        copy_str(parent, f.path, sizeof(parent));
        size_t cut = slen(parent);
        while (parent[cut] != '/') --cut;   // an absolute path starts with one
        parent[cut ? cut : 1] = 0;
        if (!FS::is_directory(parent)) {
            if (path_exists(parent)) fail_with(E_NOTADIR, "[Errno 20] Not a directory: '", path, "'");
            fail_with(E_FILENOTFOUND, "[Errno 2] No such file or directory: '", path, "'");
        }
    }

    f.data = nullptr;
    f.size = f.cap = f.pos = 0;
    if (exists && mode != 'w' && size != 0) {   // 'r' and 'a' start from what is there
        f.data = static_cast<uint8_t*>(Memory::allocate(size, 1));
        if (!f.data) fail(E_MEMORY, "out of memory");
        size_t got = 0;
        if (!FS::read_file(f.path, f.data, size, got)) {
            file_release(f);
            fail_with(E_OSERROR, "cannot read '", path, "'");
        }
        f.size = f.cap = got;
    }
    if (mode == 'w' || !exists) {
        static const uint8_t none = 0;
        if (!FS::write_file(f.path, &none, 0)) fail_with(E_OSERROR, "cannot write '", path, "'");
    }
    f.open = true;
    f.dirty = false;
    f.mode = mode;
    f.serial = ++file_serial;
    return mkpacked(FILEOBJ, f.serial, id);
}

// The next line of a file open for reading, with its '\n' (the last line may
// have none). False at the end of the file.
bool file_line(const Value& v, Value& out) {
    FileSlot& f = live_file(v);
    need_readable(f);
    if (f.pos >= f.size) return false;
    size_t n = 0;
    while (f.pos + n < f.size)
        if (f.data[f.pos + n++] == '\n') break;
    out = mkstr(reinterpret_cast<const char*>(f.data) + f.pos, n);
    if (out.type != STR) fail(E_MEMORY, "out of memory");
    f.pos += n;
    return true;
}

// Is `node` a call of the builtin open()? Its result is then a file nothing
// else can refer to: `open(p).read()` and `for line in open(p):` close it
// themselves when they are done, as Python's reference counting would, so
// that such one-liners do not use up the MAX_FILES slots.
bool is_open_call(int node) {
    Value shadow;
    return nodes[node].kind == Node::CALL && nodes[nodes[node].a].kind == Node::NAME &&
           str_eq(nodes[nodes[node].a].text, "open") && !lookup("open", shadow);
}

Value call_file_method(const Value& obj, const char* name, const Value* args, int argc) {
    if (str_eq(name, "close")) {
        if (argc != 0) fail(E_TYPE, "close() takes no arguments");
        file_close(obj);
        return nil();
    }
    const bool is_read = str_eq(name, "read"), is_readline = str_eq(name, "readline"),
               is_readlines = str_eq(name, "readlines"), is_write = str_eq(name, "write"),
               is_flush = str_eq(name, "flush");
    if (!is_read && !is_readline && !is_readlines && !is_write && !is_flush) attr_fail(FILE_TYPE_NAME, name);
    FileSlot& f = live_file(obj);
    if (is_read) {   // read() / read(None) / read(-1): the rest; read(n): at most n characters
        if (argc > 1) fail(E_TYPE, "read() takes at most one argument");
        need_readable(f);
        size_t n = f.size - f.pos;
        if (argc == 1 && args[0].type != NIL) {
            if (args[0].type != INT) fail(E_TYPE, "read() size must be an integer or None");
            if (args[0].v.i >= 0 && static_cast<unsigned long long>(args[0].v.i) < n)
                n = static_cast<size_t>(args[0].v.i);
        }
        const Value s = mkstr(reinterpret_cast<const char*>(f.data) + f.pos, n);
        if (s.type != STR) fail(E_MEMORY, "out of memory");
        f.pos += n;
        return s;
    }
    if (is_readline) {
        if (argc != 0) fail(E_TYPE, "readline() takes no arguments");
        Value line;
        return file_line(obj, line) ? line : mkstr("", 0);
    }
    if (is_readlines) {
        if (argc != 0) fail(E_TYPE, "readlines() takes no arguments");
        need_readable(f);
        const size_t start = f.pos;
        const Value l = new_list_value();
        ListSlot& ls = lists[l.v.s];
        Value line;
        while (file_line(obj, line)) {
            if (ls.count >= MAX_LIST_ITEMS) {   // nothing was read, as far as the script can tell
                ls.used = false;
                f.pos = start;
                fail(E_MEMORY, "file has too many lines for a list");
            }
            ls.items[ls.count++] = line;
        }
        return l;
    }
    if (is_flush) {
        if (argc != 0) fail(E_TYPE, "flush() takes no arguments");
        if (!file_flush(f)) fail_with(E_OSERROR, "cannot write '", f.path, "'");
        return nil();
    }
    // write(text): the number of characters written.
    if (argc != 1) fail(E_TYPE, "write() takes exactly one argument");
    if (f.mode == 'r') fail(E_UNSUPPORTED, "not writable");
    if (args[0].type != STR) fail(E_TYPE, "write() argument must be str");
    const char* s = str_of(args[0]);
    const size_t n = slen(s);
    if (f.size + n > f.cap) {
        size_t cap = f.cap ? f.cap : 256;
        while (cap < f.size + n) cap *= 2;
        uint8_t* grown = static_cast<uint8_t*>(Memory::allocate(cap, 1));
        if (!grown) fail(E_MEMORY, "out of memory");
        for (size_t i = 0; i < f.size; ++i) grown[i] = f.data[i];
        if (f.data) Memory::deallocate(f.data);
        f.data = grown;
        f.cap = cap;
    }
    for (size_t i = 0; i < n; ++i) f.data[f.size + i] = static_cast<uint8_t>(s[i]);
    f.size += n;
    if (n) f.dirty = true;
    return mkint(static_cast<long long>(n));
}

constexpr const char* const BUILTINS[] = {
    "print", "len", "range", "str", "int", "float", "abs", "min", "max",
    "sum", "sorted", "input", "open", "__fmt", nullptr
};

void to_text(const Value& v, char* out, size_t cap);
void repr_text(const Value& v, char* out, size_t cap);
void instance_text(const Value& v, char* out, size_t cap, bool repr);

// Text of a container element: repr() for strings (quoted, with '\n' and the
// like escaped) and instances (their __repr__), else str().
void elem_text(const Value& v, char* out, size_t cap) {
    if (v.type == INSTANCE || v.type == STR) repr_text(v, out, cap); else to_text(v, out, cap);
}

// Python-style float text: up to 6 decimals with trailing zeros trimmed, but
// always at least one ("2.0", "1.5", "0.333333"). From 2^63 on, where the
// integer part no longer fits, it is "1.5e+30" with as many decimals.
void float_text(double d, char* out, size_t cap) {
    if (is_nan(d)) { copy_str(out, "nan", cap); return; }
    const bool neg = d < 0;
    if (neg) d = -d;
    if (is_inf(d)) { copy_str(out, neg ? "-inf" : "inf", cap); return; }
    if (d >= 9223372036854775808.0) {
        int e = static_cast<int>(m_log10(d));
        long long digits = static_cast<long long>(d / m_pow(10, e) * 1000000.0 + 0.5);
        if (digits < 1000000) digits = static_cast<long long>(d / m_pow(10, --e) * 1000000.0 + 0.5);
        if (digits >= 10000000) { digits = (digits + 5) / 10; ++e; }
        float_text(static_cast<double>(digits) / 1000000.0, out, cap);
        size_t o = slen(out);
        if (o > 2 && out[o - 1] == '0' && out[o - 2] == '.') out[o -= 2] = 0;   // 1e+30, not 1.0e+30
        copy_str(out + o, "e+", cap - o);
        append_num(e, out, cap);
        if (neg) {
            for (size_t i = slen(out) + 1; i > 0; --i) out[i] = out[i - 1];
            out[0] = '-';
        }
        return;
    }
    long long whole = static_cast<long long>(d);
    long long frac = static_cast<long long>((d - static_cast<double>(whole)) * 1000000.0 + 0.5);
    if (frac >= 1000000) { frac -= 1000000; ++whole; }
    out[0] = 0;
    if (neg) copy_str(out, "-", cap);
    append_num(whole, out, cap);
    char tail[10];
    tail[0] = '.';
    for (int i = 6; i >= 1; --i) { tail[i] = static_cast<char>('0' + frac % 10); frac /= 10; }
    int end = 6;
    while (end > 1 && tail[end] == '0') --end;
    tail[end + 1] = 0;
    const size_t o = slen(out);
    copy_str(out + o, tail, cap - o);
}

void to_text(const Value& v, char* out, size_t cap) {
    if (stack_exhausted()) runtime_fail("maximum recursion depth exceeded");   // a list that contains itself
    switch (v.type) {
    case NIL:   copy_str(out, "None", cap); break;
    case BOOL:  copy_str(out, v.v.b ? "True" : "False", cap); break;
    case INT:   out[0] = 0; append_num(v.v.i, out, cap); break;
    case FLOAT: float_text(v.v.d, out, cap); break;
    case STR:   copy_str(out, str_of(v), cap); break;
    case LIST: {
        size_t o = 0;
        if (o + 1 < cap) out[o++] = '[';
        const ListSlot* l = list_of(v);
        for (size_t i = 0; i < l->count; ++i) {
            if (i && o + 2 < cap) { out[o++] = ','; out[o++] = ' '; }
            char item[MAX_STR];
            elem_text(l->items[i], item, sizeof(item));
            for (size_t q = 0; item[q] && o + 2 < cap; ++q) out[o++] = item[q];
        }
        if (o + 1 < cap) out[o++] = ']';
        out[o] = 0;
        break;
    }
    case DICT: {
        size_t o = 0;
        if (o + 1 < cap) out[o++] = '{';
        const DictSlot* d = dict_of(v);
        for (size_t i = 0; i < d->count; ++i) {
            if (i && o + 2 < cap) { out[o++] = ','; out[o++] = ' '; }
            for (int part = 0; part < 2; ++part) {
                const Value& x = part == 0 ? d->keys[i] : d->vals[i];
                if (part == 1 && o + 2 < cap) { out[o++] = ':'; out[o++] = ' '; }
                char item[MAX_STR];
                elem_text(x, item, sizeof(item));
                for (size_t q = 0; item[q] && o + 2 < cap; ++q) out[o++] = item[q];
            }
        }
        if (o + 1 < cap) out[o++] = '}';
        out[o] = 0;
        break;
    }
    case EXC: copy_str(out, exc_msg(v), cap); break;
    case INSTANCE: instance_text(v, out, cap, false); break;
    case CLASS: {
        copy_str(out, "<class '", cap);
        size_t o = slen(out);
        copy_str(out + o, classes[v.v.s].module, cap - o);
        o = slen(out);
        copy_str(out + o, ".", cap - o);
        o = slen(out);
        copy_str(out + o, classes[v.v.s].name, cap - o);
        o = slen(out);
        copy_str(out + o, "'>", cap - o);
        break;
    }
    case BOUND: {
        copy_str(out, "<bound method ", cap);
        size_t o = slen(out);
        copy_str(out + o, funcs[packed_low(v)].name, cap - o);
        o = slen(out);
        copy_str(out + o, ">", cap - o);
        break;
    }
    case SUPER: copy_str(out, "<super object>", cap); break;
    case MODULE: {
        copy_str(out, "<module '", cap);
        size_t o = slen(out);
        copy_str(out + o, module_name(v), cap - o);
        o = slen(out);
        const FileModule* m = file_module(v);
        copy_str(out + o, m ? "' from '" : "' (built-in)>", cap - o);
        if (!m) break;
        o = slen(out);
        copy_str(out + o, m->path, cap - o);
        o = slen(out);
        copy_str(out + o, "'>", cap - o);
        break;
    }
    case NATIVEFN: {
        copy_str(out, "<built-in function ", cap);
        size_t o = slen(out);
        copy_str(out + o, NATIVE_MODULES[packed_inst(v)].attrs[packed_low(v)].name, cap - o);
        o = slen(out);
        copy_str(out + o, ">", cap - o);
        break;
    }
    case FILEOBJ: {
        const FileSlot* f = file_of(v);
        if (!f) { copy_str(out, "<closed file>", cap); break; }
        const char mode[2] = {f->mode, 0};
        copy_str(out, "<file '", cap);
        size_t o = slen(out);
        copy_str(out + o, f->path, cap - o);
        o = slen(out);
        copy_str(out + o, "' mode '", cap - o);
        o = slen(out);
        copy_str(out + o, mode, cap - o);
        o = slen(out);
        copy_str(out + o, "'>", cap - o);
        break;
    }
    case EXCTYPE: {
        copy_str(out, "<class '", cap);
        size_t o = slen(out);
        copy_str(out + o, EXC_TYPES[v.v.i].name, cap - o);
        o = slen(out);
        copy_str(out + o, "'>", cap - o);
        break;
    }
    default: {
        copy_str(out, "<function ", cap);
        size_t o = slen(out);
        copy_str(out + o, funcs[v.v.s].name, cap - o);
        o = slen(out);
        copy_str(out + o, ">", cap - o);
    }
    }
}

// --- format specs (f-strings and str.format) ----------------------------------------
//
// [[fill]align][sign][#][0][width][,|_][.precision][type] with types
// s d b o x X f F (and none). Floats take no e/g types; a float with a
// precision but no type is rendered fixed-point.

struct Spec {
    char fill = ' ', align = 0, sign = '-', group = 0, type = 0;
    bool alt = false;
    int width = 0, prec = -1;
};

bool is_align(char c) { return c == '<' || c == '>' || c == '^' || c == '='; }

bool parse_spec(const char* s, Spec& sp) {
    size_t i = 0;
    const size_t n = slen(s);
    if (n >= 2 && is_align(s[1])) { sp.fill = s[0]; sp.align = s[1]; i = 2; }
    else if (n >= 1 && is_align(s[0])) { sp.align = s[0]; i = 1; }
    if (s[i] == '+' || s[i] == '-' || s[i] == ' ') sp.sign = s[i++];
    if (s[i] == '#') { sp.alt = true; ++i; }
    if (s[i] == '0') {
        if (!sp.align) { sp.fill = '0'; sp.align = '='; }
        ++i;
    }
    while (s[i] >= '0' && s[i] <= '9') { sp.width = sp.width * 10 + (s[i] - '0'); ++i; if (sp.width > 1000) return false; }
    if (s[i] == ',' || s[i] == '_') sp.group = s[i++];
    if (s[i] == '.') {
        ++i;
        if (!(s[i] >= '0' && s[i] <= '9')) return false;
        sp.prec = 0;
        while (s[i] >= '0' && s[i] <= '9') { sp.prec = sp.prec * 10 + (s[i] - '0'); ++i; if (sp.prec > 1000) return false; }
    }
    if (s[i]) sp.type = s[i++];
    return s[i] == 0;
}

// Appends |a| in fixed-point with `prec` decimals (round-half-even on exact ties).
void fixed_text(double a, int prec, char* out, size_t cap) {
    if (is_nan(a) || is_inf(a)) { copy_str(out, is_nan(a) ? "nan" : "inf", cap); return; }
    if (prec > 15) fail(E_VALUE, "format: precision too large");
    if (a >= 1.8e19) fail(E_VALUE, "format: float too large");
    unsigned long long scale = 1;
    for (int i = 0; i < prec; ++i) scale *= 10;
    unsigned long long whole = static_cast<unsigned long long>(a);
    const double fd = (a - static_cast<double>(whole)) * static_cast<double>(scale);
    unsigned long long fl = static_cast<unsigned long long>(fd);
    const double rem = fd - static_cast<double>(fl);
    if (rem > 0.5 || (rem == 0.5 && (((prec == 0 ? whole : fl) & 1) != 0))) ++fl;
    if (fl >= scale) { fl -= scale; ++whole; }
    char d[24]; int n = 0;
    do { d[n++] = static_cast<char>('0' + whole % 10); whole /= 10; } while (whole);
    size_t o = 0;
    for (int i = n - 1; i >= 0 && o + 1 < cap; --i) out[o++] = d[i];
    if (prec > 0 && o + static_cast<size_t>(prec) + 2 < cap) {
        out[o++] = '.';
        for (int i = prec - 1; i >= 0; --i) { out[o + static_cast<size_t>(i)] = static_cast<char>('0' + fl % 10); fl /= 10; }
        o += static_cast<size_t>(prec);
    }
    out[o] = 0;
}

// repr(): quoted, with the common escapes, for non-strings same as str().
void repr_text(const Value& v, char* out, size_t cap) {
    if (v.type == EXC) {   // ValueError('msg'); a KeyError's message is already a repr
        const char* m = exc_msg(v);
        const bool quote = m[0] && exc_type(v) != E_KEY;
        size_t o = 0;
        auto put = [&](const char* t) { for (; *t && o + 1 < cap; ++t) out[o++] = *t; };
        put(EXC_TYPES[exc_type(v)].name);
        put(quote ? "('" : "(");
        put(m);
        put(quote ? "')" : ")");
        out[o] = 0;
        return;
    }
    if (v.type == INSTANCE) { instance_text(v, out, cap, true); return; }
    if (v.type != STR) { to_text(v, out, cap); return; }
    const char* t = str_of(v);
    bool has_sq = false, has_dq = false;
    for (size_t i = 0; t[i]; ++i) { if (t[i] == '\'') has_sq = true; if (t[i] == '"') has_dq = true; }
    const char q = (has_sq && !has_dq) ? '"' : '\'';
    size_t o = 0;
    auto put = [&](char c) { if (o + 1 < cap) out[o++] = c; };
    put(q);
    for (size_t i = 0; t[i]; ++i) {
        const char c = t[i];
        if (c == '\\') { put('\\'); put('\\'); }
        else if (c == '\n') { put('\\'); put('n'); }
        else if (c == '\t') { put('\\'); put('t'); }
        else if (c == q) { put('\\'); put(c); }
        else put(c);
    }
    put(q);
    out[o] = 0;
}

// Formats `v` per `conv` ("", "r", "s", "a") and `spec` into out.
void format_value(Value v, const char* spec, const char* conv, char* out, size_t cap) {
    char tmp[MAX_STR];
    if (conv[0] == 'r' || conv[0] == 'a') {
        repr_text(v, tmp, sizeof(tmp));
        v = mkstr(tmp, slen(tmp));
    } else if (conv[0] == 's') {
        to_text(v, tmp, sizeof(tmp));
        v = mkstr(tmp, slen(tmp));
    }
    if (!spec[0]) { to_text(v, out, cap); return; }

    Spec sp;
    if (!parse_spec(spec, sp)) fail(E_VALUE, "format: invalid format spec");

    const bool numeric = v.type == INT || v.type == BOOL || v.type == FLOAT;
    char body[MAX_STR];     // digits / text without sign or prefix
    char prefix[4] = {0, 0, 0, 0};
    bool neg = false;

    if (!numeric) {
        if (sp.type && sp.type != 's') fail(E_VALUE, "format: bad type for this value");
        if (sp.sign != '-' || sp.alt || sp.group) fail(E_VALUE, "format: option not allowed for strings");
        to_text(v, body, sizeof(body));
        if (sp.prec >= 0 && static_cast<size_t>(sp.prec) < slen(body)) body[sp.prec] = 0;
        if (!sp.align) sp.align = '<';
    } else {
        const bool isf = v.type == FLOAT;
        char t = sp.type;
        if (t == 's' || t == 'e' || t == 'E' || t == 'g' || t == 'G' || t == 'c' || t == '%' || t == 'n')
            fail(E_VALUE, "format: unsupported type for number");
        if (isf && (t == 'd' || t == 'b' || t == 'o' || t == 'x' || t == 'X'))
            fail(E_VALUE, "format: integer type needs an int");
        if (!isf && sp.prec >= 0 && t != 'f' && t != 'F')
            fail(E_VALUE, "format: precision not allowed for integers");
        if (isf || t == 'f' || t == 'F') {
            const double d = isf ? v.v.d : static_cast<double>(v.type == BOOL ? (v.v.b ? 1 : 0) : v.v.i);
            neg = d < 0;
            const double a = neg ? -d : d;
            if (t == 0 && sp.prec < 0) float_text(a, body, sizeof(body));
            else fixed_text(a, sp.prec < 0 ? 6 : sp.prec, body, sizeof(body));
        } else {
            long long x = v.type == BOOL ? (v.v.b ? 1 : 0) : v.v.i;
            neg = x < 0;
            unsigned long long u = neg ? 0ull - static_cast<unsigned long long>(x) : static_cast<unsigned long long>(x);
            const unsigned base = t == 'x' || t == 'X' ? 16 : t == 'o' ? 8 : t == 'b' ? 2 : 10;
            char d[72]; int n = 0;
            do {
                const unsigned dig = static_cast<unsigned>(u % base);
                d[n++] = static_cast<char>(dig < 10 ? '0' + dig : (t == 'X' ? 'A' : 'a') + dig - 10);
                u /= base;
            } while (u);
            for (int i = 0; i < n; ++i) body[i] = d[n - 1 - i];
            body[n] = 0;
            if (sp.alt && base != 10) { prefix[0] = '0'; prefix[1] = t; }
        }
        if (sp.group) {   // group the integer part in threes
            char g[MAX_STR];
            size_t ip = 0;
            while (body[ip] >= '0' && body[ip] <= '9') ++ip;
            size_t o = 0;
            for (size_t i = 0; i < ip; ++i) {
                if (i && (ip - i) % 3 == 0 && o + 1 < sizeof(g)) g[o++] = sp.group;
                if (o + 1 < sizeof(g)) g[o++] = body[i];
            }
            for (size_t i = ip; body[i] && o + 1 < sizeof(g); ++i) g[o++] = body[i];
            g[o] = 0;
            copy_str(body, g, sizeof(body));
        }
        if (!sp.align) sp.align = '>';
    }

    char signc = 0;
    if (numeric) signc = neg ? '-' : (sp.sign == '+' ? '+' : sp.sign == ' ' ? ' ' : 0);
    char head[8];
    size_t hl = 0;
    if (signc) head[hl++] = signc;
    for (size_t i = 0; prefix[i]; ++i) head[hl++] = prefix[i];
    head[hl] = 0;

    const size_t len = hl + slen(body);
    const size_t pad = sp.width > 0 && static_cast<size_t>(sp.width) > len ? static_cast<size_t>(sp.width) - len : 0;
    if (len + pad + 1 > cap) fail(E_VALUE, "format: result too long");
    size_t left = 0, mid = 0, right = 0;
    if (sp.align == '<') right = pad;
    else if (sp.align == '>') left = pad;
    else if (sp.align == '^') { left = pad / 2; right = pad - left; }
    else mid = pad;   // '=': between sign/prefix and digits
    size_t o = 0;
    for (size_t i = 0; i < left; ++i) out[o++] = sp.fill;
    for (size_t i = 0; i < hl; ++i) out[o++] = head[i];
    for (size_t i = 0; i < mid; ++i) out[o++] = sp.fill;
    for (size_t i = 0; body[i]; ++i) out[o++] = body[i];
    for (size_t i = 0; i < right; ++i) out[o++] = sp.fill;
    out[o] = 0;
}

// "{} {1:>5} {!r} {{}}".format(...): positional fields only.
Value str_format(const char* fmt, const Value* args, int argc) {
    char out[MAX_STR];
    size_t o = 0;
    auto put = [&](char c) { if (o + 1 >= sizeof(out)) fail(E_VALUE, "format: result too long"); out[o++] = c; };
    int auto_idx = 0;
    int mode = 0;   // 1 = automatic numbering, 2 = manual
    auto take = [&](const char* name, size_t nl) -> const Value& {
        int idx;
        if (nl == 0) {
            if (mode == 2) fail(E_VALUE, "format: cannot mix automatic and manual numbering");
            mode = 1;
            idx = auto_idx++;
        } else {
            idx = 0;
            for (size_t i = 0; i < nl; ++i) {
                if (name[i] < '0' || name[i] > '9') fail(E_VALUE, "format: only positional fields are supported");
                idx = idx * 10 + (name[i] - '0');
                if (idx > 1000) break;
            }
            if (mode == 1) fail(E_VALUE, "format: cannot mix automatic and manual numbering");
            mode = 2;
        }
        if (idx >= argc) fail(E_VALUE, "format: not enough arguments");
        return args[idx];
    };

    for (size_t i = 0; fmt[i];) {
        const char c = fmt[i];
        if (c == '{' && fmt[i + 1] == '{') { put('{'); i += 2; continue; }
        if (c == '}') {
            if (fmt[i + 1] == '}') { put('}'); i += 2; continue; }
            fail(E_VALUE, "format: single '}' in format string");
        }
        if (c != '{') { put(c); ++i; continue; }

        size_t k = i + 1;
        int depth = 0;
        for (; fmt[k]; ++k) {
            if (fmt[k] == '{') ++depth;
            else if (fmt[k] == '}') { if (depth == 0) break; --depth; }
        }
        if (!fmt[k]) fail(E_VALUE, "format: unterminated '{'");
        size_t e = i + 1;
        while (e < k && fmt[e] != '!' && fmt[e] != ':') ++e;
        const Value& arg = take(fmt + i + 1, e - (i + 1));
        char conv[2] = {0, 0};
        if (e < k && fmt[e] == '!') {
            if (e + 1 >= k || (fmt[e + 1] != 'r' && fmt[e + 1] != 's' && fmt[e + 1] != 'a'))
                fail(E_VALUE, "format: bad conversion");
            conv[0] = fmt[e + 1];
            e += 2;
            if (e < k && fmt[e] != ':') fail(E_VALUE, "format: bad conversion");
        }
        char spec[96];
        size_t so = 0;
        if (e < k && fmt[e] == ':') {   // nested {} / {N} inside the spec take arguments too
            for (size_t q = e + 1; q < k;) {
                if (fmt[q] != '{') {
                    if (so + 1 >= sizeof(spec)) fail(E_VALUE, "format: spec too long");
                    spec[so++] = fmt[q++];
                    continue;
                }
                size_t r = q + 1;
                while (r < k && fmt[r] != '}') ++r;
                if (r >= k) fail(E_VALUE, "format: bad nested field");
                char nt[MAX_STR];
                to_text(take(fmt + q + 1, r - (q + 1)), nt, sizeof(nt));
                for (size_t z = 0; nt[z]; ++z) {
                    if (so + 1 >= sizeof(spec)) fail(E_VALUE, "format: spec too long");
                    spec[so++] = nt[z];
                }
                q = r + 1;
            }
        }
        spec[so] = 0;
        char piece[MAX_STR];
        format_value(arg, spec, conv, piece, sizeof(piece));
        for (size_t z = 0; piece[z]; ++z) put(piece[z]);
        i = k + 1;
    }
    out[o] = 0;
    return mkstr(out, o);
}

Value eval(int n);

// Raises `type` with the message pre + mid + post, kept in the arena.
[[noreturn]] void fail_with(ExcType type, const char* pre, const char* mid, const char* post) {
    char m[MAX_STR];
    copy_str(m, pre, sizeof(m));
    size_t o = slen(m);
    copy_str(m + o, mid, sizeof(m) - o);
    o = slen(m);
    copy_str(m + o, post, sizeof(m) - o);
    const Value v = mkstr(m, slen(m));
    fail(type, v.type == STR ? str_of(v) : pre);
}
// KeyError: 'key' -- like Python, the message is the repr of the missing key.
[[noreturn]] void key_fail(const Value& key) {
    char m[MAX_STR];
    repr_text(key, m, sizeof(m));
    fail_with(E_KEY, m, "", "");
}
[[noreturn]] void name_fail(const char* name) { fail_with(E_NAME, "name '", name, "' is not defined"); }

Value new_list_value() {
    for (size_t i = 0; i < MAX_LISTS; ++i)
        if (!lists[i].used) {
            lists[i].used = true;
            lists[i].count = 0;
            Value out;
            out.type = LIST;
            out.v.s = i;
            return out;
        }
    fail(E_MEMORY, "out of memory (too many lists)");
}

Value new_dict_value() {
    for (size_t i = 0; i < MAX_DICTS; ++i)
        if (!dicts[i].used) {
            dicts[i].used = true;
            dicts[i].count = 0;
            Value out;
            out.type = DICT;
            out.v.s = i;
            return out;
        }
    fail(E_MEMORY, "out of memory (too many dicts)");
}

// Keys are strings or ints; returns the entry index or -1.
void check_key(const Value& k) {
    if (k.type != STR && k.type != INT) fail(E_TYPE, "dict keys must be str or int");
}
int dict_find(const DictSlot* d, const Value& k) {
    check_key(k);
    for (size_t i = 0; i < d->count; ++i) {
        const Value& c = d->keys[i];
        if (c.type != k.type) continue;
        if (k.type == INT ? c.v.i == k.v.i : str_eq(str_of(c), str_of(k))) return static_cast<int>(i);
    }
    return -1;
}
void dict_set(DictSlot* d, const Value& k, const Value& v) {
    const int at_i = dict_find(d, k);
    if (at_i >= 0) { d->vals[at_i] = v; return; }
    if (d->count >= MAX_DICT_ITEMS) fail(E_MEMORY, "dict full");
    d->keys[d->count] = k;
    d->vals[d->count] = v;
    ++d->count;
}
void dict_remove_at(DictSlot* d, int i) {
    for (size_t q = static_cast<size_t>(i) + 1; q < d->count; ++q) {
        d->keys[q - 1] = d->keys[q];
        d->vals[q - 1] = d->vals[q];
    }
    --d->count;
}

// --- classes and instances ------------------------------------------------------------

Value new_instance_value(size_t cid) {
    for (size_t i = 0; i < MAX_INSTANCES; ++i)
        if (!instances[i].used) {
            instances[i].used = true;
            instances[i].cls = cid;
            instances[i].count = 0;
            return mkinstance(i);
        }
    fail(E_MEMORY, "out of memory (too many instances)");
}

// Looks `name` up in class `cid` and then its bases (the derived class wins).
// A method sets fid; a class attribute sets val and leaves fid at -1.
bool find_member(int cid, const char* name, int& fid, Value& val) {
    fid = -1;
    for (size_t hops = 0; cid >= 0 && hops < MAX_CLASSES; ++hops) {
        const ClassDef& c = classes[cid];
        for (size_t i = c.method_count; i > 0; --i)
            if (str_eq(c.methods[i - 1].name, name)) { fid = static_cast<int>(c.methods[i - 1].fid); return true; }
        for (size_t i = 0; i < c.attr_count; ++i)
            if (str_eq(c.attrs[i].name, name)) { val = c.attrs[i].val; return true; }
        cid = c.base;
    }
    return false;
}
int find_method(int cid, const char* name) {
    int fid;
    Value v;
    return find_member(cid, name, fid, v) && fid >= 0 ? fid : -1;
}

void check_attr_name(const char* name) {
    if (slen(name) >= MAX_ATTR_NAME) fail(E_ATTR, "attribute name too long");
}
void inst_set(InstSlot* in, const char* name, const Value& v) {
    check_attr_name(name);
    for (size_t i = 0; i < in->count; ++i)
        if (str_eq(in->attrs[i].name, name)) { in->attrs[i].val = v; return; }
    if (in->count >= MAX_ATTRS) fail(E_MEMORY, "too many attributes on an instance");
    copy_str(in->attrs[in->count].name, name, MAX_ATTR_NAME);
    in->attrs[in->count].val = v;
    ++in->count;
}
void class_set(ClassDef& c, const char* name, const Value& v) {
    check_attr_name(name);
    for (size_t i = 0; i < c.attr_count; ++i)
        if (str_eq(c.attrs[i].name, name)) { c.attrs[i].val = v; return; }
    if (c.attr_count >= MAX_CLASS_ATTRS) fail(E_MEMORY, "too many class attributes");
    copy_str(c.attrs[c.attr_count].name, name, MAX_ATTR_NAME);
    c.attrs[c.attr_count].val = v;
    ++c.attr_count;
}

Value mkmodule(size_t id) { Value v; v.type = MODULE; v.v.s = id; return v; }

bool import_file(const char* name, Value& out);

// `import name`: the module's value, or ModuleNotFoundError. Built-in modules
// come first, so a file cannot replace one.
Value import_module(const char* name) {
    for (size_t i = 0; i < NATIVE_MODULE_COUNT; ++i)
        if (str_eq(NATIVE_MODULES[i].name, name)) return mkmodule(i);
    for (size_t i = 0; i < module_count; ++i)
        if (modules[i].state != FileModule::FAILED && str_eq(modules[i].name, name))
            return mkmodule(NATIVE_MODULE_COUNT + i);
    Value m;
    if (import_file(name, m)) return m;
    fail_with(E_MODNOTFOUND, "No module named '", name, "'");
}

// mod.name: a global of a file module; a constant's value or a callable
// native function of a built-in one.
bool module_attr(const Value& mod, const char* name, Value& out) {
    if (const FileModule* fm = file_module(mod)) return scope_get(fm->globals, name, out);
    const NativeModule& m = NATIVE_MODULES[mod.v.s];
    for (size_t i = 0; i < m.count; ++i) {
        if (!str_eq(m.attrs[i].name, name)) continue;
        out = m.attrs[i].get ? m.attrs[i].get() : mkpacked(NATIVEFN, mod.v.s, i);
        return true;
    }
    return false;
}

Value call_native(const Value& fn, const Value* args, int argc) {
    return NATIVE_MODULES[packed_inst(fn)].attrs[packed_low(fn)].fn(args, argc);
}

[[noreturn]] void attr_fail(const char* owner, const char* name) {
    char m[MAX_STR];
    copy_str(m, "'", sizeof(m));
    size_t o = slen(m);
    copy_str(m + o, owner, sizeof(m) - o);
    o = slen(m);
    copy_str(m + o, "' object has no attribute '", sizeof(m) - o);
    o = slen(m);
    copy_str(m + o, name, sizeof(m) - o);
    o = slen(m);
    copy_str(m + o, "'", sizeof(m) - o);
    const Value v = mkstr(m, slen(m));
    fail(E_ATTR, v.type == STR ? str_of(v) : "object has no such attribute");
}

// obj.name for instances, classes and super(): instance attributes first,
// then the class chain; a method found through an instance comes back bound.
Value get_attr(const Value& obj, const char* name) {
    int fid;
    Value val;
    if (obj.type == INSTANCE) {
        const InstSlot* in = inst_of(obj);
        for (size_t i = 0; i < in->count; ++i)
            if (str_eq(in->attrs[i].name, name)) return in->attrs[i].val;
        if (find_member(static_cast<int>(in->cls), name, fid, val))
            return fid >= 0 ? mkpacked(BOUND, obj.v.s, static_cast<size_t>(fid)) : val;
        attr_fail(classes[in->cls].name, name);
    }
    if (obj.type == CLASS) {
        if (str_eq(name, "__name__")) return mkstr(classes[obj.v.s].name, slen(classes[obj.v.s].name));
        if (find_member(static_cast<int>(obj.v.s), name, fid, val)) return fid >= 0 ? mkfunc(static_cast<size_t>(fid)) : val;
        attr_fail(classes[obj.v.s].name, name);
    }
    if (obj.type == SUPER) {
        const size_t base = packed_low(obj);
        if (base > 0 && find_member(static_cast<int>(base - 1), name, fid, val))
            return fid >= 0 ? mkpacked(BOUND, packed_inst(obj), static_cast<size_t>(fid)) : val;
        attr_fail("super", name);
    }
    if (obj.type == MODULE) {
        Value out;
        if (module_attr(obj, name, out)) return out;
        const FileModule* fm = file_module(obj);
        const bool partial = fm && fm->state == FileModule::LOADING;
        char pre[MAX_STR];
        copy_str(pre, partial ? "partially initialized module '" : "module '", sizeof(pre));
        size_t o = slen(pre);
        copy_str(pre + o, module_name(obj), sizeof(pre) - o);
        o = slen(pre);
        copy_str(pre + o, "' has no attribute '", sizeof(pre) - o);
        fail_with(E_ATTR, pre, name, partial ? "' (most likely due to a circular import)" : "'");
    }
    if (obj.type == FILEOBJ) {
        if (str_eq(name, "closed")) return mkbool(file_of(obj) == nullptr);
        attr_fail(FILE_TYPE_NAME, name);
    }
    attr_fail("object", name);
}

Value call_dict_method(const Value& obj, const char* name, const Value* args, int argc) {
    DictSlot* d = dict_of(obj);
    if (str_eq(name, "keys") || str_eq(name, "values")) {
        if (argc != 0) fail(E_TYPE, "keys()/values() take no arguments");
        const bool want_keys = str_eq(name, "keys");
        const Value out = new_list_value();
        ListSlot* l = list_of(out);
        for (size_t i = 0; i < d->count && i < MAX_LIST_ITEMS; ++i)
            l->items[l->count++] = want_keys ? d->keys[i] : d->vals[i];
        return out;
    }
    if (str_eq(name, "items")) {
        if (argc != 0) fail(E_TYPE, "items() takes no arguments");
        const Value out = new_list_value();
        for (size_t i = 0; i < d->count && i < MAX_LIST_ITEMS; ++i) {
            const Value pair = new_list_value();
            ListSlot* p = list_of(pair);
            p->items[0] = d->keys[i];
            p->items[1] = d->vals[i];
            p->count = 2;
            ListSlot* l = list_of(out);
            l->items[l->count++] = pair;
        }
        return out;
    }
    if (str_eq(name, "get")) {
        if (argc < 1 || argc > 2) fail(E_TYPE, "get() takes one or two arguments");
        const int i = dict_find(d, args[0]);
        if (i >= 0) return d->vals[i];
        return argc == 2 ? args[1] : nil();
    }
    if (str_eq(name, "pop")) {
        if (argc < 1 || argc > 2) fail(E_TYPE, "pop() takes one or two arguments");
        const int i = dict_find(d, args[0]);
        if (i < 0) {
            if (argc == 2) return args[1];
            key_fail(args[0]);
        }
        const Value v = d->vals[i];
        dict_remove_at(d, i);
        return v;
    }
    fail(E_ATTR, "unknown dict method");
}

Value call_list_method(const Value& obj, const char* name, const Value* args, int argc) {
    ListSlot* l = list_of(obj);
    if (str_eq(name, "append")) {
        if (argc != 1) fail(E_TYPE, "append() takes exactly one argument");
        if (l->count >= MAX_LIST_ITEMS) fail(E_MEMORY, "list full");
        l->items[l->count++] = args[0];
        return nil();
    }
    fail(E_ATTR, "unknown list method");
}

Value call_builtin(const char* name, int args_node) {
    Value args[16];
    int argc = 0;
    const bool is_print = str_eq(name, "print");
    const bool is_open = str_eq(name, "open");
    Value mode_kw;   // open(path, mode=...)
    bool have_mode = false;
    char sep[MAX_STR] = " ";
    char endt[MAX_STR] = "\n";
    bool have_sep = false, have_end = false;
    // Only print() (sep, end) and open() (mode) take keywords; anything else
    // is an error, never silently dropped. Applies to `k=v` and to each entry
    // of `**d`.
    auto apply_kw = [&](const char* kw, const Value& v) {
        if (is_open && str_eq(kw, "mode")) {
            if (have_mode) fail(E_TYPE, "got multiple values for keyword argument");
            have_mode = true;
            mode_kw = v;
            return;
        }
        const bool is_sep = str_eq(kw, "sep"), is_end = str_eq(kw, "end");
        if (!is_print || !(is_sep || is_end)) fail(E_TYPE, "unexpected keyword argument");
        if (is_sep ? have_sep : have_end) fail(E_TYPE, "got multiple values for keyword argument");
        char* dst = is_sep ? sep : endt;
        (is_sep ? have_sep : have_end) = true;
        if (v.type == NIL) copy_str(dst, is_sep ? " " : "\n", MAX_STR);
        else if (v.type == STR) copy_str(dst, str_of(v), MAX_STR);
        else fail(E_TYPE, "sep and end must be None or a string");
    };
    for (int link = args_node >= 0 ? nodes[args_node].b : -1;
         link >= 0; link = nodes[link].c) {
        const char* kw = nodes[link].text;
        const Value v = eval(nodes[link].a);
        if (nodes[link].num == 2) {   // *xs
            if (v.type != LIST) fail(E_TYPE, "argument after * must be a list");
            const ListSlot* l = list_of(v);
            for (size_t i = 0; i < l->count; ++i) {
                if (argc >= 16) fail(E_TYPE, "too many arguments");
                args[argc++] = l->items[i];
            }
            continue;
        }
        if (nodes[link].num) {   // **d
            if (v.type != DICT) fail(E_TYPE, "argument after ** must be a mapping");
            const DictSlot* d = dict_of(v);
            for (size_t i = 0; i < d->count; ++i) {
                if (d->keys[i].type != STR) fail(E_TYPE, "keywords must be strings");
                apply_kw(str_of(d->keys[i]), d->vals[i]);
            }
            continue;
        }
        if (!kw[0]) {
            if (argc >= 16) fail(E_TYPE, "too many arguments");
            args[argc++] = v;
            continue;
        }
        apply_kw(kw, v);
    }

    if (is_print) {
        char line[MAX_STR];
        line[0] = 0;
        size_t o = 0;
        for (int i = 0; i < argc; ++i) {
            if (i) for (size_t q = 0; sep[q] && o + 1 < sizeof(line); ++q) line[o++] = sep[q];
            char item[MAX_STR];
            to_text(args[i], item, sizeof(item));
            for (size_t q = 0; item[q] && o + 1 < sizeof(line); ++q) line[o++] = item[q];
        }
        line[o] = 0;
        say(line);
        say(endt);
        return nil();
    }
    if (is_open) {
        if (have_mode) {
            if (argc != 1) fail(E_TYPE, argc ? "got multiple values for argument" : "open() takes one or two arguments");
            args[argc++] = mode_kw;
        }
        return file_open(args, argc);
    }
    if (str_eq(name, "len")) {
        if (argc != 1) fail(E_TYPE, "len() takes exactly one argument");
        if (args[0].type == STR) return mkint(static_cast<long long>(slen(str_of(args[0]))));
        if (args[0].type == LIST) return mkint(static_cast<long long>(list_of(args[0])->count));
        if (args[0].type == DICT) return mkint(static_cast<long long>(dict_of(args[0])->count));
        fail(E_TYPE, "len() of an object without a length");
    }
    if (str_eq(name, "str") && argc == 1) {
        char t[MAX_STR];
        to_text(args[0], t, sizeof(t));
        return mkstr(t, slen(t));
    }
    if (str_eq(name, "int") && argc == 1) {
        if (args[0].type == INT) return args[0];
        if (args[0].type == FLOAT) return float_to_int(args[0].v.d);
        if (args[0].type == BOOL) return mkint(args[0].v.b ? 1 : 0);
        if (args[0].type == STR) {
            const char* s = str_of(args[0]);
            bool neg = s[0] == '-';
            long long r = 0;
            for (size_t i = neg ? 1 : 0; s[i]; ++i) {
                if (s[i] < '0' || s[i] > '9') fail(E_VALUE, "int(): not a number");
                r = r * 10 + (s[i] - '0');
            }
            return mkint(neg ? -r : r);
        }
        fail(E_TYPE, "int(): unsupported type");
    }
    if (str_eq(name, "float") && argc == 1) {
        if (args[0].type == FLOAT) return args[0];
        if (args[0].type == INT) return mkfloat(static_cast<double>(args[0].v.i));
        if (args[0].type == STR) {
            const char* s = str_of(args[0]);
            return mkfloat(parse_double(s));
        }
        fail(E_TYPE, "float(): unsupported type");
    }
    if (str_eq(name, "abs") && argc == 1) {
        if (args[0].type == INT) return mkint(args[0].v.i < 0 ? -args[0].v.i : args[0].v.i);
        if (args[0].type == FLOAT) return mkfloat(args[0].v.d < 0 ? -args[0].v.d : args[0].v.d);
        fail(E_TYPE, "abs(): unsupported type");
    }
    if ((str_eq(name, "min") || str_eq(name, "max")) && argc >= 1) {
        const bool want_min = str_eq(name, "min");
        // min(list) / max(list) range over the list's items.
        const Value* items = args;
        size_t count = static_cast<size_t>(argc);
        if (argc == 1 && args[0].type == LIST) {
            items = list_of(args[0])->items;
            count = list_of(args[0])->count;
            if (count == 0) fail(E_VALUE, "min()/max() of an empty list");
        }
        Value best = items[0];
        for (size_t i = 1; i < count; ++i) {
            bool take = false;
            const bool nums = (items[i].type == INT || items[i].type == FLOAT) &&
                              (best.type == INT || best.type == FLOAT);
            if (nums) {
                const double a = items[i].type == FLOAT ? items[i].v.d : static_cast<double>(items[i].v.i);
                const double b = best.type == FLOAT ? best.v.d : static_cast<double>(best.v.i);
                take = want_min ? a < b : a > b;
            } else if (items[i].type == STR && best.type == STR) {
                const int c = str_cmp(str_of(items[i]), str_of(best));
                take = want_min ? c < 0 : c > 0;
            } else {
                fail(E_TYPE, "min()/max(): cannot compare these types");
            }
            if (take) best = items[i];
        }
        return best;
    }
    if (str_eq(name, "sum") && argc == 1 && args[0].type == LIST) {
        long long total = 0;
        const ListSlot* l = list_of(args[0]);
        for (size_t i = 0; i < l->count; ++i) {
            if (l->items[i].type != INT) fail(E_TYPE, "sum(): non-integer list");
            total += l->items[i].v.i;
        }
        return mkint(total);
    }
    if (str_eq(name, "sorted") && argc == 1 && args[0].type == LIST) {
        int id = -1;
        for (size_t i = 0; i < MAX_LISTS; ++i)
            if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
        if (id < 0) fail(E_MEMORY, "out of memory");
        ListSlot& l = lists[id];
        const ListSlot* src = list_of(args[0]);
        l.count = src->count;
        for (size_t i = 0; i < src->count; ++i) l.items[i] = src->items[i];
        for (size_t i = 0; i + 1 < l.count; ++i)
            for (size_t q = 0; q + 1 + i < l.count; ++q) {
                bool swap;
                if (l.items[q].type == INT) swap = l.items[q].v.i > l.items[q + 1].v.i;
                else swap = str_cmp(str_of(l.items[q]), str_of(l.items[q + 1])) > 0;
                if (swap) { const Value t = l.items[q]; l.items[q] = l.items[q + 1]; l.items[q + 1] = t; }
            }
        Value out;
        out.type = LIST;
        out.v.s = static_cast<size_t>(id);
        return out;
    }
    if (str_eq(name, "range") && argc >= 1 && argc <= 3) {
        long long start = 0, stop = 0, step = 1;
        if (argc == 1) stop = args[0].v.i;
        else {
            start = args[0].v.i;
            stop = args[1].v.i;
            if (argc == 3) step = args[2].v.i;
        }
        if (step == 0) fail(E_VALUE, "range(): step must not be zero");
        int id = -1;
        for (size_t i = 0; i < MAX_LISTS; ++i)
            if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
        if (id < 0) fail(E_MEMORY, "out of memory");
        ListSlot& l = lists[id];
        for (long long x = start; step > 0 ? x < stop : x > stop; x += step) {
            if (l.count >= MAX_LIST_ITEMS) break;
            l.items[l.count++] = mkint(x);
        }
        Value out;
        out.type = LIST;
        out.v.s = static_cast<size_t>(id);
        return out;
    }
    if (str_eq(name, "__fmt")) {   // target of the f-string desugaring (see lex_fstring_body)
        if (argc != 3 || args[1].type != STR || args[2].type != STR) runtime_fail("bad f-string");
        char t[MAX_STR];
        format_value(args[0], str_of(args[1]), str_of(args[2]), t, sizeof(t));
        return mkstr(t, slen(t));
    }
    if (str_eq(name, "input")) {
        char line[256];
        if (argc == 1) {
            char t[MAX_STR];
            to_text(args[0], t, sizeof(t));
            say(t);
        }
        Terminal::read_line(line, sizeof(line));
        return mkstr(line, slen(line));
    }
    fail(E_TYPE, "unknown builtin");
    return nil();
}

// Binds a call's arguments to fd's parameters in frame f: positional
// arguments first, then keywords by name, then the stored default of every
// parameter the call left out. Keywords that match no parameter go into a
// fresh dict when fd has a `**name` parameter (its id is returned through
// kw_dict, -1 otherwise); without one they are a TypeError. Raises TypeError
// when the arguments fit no such binding.
void bind_args(const FuncDef& fd, const Value* args, size_t argc, const Value* extras,
               const char (*kwn)[80], const Value* kwv, size_t kwc, Frame& f,
               int& kw_dict, int& va_list) {
    kw_dict = -1;
    va_list = -1;
    if (argc > fd.param_count && !fd.has_varargs) fail(E_TYPE, "argument count mismatch");
    bool filled[MAX_PARAMS];
    bool matched[MAX_KW];
    for (size_t i = 0; i < fd.param_count; ++i) filled[i] = i < argc;
    for (size_t k = 0; k < kwc; ++k) {
        for (size_t j = 0; j < k; ++j)
            if (str_eq(kwn[j], kwn[k])) fail(E_TYPE, "got multiple values for argument");
        size_t i = 0;
        while (i < fd.param_count && !str_eq(fd.params[i], kwn[k])) ++i;
        matched[k] = i < fd.param_count;
        if (!matched[k]) {
            if (!fd.has_kwargs) fail(E_TYPE, "unexpected keyword argument");
            continue;
        }
        if (filled[i]) fail(E_TYPE, "got multiple values for argument");
        filled[i] = true;
    }
    for (size_t i = 0; i < fd.required_count; ++i)
        if (!filled[i]) fail(E_TYPE, "argument count mismatch");
    f.count = 0;
    for (size_t i = 0; i < fd.param_count; ++i) {
        copy_str(f.names[i], fd.params[i], sizeof(f.names[0]));
        f.vals[i] = i < argc ? args[i] : fd.default_vals[i];
        for (size_t k = 0; k < kwc; ++k)
            if (matched[k] && str_eq(fd.params[i], kwn[k])) f.vals[i] = kwv[k];
        ++f.count;
    }
    if (fd.has_varargs) {
        const Value l = new_list_value();   // "out of memory (too many lists)" when the pool is spent
        va_list = static_cast<int>(l.v.s);
        ListSlot& ls = lists[l.v.s];
        // call_function guarantees argc - param_count <= MAX_LIST_ITEMS
        for (size_t i = fd.param_count; i < argc; ++i) ls.items[ls.count++] = extras[i - fd.param_count];
        copy_str(f.names[f.count], fd.vaname, sizeof(f.names[0]));
        f.vals[f.count++] = l;
    }
    if (fd.has_kwargs) {
        // Nothing frees the *args list if the dict cannot be allocated.
        bool dict_free = false;
        for (size_t i = 0; i < MAX_DICTS; ++i) if (!dicts[i].used) dict_free = true;
        if (!dict_free && va_list >= 0) { lists[va_list].used = false; va_list = -1; }
        const Value d = new_dict_value();   // "out of memory (too many dicts)" when the pool is spent
        for (size_t k = 0; k < kwc; ++k)
            if (!matched[k]) dict_set(dict_of(d), mkstr(kwn[k], slen(kwn[k])), kwv[k]);
        copy_str(f.names[f.count], fd.kwname, sizeof(f.names[0]));
        f.vals[f.count++] = d;
        kw_dict = static_cast<int>(d.v.s);
    }
}

// Is dict `target` still referenced by anything a running program can reach:
// a variable in a live frame (0..top) or an imported module, a default value, the return value, or
// a list/dict held by one of those?
bool pool_reachable(bool target_dict, size_t target, size_t top, const Value* extra = nullptr, size_t extra_n = 0) {
    bool seen_l[MAX_LISTS] = {};
    bool seen_d[MAX_DICTS] = {};
    bool seen_i[MAX_INSTANCES] = {};
    struct Ref { int kind; size_t id; };   // 0 list, 1 dict, 2 instance
    Ref work[MAX_LISTS + MAX_DICTS + MAX_INSTANCES];
    size_t n = 0;
    bool found = false;
    auto push = [&](const Value& v) {
        if (v.type == LIST && !seen_l[v.v.s]) {
            seen_l[v.v.s] = true;
            if (!target_dict && v.v.s == target) found = true;
            work[n++] = {0, v.v.s};
        } else if (v.type == DICT && !seen_d[v.v.s]) {
            seen_d[v.v.s] = true;
            if (target_dict && v.v.s == target) found = true;
            work[n++] = {1, v.v.s};
        } else if (v.type == INSTANCE || v.type == BOUND || v.type == SUPER) {
            const size_t id = v.type == INSTANCE ? v.v.s : packed_inst(v);
            if (!seen_i[id]) { seen_i[id] = true; work[n++] = {2, id}; }
        }
    };
    for (size_t d = 0; d <= top; ++d)
        for (size_t i = 0; i < frames[d].count; ++i) push(frames[d].vals[i]);
    for (size_t m = 0; m < module_count; ++m)
        for (size_t i = 0; i < modules[m].globals.count; ++i) push(modules[m].globals.vals[i]);
    push(ret_slot);
    for (size_t i = 0; i < extra_n; ++i) push(extra[i]);   // in-flight call arguments
    for (size_t c = 0; c < class_count; ++c)
        for (size_t i = 0; i < classes[c].attr_count; ++i) push(classes[c].attrs[i].val);
    for (size_t f = 0; f < func_count; ++f)
        if (funcs[f].defaults_ready)
            for (size_t i = funcs[f].required_count; i < funcs[f].param_count; ++i) push(funcs[f].default_vals[i]);
    while (n > 0 && !found) {
        const Ref r = work[--n];
        if (r.kind == 2) {
            for (size_t i = 0; i < instances[r.id].count; ++i) push(instances[r.id].attrs[i].val);
        } else if (r.kind == 1) {
            for (size_t i = 0; i < dicts[r.id].count; ++i) { push(dicts[r.id].keys[i]); push(dicts[r.id].vals[i]); }
        } else {
            for (size_t i = 0; i < lists[r.id].count; ++i) push(lists[r.id].items[i]);
        }
    }
    return found;
}
bool dict_reachable(size_t target, size_t top, const Value* extra = nullptr, size_t extra_n = 0) {
    return pool_reachable(true, target, top, extra, extra_n);
}
bool list_reachable(size_t target, size_t top, const Value* extra = nullptr, size_t extra_n = 0) {
    return pool_reachable(false, target, top, extra, extra_n);
}

// `pre` holds leading positional arguments that are not in the call node (self).
Value call_function(size_t fid, int args_node, const Value* pre = nullptr, size_t npre = 0) {
    FuncDef& fd = funcs[fid];
    // Defaults exist only once the def statement has run; before that the
    // name is not bound yet as far as Python is concerned.
    if (fd.required_count < fd.param_count && !fd.defaults_ready) name_fail(fd.name);
    // Named parameters take at most MAX_PARAMS; the rest go to a *args list,
    // which holds at most MAX_LIST_ITEMS.
    Value args[MAX_PARAMS];
    size_t argc = 0;
    const size_t extra_base = extra_sp;
    auto add_pos = [&](const Value& v) {
        if (argc < fd.param_count) { args[argc++] = v; return; }
        if (argc - fd.param_count >= MAX_LIST_ITEMS || extra_sp >= EXTRA_STACK)
            fail(E_TYPE, "too many arguments");
        extra_vals[extra_sp++] = v;
        ++argc;
    };
    char kwn[MAX_KW][80];
    Value kwv[MAX_KW];
    size_t kwc = 0;
    auto add_kw = [&](const char* name, const Value& v) {
        if (kwc >= MAX_KW) fail(E_TYPE, "too many keyword arguments");
        if (slen(name) >= sizeof(kwn[0])) fail(E_TYPE, "keyword name too long");
        copy_str(kwn[kwc], name, sizeof(kwn[0]));
        kwv[kwc++] = v;
    };
    for (size_t i = 0; i < npre; ++i) add_pos(pre[i]);
    for (int link = args_node >= 0 ? nodes[args_node].b : -1; link >= 0; link = nodes[link].c) {
        const Value v = eval(nodes[link].a);
        if (nodes[link].num == 2) {   // f(*xs): every item becomes a positional argument
            if (v.type != LIST) fail(E_TYPE, "argument after * must be a list");
            const ListSlot* l = list_of(v);
            for (size_t i = 0; i < l->count; ++i) add_pos(l->items[i]);
            continue;
        }
        if (nodes[link].num) {   // f(**d): every entry becomes a keyword
            if (v.type != DICT) fail(E_TYPE, "argument after ** must be a mapping");
            const DictSlot* d = dict_of(v);
            for (size_t i = 0; i < d->count; ++i) {
                if (d->keys[i].type != STR) fail(E_TYPE, "keywords must be strings");
                add_kw(str_of(d->keys[i]), d->vals[i]);
            }
            continue;
        }
        if (nodes[link].text[0]) { add_kw(nodes[link].text, v); continue; }
        add_pos(v);
    }

    if (depth + 1 >= MAX_DEPTH) runtime_fail("maximum recursion depth exceeded");
    int kw_dict = -1, va_list = -1;
    bind_args(fd, args, argc, extra_vals + extra_base, kwn, kwv, kwc, frames[depth + 1], kw_dict, va_list);
    extra_sp = extra_base;
    frames[depth + 1].kw_dict = kw_dict;   // lets an exception unwind release them
    frames[depth + 1].va_list = va_list;
    frames[depth + 1].fid = static_cast<int>(fid);
    frames[depth + 1].globals = fd.globals;
    const size_t saved = depth;
    ++depth;

    // Run the body; RETURN surfaces through ret_slot (None if it never runs).
    ret_slot = nil();
    Flow flow = FLOW_NONE;
    for (int link = fd.body >= 0 ? nodes[fd.body].a : -1;
         link >= 0 && flow == FLOW_NONE; link = nodes[link].c) {
        stmt_exec(nodes[link].a, flow);
    }
    depth = saved;
    if (flow != FLOW_RETURN) ret_slot = nil();   // falling off the end returns None
    // The pool has only MAX_DICTS slots, so a **kwargs dict that did not
    // escape (not returned, not stored anywhere) is released here; otherwise
    // a loop calling such a function would use one slot per call. The call's
    // own arguments are roots too: the body may have stored the dict in one.
    frames[saved + 1].kw_dict = -1;
    frames[saved + 1].va_list = -1;
    if (kw_dict >= 0 || va_list >= 0) {
        Value roots[MAX_PARAMS + MAX_KW];
        size_t nr = 0;
        for (size_t i = 0; i < argc && i < fd.param_count; ++i) roots[nr++] = args[i];
        for (size_t i = 0; i < kwc; ++i) roots[nr++] = kwv[i];
        if (kw_dict >= 0 && !dict_reachable(static_cast<size_t>(kw_dict), saved, roots, nr))
            dicts[kw_dict].used = false;
        if (va_list >= 0 && !list_reachable(static_cast<size_t>(va_list), saved, roots, nr))
            lists[va_list].used = false;
    }
    return ret_slot;
}

// Text of an instance: its __str__ (or, for repr, __repr__), falling back to
// the other, then to a default like <__main__.Point object>.
void instance_text(const Value& v, char* out, size_t cap, bool repr) {
    const size_t cls = inst_of(v)->cls;
    int fid = repr ? -1 : find_method(static_cast<int>(cls), "__str__");
    if (fid < 0) fid = find_method(static_cast<int>(cls), "__repr__");
    if (fid < 0) {
        copy_str(out, "<", cap);
        size_t o = slen(out);
        copy_str(out + o, classes[cls].module, cap - o);
        o = slen(out);
        copy_str(out + o, ".", cap - o);
        o = slen(out);
        copy_str(out + o, classes[cls].name, cap - o);
        o = slen(out);
        copy_str(out + o, " object>", cap - o);
        return;
    }
    const Value r = call_function(static_cast<size_t>(fid), -1, &v, 1);
    if (r.type != STR) fail(E_TYPE, "__str__/__repr__ returned non-string");
    copy_str(out, str_of(r), cap);
}

// Class(args): a fresh instance, initialised by the nearest __init__.
Value instantiate(size_t cid, int call_node) {
    const Value inst = new_instance_value(cid);
    const int fid = find_method(static_cast<int>(cid), "__init__");
    if (fid >= 0) call_function(static_cast<size_t>(fid), call_node, &inst, 1);
    else if (nodes[call_node].b >= 0) fail(E_TYPE, "class takes no arguments");
    return inst;
}

// super(): a proxy that looks names up from the base of the class whose
// method is running, bound to that method's first argument.
Value make_super(int call_node) {
    if (nodes[call_node].b >= 0) fail(E_TYPE, "super() takes no arguments");
    const int fid = frames[depth].fid;
    if (depth == 0 || fid < 0 || funcs[fid].owner < 0 || frames[depth].count == 0 ||
        frames[depth].vals[0].type != INSTANCE)
        runtime_fail("super(): no arguments");
    return mkpacked(SUPER, frames[depth].vals[0].v.s,
                    static_cast<size_t>(classes[funcs[fid].owner].base + 1));
}

Value make_exc(ExcType t, int call_node);

// Calls a function, bound method, class or exception type.
Value call_value(const Value& callee, int call_node) {
    if (callee.type == FUNC) return call_function(callee.v.s, call_node);
    if (callee.type == BOUND) {
        const Value self = mkinstance(packed_inst(callee));
        return call_function(packed_low(callee), call_node, &self, 1);
    }
    if (callee.type == CLASS) return instantiate(callee.v.s, call_node);
    if (callee.type == NATIVEFN) {
        Value args[16];
        int argc = 0;
        for (int link = nodes[call_node].b; link >= 0; link = nodes[link].c) {
            if (nodes[link].num == 2) fail(E_TYPE, "argument unpacking not supported for built-in functions");
            if (nodes[link].text[0] || nodes[link].num) fail(E_TYPE, "built-in functions take no keyword arguments");
            if (argc >= 16) fail(E_TYPE, "too many arguments");
            args[argc++] = eval(nodes[link].a);
        }
        return call_native(callee, args, argc);
    }
    if (callee.type == EXCTYPE) return make_exc(static_cast<ExcType>(callee.v.i), call_node);
    fail(E_TYPE, "object is not callable");
}

// ValueError("msg"): at most one argument, which becomes the message.
Value make_exc(ExcType t, int call_node) {
    Value arg;
    int argc = 0;
    for (int link = nodes[call_node].b; link >= 0; link = nodes[link].c) {
        if (nodes[link].num == 2) fail(E_TYPE, "argument unpacking not supported for exceptions");
        if (nodes[link].text[0] || nodes[link].num) fail(E_TYPE, "exceptions take no keyword arguments");
        const Value v = eval(nodes[link].a);
        if (argc++ == 0) arg = v;
    }
    if (argc > 1) fail(E_TYPE, "exceptions take at most one argument");
    if (t == E_SYSEXIT) return make_sysexit(argc == 1, arg);
    if (argc == 0) return mkexc(t, "");
    char m[MAX_STR];
    if (t == E_KEY) repr_text(arg, m, sizeof(m)); else to_text(arg, m, sizeof(m));
    return mkexc(t, m);
}

Value eval(int n) {
    if (n < 0) return nil();
    if (stack_exhausted()) runtime_fail("maximum recursion depth exceeded");
    const Node& nd = nodes[n];
    switch (nd.kind) {
    case Node::NUM:    return mkint(nd.num);
    case Node::FLOATN: return mkfloat(parse_double(nd.text));
    case Node::STRLIT: return mkstr(nd.text, slen(nd.text));
    case Node::BOOL:   return mkbool(nd.num != 0);
    case Node::NONE:   return nil();
    case Node::LAMBDA: {   // defaults are evaluated each time the lambda is
        FuncDef& fd = funcs[nd.num];
        for (size_t i = fd.required_count; i < fd.param_count; ++i)
            fd.default_vals[i] = eval(fd.defaults[i]);
        fd.defaults_ready = true;
        return mkfunc(static_cast<size_t>(nd.num));
    }
    case Node::NAME: {
        Value v;
        if (lookup(nd.text, v)) return v;
        const int fid = find_function(nd.text);
        if (fid >= 0) return mkfunc(static_cast<size_t>(fid));
        const int e = exc_by_name(nd.text);
        if (e >= 0) return mkexctype(static_cast<ExcType>(e));
        name_fail(nd.text);
    }
    case Node::LISTLIT: {
        int id = -1;
        for (size_t i = 0; i < MAX_LISTS; ++i)
            if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
        if (id < 0) fail(E_MEMORY, "out of memory");
        ListSlot& l = lists[id];
        for (int link = nd.a; link >= 0 && l.count < MAX_LIST_ITEMS; link = nodes[link].c)
            l.items[l.count++] = eval(nodes[link].a);
        Value out;
        out.type = LIST;
        out.v.s = static_cast<size_t>(id);
        return out;
    }
    case Node::DICTLIT: {
        const Value out = new_dict_value();
        for (int link = nd.a; link >= 0; link = nodes[link].c) {
            const Value k = eval(nodes[link].a);
            const Value v = eval(nodes[link].b);
            dict_set(dict_of(out), k, v);
        }
        return out;
    }
    case Node::INDEX: {
        const Value base = eval(nd.a);
        if (nd.num == 1) {   // slice
            if (base.type != STR && base.type != LIST) fail(E_TYPE, "not sliceable");
            const long long len = base.type == STR
                ? static_cast<long long>(slen(str_of(base)))
                : static_cast<long long>(list_of(base)->count);
            long long lo = 0, hi = len;
            if (nd.b >= 0) {
                const Value v = eval(nd.b);
                if (v.type != INT) fail(E_TYPE, "slice bounds must be integers");
                lo = v.v.i < 0 ? len + v.v.i : v.v.i;
            }
            if (nd.c >= 0) {
                const Value v = eval(nd.c);
                if (v.type != INT) fail(E_TYPE, "slice bounds must be integers");
                hi = v.v.i < 0 ? len + v.v.i : v.v.i;
            }
            if (lo < 0) lo = 0;
            if (hi > len) hi = len;
            if (hi < lo) hi = lo;
            if (base.type == STR) return mkstr(str_of(base) + lo, static_cast<size_t>(hi - lo));
            int id = -1;
            for (size_t i = 0; i < MAX_LISTS; ++i)
                if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
            if (id < 0) fail(E_MEMORY, "out of memory");
            for (long long i = lo; i < hi; ++i) lists[id].items[lists[id].count++] = list_of(base)->items[i];
            Value out;
            out.type = LIST;
            out.v.s = static_cast<size_t>(id);
            return out;
        }
        const Value ix = eval(nd.b);
        if (base.type == DICT) {
            const int i = dict_find(dict_of(base), ix);
            if (i < 0) key_fail(ix);
            return dict_of(base)->vals[i];
        }
        if (base.type == STR) {
            const char* s = str_of(base);
            const long long n2 = static_cast<long long>(slen(s));
            if (ix.type != INT) fail(E_TYPE, "index must be an integer");
            long long i = ix.v.i < 0 ? n2 + ix.v.i : ix.v.i;
            if (i < 0 || i >= n2) fail(E_INDEX, "string index out of range");
            return mkstr(s + i, 1);
        }
        if (base.type == LIST) {
            const ListSlot* l = list_of(base);
            if (ix.type != INT) fail(E_TYPE, "index must be an integer");
            long long i = ix.v.i < 0 ? static_cast<long long>(l->count) + ix.v.i : ix.v.i;
            if (i < 0 || i >= static_cast<long long>(l->count)) fail(E_INDEX, "list index out of range");
            return l->items[i];
        }
        fail(E_TYPE, "not indexable");
    }
    case Node::ATTR: return get_attr(eval(nd.a), nd.text);
    case Node::CALL: {
        const Node& fn = nodes[nd.a];
        if (fn.kind == Node::ATTR) {
            const Value obj = eval(fn.a);
            if (obj.type == SUPER && packed_low(obj) == 0) {   // object.__init__: nothing to do
                if (!str_eq(fn.text, "__init__") || nd.b >= 0) attr_fail("super", fn.text);
                return nil();
            }
            if (obj.type == INSTANCE || obj.type == CLASS || obj.type == SUPER || obj.type == MODULE)
                return call_value(get_attr(obj, fn.text), n);
            Value margs[16];
            int margc = 0;
            for (int link = nd.b; link >= 0 && margc < 16; link = nodes[link].c) {
                if (nodes[link].num == 2) fail(E_TYPE, "argument unpacking not supported for methods");
                if (nodes[link].text[0] || nodes[link].num) fail(E_TYPE, "methods take no keyword arguments");
                margs[margc++] = eval(nodes[link].a);
            }
            if (obj.type == STR && str_eq(fn.text, "format")) return str_format(str_of(obj), margs, margc);
            if (obj.type == DICT) return call_dict_method(obj, fn.text, margs, margc);
            if (obj.type == LIST) return call_list_method(obj, fn.text, margs, margc);
            if (obj.type == FILEOBJ) {
                const Value r = call_file_method(obj, fn.text, margs, margc);
                if (is_open_call(fn.a)) file_close(obj);
                return r;
            }
            fail(E_ATTR, "object has no such method");
        }
        if (fn.kind != Node::NAME) {   // any expression that yields a function
            return call_value(eval(nd.a), n);
        }
        Value v;
        if (lookup(fn.text, v)) {
            if (v.type == FUNC || v.type == EXCTYPE || v.type == BOUND || v.type == CLASS || v.type == NATIVEFN) return call_value(v, n);
            fail(E_TYPE, "not callable");
        }
        for (int i = 0; BUILTINS[i]; ++i)
            if (str_eq(fn.text, BUILTINS[i])) return call_builtin(fn.text, n);
        const int fid = find_function(fn.text);
        if (fid >= 0) return call_function(static_cast<size_t>(fid), n);
        if (str_eq(fn.text, "super")) return make_super(n);
        const int e = exc_by_name(fn.text);
        if (e >= 0) return make_exc(static_cast<ExcType>(e), n);
        name_fail(fn.text);
    }
    case Node::BINOP: {
        const Value l = eval(nd.a);
        const Value r = eval(nd.b);
        if (nd.op == '&') return truthy(l) ? r : l;
        if (nd.op == '|') return truthy(l) ? l : r;
        if (nd.op == '+') {
            if (l.type == STR && r.type == STR) {
                char t[MAX_STR];
                copy_str(t, str_of(l), MAX_STR);
                const size_t base = slen(t);
                copy_str(t + base, str_of(r), MAX_STR - base);
                return mkstr(t, slen(t));
            }
        }
        const bool floats = l.type == FLOAT || r.type == FLOAT;
        const double ld = l.type == FLOAT ? l.v.d : static_cast<double>(l.v.i);
        const double rd = r.type == FLOAT ? r.v.d : static_cast<double>(r.v.i);
        if (l.type != INT && l.type != FLOAT) fail(E_TYPE, "type error in arithmetic");
        if (r.type != INT && r.type != FLOAT) fail(E_TYPE, "type error in arithmetic");
        if (floats) {
            switch (nd.op) {
            case '+': return mkfloat(ld + rd);
            case '-': return mkfloat(ld - rd);
            case '*': return mkfloat(ld * rd);
            case '/': if (rd == 0) fail(E_ZERODIV, "division by zero"); return mkfloat(ld / rd);
            case 'D': if (rd == 0) fail(E_ZERODIV, "division by zero"); return mkfloat(floor_d(ld / rd));
            case '%': if (rd == 0) fail(E_ZERODIV, "division by zero"); return mkfloat(ld - floor_d(ld / rd) * rd);
            }
        }
        const long long li = l.v.i, ri = r.v.i;
        switch (nd.op) {
        case '+': return mkint(li + ri);
        case '-': return mkint(li - ri);
        case '*': return mkint(li * ri);
        case '/':
            if (ri == 0) fail(E_ZERODIV, "division by zero");
            return mkfloat(static_cast<double>(li) / static_cast<double>(ri));
        case 'D':
            if (ri == 0) fail(E_ZERODIV, "division by zero");
            return mkint(floor_div(li, ri));
        case '%':
            if (ri == 0) fail(E_ZERODIV, "division by zero");
            return mkint(li - floor_div(li, ri) * ri);
        }
        runtime_fail("bad operator");
    }
    case Node::UNOP: {
        const Value v = eval(nd.a);
        if (nd.op == '-') {
            if (v.type == INT) return mkint(-v.v.i);
            if (v.type == FLOAT) return mkfloat(-v.v.d);
            fail(E_TYPE, "type error in unary '-'");
        }
        return mkbool(!truthy(v));
    }
    case Node::COMPARE: {
        const Value l = eval(nd.a);
        const Value r = eval(nd.b);
        if (nd.op == 'I' || nd.op == 'O') {   // in / not in
            bool found = false;
            if (r.type == DICT) found = dict_find(dict_of(r), l) >= 0;
            else if (r.type == LIST) {
                const ListSlot* ls = list_of(r);
                for (size_t i = 0; i < ls->count && !found; ++i) {
                    const Value& x = ls->items[i];
                    if (x.type != l.type) continue;
                    if (x.type == INT) found = x.v.i == l.v.i;
                    else if (x.type == STR) found = str_eq(str_of(x), str_of(l));
                    else if (x.type == BOOL) found = x.v.b == l.v.b;
                    else if (x.type == FLOAT) found = x.v.d == l.v.d;
                    else if (x.type == NIL) found = true;
                    else if (x.type == INSTANCE || x.type == CLASS) found = x.v.s == l.v.s;
                }
            } else if (r.type == STR && l.type == STR) {
                const char* h = str_of(r);
                const char* nn = str_of(l);
                const size_t hl = slen(h), nl = slen(nn);
                for (size_t i = 0; i + nl <= hl && !found; ++i) {
                    size_t q = 0;
                    while (q < nl && h[i + q] == nn[q]) ++q;
                    found = q == nl;
                }
            } else fail(E_TYPE, "'in' needs a list, dict or string on the right");
            return mkbool(nd.op == 'I' ? found : !found);
        }
        int c;
        if (l.type == STR && r.type == STR) {
            c = str_cmp(str_of(l), str_of(r));
        } else if (l.type == INT && r.type == INT) {
            c = l.v.i < r.v.i ? -1 : l.v.i > r.v.i ? 1 : 0;
        } else if (l.type == FLOAT || r.type == FLOAT) {
            const double ld = l.type == FLOAT ? l.v.d : static_cast<double>(l.v.i);
            const double rd = r.type == FLOAT ? r.v.d : static_cast<double>(r.v.i);
            if (is_nan(ld) || is_nan(rd)) return mkbool(nd.op == '!');   // nan is unordered
            c = ld < rd ? -1 : ld > rd ? 1 : 0;
        }
        else if (l.type == BOOL && r.type == BOOL) c = (l.v.b ? 1 : 0) - (r.v.b ? 1 : 0);
        else if (l.type == NIL && r.type == NIL) c = 0;
        else if ((l.type == INSTANCE || l.type == CLASS || l.type == MODULE) && l.type == r.type &&
                 (nd.op == '=' || nd.op == '!')) c = l.v.s == r.v.s ? 0 : 1;   // identity
        else if ((nd.op == '=' || nd.op == '!') &&
                 ((l.type == NIL && (r.type == INSTANCE || r.type == CLASS)) ||
                  (r.type == NIL && (l.type == INSTANCE || l.type == CLASS)))) c = 1;   // never None
        else fail(E_TYPE, "cannot compare these types");
        switch (nd.op) {
        case '<': return mkbool(c < 0);
        case '>': return mkbool(c > 0);
        case '=': return mkbool(c == 0);
        case '!': return mkbool(c != 0);
        case 'L': return mkbool(c <= 0);
        case 'G': return mkbool(c >= 0);
        }
        runtime_fail("bad comparison");
    }
    default: runtime_fail("not an expression");
    }
    return nil();
}

// Runs one statement under a guard. Returns false when it raised; the
// exception is then in `pending`.
struct ExecCall { int node; Flow* flow; };
void exec_thunk(void* p) {
    const ExecCall* c = static_cast<const ExecCall*>(p);
    stmt_exec(c->node, *c->flow);
}
// An exception escaped through call_function, which therefore never released
// its **kwargs dict. Free the dicts of the abandoned frames (above `saved`)
// unless something still live holds them, then pop back to `saved`.
void unwind_to(size_t saved, size_t saved_extra) {
    extra_sp = saved_extra;
    for (size_t d = saved + 1; d <= depth && d < MAX_DEPTH; ++d) {
        const int kd = frames[d].kw_dict;
        frames[d].kw_dict = -1;
        if (kd >= 0 && !dict_reachable(static_cast<size_t>(kd), saved)) dicts[kd].used = false;
        const int vl = frames[d].va_list;
        frames[d].va_list = -1;
        if (vl >= 0 && !list_reachable(static_cast<size_t>(vl), saved)) lists[vl].used = false;
    }
    depth = saved;
}

bool exec_guarded(int node, Flow& flow) {
    ExecCall c = {node, &flow};
    return guard_run(exec_thunk, &c);
}

// Runs the statements of a module body.
void run_body(int block) {
    Flow flow = FLOW_NONE;
    for (int link = nodes[block].a; link >= 0 && flow == FLOW_NONE; link = nodes[link].c)
        stmt_exec(nodes[link].a, flow);
}
void body_thunk(void* p) { run_body(*static_cast<const int*>(p)); }
void parse_thunk(void* p) { *static_cast<int*>(p) = parse_program(); }

// <dir><name>.py into out; false when there is no such file.
bool find_module_file(const char* dir, const char* name, char* out, size_t cap) {
    const size_t d = slen(dir), n = slen(name);
    if (d + n + 4 > cap) return false;
    copy_str(out, dir, cap);
    copy_str(out + d, name, cap - d);
    copy_str(out + d + n, ".py", cap - d - n);
    size_t size = 0;
    return !FS::is_directory(out) && FS::file_size(out, size);
}

// Reads and tokenizes a module's file. Runs when nothing is being parsed: the
// token buffer is free again once a file has been parsed, before its code runs.
void lex_module(const char* path) {
    size_t size = 0;
    if (!FS::file_size(path, size)) fail_with(E_OSERROR, "cannot read '", path, "'");
    if (size > ARENA_BYTES) fail_with(E_MEMORY, "module too large: '", path, "'");
    uint8_t* src = static_cast<uint8_t*>(Memory::allocate(size + 1, 1));
    if (!src) fail(E_MEMORY, "out of memory");
    size_t got = 0;
    const bool read = FS::read_file(path, src, size, got);
    const bool lexed = read && tokenize(reinterpret_cast<const char*>(src), got);
    Memory::deallocate(src);
    if (!read) fail_with(E_OSERROR, "cannot read '", path, "'");
    if (!lexed) fail_with(E_SYNTAX, lex_error ? lex_error : "too many tokens or bad character", " in ", path);
}

// Imports name.py from the script's directory or else from the root of the
// filesystem. False when neither has it; raises what its code raises.
bool import_file(const char* name, Value& out) {
    for (size_t i = 0; name[i]; ++i) if (name[i] == '.') return false;   // no packages
    char path[MAX_PATH];
    if (!find_module_file(script_dir, name, path, sizeof(path)) &&
        !find_module_file("/", name, path, sizeof(path)))
        return false;
    if (module_count >= MAX_FILE_MODULES) fail(E_MEMORY, "too many imported modules");
    if (depth + 1 >= MAX_DEPTH) runtime_fail("maximum recursion depth exceeded");
    lex_module(path);

    const size_t id = module_count++;
    FileModule& m = modules[id];
    m.state = FileModule::LOADING;
    copy_str(m.name, name, sizeof(m.name));
    copy_str(m.path, path, sizeof(m.path));
    m.globals.count = 0;

    const size_t first_node = node_count, first_func = func_count, first_class = class_count;
    parse_globals = &m.globals;
    parse_module = m.name;
    cur_class = -1;
    int body = -1;
    if (!guard_run(parse_thunk, &body)) {   // none of its code ran, so nothing refers to it
        node_count = first_node;
        func_count = first_func;
        class_count = first_class;
        module_count = id;
        fail_with(E_SYNTAX, pending.msg, " in ", path);
    }
    scope_set(m.globals, "__name__", mkstr(m.name, slen(m.name)));

    const size_t saved_depth = depth, saved_extra = extra_sp;
    Frame& f = frames[depth + 1];
    f.count = 0;
    f.kw_dict = f.va_list = f.fid = -1;
    f.globals = &m.globals;
    ++depth;
    if (!guard_run(body_thunk, &body)) {
        const RunError err = pending;
        unwind_to(saved_depth, saved_extra);
        m.state = FileModule::FAILED;
        fail(err.type, err.msg);
    }
    depth = saved_depth;
    m.state = FileModule::READY;
    out = mkmodule(NATIVE_MODULE_COUNT + id);
    return true;
}

void stmt_exec(int n, Flow& flow) {
    flow = FLOW_NONE;
    if (n < 0) return;
    if (stack_exhausted()) runtime_fail("maximum recursion depth exceeded");
    const Node& nd = nodes[n];
    switch (nd.kind) {
    case Node::ASSIGN: bind(nd.text, eval(nd.a)); return;
    case Node::SETITEM: {
        const Value base = eval(nd.a);
        const Value ix = eval(nd.b);
        const Value val = eval(nd.c);
        if (base.type == DICT) { dict_set(dict_of(base), ix, val); return; }
        if (base.type == LIST) {
            ListSlot* l = list_of(base);
            if (ix.type != INT) fail(E_TYPE, "index must be an integer");
            const long long i = ix.v.i < 0 ? static_cast<long long>(l->count) + ix.v.i : ix.v.i;
            if (i < 0 || i >= static_cast<long long>(l->count)) fail(E_INDEX, "list index out of range");
            l->items[i] = val;
            return;
        }
        fail(E_TYPE, "object does not support item assignment");
    }
    case Node::IMPORT: {
        for (int link = nd.a; link >= 0; link = nodes[link].c) {
            // `import a.b` binds `a`, the package, once a.b is known to
            // exist; `import a.b as n` binds the submodule itself.
            char top[sizeof(nodes[0].text)];
            copy_str(top, nodes[link].text, sizeof(top));
            for (size_t i = 0; top[i]; ++i) if (top[i] == '.') { top[i] = 0; break; }
            const Value pkg = import_module(top);
            const Value m = import_module(nodes[link].text);
            if (nodes[link].b >= 0) bind(nodes[nodes[link].b].text, m);
            else bind(top, pkg);
        }
        return;
    }
    case Node::FROMIMPORT: {
        const Value m = import_module(nd.text);
        for (int link = nd.a; link >= 0; link = nodes[link].c) {
            const Node& item = nodes[link];
            const FileModule* fm = file_module(m);
            if (str_eq(item.text, "*") && fm) {
                for (size_t i = 0; i < fm->globals.count; ++i)
                    if (fm->globals.names[i][0] != '_') bind(fm->globals.names[i], fm->globals.vals[i]);
                continue;
            }
            if (str_eq(item.text, "*")) {
                const NativeModule& nm = NATIVE_MODULES[m.v.s];
                for (size_t i = 0; i < nm.count; ++i) {
                    if (nm.attrs[i].name[0] == '_') continue;
                    Value v;
                    module_attr(m, nm.attrs[i].name, v);
                    bind(nm.attrs[i].name, v);
                }
                continue;
            }
            Value v;
            if (!module_attr(m, item.text, v)) {
                char pre[MAX_STR];
                copy_str(pre, "cannot import name '", sizeof(pre));
                size_t o = slen(pre);
                copy_str(pre + o, item.text, sizeof(pre) - o);
                o = slen(pre);
                const bool partial = fm && fm->state == FileModule::LOADING;
                copy_str(pre + o, partial ? "' from partially initialized module '" : "' from '", sizeof(pre) - o);
                fail_with(E_IMPORT, pre, nd.text, partial ? "' (most likely due to a circular import)" : "'");
            }
            bind(item.b >= 0 ? nodes[item.b].text : item.text, v);
        }
        return;
    }
    case Node::SETATTR: {
        const Value obj = eval(nd.a);
        const Value val = eval(nd.c);
        if (obj.type == INSTANCE) inst_set(inst_of(obj), nd.text, val);
        else if (obj.type == CLASS) class_set(classes[obj.v.s], nd.text, val);
        else if (obj.type == MODULE && file_module(obj)) scope_set(file_module(obj)->globals, nd.text, val);
        else fail(E_ATTR, "cannot set attributes on this object");
        return;
    }
    case Node::CLASSDEF: {
        // Runs the class body: defs register their defaults, `name = value`
        // becomes a class attribute, then the class name is bound.
        ClassDef& cd = classes[nd.num];
        cd.base = -1;
        cd.attr_count = 0;
        if (cd.base_name[0] && !str_eq(cd.base_name, "object")) {
            Value b;
            if (!lookup(cd.base_name, b)) name_fail(cd.base_name);
            if (b.type != CLASS) fail(E_TYPE, "base must be a class");
            if (static_cast<long long>(b.v.s) == nd.num) fail(E_TYPE, "class cannot inherit from itself");
            cd.base = static_cast<int>(b.v.s);
        }
        for (int link = nodes[nd.a].a; link >= 0; link = nodes[link].c) {
            const Node& st = nodes[nodes[link].a];
            if (st.kind == Node::DEF) { Flow f2 = FLOW_NONE; stmt_exec(nodes[link].a, f2); }
            else if (st.kind == Node::ASSIGN) class_set(cd, st.text, eval(st.a));
        }
        bind(cd.name, mkclass(static_cast<size_t>(nd.num)));
        return;
    }
    case Node::DEL: {
        const Value base = eval(nd.a);
        const Value ix = eval(nd.b);
        if (base.type != DICT) fail(E_TYPE, "del works on dict entries only");
        const int i = dict_find(dict_of(base), ix);
        if (i < 0) key_fail(ix);
        dict_remove_at(dict_of(base), i);
        return;
    }
    case Node::IF: {
        if (truthy(eval(nd.a))) {
            for (int link = nodes[nd.b].a; link >= 0 && flow == FLOW_NONE; link = nodes[link].c)
                stmt_exec(nodes[link].a, flow);
        } else if (nd.d >= 0) {
            stmt_exec(nd.d, flow);   // else block or elif chain
        }
        return;
    }
    case Node::WHILE: {
        while (truthy(eval(nd.a))) {
            Flow inner = FLOW_NONE;
            for (int link = nodes[nd.b].a; link >= 0 && inner == FLOW_NONE; link = nodes[link].c)
                stmt_exec(nodes[link].a, inner);
            if (inner == FLOW_BREAK) break;
            if (inner == FLOW_RETURN) { flow = FLOW_RETURN; return; }
            // CONTINUE falls through to the next iteration
        }
        return;
    }
    case Node::FOR: {
        const Value seq = eval(nd.a);
        const bool is_file = seq.type == FILEOBJ;   // read a line at a time, as the loop goes
        if (seq.type != LIST && seq.type != STR && seq.type != DICT && !is_file) fail(E_TYPE, "for: not iterable");
        // Iterate over a copy so rebinding inside the loop is safe.
        Value items[MAX_LIST_ITEMS];
        size_t count = 0;
        if (seq.type == LIST) {
            const ListSlot* l = list_of(seq);
            count = l->count;
            for (size_t i = 0; i < count; ++i) items[i] = l->items[i];
        } else if (seq.type == DICT) {   // iterates keys, in insertion order
            const DictSlot* d = dict_of(seq);
            count = d->count;
            for (size_t i = 0; i < count; ++i) items[i] = d->keys[i];
        } else if (!is_file) {
            const char* s = str_of(seq);
            count = slen(s);
            for (size_t i = 0; i < count; ++i) items[i] = mkstr(s + i, 1);
        }
        for (size_t i = 0; is_file || i < count; ++i) {
            Value item;
            if (!is_file) item = items[i];
            else if (!file_line(seq, item)) break;
            bind(nd.text, item);
            Flow inner = FLOW_NONE;
            for (int link = nodes[nd.b].a; link >= 0 && inner == FLOW_NONE; link = nodes[link].c)
                stmt_exec(nodes[link].a, inner);
            if (inner == FLOW_BREAK) break;
            if (inner == FLOW_RETURN) { flow = FLOW_RETURN; break; }
        }
        if (is_file && is_open_call(nd.a)) file_close(seq);
        return;
    }
    case Node::RETURN:
        ret_slot = nd.a >= 0 ? eval(nd.a) : nil();
        flow = FLOW_RETURN;
        return;
    case Node::RAISE: {
        if (nd.a < 0) {   // bare raise: re-raise what is being handled
            if (!handling) runtime_fail("No active exception to reraise");
            fail(cur_exc.type, cur_exc.msg);
        }
        const Value v = eval(nd.a);
        if (v.type == EXCTYPE) fail(static_cast<ExcType>(v.v.i), "");
        if (v.type == EXC) fail(exc_type(v), exc_msg(v));
        fail(E_TYPE, "exceptions must derive from BaseException");
    }
    case Node::TRY: {
        // `raised` tracks an exception that is still propagating once the
        // body/handler/else part is over; it is raised again after `finally`
        // unless the finally suite itself leaves by return/break/continue.
        const size_t saved_depth = depth;   // frames abandoned by the escape
        const size_t saved_extra = extra_sp;
        Flow f = FLOW_NONE;
        bool raised = !exec_guarded(nd.a, f);
        RunError err = pending;
        if (raised) {
            unwind_to(saved_depth, saved_extra);
            int h = nd.b;
            while (h >= 0 && !(nodes[h].num & ebit(err.type))) h = nodes[h].c;
            if (h >= 0) {
                raised = false;
                const RunError outer = cur_exc;
                const bool outer_handling = handling;
                cur_exc = err;
                handling = true;
                if (nodes[h].text[0]) bind(nodes[h].text, mkexc(err.type, err.msg));
                if (!exec_guarded(nodes[h].b, f)) {
                    raised = true;
                    err = pending;
                    unwind_to(saved_depth, saved_extra);
                }
                cur_exc = outer;
                handling = outer_handling;
            }
        } else if (f == FLOW_NONE && nd.c >= 0) {   // else: body finished normally
            if (!exec_guarded(nd.c, f)) {
                raised = true;
                err = pending;
                unwind_to(saved_depth, saved_extra);
            }
        }
        if (nd.d >= 0) {
            const Value pending_ret = ret_slot;   // a `return` waiting on finally
            Flow ff = FLOW_NONE;
            stmt_exec(nd.d, ff);
            if (ff != FLOW_NONE) { flow = ff; return; }   // overrides everything pending
            ret_slot = pending_ret;
        }
        if (raised) fail(err.type, err.msg);
        flow = f;
        return;
    }
    case Node::BREAK:    flow = FLOW_BREAK; return;
    case Node::CONTINUE: flow = FLOW_CONTINUE; return;
    case Node::BLOCK:   // else suite
        for (int link = nd.a; link >= 0 && flow == FLOW_NONE; link = nodes[link].c)
            stmt_exec(nodes[link].a, flow);
        return;
    case Node::DEF: {
        // The function itself was registered during parse; running the def
        // statement evaluates its default values, once, in the current scope,
        // and binds its name there. Methods belong to their class instead.
        FuncDef& fd = funcs[nd.num];
        for (size_t i = fd.required_count; i < fd.param_count; ++i)
            fd.default_vals[i] = eval(fd.defaults[i]);
        fd.defaults_ready = true;
        if (fd.owner < 0) bind(fd.name, mkfunc(static_cast<size_t>(nd.num)));
        return;
    }
    case Node::PASS: return;
    default: eval(n); return;   // expression statement
    }
}

// Parses the token stream and runs the program (under py_main's guard).
void run_program(void*) {
    run_body(parse_program());
}

// The status in an E_SYSEXIT message: a decimal integer, "" for 0.
int exit_status(const char* msg) {
    const bool neg = msg[0] == '-';
    unsigned long long n = 0;
    for (const char* p = msg + (neg ? 1 : 0); *p >= '0' && *p <= '9'; ++p) n = n * 10 + static_cast<unsigned>(*p - '0');
    return static_cast<int>(neg ? 0 - n : n);
}

// How much of PY_STACK_BYTES the recursive parts may use; the rest is left for
// the non-recursive calls below a stack check (formatting buffers and so on).
constexpr size_t STACK_RESERVE = 96 * 1024;

} // namespace

void py_set_cwd(const char* cwd) {
    char abs[MAX_PATH];
    copy_str(work_dir, "/", sizeof(work_dir));   // a relative cwd counts from the root
    if (cwd && abs_path(cwd, abs, sizeof(abs))) copy_str(work_dir, abs, sizeof(work_dir));
}

int py_main(int argc, const char* const* argv, PrintFn out_fn) {
    say = out_fn;
    if (argc < 2) { say("usage: py <script.py> [args]\n"); return 2; }

    size_t size = 0;
    if (!FS::file_size(argv[1], size)) { say("py: no such file\n"); return 2; }
    if (size > ARENA_BYTES) { say("py: script too large\n"); return 2; }
    uint8_t* src = static_cast<uint8_t*>(Memory::allocate(size + 1, 1));
    if (!src) { say("py: out of memory\n"); return 2; }
    size_t got = 0;
    if (!FS::read_file(argv[1], src, size, got)) {
        Memory::deallocate(src);
        say("py: read failed\n");
        return 2;
    }
    src[got] = 0;

    arena = static_cast<uint8_t*>(Memory::allocate(ARENA_BYTES, 1));
    if (!arena) { Memory::deallocate(src); say("py: out of memory\n"); return 2; }
    arena_at = 0;
    for (size_t i = 0; i < MAX_LISTS; ++i) lists[i].used = false;
    extra_sp = 0;
    for (size_t i = 0; i < MAX_DICTS; ++i) dicts[i].used = false;
    for (size_t i = 0; i < MAX_INSTANCES; ++i) instances[i].used = false;
    for (size_t i = 0; i < MAX_FILES; ++i) { files[i].open = false; files[i].data = nullptr; }
    class_count = 0;
    cur_class = -1;
    node_count = 0;
    token_count = 0;
    token_pos = 0;
    func_count = 0;
    depth = 0;
    frames[0].count = 0;
    frames[0].kw_dict = frames[0].va_list = frames[0].fid = -1;
    frames[0].globals = &frames[0];
    parse_globals = &frames[0];
    parse_module = "__main__";
    module_count = 0;
    copy_str(script_dir, argv[1], sizeof(script_dir));
    size_t dir_len = slen(script_dir);
    while (dir_len > 0 && script_dir[dir_len - 1] != '/') --dir_len;
    script_dir[dir_len] = 0;
    bind("__name__", mkstr("__main__", 8));
    ret_slot = nil();
    handling = false;
    script_argv = argv + 1;
    script_argc = argc - 1;
    sys_argv_list = nil();
    clock_started = false;
    stack_floor = reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) - (PY_STACK_BYTES - STACK_RESERVE);

    // argv0..argvN (script arguments after the script path); older than
    // sys.argv and kept for the scripts that use them.
    for (int i = 2; i < argc && i < 10; ++i) {
        char name[16];
        copy_str(name, "argv", sizeof(name));
        const size_t l = slen(name);
        name[l] = static_cast<char>('0' + (i - 2));
        name[l + 1] = 0;
        bind(name, mkstr(argv[i], slen(argv[i])));
    }

    int code = 0;
    if (!tokenize(reinterpret_cast<const char*>(src), got)) {
        if (lex_error) { say("py: syntax error: "); say(lex_error); say("\n"); }
        else say("py: too many tokens or bad character\n");
        code = 1;
    } else if (!guard_run(run_program, nullptr)) {
        code = 1;
        if (!pending_is_syntax && (ebit(pending.type) & EXIT_BITS)) {
            // sys.exit(): no "Type: message" line, the status is the result.
            if (pending.type == E_SYSEXIT_STR) {
                say(pending.msg);
                say("\n");
            } else {
                code = exit_status(pending.msg);
            }
        } else if (pending_is_syntax) {
            say("py: syntax error: ");
            say(pending.msg);
            say("\n");
        } else {   // uncaught: "ValueError: message", like Python's last line
            say(EXC_TYPES[pending.type].name);
            if (pending.msg[0]) { say(": "); say(pending.msg); }
            say("\n");
        }
    }
    if (!close_all_files() && code == 0) code = 1;   // text the script wrote was lost
    Memory::deallocate(arena);
    arena = nullptr;
    Memory::deallocate(src);
    return code;
}

} // namespace KTools
