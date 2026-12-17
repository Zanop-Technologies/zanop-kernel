// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_TIME_HPP
#define COMPAT_FREEBSD_TIME_HPP

// <sys/time.h> / <sys/kernel.h> time pieces used by network drivers.
//
// The drivers mostly need monotonic milliseconds (watchdogs, link timers)
// and the event/callout registration that runs attach() code after boot.
// Zanop has no scheduler clock in the driver layer, so get_cyclecount() is a
// counter bumped from the receive poll path, and callouts are driven from the
// same place in interrupt context.

#include "types.hpp"

namespace freebsd {

struct timecounter;
typedef uint64_t sbintime_t;

struct bintime {
    time_t    sec;
    uint64_t  frac;
};

struct timespec {
    time_t tv_sec;
    long   tv_nsec;
};

// timeval in <sys/time.h> shape; NIC drivers compare it to 0.
struct timeval {
    time_t tv_sec;
    long   tv_usec;
};

constexpr uint64_t SBT_1S = 1ull << 32;   // sbintime_t ticks per second
constexpr uint64_t SBT_1MS = SBT_1S / 1000;
constexpr uint64_t SBT_1US = SBT_1S / 1000000;

// Wall-clock time (seconds since boot + a fixed epoch offset). Only used for
// diagnostics; drivers never depend on its absolute value.
void getmicrouptime(struct timeval* tv);

// Time-domain / TSC helpers; cycle count is a monotonically increasing
// counter advanced by the network poll loop.
uint64_t get_cyclecount(void);
void pause(const char* what, int timo);

struct callout {
    void (*c_func)(void*);   // handler
    void*  c_arg;            // handler argument
    int    c_ms;             // period in milliseconds
    uint64_t c_next;         // heartbeat at which it fires next
    bool   c_armed;
};

// The driver-facing callout API: callout_init_mtx is a clock-lock init that
// we ignore, callout_reset arms the periodic timer, callout_stop disarms it.
void callout_init_mtx(struct callout* c, void* mtx, int flags);
void callout_reset_sbt(struct callout* c, sbintime_t sbt, sbintime_t prec,
                       void (*fn)(void*), void* arg, int flags);
void callout_reset(struct callout* c, int ticks, void (*fn)(void*), void* arg);
void callout_stop(struct callout* c);
// callout_schedule(): re-arm with the function and argument of the last reset.
inline void callout_schedule(struct callout* c, int ticks) { callout_reset(c, ticks, c->c_func, c->c_arg); }
int  callout_pending(struct callout* c);
void callout_drain(struct callout* c);

// Called from the network poll loop to advance timers and fire due callouts.
void time_heartbeat(void);
uint64_t time_uptime_ms(void);

// One driver-side tick: advances the callout clock, polls compat-driver
// interrupt handlers and runs any pending taskqueue work. Net::periodic()
// calls this once per stack tick.
void tick(void);

} // namespace freebsd

using freebsd::getmicrouptime;
using freebsd::get_cyclecount;
using freebsd::pause;
using freebsd::callout;
using freebsd::callout_init_mtx;
using freebsd::callout_reset_sbt;
using freebsd::callout_reset;
using freebsd::callout_stop;
using freebsd::callout_schedule;
using freebsd::callout_pending;
using freebsd::callout_drain;
using freebsd::time_heartbeat;
using freebsd::time_uptime_ms;
using freebsd::tick;

#define C_PREL(x)  (x)
#define CALLOUT_MPSAFE 0x0001
#define CALLOUT_PENDING 0x0002

// hz is the kernel tick rate; callout_reset takes ticks.
constexpr int hz = 1000;
// <sys/kernel.h> `ticks`: hz-rate counter advanced by freebsd::tick().
extern volatile int ticks;

#endif
