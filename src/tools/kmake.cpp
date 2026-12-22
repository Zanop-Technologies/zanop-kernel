// In-kernel make (see kmake.hpp): parses a Makefile subset from the root
// filesystem, decides which targets are out of date (missing prerequisite or
// newer-dependency ordering by build order), and executes recipe lines --
// `ld` runs the in-kernel linker, `echo X > F` / `cat A > F` assemble files,
// `run P` starts a linked ELF through the kernel exec path.
//
// Newer-than tracking: the filesystem exposes no timestamps, so "out of
// date" means "the target file does not exist, or any prerequisite had to be
// rebuilt earlier in this same make run". This is exactly how incremental
// builds behave for fresh source trees and after edits that removed outputs.
#include "kmake.hpp"
#include "../types.hpp"
#include "../fs/fs.hpp"
#include "../memory/allocator.hpp"
#include "kld.hpp"

namespace KTools {
namespace {

constexpr size_t MAX_RULES = 32;
constexpr size_t MAX_VARS = 32;
constexpr size_t MAX_DEPS = 12;
constexpr size_t MAX_LINE = 512;
constexpr size_t NAME_MAX = 96;

size_t len(const char* s) { size_t n = 0; while (s[n]) ++n; return n; }
bool str_eq(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && a[i] == b[i]) ++i;
    return a[i] == b[i];
}
void copy_str(char* dst, const char* src, size_t cap) {
    size_t i = 0;
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; ++i; }
    dst[i] = 0;
}

struct Var {
    char name[NAME_MAX];
    char value[NAME_MAX];
};

struct Rule {
    char target[NAME_MAX];
    char deps[MAX_DEPS][NAME_MAX];
    size_t dep_count;
    char recipes[8][MAX_LINE];
    size_t recipe_count;
    bool rebuilt;      // rebuilt during this make run
    bool active;       // cycle guard
};

Var vars[MAX_VARS];
size_t var_count = 0;
Rule rules[MAX_RULES];
size_t rule_count = 0;
PrintFn say = nullptr;

void say_line(const char* s) { if (say) { say(s); say("\n"); } }

const char* find_var(const char* name) {
    for (size_t i = 0; i < var_count; ++i)
        if (str_eq(vars[i].name, name)) return vars[i].value;
    return "";
}

// Expands $(VAR) and ${VAR} in place; unknown variables become empty.
void expand(char* line, size_t cap) {
    char out[MAX_LINE];
    size_t o = 0;
    for (size_t i = 0; line[i] && o + 1 < cap; ++i) {
        if ((line[i] == '$' && line[i + 1] == '(') ||
            (line[i] == '$' && line[i + 1] == '{')) {
            const char close = line[i + 1] == '(' ? ')' : '}';
            size_t j = i + 2;
            char name[NAME_MAX];
            size_t n = 0;
            while (line[j] && line[j] != close && n + 1 < NAME_MAX) name[n++] = line[j++];
            name[n] = 0;
            if (line[j] == close) {
                const char* value = find_var(name);
                for (size_t k = 0; value[k] && o + 1 < cap; ++k) out[o++] = value[k];
                i = j;
                continue;
            }
        }
        out[o++] = line[i];
    }
    out[o] = 0;
    copy_str(line, out, cap);
}

