// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef KTOOLS_KGUARD_HPP
#define KTOOLS_KGUARD_HPP

// Non-local exit for the in-kernel language runtimes (kpy, kjava).
//
// The kernel is built with -fno-exceptions and carries no unwinder, so the
// interpreters cannot use C++ throw/catch to abandon a deeply nested
// evaluation. They use this instead: guard_run() marks a point on the stack
// and guard_escape() returns to the innermost mark. In the kernel it is built
// on the compiler's __builtin_setjmp/__builtin_longjmp, which are plain code
// generation and need no runtime library. Hosted builds (the unit tests) use
// the C library's setjmp/longjmp, because not every host target has the
// builtins.
//
// No destructors run for the frames an escape abandons, so code between a
// guard_run() and a guard_escape() must not rely on any.

#if __STDC_HOSTED__
#include <csetjmp>
#define KTOOLS_GUARD_MARK(state) setjmp(state)
#define KTOOLS_GUARD_JUMP(state) std::longjmp(state, 1)
#else
#define KTOOLS_GUARD_MARK(state) __builtin_setjmp(state)
#define KTOOLS_GUARD_JUMP(state) __builtin_longjmp(state, 1)
#endif

namespace KTools {

struct Guard {
#if __STDC_HOSTED__
    std::jmp_buf state;
#else
    void* state[5];   // the layout __builtin_setjmp requires
#endif
    Guard* outer;
};

// The innermost active guard, shared by every runtime that includes this.
inline Guard*& guard_top_slot() {
    static Guard* top = nullptr;
    return top;
}

// Calls fn(ctx). Returns true when it returned normally and false when it
// was abandoned by guard_escape().
__attribute__((noinline)) inline bool guard_run(void (*fn)(void*), void* ctx) {
    Guard*& top = guard_top_slot();
    Guard g;
    g.outer = top;
    top = &g;
    if (KTOOLS_GUARD_MARK(g.state) == 0) {
        fn(ctx);
        guard_top_slot() = guard_top_slot()->outer;
        return true;
    }
    guard_top_slot() = guard_top_slot()->outer;   // an escape lands here with the slot == &g
    return false;
}

// Abandons everything down to the innermost guard_run(), which then returns
// false. Must only be called while a guard_run() is active. Kept out of line:
// __builtin_longjmp may not share a function with the matching __builtin_setjmp.
[[noreturn]] __attribute__((noinline)) inline void guard_escape() {
    KTOOLS_GUARD_JUMP(guard_top_slot()->state);
}

} // namespace KTools

#endif
