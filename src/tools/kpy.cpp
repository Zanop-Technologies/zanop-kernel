// In-kernel Python compatibility layer (see kpy.hpp).
//
// A tree-walking interpreter over a Memory::allocate-backed heap: tokenizer
// (with INDENT/DEDENT), recursive-descent parser, and evaluator for a
// practical Python 3 subset. Strings live in a bump arena and lists in a
// fixed pool; everything is reset per run. Control flow (break/continue/
// return) travels through a Flow out-parameter, not exceptions.
#include "kpy.hpp"
#include "../types.hpp"
#include "../fs/fs.hpp"
#include "../memory/allocator.hpp"
#include "../terminal.hpp"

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

enum Type { NIL, BOOL, INT, FLOAT, STR, LIST, FUNC, DICT };

constexpr size_t MAX_LOCALS = 64;
constexpr size_t MAX_NODES = 4096;
constexpr size_t MAX_TOKENS = 8192;
constexpr size_t MAX_STR = 2048;
constexpr size_t MAX_LISTS = 64;
constexpr size_t MAX_LIST_ITEMS = 256;
constexpr size_t MAX_DICTS = 32;
constexpr size_t MAX_DICT_ITEMS = 128;
constexpr size_t MAX_FUNCS = 32;
constexpr size_t MAX_DEPTH = 24;

struct Value {
    Type type = NIL;
    union {
        bool b;
        long long i;
        double d;
        size_t s;    // STR: arena offset; LIST/DICT: pool id; FUNC: function id
    } v = {0};
};

Value nil() { return Value(); }
Value mkint(long long i) { Value v; v.type = INT; v.v.i = i; return v; }
Value mkfloat(double d) { Value v; v.type = FLOAT; v.v.d = d; return v; }
Value mkbool(bool b) { Value v; v.type = BOOL; v.v.b = b; return v; }
Value mkfunc(size_t id) { Value v; v.type = FUNC; v.v.s = id; return v; }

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
ListSlot* list_of(const Value& v) { return &lists[v.v.s]; }
DictSlot* dict_of(const Value& v) { return &dicts[v.v.s]; }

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
    "if", "elif", "else", "while", "for", "in", "def", "return",
    "break", "continue", "pass", "del", "and", "or", "not", "True", "False", "None",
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
        const char* two[] = {"//", "==", "!=", "<=", ">=", nullptr};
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
        BINOP, UNOP, ASSIGN, SETITEM, DEL, DICTLIT, ATTR, IF, WHILE, FOR, DEF, RETURN, BREAK, CONTINUE, PASS, COMPARE
    } kind;
    long long num;
    char text[80];
    int a = -1, b = -1, c = -1, d = -1;
    char op;
};

Node nodes[MAX_NODES];
size_t node_count = 0;

int new_node(Node::Kind k) {
    if (node_count >= MAX_NODES) return -1;
    Node& n = nodes[node_count];
    n.kind = k;
    n.num = 0;
    n.text[0] = 0;
    n.a = n.b = n.c = n.d = -1;
    n.op = 0;
    return static_cast<int>(node_count++);
}

struct FuncDef {
    char name[64];
    int body;
    char params[8][64];
    size_t param_count;
};
FuncDef funcs[MAX_FUNCS];
size_t func_count = 0;

// Parse failures surface as ParseFail exceptions (see below).

struct ParseFail { const char* msg; };

const Token& tok(size_t off = 0) { return tokens[token_pos + off]; }
bool at(Token::Kind k, const char* text = nullptr) {
    const Token& t = tok();
    return t.kind == k && (!text || str_eq(t.text, text));
}
bool at_kw(const char* w) { return at(Token::KW, w); }
bool at_op(const char* o) { return at(Token::OP, o); }
void expect(bool ok, const char* msg) {
    if (!ok) throw ParseFail{msg};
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
    throw ParseFail{"unexpected token"};
}