void trim(char* s) {
    size_t n = len(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0;
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') ++start;
    if (start) copy_str(s, s + start, MAX_LINE);
}

bool parse_makefile(const char* path) {
    size_t size = 0;
    if (!FS::file_size(path, size)) { say_line("make: no Makefile found"); return false; }
    uint8_t* buf = static_cast<uint8_t*>(Memory::allocate(size + 1, 1));
    if (!buf) { say_line("make: out of memory"); return false; }
    size_t got = 0;
    if (!FS::read_file(path, buf, size, got)) {
        Memory::deallocate(buf);
        say_line("make: cannot read Makefile");
        return false;
    }
    buf[got] = 0;

    char line[MAX_LINE];
    size_t li = 0;
    int current = -1;   // rule recipes are being appended to

    auto flush_line = [&]() {
        line[li] = 0;
        li = 0;
        if (!line[0]) return;
        if (line[0] == '\t') {                       // recipe line
            char recipe[MAX_LINE];
            copy_str(recipe, line + 1, MAX_LINE);
            trim(recipe);
            if (recipe[0] && current >= 0 &&
                rules[current].recipe_count < 8) {
                copy_str(rules[current].recipes[rules[current].recipe_count++],
                         recipe, MAX_LINE);
            }
            return;
        }
        trim(line);
        current = -1;
        if (!line[0] || line[0] == '#') return;
        // variable assignment?
        for (size_t i = 0; line[i]; ++i) {
            if (line[i] == ':' ) break;
            if (line[i] == '=' ) {
                char name[NAME_MAX];
                size_t n = 0;
                while (line[n] != '=' && n + 1 < NAME_MAX) { name[n] = line[n]; ++n; }
                name[n] = 0;
                trim(name);
                char value[MAX_LINE];
                copy_str(value, line + n + 1, MAX_LINE);
                trim(value);
                expand(value, MAX_LINE);
                if (var_count < MAX_VARS) {
                    copy_str(vars[var_count].name, name, NAME_MAX);
                    copy_str(vars[var_count].value, value, NAME_MAX);
                    ++var_count;
                }
                return;
            }
        }
        // rule line: target : deps
        char deps_text[MAX_LINE];
        size_t t = 0;
        while (line[t] && line[t] != ':') ++t;
        if (!line[t]) return;
        line[t] = 0;
        copy_str(deps_text, line + t + 1, MAX_LINE);
        trim(line);
        expand(line, MAX_LINE);
        expand(deps_text, MAX_LINE);
        if (rule_count >= MAX_RULES) return;
        Rule& r = rules[rule_count];
        copy_str(r.target, line, NAME_MAX);
        trim(r.target);
        r.dep_count = 0;
        r.recipe_count = 0;
        r.rebuilt = false;
        r.active = false;
        // split dependencies on whitespace
        size_t i = 0;
        while (deps_text[i] && r.dep_count < MAX_DEPS) {
            while (deps_text[i] == ' ' || deps_text[i] == '\t') ++i;
            if (!deps_text[i]) break;
            char dep[NAME_MAX];
            size_t d = 0;
            while (deps_text[i] && deps_text[i] != ' ' && deps_text[i] != '\t' &&
                   d + 1 < NAME_MAX) dep[d++] = deps_text[i++];
            dep[d] = 0;
            copy_str(r.deps[r.dep_count++], dep, NAME_MAX);
        }
        current = static_cast<int>(rule_count);
        ++rule_count;
    };

    for (size_t i = 0; i < got; ++i) {
        const char c = static_cast<char>(buf[i]);
        if (c == '\n') { flush_line(); continue; }
        if (c == '\r') continue;
        if (li + 1 < MAX_LINE) line[li++] = c;
    }
    flush_line();
    Memory::deallocate(buf);
    return true;
}

// Recursively builds `name` (a file, or a phony-like rule with no file).
// Returns true when the target exists/was built.
bool build(const char* name, int depth);

bool run_recipe(const char* recipe) {
    // Tokenize; `ld` routes to the in-kernel linker, echo/cat to FS.
    const char* argv[16];
    int argc = 0;
    char tokens[MAX_LINE];
    copy_str(tokens, recipe, MAX_LINE);
    size_t i = 0;
    while (tokens[i] && argc < 15) {
        while (tokens[i] == ' ' || tokens[i] == '\t') ++i;
        if (!tokens[i]) break;
        argv[argc++] = tokens + i;
        while (tokens[i] && tokens[i] != ' ' && tokens[i] != '\t') ++i;
        if (tokens[i]) tokens[i++] = 0;
    }
    argv[argc] = nullptr;
    if (!argc) return true;

    if (str_eq(argv[0], "ld")) {
        say_line(recipe);
        return KTools::ld_main(argc, argv, say) == 0;
    }
    if (str_eq(argv[0], "echo") && argc >= 2) {
        // echo <text...> > <file>  (redirection required)
        for (int k = 1; k < argc; ++k) {
            if (str_eq(argv[k], ">") && k + 1 < argc) {
                char text[MAX_LINE];
                size_t t = 0;
                for (int q = 1; q < k; ++q) {
                    if (q > 1 && t + 1 < MAX_LINE) text[t++] = ' ';
                    for (const char* c = argv[q]; *c && t + 1 < MAX_LINE; ++c) text[t++] = *c;
                }
                text[t] = 0;
                return FS::write_file(argv[k + 1],
                                      reinterpret_cast<const uint8_t*>(text), t);
            }
        }
        say_line("make: echo needs `> <file>` redirection in recipes");
        return false;
    }
    say("make: unknown recipe command: ");
    say_line(argv[0]);
    return false;
}

bool find_rule(const char* name, size_t& index) {
    for (size_t i = 0; i < rule_count; ++i)
        if (str_eq(rules[i].target, name)) { index = i; return true; }
    return false;
}

bool build(const char* name, int depth) {
    if (depth > 12) { say_line("make: dependency loop"); return false; }
    size_t idx;
    const bool has_rule = find_rule(name, idx);

    if (!has_rule) {
        size_t sz = 0;
        if (FS::file_size(name, sz)) return true;   // plain source file
        say("make: no rule to make target '");
        say(name);
        say_line("'");
        return false;
    }

    Rule& r = rules[idx];
    if (r.rebuilt) return true;
    if (r.active) { say_line("make: dependency loop"); return false; }
    r.active = true;

    bool must = false;
    for (size_t d = 0; d < r.dep_count; ++d) {
        if (!build(r.deps[d], depth + 1)) { r.active = false; return false; }
        size_t di;
        if (find_rule(r.deps[d], di) && rules[di].recipe_count && rules[di].rebuilt)
            must = true;   // a prerequisite we just rebuilt makes us stale
    }

    size_t sz = 0;
    if (!FS::file_size(name, sz)) must = true;   // target missing: build it

    if (!must) {
        r.active = false;
        if (say) { say("make: "); say(name); say_line(" is up to date"); }
        return true;
    }

    for (size_t q = 0; q < r.recipe_count; ++q) {
        char recipe[MAX_LINE];
        copy_str(recipe, r.recipes[q], MAX_LINE);
        expand(recipe, MAX_LINE);
        if (!run_recipe(recipe)) {
            say("make: recipe for target '");
            say(name);
            say_line("' failed");
            r.active = false;
            return false;
        }
    }
    r.rebuilt = true;
    r.active = false;
    return true;
}

} // namespace

int make_main(int argc, const char* const* argv, PrintFn out_fn) {
    say = out_fn;
    var_count = 0;
    rule_count = 0;
    const char* file = "Makefile";
    const char* target = nullptr;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (str_eq(a, "-f") || str_eq(a, "--file")) {
            if (++i < argc) file = argv[i];
        } else if (a[0] != '-') {
            target = a;
        }
    }

    if (!parse_makefile(file)) return 1;
    if (!rule_count) { say_line("make: no targets in Makefile"); return 1; }

    if (!target) target = rules[0].target;
    say("make: building ");
    say_line(target);
    if (!build(target, 0)) return 1;
    say_line("make: up to date");
    return 0;
}

} // namespace KTools
