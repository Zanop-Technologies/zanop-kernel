// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_TASKQUEUE_HPP
#define COMPAT_FREEBSD_TASKQUEUE_HPP

// <sys/taskqueue.h> for FreeBSD network drivers.
//
// The FreeBSD e1000/igb drivers do not call if_input() from the interrupt
// handler: they enqueue a task (em_rxeof_task / igb_rxeof_task) and the
// taskqueue thread drains descriptors from bottom half context. NAPI-style
// polling in Zanop is a cooperative loop, so the "task" is just a function
// pointer that the network poll loop runs once per tick after the hardware
// interrupt has raised it. This keeps the driver's interrupt/thread split
// and gives it a real bottom half.

#include "types.hpp"

namespace freebsd {

struct task {
    void  (*ta_func)(void*);   // function to run
    void*   ta_arg;            // its argument
    bool    ta_pending;        // queued and not yet run
};

struct taskqueue {
    struct task* tasks[32];
    int          count;
};

struct taskqueue* taskqueue_create(const char* name, int mflags,
                                   void* (*enqueue)(void*), void* ctx);
void taskqueue_free(struct taskqueue* tq);
void taskqueue_thread_enqueue(void* ctx);

void taskqueue_enqueue(struct taskqueue* tq, struct task* t);
void taskqueue_drain(struct taskqueue* tq, struct task* t);

#define TASK_INIT(t, pri, func, arg) \
    do { (t)->ta_func = (func); (t)->ta_arg = (arg); (t)->ta_pending = false; } while (0)

// Run every queued task; called from the network poll loop.
void taskqueue_run_all(void);

} // namespace freebsd

using freebsd::task;
using freebsd::taskqueue;
using freebsd::taskqueue_create;
using freebsd::taskqueue_free;
using freebsd::taskqueue_enqueue;
using freebsd::taskqueue_drain;
using freebsd::taskqueue_run_all;

// TASK_INIT is a function-like macro (call it with parentheses); the
// priority argument is unused.
#define PI_NET 0

#endif
