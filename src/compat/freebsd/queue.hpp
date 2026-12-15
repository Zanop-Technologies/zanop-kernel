// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_QUEUE_HPP
#define COMPAT_FREEBSD_QUEUE_HPP

// <sys/queue.h>: the TAILQ doubly-linked tail queue (the only list type the
// Intel drivers walk). Same field names and macro spellings as FreeBSD so
// driver code compiles unchanged.

#ifndef TAILQ_HEAD
#define TAILQ_HEAD(name, type) \
    struct name { struct type* tqh_first; struct type** tqh_last; }
#define TAILQ_ENTRY(type) \
    struct { struct type* tqe_next; struct type** tqe_prev; }
#define TAILQ_INIT(head) do { \
    (head)->tqh_first = nullptr; (head)->tqh_last = &(head)->tqh_first; } while (0)
#define TAILQ_EMPTY(head)   ((head)->tqh_first == nullptr)
#define TAILQ_FIRST(head)   ((head)->tqh_first)
#define TAILQ_NEXT(elm, field) ((elm)->field.tqe_next)
#define TAILQ_FOREACH(var, head, field) \
    for ((var) = TAILQ_FIRST(head); (var) != nullptr; (var) = TAILQ_NEXT(var, field))
#define TAILQ_INSERT_TAIL(head, elm, field) do { \
    (elm)->field.tqe_next = nullptr; \
    (elm)->field.tqe_prev = (head)->tqh_last; \
    *(head)->tqh_last = (elm); \
    (head)->tqh_last = &(elm)->field.tqe_next; } while (0)
#define TAILQ_REMOVE(head, elm, field) do { \
    if ((elm)->field.tqe_next != nullptr) \
        (elm)->field.tqe_next->field.tqe_prev = (elm)->field.tqe_prev; \
    else (head)->tqh_last = (elm)->field.tqe_prev; \
    *(elm)->field.tqe_prev = (elm)->field.tqe_next; } while (0)
#endif

#endif // COMPAT_FREEBSD_QUEUE_HPP
