// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_TASKQUEUE_HPP
#define COMPAT_FREEBSD_TASKQUEUE_HPP

// <sys/taskqueue.h> for FreeBSD network drivers.
//
// FreeBSD drivers defer receive/transmit/link work to a taskqueue thread. The
// Zanop kernel has no such threads: tasks queue up here and the network poll
// loop (time_heartbeat -> taskqueue_run_all) runs them, in order, outside the
// interrupt handler. As in FreeBSD, enqueueing a task that is already pending
// does not queue it twice; the handler receives the number of enqueues it
// stands for.

#include "types.hpp"

#define PI_NET 0

struct task {
    struct task* ta_next;
    unsigned short ta_pending;           // enqueues since the last run
    unsigned short ta_priority;
    void (*ta_func)(void* context, int pending);
    void* ta_context;
};

struct taskqueue {
    const char*       tq_name;
    struct task*      tq_head;
    struct task*      tq_tail;
    struct taskqueue* tq_next;           // registry of all queues
    void            (*tq_enqueue)(void*);
    void*             tq_context;
    int               tq_running;
};

typedef void (*task_fn_t)(void*, int);

// TASK_INIT(task, priority, func, context)
#define TASK_INIT(t, pri, func, ctx) \
    do { (t)->ta_next = nullptr; (t)->ta_pending = 0; \
         (t)->ta_priority = static_cast<unsigned short>(pri); \
         (t)->ta_func = (func); (t)->ta_context = (ctx); } while (0)

namespace freebsd {

typedef void (*taskqueue_enqueue_fn)(void* context);

struct taskqueue* taskqueue_create(const char* name, int mflags,
                                   taskqueue_enqueue_fn enqueue, void* context);
struct taskqueue* taskqueue_create_fast(const char* name, int mflags,
                                        taskqueue_enqueue_fn enqueue, void* context);
void taskqueue_free(struct taskqueue* tq);
void taskqueue_thread_enqueue(void* context);       // no thread: no-op
int  taskqueue_start_threads(struct taskqueue** tqp, int count, int pri, const char* fmt, ...);

int  taskqueue_enqueue(struct taskqueue* tq, struct task* t);
int  taskqueue_enqueue_fast(struct taskqueue* tq, struct task* t);
void taskqueue_drain(struct taskqueue* tq, struct task* t);
int  taskqueue_cancel(struct taskqueue* tq, struct task* t, unsigned short* pendp);
void taskqueue_run(struct taskqueue* tq);

// Run every queued task of every queue; called from the network poll loop.
void taskqueue_run_all(void);

extern struct taskqueue* taskqueue_fast;            // the shared fast queue

} // namespace freebsd

using freebsd::taskqueue_create;
using freebsd::taskqueue_create_fast;
using freebsd::taskqueue_free;
using freebsd::taskqueue_thread_enqueue;
using freebsd::taskqueue_start_threads;
using freebsd::taskqueue_enqueue;
using freebsd::taskqueue_enqueue_fast;
using freebsd::taskqueue_drain;
using freebsd::taskqueue_cancel;
using freebsd::taskqueue_run;
using freebsd::taskqueue_run_all;
using freebsd::taskqueue_fast;

#endif