int parse_atom() {
    int n = parse_primary();
    while (true) {
        if (at_op("(")) {
            ++token_pos;
            const int c = new_node(Node::CALL);
            nodes[c].a = n;
            int tail = -1;
            if (!at_op(")")) {
                while (true) {
                    const int arg = parse_expr();
                    const int link = new_node(Node::LINK);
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

int parse_expr() { return parse_or(); }

int parse_simple_stmt() {
    if (at(Token::NAME) && tok(1).kind == Token::OP && str_eq(tok(1).text, "=")) {
        const int n = new_node(Node::ASSIGN);
        copy_str(nodes[n].text, tok().text, sizeof(nodes[n].text));
        token_pos += 2;
        nodes[n].a = parse_expr();
        return n;
    }
    const int e = parse_expr();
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

int parse_stmt() {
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
        // `for a, b in ...`: extra targets hang off nodes[n].c as a chain of NAME nodes.
        for (int tail = n; at_op(","); ) {
            ++token_pos;
            expect(at(Token::NAME), "expected loop variable");
            const int t = new_node(Node::NAME);
            copy_str(nodes[t].text, tok().text, sizeof(nodes[t].text));
            if (tail == n) nodes[n].c = t; else nodes[tail].c = t;
            tail = t;
            ++token_pos;
        }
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
        FuncDef& fd = funcs[fid];
        copy_str(fd.name, tok().text, sizeof(fd.name));
        fd.body = -1;
        fd.param_count = 0;
        ++token_pos;
        expect(at_op("("), "expected '('");
        ++token_pos;
        while (at(Token::NAME) && fd.param_count < 8) {
            copy_str(fd.params[fd.param_count++], tok().text, sizeof(fd.params[0]));
            ++token_pos;
            if (at_op(",")) { ++token_pos; continue; }
            break;
        }
        expect(at_op(")"), "expected ')'");
        ++token_pos;
        expect(at_op(":"), "expected ':' after def");
        ++token_pos;
        fd.body = parse_block();
        ++func_count;
        skip_after_suite();
        // DEF node only marks the point of definition; lookup uses funcs[]
        const int n = new_node(Node::DEF);
        nodes[n].num = static_cast<long long>(fid);
        return n;
    }
    if (at_kw("return")) {
        ++token_pos;
        const int n = new_node(Node::RETURN);
        if (!at(Token::NEWLINE) && !at(Token::END) && !at(Token::DEDENT))
            nodes[n].a = parse_expr();
        return n;
    }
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

struct Frame {
    char names[MAX_LOCALS][64];
    Value vals[MAX_LOCALS];
    size_t count;
};
Frame frames[MAX_DEPTH];
size_t depth = 0;

enum Flow : int { FLOW_NONE, FLOW_BREAK, FLOW_CONTINUE, FLOW_RETURN };
Value ret_slot;

struct RunError { const char* msg; };
[[noreturn]] void runtime_fail(const char* msg) { throw RunError{msg}; }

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

bool lookup(const char* name, Value& out) {
    for (size_t i = frames[depth].count; i > 0; --i)
        if (str_eq(frames[depth].names[i - 1], name)) { out = frames[depth].vals[i - 1]; return true; }
    if (depth != 0) {   // module globals visible inside functions
        for (size_t i = frames[0].count; i > 0; --i)
            if (str_eq(frames[0].names[i - 1], name)) { out = frames[0].vals[i - 1]; return true; }
    }
    return false;
}

void bind(const char* name, const Value& v) {
    Frame& f = frames[depth];
    for (size_t i = 0; i < f.count; ++i)
        if (str_eq(f.names[i], name)) { f.vals[i] = v; return; }
    if (f.count < MAX_LOCALS) {
        copy_str(f.names[f.count], name, sizeof(f.names[0]));
        f.vals[f.count] = v;
        ++f.count;
    }
}

constexpr const char* const BUILTINS[] = {
    "print", "len", "range", "str", "int", "float", "abs", "min", "max",
    "sum", "sorted", "input", "__fmt", "enumerate", "zip", "reversed", "any", "all", nullptr
};

void to_text(const Value& v, char* out, size_t cap);

// Python-style float text: up to 6 decimals with trailing zeros trimmed, but
// always at least one ("2.0", "1.5", "0.333333").
void float_text(double d, char* out, size_t cap) {
    const bool neg = d < 0;
    if (neg) d = -d;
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
            to_text(l->items[i], item, sizeof(item));
            const bool quote = l->items[i].type == STR;   // repr() inside a list
            if (quote && o + 2 < cap) out[o++] = '\'';
            for (size_t q = 0; item[q] && o + 2 < cap; ++q) out[o++] = item[q];
            if (quote && o + 2 < cap) out[o++] = '\'';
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
                to_text(x, item, sizeof(item));
                const bool quote = x.type == STR;
                if (quote && o + 2 < cap) out[o++] = '\'';
                for (size_t q = 0; item[q] && o + 2 < cap; ++q) out[o++] = item[q];
                if (quote && o + 2 < cap) out[o++] = '\'';
            }
        }
        if (o + 1 < cap) out[o++] = '}';
        out[o] = 0;
        break;
    }
    default: copy_str(out, "<function>", cap);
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
    if (prec > 15) runtime_fail("format: precision too large");
    if (a >= 1.8e19) runtime_fail("format: float too large");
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
    if (!parse_spec(spec, sp)) runtime_fail("format: invalid format spec");

    const bool numeric = v.type == INT || v.type == BOOL || v.type == FLOAT;
    char body[MAX_STR];     // digits / text without sign or prefix
    char prefix[4] = {0, 0, 0, 0};
    bool neg = false;

    if (!numeric) {
        if (sp.type && sp.type != 's') runtime_fail("format: bad type for this value");
        if (sp.sign != '-' || sp.alt || sp.group) runtime_fail("format: option not allowed for strings");
        to_text(v, body, sizeof(body));
        if (sp.prec >= 0 && static_cast<size_t>(sp.prec) < slen(body)) body[sp.prec] = 0;
        if (!sp.align) sp.align = '<';
    } else {
        const bool isf = v.type == FLOAT;
        char t = sp.type;
        if (t == 's' || t == 'e' || t == 'E' || t == 'g' || t == 'G' || t == 'c' || t == '%' || t == 'n')
            runtime_fail("format: unsupported type for number");
        if (isf && (t == 'd' || t == 'b' || t == 'o' || t == 'x' || t == 'X'))
            runtime_fail("format: integer type needs an int");
        if (!isf && sp.prec >= 0 && t != 'f' && t != 'F')
            runtime_fail("format: precision not allowed for integers");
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
            while (body[ip] && body[ip] != '.') ++ip;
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
    if (len + pad + 1 > cap) runtime_fail("format: result too long");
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
    auto put = [&](char c) { if (o + 1 >= sizeof(out)) runtime_fail("format: result too long"); out[o++] = c; };
    int auto_idx = 0;
    int mode = 0;   // 1 = automatic numbering, 2 = manual
    auto take = [&](const char* name, size_t nl) -> const Value& {
        int idx;
        if (nl == 0) {
            if (mode == 2) runtime_fail("format: cannot mix automatic and manual numbering");
            mode = 1;
            idx = auto_idx++;
        } else {
            idx = 0;
            for (size_t i = 0; i < nl; ++i) {
                if (name[i] < '0' || name[i] > '9') runtime_fail("format: only positional fields are supported");
                idx = idx * 10 + (name[i] - '0');
                if (idx > 1000) break;
            }
            if (mode == 1) runtime_fail("format: cannot mix automatic and manual numbering");
            mode = 2;
        }
        if (idx >= argc) runtime_fail("format: not enough arguments");
        return args[idx];
    };

    for (size_t i = 0; fmt[i];) {
        const char c = fmt[i];
        if (c == '{' && fmt[i + 1] == '{') { put('{'); i += 2; continue; }
        if (c == '}') {
            if (fmt[i + 1] == '}') { put('}'); i += 2; continue; }
            runtime_fail("format: single '}' in format string");
        }
        if (c != '{') { put(c); ++i; continue; }

        size_t k = i + 1;
        int depth = 0;
        for (; fmt[k]; ++k) {
            if (fmt[k] == '{') ++depth;
            else if (fmt[k] == '}') { if (depth == 0) break; --depth; }
        }
        if (!fmt[k]) runtime_fail("format: unterminated '{'");
        size_t e = i + 1;
        while (e < k && fmt[e] != '!' && fmt[e] != ':') ++e;
        const Value& arg = take(fmt + i + 1, e - (i + 1));
        char conv[2] = {0, 0};
        if (e < k && fmt[e] == '!') {
            if (e + 1 >= k || (fmt[e + 1] != 'r' && fmt[e + 1] != 's' && fmt[e + 1] != 'a'))
                runtime_fail("format: bad conversion");
            conv[0] = fmt[e + 1];
            e += 2;
            if (e < k && fmt[e] != ':') runtime_fail("format: bad conversion");
        }
        char spec[96];
        size_t so = 0;
        if (e < k && fmt[e] == ':') {   // nested {} / {N} inside the spec take arguments too
            for (size_t q = e + 1; q < k;) {
                if (fmt[q] != '{') {
                    if (so + 1 >= sizeof(spec)) runtime_fail("format: spec too long");
                    spec[so++] = fmt[q++];
                    continue;
                }
                size_t r = q + 1;
                while (r < k && fmt[r] != '}') ++r;
                if (r >= k) runtime_fail("format: bad nested field");
                char nt[MAX_STR];
                to_text(take(fmt + q + 1, r - (q + 1)), nt, sizeof(nt));
                for (size_t z = 0; nt[z]; ++z) {
                    if (so + 1 >= sizeof(spec)) runtime_fail("format: spec too long");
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
    runtime_fail("out of memory");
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
    runtime_fail("out of memory (too many dicts)");
}

// Keys are strings or ints; returns the entry index or -1.
void check_key(const Value& k) {
    if (k.type != STR && k.type != INT) runtime_fail("dict keys must be str or int");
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
    if (d->count >= MAX_DICT_ITEMS) runtime_fail("dict full");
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

Value call_dict_method(const Value& obj, const char* name, const Value* args, int argc) {
    DictSlot* d = dict_of(obj);
    if (str_eq(name, "keys") || str_eq(name, "values")) {
        if (argc != 0) runtime_fail("keys()/values() take no arguments");
        const bool want_keys = str_eq(name, "keys");
        const Value out = new_list_value();
        ListSlot* l = list_of(out);
        for (size_t i = 0; i < d->count && i < MAX_LIST_ITEMS; ++i)
            l->items[l->count++] = want_keys ? d->keys[i] : d->vals[i];
        return out;
    }
    if (str_eq(name, "items")) {
        if (argc != 0) runtime_fail("items() takes no arguments");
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
        if (argc < 1 || argc > 2) runtime_fail("get() takes one or two arguments");
        const int i = dict_find(d, args[0]);
        if (i >= 0) return d->vals[i];
        return argc == 2 ? args[1] : nil();
    }
    if (str_eq(name, "pop")) {
        if (argc < 1 || argc > 2) runtime_fail("pop() takes one or two arguments");
        const int i = dict_find(d, args[0]);
        if (i < 0) {
            if (argc == 2) return args[1];
            runtime_fail("key not found");
        }
        const Value v = d->vals[i];
        dict_remove_at(d, i);
        return v;
    }
    runtime_fail("unknown dict method");
}

// Python ==: numbers compare across int/float, lists structurally.
bool vals_equal(const Value& a, const Value& b) {
    const bool an = a.type == INT || a.type == FLOAT || a.type == BOOL;
    const bool bn = b.type == INT || b.type == FLOAT || b.type == BOOL;
    if (an && bn) {
        const double x = a.type == FLOAT ? a.v.d : a.type == BOOL ? (a.v.b ? 1.0 : 0.0) : static_cast<double>(a.v.i);
        const double y = b.type == FLOAT ? b.v.d : b.type == BOOL ? (b.v.b ? 1.0 : 0.0) : static_cast<double>(b.v.i);
        return x == y;
    }
    if (a.type != b.type) return false;
    if (a.type == NIL) return true;
    if (a.type == STR) return str_eq(str_of(a), str_of(b));
    if (a.type == LIST) {
        const ListSlot* x = list_of(a);
        const ListSlot* y = list_of(b);
        if (x->count != y->count) return false;
        for (size_t i = 0; i < x->count; ++i)
            if (!vals_equal(x->items[i], y->items[i])) return false;
        return true;
    }
    return a.v.s == b.v.s;   // dict/function: identity
}

Value call_list_method(const Value& obj, const char* name, const Value* args, int argc) {
    ListSlot* l = list_of(obj);
    if (str_eq(name, "append")) {
        if (argc != 1) runtime_fail("append() takes exactly one argument");
        if (l->count >= MAX_LIST_ITEMS) runtime_fail("list full");
        l->items[l->count++] = args[0];
        return nil();
    }
    if (str_eq(name, "extend")) {
        if (argc != 1) runtime_fail("extend() takes exactly one argument");
        if (args[0].type == LIST) {
            const size_t n = list_of(args[0])->count;   // snapshot: a.extend(a) must terminate
            if (l->count + n > MAX_LIST_ITEMS) runtime_fail("list full");
            for (size_t i = 0; i < n; ++i) l->items[l->count++] = list_of(args[0])->items[i];
        } else if (args[0].type == STR) {
            const char* s = str_of(args[0]);
            const size_t n = slen(s);
            if (l->count + n > MAX_LIST_ITEMS) runtime_fail("list full");
            for (size_t i = 0; i < n; ++i) l->items[l->count++] = mkstr(s + i, 1);
        } else runtime_fail("extend() needs a list or string");
        return nil();
    }
    if (str_eq(name, "insert")) {
        if (argc != 2) runtime_fail("insert() takes exactly two arguments");
        if (args[0].type != INT) runtime_fail("insert() index must be an integer");
        if (l->count >= MAX_LIST_ITEMS) runtime_fail("list full");
        long long at = args[0].v.i;
        const long long n = static_cast<long long>(l->count);
        if (at < 0) at += n;
        if (at < 0) at = 0;
        if (at > n) at = n;
        for (long long i = n; i > at; --i) l->items[i] = l->items[i - 1];
        l->items[at] = args[1];
        ++l->count;
        return nil();
    }
    if (str_eq(name, "pop")) {
        if (argc > 1) runtime_fail("pop() takes at most one argument");
        if (l->count == 0) runtime_fail("pop from empty list");
        long long at = static_cast<long long>(l->count) - 1;
        if (argc == 1) {
            if (args[0].type != INT) runtime_fail("pop() index must be an integer");
            at = args[0].v.i < 0 ? static_cast<long long>(l->count) + args[0].v.i : args[0].v.i;
            if (at < 0 || at >= static_cast<long long>(l->count)) runtime_fail("pop index out of range");
        }
        const Value out = l->items[at];
        for (size_t i = static_cast<size_t>(at) + 1; i < l->count; ++i) l->items[i - 1] = l->items[i];
        --l->count;
        return out;
    }
    if (str_eq(name, "remove")) {
        if (argc != 1) runtime_fail("remove() takes exactly one argument");
        for (size_t i = 0; i < l->count; ++i) {
            if (!vals_equal(l->items[i], args[0])) continue;
            for (size_t q = i + 1; q < l->count; ++q) l->items[q - 1] = l->items[q];
            --l->count;
            return nil();
        }
        runtime_fail("remove(): value not in list");
    }
    if (str_eq(name, "index")) {
        if (argc != 1) runtime_fail("index() takes exactly one argument");
        for (size_t i = 0; i < l->count; ++i)
            if (vals_equal(l->items[i], args[0])) return mkint(static_cast<long long>(i));
        runtime_fail("index(): value not in list");
    }
    if (str_eq(name, "sort")) {
        if (argc != 0) runtime_fail("sort() takes no arguments");
        // Stable insertion sort; numbers and strings, never mixed.
        for (size_t i = 1; i < l->count; ++i) {
            const Value key = l->items[i];
            size_t q = i;
            while (q > 0) {
                const Value& prev = l->items[q - 1];
                const bool nums = (prev.type == INT || prev.type == FLOAT) &&
                                  (key.type == INT || key.type == FLOAT);
                bool greater;
                if (nums) {
                    const double a = prev.type == FLOAT ? prev.v.d : static_cast<double>(prev.v.i);
                    const double b = key.type == FLOAT ? key.v.d : static_cast<double>(key.v.i);
                    greater = a > b;
                } else if (prev.type == STR && key.type == STR) {
                    greater = str_cmp(str_of(prev), str_of(key)) > 0;
                } else runtime_fail("sort(): cannot compare these types");
                if (!greater) break;
                l->items[q] = l->items[q - 1];
                --q;
            }
            l->items[q] = key;
        }
        return nil();
    }
    if (str_eq(name, "reverse")) {
        if (argc != 0) runtime_fail("reverse() takes no arguments");
        for (size_t i = 0; i < l->count / 2; ++i) {
            const Value t = l->items[i];
            l->items[i] = l->items[l->count - 1 - i];
            l->items[l->count - 1 - i] = t;
        }
        return nil();
    }
    runtime_fail("unknown list method");
}

Value call_str_method(const Value& obj, const char* name, const Value* args, int argc) {
    const char* s = str_of(obj);
    const size_t n = slen(s);
    if (str_eq(name, "split")) {
        if (argc > 1) runtime_fail("split() takes at most one argument");
        const Value out = new_list_value();
        ListSlot* l = list_of(out);
        if (argc == 1 && args[0].type != STR) runtime_fail("split() separator must be a string");
        if (argc == 0) {   // runs of whitespace; no empty fields
            size_t i = 0;
            while (i < n) {
                while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
                const size_t start = i;
                while (i < n && !(s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
                if (i > start) {
                    if (l->count >= MAX_LIST_ITEMS) runtime_fail("list full");
                    l->items[l->count++] = mkstr(s + start, i - start);
                }
            }
            return out;
        }
        const char* sep = str_of(args[0]);
        const size_t sl = slen(sep);
        if (sl == 0) runtime_fail("empty separator");
        size_t start = 0;
        for (size_t i = 0; i <= n;) {
            size_t q = 0;
            while (q < sl && i + q < n && s[i + q] == sep[q]) ++q;
            if (q == sl || i == n) {
                if (l->count >= MAX_LIST_ITEMS) runtime_fail("list full");
                l->items[l->count++] = mkstr(s + start, i - start);
                if (i == n) break;
                i += sl;
                start = i;
            } else ++i;
        }
        return out;
    }
    if (str_eq(name, "join")) {
        if (argc != 1 || args[0].type != LIST) runtime_fail("join() takes exactly one list");
        const ListSlot* l = list_of(args[0]);
        char t[MAX_STR];
        size_t o = 0;
        for (size_t i = 0; i < l->count; ++i) {
            if (l->items[i].type != STR) runtime_fail("join(): list items must be strings");
            const char* part = str_of(l->items[i]);
            if (i) for (size_t q = 0; q < n; ++q) { if (o + 1 >= sizeof(t)) runtime_fail("string too long"); t[o++] = s[q]; }
            for (size_t q = 0; part[q]; ++q) { if (o + 1 >= sizeof(t)) runtime_fail("string too long"); t[o++] = part[q]; }
        }
        return mkstr(t, o);
    }
    if (str_eq(name, "strip")) {
        if (argc > 1) runtime_fail("strip() takes at most one argument");
        if (argc == 1 && args[0].type != STR) runtime_fail("strip() characters must be a string");
        const char* set = argc == 1 ? str_of(args[0]) : " \t\n\r";
        auto in_set = [&](char c) { for (size_t i = 0; set[i]; ++i) if (set[i] == c) return true; return false; };
        size_t lo = 0, hi = n;
        while (lo < hi && in_set(s[lo])) ++lo;
        while (hi > lo && in_set(s[hi - 1])) --hi;
        return mkstr(s + lo, hi - lo);
    }
    if (str_eq(name, "replace")) {
        if (argc != 2 || args[0].type != STR || args[1].type != STR)
            runtime_fail("replace() takes two strings");
        const char* from = str_of(args[0]);
        const char* to = str_of(args[1]);
        const size_t fl = slen(from), tl = slen(to);
        char t[MAX_STR];
        size_t o = 0;
        for (size_t i = 0; i < n;) {
            size_t q = 0;
            while (fl && q < fl && i + q < n && s[i + q] == from[q]) ++q;
            if (fl && q == fl) {
                for (size_t k = 0; k < tl; ++k) { if (o + 1 >= sizeof(t)) runtime_fail("string too long"); t[o++] = to[k]; }
                i += fl;
            } else {
                if (o + 1 >= sizeof(t)) runtime_fail("string too long");
                t[o++] = s[i++];
            }
        }
        return mkstr(t, o);
    }
    if (str_eq(name, "find")) {
        if (argc != 1 || args[0].type != STR) runtime_fail("find() takes exactly one string");
        const char* nd = str_of(args[0]);
        const size_t nl = slen(nd);
        for (size_t i = 0; i + nl <= n; ++i) {
            size_t q = 0;
            while (q < nl && s[i + q] == nd[q]) ++q;
            if (q == nl) return mkint(static_cast<long long>(i));
        }
        return mkint(-1);
    }
    if (str_eq(name, "startswith")) {
        if (argc != 1 || args[0].type != STR) runtime_fail("startswith() takes exactly one string");
        const char* p = str_of(args[0]);
        const size_t pl = slen(p);
        if (pl > n) return mkbool(false);
        for (size_t i = 0; i < pl; ++i) if (s[i] != p[i]) return mkbool(false);
        return mkbool(true);
    }
    if (str_eq(name, "endswith")) {
        if (argc != 1 || args[0].type != STR) runtime_fail("endswith() takes exactly one string");
        const char* p = str_of(args[0]);
        const size_t pl = slen(p);
        if (pl > n) return mkbool(false);
        for (size_t i = 0; i < pl; ++i) if (s[n - pl + i] != p[i]) return mkbool(false);
        return mkbool(true);
    }
    if (str_eq(name, "upper")) {
        if (argc != 0) runtime_fail("upper() takes no arguments");
        char t[MAX_STR];
        size_t i = 0;
        for (; i < n && i + 1 < sizeof(t); ++i) t[i] = (s[i] >= 'a' && s[i] <= 'z') ? static_cast<char>(s[i] - 32) : s[i];
        return mkstr(t, i);
    }
    if (str_eq(name, "lower")) {
        if (argc != 0) runtime_fail("lower() takes no arguments");
        char t[MAX_STR];
        size_t i = 0;
        for (; i < n && i + 1 < sizeof(t); ++i) t[i] = (s[i] >= 'A' && s[i] <= 'Z') ? static_cast<char>(s[i] + 32) : s[i];
        return mkstr(t, i);
    }
    runtime_fail("unknown string method");
}

// Flatten a list, string (characters) or dict (keys) into values.
size_t iter_items(const Value& v, Value* out) {
    size_t count = 0;
    if (v.type == LIST) {
        const ListSlot* l = list_of(v);
        for (; count < l->count; ++count) out[count] = l->items[count];
    } else if (v.type == DICT) {
        const DictSlot* d = dict_of(v);
        for (; count < d->count && count < MAX_LIST_ITEMS; ++count) out[count] = d->keys[count];
    } else if (v.type == STR) {
        const char* s = str_of(v);
        for (; s[count] && count < MAX_LIST_ITEMS; ++count) out[count] = mkstr(s + count, 1);
    } else runtime_fail("object is not iterable");
    return count;
}

Value call_builtin(const char* name, int args_node) {
    Value args[16];
    int argc = 0;
    for (int link = args_node >= 0 ? nodes[args_node].b : -1;
         link >= 0 && argc < 16; link = nodes[link].c)
        args[argc++] = eval(nodes[link].a);

    if (str_eq(name, "print")) {
        char line[MAX_STR];
        line[0] = 0;
        size_t o = 0;
        for (int i = 0; i < argc; ++i) {
            if (i && o + 1 < sizeof(line)) line[o++] = ' ';
            char item[MAX_STR];
            to_text(args[i], item, sizeof(item));
            for (size_t q = 0; item[q] && o + 1 < sizeof(line); ++q) line[o++] = item[q];
        }
        line[o] = 0;
        say(line);
        say("\n");
        return nil();
    }
    if (str_eq(name, "len")) {
        if (argc != 1) runtime_fail("len() takes exactly one argument");
        if (args[0].type == STR) return mkint(static_cast<long long>(slen(str_of(args[0]))));
        if (args[0].type == LIST) return mkint(static_cast<long long>(list_of(args[0])->count));
        if (args[0].type == DICT) return mkint(static_cast<long long>(dict_of(args[0])->count));
        runtime_fail("len() of an object without a length");
    }
    if (str_eq(name, "str") && argc == 1) {
        char t[MAX_STR];
        to_text(args[0], t, sizeof(t));
        return mkstr(t, slen(t));
    }
    if (str_eq(name, "int") && argc == 1) {
        if (args[0].type == INT) return args[0];
        if (args[0].type == FLOAT) return mkint(static_cast<long long>(args[0].v.d));
        if (args[0].type == BOOL) return mkint(args[0].v.b ? 1 : 0);
        if (args[0].type == STR) {
            const char* s = str_of(args[0]);
            bool neg = s[0] == '-';
            long long r = 0;
            for (size_t i = neg ? 1 : 0; s[i]; ++i) {
                if (s[i] < '0' || s[i] > '9') runtime_fail("int(): not a number");
                r = r * 10 + (s[i] - '0');
            }
            return mkint(neg ? -r : r);
        }
        runtime_fail("int(): unsupported type");
    }
    if (str_eq(name, "float") && argc == 1) {
        if (args[0].type == FLOAT) return args[0];
        if (args[0].type == INT) return mkfloat(static_cast<double>(args[0].v.i));
        if (args[0].type == STR) {
            const char* s = str_of(args[0]);
            return mkfloat(parse_double(s));
        }
        runtime_fail("float(): unsupported type");
    }
    if (str_eq(name, "abs") && argc == 1) {
        if (args[0].type == INT) return mkint(args[0].v.i < 0 ? -args[0].v.i : args[0].v.i);
        if (args[0].type == FLOAT) return mkfloat(args[0].v.d < 0 ? -args[0].v.d : args[0].v.d);
        runtime_fail("abs(): unsupported type");
    }
    if ((str_eq(name, "min") || str_eq(name, "max")) && argc >= 1) {
        const bool want_min = str_eq(name, "min");
        // min(list) / max(list) range over the list's items.
        const Value* items = args;
        size_t count = static_cast<size_t>(argc);
        if (argc == 1 && args[0].type == LIST) {
            items = list_of(args[0])->items;
            count = list_of(args[0])->count;
            if (count == 0) runtime_fail("min()/max() of an empty list");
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
                runtime_fail("min()/max(): cannot compare these types");
            }
            if (take) best = items[i];
        }
        return best;
    }
    if (str_eq(name, "sum") && argc == 1 && args[0].type == LIST) {
        long long total = 0;
        const ListSlot* l = list_of(args[0]);
        for (size_t i = 0; i < l->count; ++i) {
            if (l->items[i].type != INT) runtime_fail("sum(): non-integer list");
            total += l->items[i].v.i;
        }
        return mkint(total);
    }
    if (str_eq(name, "sorted") && argc == 1 && args[0].type == LIST) {
        int id = -1;
        for (size_t i = 0; i < MAX_LISTS; ++i)
            if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
        if (id < 0) runtime_fail("out of memory");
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
    if (str_eq(name, "enumerate")) {
        if (argc < 1 || argc > 2) runtime_fail("enumerate() takes one or two arguments");
        long long start = 0;
        if (argc == 2) {
            if (args[1].type != INT) runtime_fail("enumerate() start must be an integer");
            start = args[1].v.i;
        }
        Value items[MAX_LIST_ITEMS];
        const size_t count = iter_items(args[0], items);
        const Value out = new_list_value();
        for (size_t i = 0; i < count; ++i) {
            const Value pair = new_list_value();
            ListSlot* p = list_of(pair);
            p->items[0] = mkint(start + static_cast<long long>(i));
            p->items[1] = items[i];
            p->count = 2;
            ListSlot* l = list_of(out);
            l->items[l->count++] = pair;
        }
        return out;
    }
    if (str_eq(name, "zip")) {
        if (argc < 1) runtime_fail("zip() needs at least one iterable");
        static Value cols[16][MAX_LIST_ITEMS];
        size_t counts[16];
        size_t shortest = MAX_LIST_ITEMS;
        for (int a = 0; a < argc; ++a) {
            counts[a] = iter_items(args[a], cols[a]);
            if (counts[a] < shortest) shortest = counts[a];
        }
        const Value out = new_list_value();
        for (size_t i = 0; i < shortest; ++i) {
            const Value tup = new_list_value();
            ListSlot* t = list_of(tup);
            for (int a = 0; a < argc; ++a) t->items[t->count++] = cols[a][i];
            ListSlot* l = list_of(out);
            l->items[l->count++] = tup;
        }
        return out;
    }
    if (str_eq(name, "reversed")) {
        if (argc != 1) runtime_fail("reversed() takes exactly one argument");
        Value items[MAX_LIST_ITEMS];
        const size_t count = iter_items(args[0], items);
        const Value out = new_list_value();
        ListSlot* l = list_of(out);
        for (size_t i = 0; i < count; ++i) l->items[l->count++] = items[count - 1 - i];
        return out;
    }
    if (str_eq(name, "any")) {
        if (argc != 1) runtime_fail("any() takes exactly one argument");
        Value items[MAX_LIST_ITEMS];
        const size_t count = iter_items(args[0], items);
        for (size_t i = 0; i < count; ++i)
            if (truthy(items[i])) return mkbool(true);
        return mkbool(false);
    }
    if (str_eq(name, "all")) {
        if (argc != 1) runtime_fail("all() takes exactly one argument");
        Value items[MAX_LIST_ITEMS];
        const size_t count = iter_items(args[0], items);
        for (size_t i = 0; i < count; ++i)
            if (!truthy(items[i])) return mkbool(false);
        return mkbool(true);
    }
    if (str_eq(name, "range") && argc >= 1 && argc <= 3) {
        long long start = 0, stop = 0, step = 1;
        if (argc == 1) stop = args[0].v.i;
        else {
            start = args[0].v.i;
            stop = args[1].v.i;
            if (argc == 3) step = args[2].v.i;
        }
        if (step == 0) runtime_fail("range(): step must not be zero");
        int id = -1;
        for (size_t i = 0; i < MAX_LISTS; ++i)
            if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
        if (id < 0) runtime_fail("out of memory");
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
    runtime_fail("unknown builtin");
    return nil();
}

Value call_function(size_t fid, int args_node) {
    FuncDef& fd = funcs[fid];
    Value args[8];
    int argc = 0;
    for (int link = args_node >= 0 ? nodes[args_node].b : -1;
         link >= 0 && argc < 8; link = nodes[link].c)
        args[argc++] = eval(nodes[link].a);
    if (argc != static_cast<int>(fd.param_count))
        runtime_fail("argument count mismatch");

    if (depth + 1 >= MAX_DEPTH) runtime_fail("recursion too deep");
    const size_t saved = depth;
    Frame& f = frames[++depth];
    f.count = 0;
    for (int i = 0; i < argc; ++i) {
        copy_str(f.names[i], fd.params[i], sizeof(f.names[0]));
        f.vals[i] = args[i];
        ++f.count;
    }

    // Run the body; RETURN surfaces through ret_slot (None if it never runs).
    ret_slot = nil();
    Flow flow = FLOW_NONE;
    for (int link = fd.body >= 0 ? nodes[fd.body].a : -1;
         link >= 0 && flow == FLOW_NONE; link = nodes[link].c) {
        stmt_exec(nodes[link].a, flow);
    }
    depth = saved;
    return ret_slot;
}

// Forward declaration used by call_function's body loop.
void stmt_exec(int n, Flow& flow);

Value eval(int n) {
    if (n < 0) return nil();
    if (n < 0) return nil();
    const Node& nd = nodes[n];
    switch (nd.kind) {
    case Node::NUM:    return mkint(nd.num);
    case Node::FLOATN: return mkfloat(parse_double(nd.text));
    case Node::STRLIT: return mkstr(nd.text, slen(nd.text));
    case Node::BOOL:   return mkbool(nd.num != 0);
    case Node::NONE:   return nil();
    case Node::NAME: {
        Value v;
        if (lookup(nd.text, v)) return v;
        for (size_t i = 0; i < func_count; ++i)
            if (str_eq(funcs[i].name, nd.text)) return mkfunc(i);
        runtime_fail("undefined name");
    }
    case Node::LISTLIT: {
        int id = -1;
        for (size_t i = 0; i < MAX_LISTS; ++i)
            if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
        if (id < 0) runtime_fail("out of memory");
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
            if (base.type != STR && base.type != LIST) runtime_fail("not sliceable");
            const long long len = base.type == STR
                ? static_cast<long long>(slen(str_of(base)))
                : static_cast<long long>(list_of(base)->count);
            long long lo = 0, hi = len;
            if (nd.b >= 0) {
                const Value v = eval(nd.b);
                if (v.type != INT) runtime_fail("slice bounds must be integers");
                lo = v.v.i < 0 ? len + v.v.i : v.v.i;
            }
            if (nd.c >= 0) {
                const Value v = eval(nd.c);
                if (v.type != INT) runtime_fail("slice bounds must be integers");
                hi = v.v.i < 0 ? len + v.v.i : v.v.i;
            }
            if (lo < 0) lo = 0;
            if (hi > len) hi = len;
            if (hi < lo) hi = lo;
            if (base.type == STR) return mkstr(str_of(base) + lo, static_cast<size_t>(hi - lo));
            int id = -1;
            for (size_t i = 0; i < MAX_LISTS; ++i)
                if (!lists[i].used) { lists[i].used = true; lists[i].count = 0; id = static_cast<int>(i); break; }
            if (id < 0) runtime_fail("out of memory");
            for (long long i = lo; i < hi; ++i) lists[id].items[lists[id].count++] = list_of(base)->items[i];
            Value out;
            out.type = LIST;
            out.v.s = static_cast<size_t>(id);
            return out;
        }
        const Value ix = eval(nd.b);
        if (base.type == DICT) {
            const int i = dict_find(dict_of(base), ix);
            if (i < 0) runtime_fail("key not found");
            return dict_of(base)->vals[i];
        }
        if (base.type == STR) {
            const char* s = str_of(base);
            const long long n2 = static_cast<long long>(slen(s));
            if (ix.type != INT) runtime_fail("index must be an integer");
            long long i = ix.v.i < 0 ? n2 + ix.v.i : ix.v.i;
            if (i < 0 || i >= n2) runtime_fail("string index out of range");
            return mkstr(s + i, 1);
        }
        if (base.type == LIST) {
            const ListSlot* l = list_of(base);
            if (ix.type != INT) runtime_fail("index must be an integer");
            long long i = ix.v.i < 0 ? static_cast<long long>(l->count) + ix.v.i : ix.v.i;
            if (i < 0 || i >= static_cast<long long>(l->count)) runtime_fail("list index out of range");
            return l->items[i];
        }
        runtime_fail("not indexable");
    }
    case Node::CALL: {
        const Node& fn = nodes[nd.a];
        if (fn.kind == Node::ATTR) {
            const Value obj = eval(fn.a);
            Value margs[16];
            int margc = 0;
            for (int link = nd.b; link >= 0 && margc < 16; link = nodes[link].c)
                margs[margc++] = eval(nodes[link].a);
            if (obj.type == STR && str_eq(fn.text, "format")) return str_format(str_of(obj), margs, margc);
            if (obj.type == STR) return call_str_method(obj, fn.text, margs, margc);
            if (obj.type == DICT) return call_dict_method(obj, fn.text, margs, margc);
            if (obj.type == LIST) return call_list_method(obj, fn.text, margs, margc);
            runtime_fail("object has no such method");
        }
        if (fn.kind != Node::NAME) runtime_fail("not callable");
        Value v;
        if (lookup(fn.text, v)) {
            if (v.type == FUNC) return call_function(v.v.s, n);
            runtime_fail("not callable");
        }
        for (int i = 0; BUILTINS[i]; ++i)
            if (str_eq(fn.text, BUILTINS[i])) return call_builtin(fn.text, n);
        for (size_t i = 0; i < func_count; ++i)
            if (str_eq(funcs[i].name, fn.text)) return call_function(i, n);
        runtime_fail("undefined function");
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
        if (l.type != INT && l.type != FLOAT) runtime_fail("type error in arithmetic");
        if (r.type != INT && r.type != FLOAT) runtime_fail("type error in arithmetic");
        if (floats) {
            switch (nd.op) {
            case '+': return mkfloat(ld + rd);
            case '-': return mkfloat(ld - rd);
            case '*': return mkfloat(ld * rd);
            case '/': if (rd == 0) runtime_fail("division by zero"); return mkfloat(ld / rd);
            case 'D': if (rd == 0) runtime_fail("division by zero"); return mkfloat(floor_d(ld / rd));
            case '%': if (rd == 0) runtime_fail("division by zero"); return mkfloat(ld - floor_d(ld / rd) * rd);
            }
        }
        const long long li = l.v.i, ri = r.v.i;
        switch (nd.op) {
        case '+': return mkint(li + ri);
        case '-': return mkint(li - ri);
        case '*': return mkint(li * ri);
        case '/':
            if (ri == 0) runtime_fail("division by zero");
            return mkfloat(static_cast<double>(li) / static_cast<double>(ri));
        case 'D':
            if (ri == 0) runtime_fail("division by zero");
            return mkint(floor_div(li, ri));
        case '%':
            if (ri == 0) runtime_fail("division by zero");
            return mkint(li - floor_div(li, ri) * ri);
        }
        runtime_fail("bad operator");
    }
    case Node::UNOP: {
        const Value v = eval(nd.a);
        if (nd.op == '-') {
            if (v.type == INT) return mkint(-v.v.i);
            if (v.type == FLOAT) return mkfloat(-v.v.d);
            runtime_fail("type error in unary '-'");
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
            } else runtime_fail("'in' needs a list, dict or string on the right");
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
            c = ld < rd ? -1 : ld > rd ? 1 : 0;
        }
        else if (l.type == BOOL && r.type == BOOL) c = (l.v.b ? 1 : 0) - (r.v.b ? 1 : 0);
        else if (l.type == NIL && r.type == NIL) c = 0;
        else runtime_fail("cannot compare these types");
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

void stmt_exec(int n, Flow& flow) {
    flow = FLOW_NONE;
    if (n < 0) return;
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
            if (ix.type != INT) runtime_fail("index must be an integer");
            const long long i = ix.v.i < 0 ? static_cast<long long>(l->count) + ix.v.i : ix.v.i;
            if (i < 0 || i >= static_cast<long long>(l->count)) runtime_fail("list index out of range");
            l->items[i] = val;
            return;
        }
        runtime_fail("object does not support item assignment");
    }
    case Node::DEL: {
        const Value base = eval(nd.a);
        const Value ix = eval(nd.b);
        if (base.type != DICT) runtime_fail("del works on dict entries only");
        const int i = dict_find(dict_of(base), ix);
        if (i < 0) runtime_fail("key not found");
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
        if (seq.type != LIST && seq.type != STR && seq.type != DICT) runtime_fail("for: not iterable");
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
        } else {
            const char* s = str_of(seq);
            count = slen(s);
            for (size_t i = 0; i < count; ++i) items[i] = mkstr(s + i, 1);
        }
        for (size_t i = 0; i < count; ++i) {
            if (nd.c < 0) {
                bind(nd.text, items[i]);
            } else {   // unpack: item must be a list with exactly one value per target
                if (items[i].type != LIST) runtime_fail("cannot unpack a non-list value");
                const ListSlot* parts = list_of(items[i]);
                size_t want = 1;
                for (int t = nd.c; t >= 0; t = nodes[t].c) ++want;
                if (parts->count != want) runtime_fail("wrong number of values to unpack");
                bind(nd.text, parts->items[0]);
                size_t k = 1;
                for (int t = nd.c; t >= 0; t = nodes[t].c) bind(nodes[t].text, parts->items[k++]);
            }
            Flow inner = FLOW_NONE;
            for (int link = nodes[nd.b].a; link >= 0 && inner == FLOW_NONE; link = nodes[link].c)
                stmt_exec(nodes[link].a, inner);
            if (inner == FLOW_BREAK) break;
            if (inner == FLOW_RETURN) { flow = FLOW_RETURN; return; }
        }
        return;
    }
    case Node::RETURN:
        ret_slot = nd.a >= 0 ? eval(nd.a) : nil();
        flow = FLOW_RETURN;
        return;
    case Node::BREAK:    flow = FLOW_BREAK; return;
    case Node::CONTINUE: flow = FLOW_CONTINUE; return;
    case Node::BLOCK:   // else suite
        for (int link = nd.a; link >= 0 && flow == FLOW_NONE; link = nodes[link].c)
            stmt_exec(nodes[link].a, flow);
        return;
    case Node::DEF: return;   // registered during parse
    case Node::PASS: return;
    default: eval(n); return;   // expression statement
    }
}

} // namespace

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
    for (size_t i = 0; i < MAX_DICTS; ++i) dicts[i].used = false;
    node_count = 0;
    token_count = 0;
    token_pos = 0;
    func_count = 0;
    depth = 0;
    frames[0].count = 0;
    ret_slot = nil();

    // argv0..argvN (script arguments after the script path).
    for (int i = 2; i < argc && i < 10; ++i) {
        char name[16];
        copy_str(name, "argv", sizeof(name));
        const size_t l = slen(name);
        name[l] = static_cast<char>('0' + (i - 2));
        name[l + 1] = 0;
        bind(name, mkstr(argv[i], slen(argv[i])));
    }

    int code = 0;
    try {
        if (!tokenize(reinterpret_cast<const char*>(src), got)) {
            if (lex_error) { say("py: syntax error: "); say(lex_error); say("\n"); }
            else say("py: too many tokens or bad character\n");
            code = 1;
        } else {
            const int program = parse_program();
            Flow flow = FLOW_NONE;
            for (int link = nodes[program].a; link >= 0 && flow == FLOW_NONE; link = nodes[link].c)
                stmt_exec(nodes[link].a, flow);
        }
    } catch (const ParseFail& e) {
        say("py: syntax error: ");
        say(e.msg);
        say("\n");
        code = 1;
    } catch (const RunError& e) {
        say("py: runtime error: ");
        say(e.msg);
        say("\n");
        code = 1;
    }
    Memory::deallocate(arena);
    arena = nullptr;
    Memory::deallocate(src);
    return code;
}

} // namespace KTools
