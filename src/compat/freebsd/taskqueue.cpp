// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#include "taskqueue.hpp"
#include "malloc.hpp"

namespace freebsd {

namespace {
struct taskqueue* g_queues = nullptr;
struct taskqueue g_fast_queue = { "fast", nullptr, nullptr, nullptr, nullptr, nullptr, 0 };
bool g_fast_registered = false;

void register_queue(struct taskqueue* tq) {
    tq->tq_next = g_queues;
    g_queues = tq;
}

void ensure_fast() {
    if (!g_fast_registered) { g_fast_registered = true; register_queue(&g_fast_queue); }
}
} // anonymous namespace

struct taskqueue* taskqueue_fast = &g_fast_queue;

struct taskqueue* taskqueue_create(const char* name, int, taskqueue_enqueue_fn enqueue, void* context) {
    auto* tq = static_cast<struct taskqueue*>(malloc(sizeof(struct taskqueue), nullptr, M_NOWAIT));
    if (tq == nullptr) return nullptr;
    __builtin_memset(tq, 0, sizeof(*tq));
    tq->tq_name = name;
    tq->tq_enqueue = enqueue;
    tq->tq_context = context;
    register_queue(tq);
    return tq;
}

struct taskqueue* taskqueue_create_fast(const char* name, int mflags,
                                        taskqueue_enqueue_fn enqueue, void* context) {
    return taskqueue_create(name, mflags, enqueue, context);
}

void taskqueue_free(struct taskqueue* tq) {
    if (tq == nullptr || tq == &g_fast_queue) return;
    for (struct taskqueue** link = &g_queues; *link != nullptr; link = &(*link)->tq_next) {
        if (*link == tq) { *link = tq->tq_next; break; }
    }
    for (struct task* t = tq->tq_head; t != nullptr; ) {   // drop what never ran
        struct task* next = t->ta_next;
        t->ta_next = nullptr;
        t->ta_pending = 0;
        t = next;
    }
    free(tq, nullptr);
}

void taskqueue_thread_enqueue(void*) {}

int taskqueue_start_threads(struct taskqueue**, int, int, const char*, ...) { return 0; }

int taskqueue_enqueue(struct taskqueue* tq, struct task* t) {
    if (tq == nullptr || t == nullptr) return 22;   // EINVAL
    if (tq == &g_fast_queue) ensure_fast();
    if (t->ta_pending != 0) {                       // already queued: coalesce
        if (t->ta_pending < 0xffff) ++t->ta_pending;
        return 0;
    }
    t->ta_pending = 1;
    t->ta_next = nullptr;
    if (tq->tq_tail != nullptr) tq->tq_tail->ta_next = t; else tq->tq_head = t;
    tq->tq_tail = t;
    if (tq->tq_enqueue != nullptr) tq->tq_enqueue(tq->tq_context);
    return 0;
}

int taskqueue_enqueue_fast(struct taskqueue* tq, struct task* t) { return taskqueue_enqueue(tq, t); }

int taskqueue_cancel(struct taskqueue* tq, struct task* t, unsigned short* pendp) {
    if (tq == nullptr || t == nullptr) return 22;
    if (pendp != nullptr) *pendp = t->ta_pending;
    if (t->ta_pending == 0) return 0;
    struct task* prev = nullptr;
    for (struct task* c = tq->tq_head; c != nullptr; prev = c, c = c->ta_next) {
        if (c != t) continue;
        if (prev != nullptr) prev->ta_next = c->ta_next; else tq->tq_head = c->ta_next;
        if (tq->tq_tail == c) tq->tq_tail = prev;
        break;
    }
    t->ta_next = nullptr;
    t->ta_pending = 0;
    return 0;
}

// FreeBSD sleeps until a running task finishes; with no threads the only way
// to "drain" a queued task is to run it now.
void taskqueue_drain(struct taskqueue* tq, struct task* t) {
    if (tq == nullptr || t == nullptr || t->ta_pending == 0) return;
    unsigned short pending = 0;
    taskqueue_cancel(tq, t, &pending);
    if (t->ta_func != nullptr) t->ta_func(t->ta_context, pending);
}

void taskqueue_run(struct taskqueue* tq) {
    if (tq == nullptr || tq->tq_running) return;
    tq->tq_running = 1;
    while (tq->tq_head != nullptr) {
        struct task* t = tq->tq_head;
        tq->tq_head = t->ta_next;
        if (tq->tq_head == nullptr) tq->tq_tail = nullptr;
        t->ta_next = nullptr;
        const int pending = t->ta_pending;
        t->ta_pending = 0;                         // a task may re-enqueue itself
        if (t->ta_func != nullptr) t->ta_func(t->ta_context, pending);
    }
    tq->tq_running = 0;
}

void taskqueue_run_all(void) {
    for (struct taskqueue* tq = g_queues; tq != nullptr; tq = tq->tq_next) taskqueue_run(tq);
}

} // namespace freebsd
