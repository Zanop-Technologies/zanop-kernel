// In-kernel JVM compatibility layer (see kjava.hpp).
//
// Loads a Java .class file (JVM spec, up to class-file version 52) from the
// Zanop filesystem and interprets its bytecode. Everything runs on the
// Memory::allocate heap: the class file image, the constant pool, the
// operand stack and the locals all live in fixed buffers reset per run, so
// the interpreter never allocates after startup. Native calls into
// java/lang/System and java/lang/String are answered in C++; anything else
// outside the class itself fails the run.
#include "kjava.hpp"
#include "../types.hpp"
#include "../fs/fs.hpp"
#include "../memory/allocator.hpp"

namespace KTools {
namespace {

using PrintFn = void (*)(const char* text);

PrintFn say = nullptr;

// --- limits --------------------------------------------------------------------

constexpr size_t MAX_CODE = 16384;          // bytes of method bytecode
constexpr size_t MAX_STACK = 256;           // operand stack slots
constexpr size_t MAX_LOCALS = 128;          // local variable slots
constexpr size_t MAX_CP = 1024;             // constant pool entries
constexpr size_t MAX_FIELDS = 32;
constexpr size_t MAX_METHODS = 32;
constexpr size_t MAX_POOLS = 64;            // string/array arena bytes (KiB)
constexpr size_t ARENA_BYTES = MAX_POOLS * 1024;
constexpr size_t MAX_FRAME_DEPTH = 16;

// --- class file model --------------------------------------------------------------

struct CpEntry {
    uint8_t tag = 0;
    uint16_t a = 0, b = 0;                  // class/field/method refs, name-and-type
    long long l = 0;                        // Integer/Long
    double d = 0;                           // Float/Double
    uint16_t str_off = 0;                   // Utf8: arena offset
    uint16_t str_len = 0;
};

struct Method {
    uint16_t name_off = 0, name_len = 0;
    uint16_t desc_off = 0, desc_len = 0;
    uint16_t flags = 0;
    uint16_t max_stack = 0, max_locals = 0;
    uint32_t code_off = 0, code_len = 0;    // offset into the class image
};

struct Field {
    uint16_t name_off = 0, name_len = 0;
    uint16_t desc_off = 0, desc_len = 0;
    long long ivalue = 0;
};

CpEntry cp[MAX_CP];
size_t cp_count = 0;

Method methods[MAX_METHODS];
size_t method_count = 0;
Field fields[MAX_FIELDS];
size_t field_count = 0;
long long field_values[MAX_FIELDS];

uint8_t* image = nullptr;       // whole class file
size_t image_len = 0;

uint8_t* arena = nullptr;       // Utf8 bytes, string constants, arrays
size_t arena_at = 0;

// --- reading helpers -----------------------------------------------------------------

struct Reader {
    size_t at = 0;
    bool bad = false;
    uint8_t u8() {
        if (bad || at + 1 > image_len) { bad = true; return 0; }
        return image[at++];
    }
    uint16_t u16() {
        if (bad || at + 2 > image_len) { bad = true; return 0; }
        const uint16_t v = static_cast<uint16_t>((image[at] << 8) | image[at + 1]);
        at += 2;
        return v;
    }
    uint32_t u32() {
        const uint32_t hi = u16();
        return (static_cast<uint32_t>(hi) << 16) | u16();
    }
    uint64_t u64() {
        const uint64_t hi = u32();
        return (hi << 32) | u32();
    }
    void skip(size_t n) {
        if (bad || at + n > image_len) { bad = true; return; }
        at += n;
    }
};

size_t arena_alloc(size_t n) {
    if (arena_at + n > ARENA_BYTES) return static_cast<size_t>(-1);
    const size_t at = arena_at;
    arena_at += n;
    return at;
}

const char* utf8_at(uint16_t off) { return reinterpret_cast<const char*>(arena + off); }

bool utf8_eq(uint16_t off, uint16_t len, const char* s) {
    size_t i = 0;
    while (i < len && s[i]) {
        if (arena[off + i] != static_cast<uint8_t>(s[i])) return false;
        ++i;
    }
    return i == len && !s[i];
}

size_t slen(const char* s) { size_t n = 0; while (s[n]) ++n; return n; }

void copy_str(char* dst, const char* src, size_t cap) {
    size_t i = 0;
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; ++i; }
    dst[i] = 0;
}

// --- runtime errors --------------------------------------------------------------------

struct JavaError { const char* msg; };
void fail(const char* msg) { throw JavaError{msg}; }

// --- class loading -----------------------------------------------------------------------

void load_class() {
    Reader r;
    if (r.u32() != 0xCAFEBABE) fail("not a class file (bad magic)");
    r.u16();   // minor
    const uint16_t major = r.u16();
    if (major > 52) fail("class file version too new (need <= 52)");

    cp_count = r.u16();
    if (cp_count > MAX_CP) fail("constant pool too large");
    for (size_t i = 1; i < cp_count && !r.bad; ++i) {
        CpEntry& e = cp[i];
        e.tag = r.u8();
        switch (e.tag) {
        case 1: {   // Utf8
            const uint16_t len = r.u16();
            const size_t off = arena_alloc(len + 1);
            if (off == static_cast<size_t>(-1)) fail("out of string memory");
            for (uint16_t q = 0; q < len; ++q) arena[off + q] = r.u8();
            arena[off + len] = 0;
            e.str_off = static_cast<uint16_t>(off);
            e.str_len = len;
            break;
        }
        case 3: e.l = static_cast<long long>(r.u32()); break;            // Integer
        case 4: {                                                        // Float
            const uint32_t bits = r.u32();
            uint32_t be = ((bits & 0xFFu) << 24) | ((bits & 0xFF00u) << 8) |
                          ((bits >> 8) & 0xFF00u) | ((bits >> 24) & 0xFFu);
            float f;
            __builtin_memcpy(&f, &be, sizeof(f));
            e.d = f;
            break;
        }
        case 5: {                                                        // Long
            e.l = static_cast<long long>(r.u64());
            ++i;   // longs take two constant-pool slots
            break;
        }
        case 6: {                                                        // Double
            const uint64_t bits = r.u64();
            uint64_t be = __builtin_bswap64(bits);
            double dv;
            __builtin_memcpy(&dv, &be, sizeof(dv));
            e.d = dv;
            ++i;
            break;
        }
        case 7: case 8: e.a = r.u16(); break;                            // Class, String
        case 9: case 10: case 11: case 12:                               // refs, NameAndType
            e.a = r.u16();
            e.b = r.u16();
            break;
        default: fail("unknown constant-pool tag");
        }
    }
    if (r.bad) fail("truncated class file");

    r.u16();   // access_flags
    r.u16();   // this_class
    r.u16();   // super_class
    const uint16_t ifaces = r.u16();
    r.skip(static_cast<size_t>(ifaces) * 2);

    const uint16_t fcount = r.u16();
    if (fcount > MAX_FIELDS) fail("too many fields");
    for (uint16_t i = 0; i < fcount && !r.bad; ++i) {
        Field& f = fields[field_count++];
        f.ivalue = 0;
        f.name_off = 0;
        const uint16_t flags = r.u16();
        const uint16_t name = r.u16();
        const uint16_t desc = r.u16();
        f.name_off = cp[name].str_off;
        f.name_len = cp[name].str_len;
        f.desc_off = cp[desc].str_off;
        f.desc_len = cp[desc].str_len;
        uint16_t attrs = r.u16();
        for (uint16_t a = 0; a < attrs && !r.bad; ++a) {
            const uint16_t aname = r.u16();
            const uint32_t alen = r.u32();
            if (cp[aname].tag == 1 && utf8_eq(cp[aname].str_off, cp[aname].str_len, "ConstantValue") && alen == 2)
                f.ivalue = cp[r.u16()].l;
            else r.skip(alen);
        }
        (void)flags;
    }
    if (r.bad) fail("truncated field table");

    const uint16_t mcount = r.u16();
    if (mcount > MAX_METHODS) fail("too many methods");
    for (uint16_t i = 0; i < mcount && !r.bad; ++i) {
        Method& m = methods[method_count++];
        const uint16_t flags = r.u16();
        const uint16_t name = r.u16();
        const uint16_t desc = r.u16();
        m.name_off = cp[name].str_off;
        m.name_len = cp[name].str_len;
        m.desc_off = cp[desc].str_off;
        m.desc_len = cp[desc].str_len;
        m.flags = flags;
        uint16_t attrs = r.u16();
        for (uint16_t a = 0; a < attrs && !r.bad; ++a) {
            const uint16_t aname = r.u16();
            const uint32_t alen = r.u32();
            if (cp[aname].tag == 1 && utf8_eq(cp[aname].str_off, cp[aname].str_len, "Code") && alen >= 8) {
                const size_t code_attr = r.at;
                m.max_stack = r.u16();
                m.max_locals = r.u16();
                const uint32_t clen = r.u32();
                r.skip(2);   // attribute name index
                m.code_off = static_cast<uint32_t>(r.at);
                m.code_len = clen;
                r.at = code_attr + alen;
            } else {
                r.skip(alen);
            }
        }
    }
    if (r.bad) fail("truncated method table");
}

// --- value model -------------------------------------------------------------------------

struct Slot {
    long long i = 0;      // ints, longs, refs
    double d = 0;         // floats/doubles
};

// --- interpreter --------------------------------------------------------------------------

const char* cp_utf8(uint16_t idx, uint16_t& len) {
    if (idx == 0 || idx >= cp_count || cp[idx].tag != 1) fail("bad utf8 index");
    len = cp[idx].str_len;
    return utf8_at(cp[idx].str_off);
}

void num_text(long long v, char* out, size_t cap) {
    char d[24]; int n = 0;
    const bool neg = v < 0;
    unsigned long long u = neg ? 0ull - static_cast<unsigned long long>(v)
                               : static_cast<unsigned long long>(v);
    do { d[n++] = static_cast<char>('0' + u % 10); u /= 10; } while (u);
    size_t o = 0;
    if (neg && cap > 1) out[o++] = '-';
    for (int q = n - 1; q >= 0 && o + 1 < cap; ++q) out[o++] = d[q];
    out[o] = 0;
}

void double_text(double v, char* out, size_t cap) {
    const bool neg = v < 0;
    if (neg) v = -v;
    long long whole = static_cast<long long>(v);
    long long frac = static_cast<long long>((v - static_cast<double>(whole)) * 100.0 + 0.5);
    if (frac >= 100) { frac -= 100; ++whole; }
    char tmp[40];
    num_text(whole, tmp, sizeof(tmp));
    size_t o = 0;
    if (neg && cap > 1) out[o++] = '-';
    for (size_t q = 0; tmp[q] && o + 1 < cap; ++q) out[o++] = tmp[q];
    if (o + 4 < cap) {
        out[o++] = '.';
        out[o++] = static_cast<char>('0' + (frac / 10) % 10);
        out[o++] = static_cast<char>('0' + frac % 10);
    }
    out[o] = 0;
}

// Object model: an object is a bag of slots (its fields) in the arena.
struct Object {
    uint16_t field_ids[MAX_FIELDS];
    Slot values[MAX_FIELDS];
    uint16_t count = 0;
};

size_t object_alloc() {
    const size_t off = arena_alloc(sizeof(Object));
    if (off == static_cast<size_t>(-1)) fail("out of object memory");
    Object* o = reinterpret_cast<Object*>(arena + off);
    o->count = 0;
    return off;
}

struct Frame {
    Slot stack[MAX_STACK];
    size_t sp = 0;
    Slot locals[MAX_LOCALS];
    const uint8_t* code = nullptr;
    uint32_t pc = 0, code_len = 0;
    size_t ret_pc_slot = 0;   // unused; frames do not return into bytecode
};

Frame frames[MAX_FRAME_DEPTH];
size_t depth = 0;

void push(Frame& f, const Slot& s) {
    if (f.sp >= MAX_STACK) fail("operand stack overflow");
    f.stack[f.sp++] = s;
}
Slot& peek(Frame& f, size_t down = 0) {
    if (f.sp < down + 1) fail("operand stack underflow");
    return f.stack[f.sp - 1 - down];
}
Slot pop(Frame& f) {
    if (f.sp == 0) fail("operand stack underflow");
    return f.stack[--f.sp];
}
Slot int_slot(long long v) { Slot s; s.i = v; s.d = 0; return s; }
Slot dbl_slot(double v)    { Slot s; s.i = 0; s.d = v; return s; }

int16_t s2(const uint8_t* c, uint32_t pc) {
    return static_cast<int16_t>((c[pc] << 8) | c[pc + 1]);
}
int32_t s4(const uint8_t* c, uint32_t pc) {
    return (static_cast<int32_t>(c[pc]) << 24) | (static_cast<int32_t>(c[pc + 1]) << 16) |
           (static_cast<int32_t>(c[pc + 2]) << 8) | static_cast<int32_t>(c[pc + 3]);
}

Method* find_method(const char* name, const char* desc) {
    for (size_t i = 0; i < method_count; ++i)
        if (utf8_eq(methods[i].name_off, methods[i].name_len, name) &&
            utf8_eq(methods[i].desc_off, methods[i].desc_len, desc)) return &methods[i];
    return nullptr;
}

int find_field(const char* name) {
    for (size_t i = 0; i < field_count; ++i)
        if (utf8_eq(fields[i].name_off, fields[i].name_len, name)) return static_cast<int>(i);
    return -1;
}

// Count argument slots taken by a method descriptor (longs/doubles take 2).
size_t desc_arg_slots(const char* desc, size_t len) {
    size_t slots = 0;
    for (size_t i = 1; i < len && desc[i] != ')'; ++i) {
        if (desc[i] == 'J' || desc[i] == 'D') slots += 2;
        else if (desc[i] == '[') { ++slots; while (i + 1 < len && desc[i + 1] == '[') ++i; if (i + 1 < len && desc[i + 1] == 'L') while (i + 1 < len && desc[++i] != ';') {} }
        else ++slots;
    }
    return slots;
}

// Native print support: resolve System.out/err println/print. Returns true if
// the call was handled.
bool native_call(const char* cls, const char* name, const char* desc, Frame& f, bool& exited, int& exit_code) {
    if (str_eq_c(cls, "java/lang/System")) {
        if (str_eq_c(name, "exit")) {
            exit_code = static_cast<int>(pop(f).i);
            exited = true;
            return true;
        }
        if ((str_eq_c(name, "currentTimeMillis") || str_eq_c(name, "nanoTime"))) {
            push(f, int_slot(0));   // no wall clock in the kernel (yet)
            return true;
        }
        return false;
    }
    if (str_eq_c(cls, "java/io/PrintStream") &&
        (str_eq_c(name, "println") || str_eq_c(name, "print"))) {
        const bool newline = name[0] == 'p' && name[3] == 'l';
        char line[2048];
        if (str_eq_c(desc, "(Ljava/lang/String;)V")) {
            Slot s = pop(f);
            copy_str(line, s.i ? utf8_at(static_cast<size_t>(s.i)) : "null", sizeof(line));
        } else if (str_eq_c(desc, "(I)V") || str_eq_c(desc, "(J)V")) {
            num_text(pop(f).i, line, sizeof(line));
        } else if (str_eq_c(desc, "(D)V")) {
            double_text(pop(f).d, line, sizeof(line));
        } else if (str_eq_c(desc, "(F)V")) {
            double_text(pop(f).d, line, sizeof(line));
        } else if (str_eq_c(desc, "(C)V")) {
            const long long ch = pop(f).i;
            line[0] = static_cast<char>(ch);
            line[1] = 0;
        } else if (str_eq_c(desc, "(Z)V")) {
            copy_str(line, pop(f).i ? "true" : "false", sizeof(line));
        } else if (str_eq_c(desc, "()V")) {
            line[0] = 0;
        } else {
            pop(f);   // object forms: fall back to a placeholder
            copy_str(line, "<object>", sizeof(line));
        }
        if (newline) { copy_str(line + slen(line), "\n", sizeof(line)); }
        say(line);
        return true;
    }
    if (str_eq_c(cls, "java/lang/String")) {
        // length() and charAt are the common ones in student code.
        if (str_eq_c(name, "length") && str_eq_c(desc, "()I")) {
            Slot s = pop(f);
            push(f, int_slot(s.i ? static_cast<long long>(slen(utf8_at(static_cast<size_t>(s.i)))) : 0));
            return true;
        }
    }
    return false;
}

bool str_eq_c(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == b[i];
}

// Execute one method body. Returns when the method returns; `ret` receives
// the return value (untouched for void).
void run_method(Method& m, Slot* args, size_t nargs, Slot& ret, bool has_ret,
                bool& exited, int& exit_code) {
    if (depth + 1 >= MAX_FRAME_DEPTH) fail("call depth too deep");
    Frame& f = frames[depth + 1];
    depth++;
    f.sp = 0;
    for (size_t i = 0; i < nargs && i < MAX_LOCALS; ++i) f.locals[i] = args[i];
    f.code = image + m.code_off;
    f.code_len = m.code_len;
    f.pc = 0;

    while (!exited) {
        if (f.pc + 1 > f.code_len) fail("pc out of range");
        const uint8_t op = f.code[f.pc++];
        switch (op) {
        case 0x00: break;                                   // nop
        case 0x01: push(f, int_slot(0)); break;             // aconst_null
        case 0x02: case 0x03: case 0x04: case 0x05:         // iconst_m1..iconst_5
        case 0x06: case 0x07: case 0x08:
            push(f, int_slot(static_cast<long long>(op) - 3));
            break;
        case 0x09: case 0x0a: push(f, int_slot(op - 0x09)); break;       // lconst
        case 0x0b: case 0x0c: case 0x0d: push(f, dbl_slot(op - 0x0b)); break;  // f/dconst
        case 0x10: push(f, int_slot(static_cast<int8_t>(f.code[f.pc++]))); break;   // bipush
        case 0x11: {                                        // sipush
            const int16_t v = s2(f.code, f.pc);
            f.pc += 2;
            push(f, int_slot(v));
            break;
        }
        case 0x12: {                                        // ldc (cp index 8-bit)
            const uint8_t idx = f.code[f.pc++];
            const CpEntry& e = cp[idx];
            if (e.tag == 3) push(f, int_slot(e.l));
            else if (e.tag == 4) push(f, dbl_slot(e.d));
            else if (e.tag == 8) push(f, int_slot(cp[e.a].str_off));   // String -> arena ptr
            else fail("unsupported ldc constant");
            break;
        }
        case 0x13: case 0x14: {                             // ldc_w / ldc2_w
            const uint16_t idx = (static_cast<uint16_t>(f.code[f.pc]) << 8) | f.code[f.pc + 1];
            f.pc += 2;
            const CpEntry& e = cp[idx];
            if (e.tag == 3 || e.tag == 5) push(f, int_slot(e.l));
            else if (e.tag == 4 || e.tag == 6) push(f, dbl_slot(e.d));
            else if (e.tag == 8) push(f, int_slot(cp[e.a].str_off));
            else fail("unsupported ldc_w constant");
            break;
        }
        case 0x15: case 0x17: case 0x19:                    // iload/fload/aload
            push(f, f.locals[f.code[f.pc++]]); break;
        case 0x16: case 0x18: case 0x1a:                    // lload/dload (+ xload_n)
            push(f, f.locals[f.code[f.pc++]]); break;
        case 0x1a: case 0x1b: case 0x1c: case 0x1d:         // iload_0..3
            push(f, f.locals[op - 0x1a]); break;
        case 0x1e: case 0x1f:                               // lload_0..3
            push(f, f.locals[op - 0x1e]); break;
        case 0x20: case 0x21:                               // fload_0..3
            push(f, f.locals[op - 0x20]); break;
        case 0x22: case 0x23:                               // dload_0..3
            push(f, f.locals[op - 0x22]); break;
        case 0x24: case 0x25:                               // aload_0..3
            push(f, f.locals[op - 0x24]); break;
        case 0x26: case 0x27: case 0x28: case 0x29:         // (gap padding, unused)
        case 0x2a: case 0x2b: case 0x2c: case 0x2d:
            push(f, f.locals[op - 0x26]); break;
        case 0x2e: {                                        // iaload
            const long long ix = pop(f).i;
            Slot arr = pop(f);
            if (!arr.i) fail("null array");
            const size_t base = static_cast<size_t>(arr.i);
            const long long len = *reinterpret_cast<long long*>(arena + base);
            if (ix < 0 || ix >= len) fail("array index out of range");
            push(f, int_slot(*reinterpret_cast<long long*>(arena + base + 8 + 8 * ix)));
            break;
        }
        case 0x32: {                                        // aaload (string arrays)
            const long long ix = pop(f).i;
            Slot arr = pop(f);
            if (!arr.i) fail("null array");
            const size_t base = static_cast<size_t>(arr.i);
            const long long len = *reinterpret_cast<long long*>(arena + base);
            if (ix < 0 || ix >= len) fail("array index out of range");
            push(f, int_slot(*reinterpret_cast<long long*>(arena + base + 8 + 8 * ix)));
            break;
        }
        case 0x3b: case 0x3d: case 0x4b: case 0x4e: case 0x4f: case 0x51:
        case 0x52: case 0x53: case 0x54:                    // istore family
            f.locals[f.code[f.pc++]] = pop(f); break;
        case 0x36: case 0x38: case 0x3a: case 0x47: case 0x49: case 0x4a:
        case 0x48:                                          // istore/lstore/...
            f.locals[f.code[f.pc++]] = pop(f); break;
        case 0x37: case 0x39: case 0x3c: case 0x3e: case 0x3f: case 0x40:
        case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46:
            f.locals[op - 0x37 >= 3 ? op - 0x37 : op - 0x37] = pop(f); break;   // xstore_n
        case 0x57: pop(f); break;                           // pop
        case 0x58: pop(f); pop(f); break;                   // pop2
        case 0x59: push(f, peek(f)); break;                 // dup
        case 0x5a: {                                        // dup_x1
            Slot v1 = pop(f), v2 = pop(f);
            push(f, v1); push(f, v2); push(f, v1);
            break;
        }
        case 0x5c: {                                        // dup2
            Slot v1 = peek(f, 1), v2 = peek(f);
            push(f, v1); push(f, v2);
            break;
        }
        case 0x60: case 0x64: {                             // iadd/ladd
            const long long b = pop(f).i, a = pop(f).i;
            push(f, int_slot(a + b));
            break;
        }
        case 0x62: case 0x66: {                             // fadd/dadd
            const double b = pop(f).d, a = pop(f).d;
            push(f, dbl_slot(a + b));
            break;
        }
        case 0x61: case 0x65: {                             // isub/lsub
            const long long b = pop(f).i, a = pop(f).i;
            push(f, int_slot(a - b));
            break;
        }
        case 0x63: case 0x67: {                             // fsub/dsub
            const double b = pop(f).d, a = pop(f).d;
            push(f, dbl_slot(a - b));
            break;
        }
        case 0x68: case 0x6b: {                             // imul/lmul
            const long long b = pop(f).i, a = pop(f).i;
            push(f, int_slot(a * b));
            break;
        }
        case 0x69: case 0x6e: {                             // fmul/dmul
            const double b = pop(f).d, a = pop(f).d;
            push(f, dbl_slot(a * b));
            break;
        }
        case 0x6c: case 0x6f: {                             // idiv/ldiv
            const long long b = pop(f).i, a = pop(f).i;
            if (b == 0) fail("division by zero");
            push(f, int_slot(a / b));
            break;
        }
        case 0x6d: case 0x70: {                             // fdiv/ddiv
            const double b = pop(f).d, a = pop(f).d;
            push(f, dbl_slot(b == 0 ? 0 : a / b));
            break;
        }
        case 0x71: case 0x74: {                             // irem/lrem
            const long long b = pop(f).i, a = pop(f).i;
            if (b == 0) fail("division by zero");
            push(f, int_slot(a % b));
            break;
        }
        case 0x72: case 0x73: case 0x75: case 0x76:         // frem/drem: fmod
        case 0x77: case 0x78: {
            const double b = pop(f).d, a = pop(f).d;
            push(f, dbl_slot(b == 0 ? 0 : a - b * static_cast<long long>(a / b)));
            break;
        }
        case 0x79: case 0x7a: case 0x7d: case 0x7e: {       // ineg/lneg
            push(f, int_slot(-pop(f).i));
            break;
        }
        case 0x7b: case 0x7c: {                             // (unused slots kept for clarity)
            push(f, dbl_slot(-pop(f).d));
            break;
        }
        case 0x7f: case 0x81: {                             // iand/land
            const long long b = pop(f).i, a = pop(f).i;
            push(f, int_slot(a & b));
            break;
        }
        case 0x80: case 0x83: {                             // ior/lor
            const long long b = pop(f).i, a = pop(f).i;
            push(f, int_slot(a | b));
            break;
        }
        case 0x84: {                                        // iinc
            const uint8_t idx = f.code[f.pc++];
            const int8_t c = static_cast<int8_t>(f.code[f.pc++]);
            f.locals[idx].i += c;
            break;
        }
        case 0x85: {                                        // i2l: nothing (both in .i)
            break;
        }
        case 0x86: push(f, int_slot(static_cast<long long>(pop(f).d))); break;   // f2l/d2l
        case 0x87: push(f, dbl_slot(static_cast<double>(pop(f).i))); break;      // l2d/i2d
        case 0x88: push(f, int_slot(static_cast<int>(pop(f).i))); break;         // l2i
        case 0x8b: case 0x8c: case 0x8d: case 0x8e: case 0x8f: case 0x90:
        case 0x91: case 0x92:                               // i2b/i2c/i2s etc.
            pop(f); push(f, int_slot(0));
            fail("unsupported narrowing conversion");
            break;
        case 0x94: case 0x95: {                             // lcmp/dcmpg/dcmpl
            const long long b = pop(f).i, a = pop(f).i;
            push(f, int_slot(a < b ? -1 : a > b ? 1 : 0));
            break;
        }
        case 0x96: case 0x97: {                             // fcmpl/fcmpg
            const double b = pop(f).d, a = pop(f).d;
            push(f, int_slot(a < b ? -1 : a > b ? 1 : 0));
            break;
        }
        case 0x98: case 0x99: case 0x9a: {                  // ifeq/ifne/iflt
            const int16_t off = s2(f.code, f.pc);
            f.pc += 2;
            const long long v = pop(f).i;
            const bool take = op == 0x99 ? v == 0 : op == 0x9a ? v != 0 : v < 0;
            if (take) f.pc = static_cast<uint32_t>(f.pc - 3 + off);
            break;
        }
        case 0x9b: case 0x9c: case 0x9d: case 0x9e: {       // ifge/ifgt/ifle
            const int16_t off = s2(f.code, f.pc);
            f.pc += 2;
            const long long v = pop(f).i;
            const bool take = op == 0x9b ? v >= 0 : op == 0x9c ? v > 0 : v <= 0;
            if (take) f.pc = static_cast<uint32_t>(f.pc - 3 + off);
            break;
        }
        case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: {
            const int16_t off = s2(f.code, f.pc);           // if_icmp*
            f.pc += 2;
            const long long b = pop(f).i, a = pop(f).i;
            bool take;
            switch (op) {
            case 0x9f: take = a == b; break;
            case 0xa0: take = a != b; break;
            case 0xa1: take = a < b; break;
            case 0xa2: take = a <= b; break;
            case 0xa3: take = a > b; break;
            default:   take = a >= b; break;
            }
            if (take) f.pc = static_cast<uint32_t>(f.pc - 3 + off);
            break;
        }
        case 0xa5: case 0xa6: {                             // if_acmpeq/ne (refs)
            const int16_t off = s2(f.code, f.pc);
            f.pc += 2;
            const long long b = pop(f).i, a = pop(f).i;
            const bool take = op == 0xa5 ? a == b : a != b;
            if (take) f.pc = static_cast<uint32_t>(f.pc - 3 + off);
            break;
        }
        case 0xa7: {                                        // goto
            const int16_t off = s2(f.code, f.pc);
            f.pc = static_cast<uint32_t>(f.pc - 3 + off);
            break;
        }
        case 0xac: case 0xad: case 0xae: case 0xaf: case 0xb0: case 0xbf: {
            // iret..return: nothing further runs in this frame
            Slot v;
            if (has_ret && op != 0xb1 && op != 0xbf) v = pop(f);
            depth--;
            ret = has_ret ? v : ret;
            return;
        }
        case 0xb1: depth--; return;                         // return (void)
        case 0xb2: {                                        // getstatic
            const uint16_t idx = (static_cast<uint16_t>(f.code[f.pc]) << 8) | f.code[f.pc + 1];
            f.pc += 2;
            const CpEntry& ref = cp[idx];
            const uint16_t nt = cp[ref.a].b;   // NameAndType
            uint16_t nl;
            const char* fname = cp_utf8(cp[nt].a, nl);
            const int fi = find_field(fname);
            if (fi >= 0) push(f, int_slot(field_values[fi]));
            else if (utf8_eq(fields[0].name_off, 0, "out") || true) push(f, int_slot(0));   // out/err handle
            break;
        }
        case 0xb3: {                                        // putstatic
            const uint16_t idx = (static_cast<uint16_t>(f.code[f.pc]) << 8) | f.code[f.pc + 1];
            f.pc += 2;
            const CpEntry& ref = cp[idx];
            const uint16_t nt = cp[ref.a].b;
            uint16_t nl;
            const char* fname = cp_utf8(cp[nt].a, nl);
            const Slot v = pop(f);
            const int fi = find_field(fname);
            if (fi >= 0) field_values[fi] = v.i;
            break;
        }
        case 0xb4: {                                        // getfield
            const uint16_t idx = (static_cast<uint16_t>(f.code[f.pc]) << 8) | f.code[f.pc + 1];
            f.pc += 2;
            const CpEntry& ref = cp[idx];
            const uint16_t nt = cp[ref.a].b;
            uint16_t nl;
            const char* fname = cp_utf8(cp[nt].a, nl);
            const Slot obj = pop(f);
            if (!obj.i) fail("null object");
            Object* o = reinterpret_cast<Object*>(arena + static_cast<size_t>(obj.i));
            for (uint16_t q = 0; q < o->count; ++q) {
                uint16_t fl;
                if (utf8_eq(fields[o->field_ids[q]].name_off, fields[o->field_ids[q]].name_len, fname)) {
                    push(f, o->values[q]);
                    goto done_b4;
                }
            }
            push(f, int_slot(0));
        done_b4:
            break;
        }
        case 0xb5: {                                        // putfield
            const uint16_t idx = (static_cast<uint16_t>(f.code[f.pc]) << 8) | f.code[f.pc + 1];
            f.pc += 2;
            const CpEntry& ref = cp[idx];
            const uint16_t nt = cp[ref.a].b;
            uint16_t nl;
            const char* fname = cp_utf8(cp[nt].a, nl);
            const Slot v = pop(f);
            const Slot obj = pop(f);
            if (!obj.i) fail("null object");
            Object* o = reinterpret_cast<Object*>(arena + static_cast<size_t>(obj.i));
            for (uint16_t q = 0; q < o->count; ++q)
                if (utf8_eq(fields[o->field_ids[q]].name_off, fields[o->field_ids[q]].name_len, fname)) {
                    o->values[q] = v;
                    break;
                }
            break;
        }
        case 0xb6: case 0xb7: case 0xb8: case 0xb9: {       // invokevirtual/special/static
            const uint16_t idx = (static_cast<uint16_t>(f.code[f.pc]) << 8) | f.code[f.pc + 1];
            f.pc += 2;
            const CpEntry& ref = cp[idx];
            const uint16_t cls_idx = cp[ref.a].a;
            uint16_t cl;
            const char* cls = cp_utf8(cp[cls_idx].a, cl);
            const uint16_t nt = cp[ref.a].b;
            uint16_t nl2, dl;
            const char* mname = cp_utf8(cp[nt].a, nl2);
            const char* mdesc = cp_utf8(cp[nt].b, dl);

            const size_t slots = desc_arg_slots(mdesc, dl);
            Slot args[16];
            size_t nargs = 0;
            if (slots < 16) {
                for (size_t q = 0; q < slots + 1; ++q) {   // +1 for the receiver
                    if (f.sp == 0) break;
                    args[q] = f.stack[f.sp - 1];
                    f.sp--;
                }
                nargs = slots;
            }
            // args were popped in reverse; flip
            for (size_t q = 0; q < nargs / 2; ++q) { const Slot t = args[q]; args[q] = args[nargs - 1 - q]; args[nargs - 1 - q] = t; }

            Slot ret2;
            bool handled = native_call(cls, mname, mdesc, f, exited, exit_code);
            if (handled) {
                // native calls that consume args handled their own popping
                if (!exited && str_eq_c(cls, "java/io/PrintStream")) { /* nothing */ }
                continue;
            }
            Method* target = find_method(mname, mdesc);
            if (!target) fail("method not found in class");
            // For instance methods the receiver occupies locals[0]; shift args by one slot.
            Slot margs[16];
            size_t mi = 0;
            if (op != 0xb8 && nargs < 16) { margs[0] = int_slot(0); mi = 1; }   // receiver slot
            for (size_t q = 0; q < nargs && mi < 16; ++q) margs[mi++] = args[q];
            run_method(*target, margs, mi, ret2, mdesc[dl + 1] != 'V' && mdesc[0] == '(' ? true : has_ret_bool(mdesc, dl), exited, exit_code);
            if (exited) return;
            if (has_ret_bool(mdesc, dl)) push(f, ret2);
            break;
        }
        case 0xbb: {                                        // new
            f.pc += 2;   // cp index (class)
            push(f, int_slot(static_cast<long long>(object_alloc())));
            break;
        }
        case 0xbc: {                                        // newarray
            f.pc++;      // atype
            const long long n = pop(f).i;
            const size_t off = arena_alloc(8 + 8 * static_cast<size_t>(n < 0 ? 0 : n));
            if (off == static_cast<size_t>(-1)) fail("out of array memory");
            *reinterpret_cast<long long*>(arena + off) = n;
            for (long long q = 0; q < n; ++q) *reinterpret_cast<long long*>(arena + off + 8 + 8 * q) = 0;
            push(f, int_slot(static_cast<long long>(off)));
            break;
        }
        case 0xbd: {                                        // anewarray
            f.pc += 2;
            const long long n = pop(f).i;
            const size_t off = arena_alloc(8 + 8 * static_cast<size_t>(n < 0 ? 0 : n));
            if (off == static_cast<size_t>(-1)) fail("out of array memory");
            *reinterpret_cast<long long*>(arena + off) = n;
            for (long long q = 0; q < n; ++q) *reinterpret_cast<long long*>(arena + off + 8 + 8 * q) = 0;
            push(f, int_slot(static_cast<long long>(off)));
            break;
        }
        case 0xbe: pop(f); push(f, int_slot(   // arraylength
            *reinterpret_cast<long long*>(arena + static_cast<size_t>(peek(f).i)))
        ); pop(f); pop(f); push(f, int_slot(*reinterpret_cast<long long*>(arena + static_cast<size_t>(peek2_save)))); break;
        case 0xbf: fail("athrow is not supported"); break;
        case 0xc0: case 0xc1: f.pc += 2; break;             // checkcast/instanceof (assume ok)
        case 0xc6: case 0xc7: {                             // ifnull/ifnonnull
            const int16_t off = s2(f.code, f.pc);
            f.pc += 2;
            const long long v = pop(f).i;
            const bool take = op == 0xc6 ? v == 0 : v != 0;
            if (take) f.pc = static_cast<uint32_t>(f.pc - 3 + off);
            break;
        }
        default:
            fail("unsupported bytecode");
        }
    }
}

bool has_ret_bool(const char* desc, size_t len) {
    for (size_t i = 0; i < len; ++i) if (desc[i] == ')') return desc[i + 1] != 'V';
    return false;
}

int java_main(int argc, const char* const* argv, PrintFn out_fn) {
    say = out_fn;
    if (argc < 2) { say("usage: java <App.class> [args]\n"); return 2; }

    size_t size = 0;
    if (!FS::file_size(argv[1], size)) { say("java: no such file\n"); return 2; }
    if (size > 256 * 1024) { say("java: class file too large\n"); return 2; }
    image = static_cast<uint8_t*>(Memory::allocate(size, 1));
    if (!image) { say("java: out of memory\n"); return 2; }
    size_t got = 0;
    if (!FS::read_file(argv[1], image, size, got)) {
        Memory::deallocate(image);
        say("java: read failed\n");
        return 2;
    }
    image_len = got;

    arena = static_cast<uint8_t*>(Memory::allocate(ARENA_BYTES, 1));
    if (!arena) { Memory::deallocate(image); say("java: out of memory\n"); return 2; }
    arena_at = 0;
    cp_count = 0;
    method_count = 0;
    field_count = 0;
    depth = 0;

    int code = 0;
    try {
        load_class();
        Method* main_m = find_method("main", "([Ljava/lang/String;)V");
        if (!main_m) { say("java: main method not found\n"); Memory::deallocate(image); Memory::deallocate(arena); return 1; }
        // Build the String[] argument for main.
        const int nargs = argc - 2;
        const size_t arr_off = arena_alloc(8 + 8 * static_cast<size_t>(nargs < 0 ? 0 : nargs));
        if (arr_off == static_cast<size_t>(-1)) fail("out of array memory");
        *reinterpret_cast<long long*>(arena + arr_off) = nargs;
        for (int i = 0; i < nargs; ++i) {
            const size_t s_off = arena_alloc(slen(argv[i + 2]) + 1);
            copy_str(reinterpret_cast<char*>(arena + s_off), argv[i + 2], slen(argv[i + 2]) + 1);
            *reinterpret_cast<long long*>(arena + arr_off + 8 + 8 * i) = static_cast<long long>(s_off);
        }
        Slot margs[2];
        margs[0] = int_slot(0);   // receiver (static: unused)
        margs[1] = int_slot(static_cast<long long>(arr_off));
        Slot ret;
        bool exited = false;
        run_method(*main_m, margs, 2, ret, false, exited, code);
        if (!exited) code = 0;
    } catch (const JavaError& e) {
        say("java: ");
        say(e.msg);
        say("\n");
        code = 1;
    }
    Memory::deallocate(arena);
    arena = nullptr;
    Memory::deallocate(image);
    image = nullptr;
    return code;
}

} // namespace
} // namespace KTools
