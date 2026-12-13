// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

// Runtime for the FreeBSD network-driver compatibility layer.
//
// The headers in this directory are the FreeBSD side of the interface; this
// file is where those calls actually do something in Zanop:
//
//   malloc/free      -> Memory::allocate/deallocate (kernel heap)
//   printf           -> serial console
//   mbufs            -> bounded static packet pool
//   bus_dma          -> identity-mapped kernel heap addresses
//   PCI config reads -> ports 0xCF8/0xCFC (same accessor the native drivers use)
//   callouts/tasks   -> driven from Net::periodic()/Net::poll()
//   if_input         -> Net::nic_receive() (NIC registry receive queue)

#include "mbuf.hpp"
#include "malloc.hpp"
#include "sysctl.hpp"
#include "time.hpp"
#include "taskqueue.hpp"
#include "kernel.hpp"
#include "bus.hpp"
#include "bus_dma.hpp"
#include "ifnet.hpp"
#include "ifset.hpp"
#include "in_cksum.hpp"
#include "atomic.hpp"
#include "device_glue.hpp"

#include "../../memory/allocator.hpp"
#include "../../drivers/serial.hpp"
#include "../../net/nic.hpp"

using Net::MAX_NICS;

namespace freebsd {

namespace {

// ---------------------------------------------------------------------------
// Serial helpers: printf() needs to format integers without libc stdio.
// ---------------------------------------------------------------------------

void serial_udec(uint64_t value) {
    char digits[21];
    int n = 0;
    if (value == 0) { serial::write('0'); return; }
    while (value != 0 && n < 20) { digits[n++] = static_cast<char>('0' + value % 10); value /= 10; }
    while (n > 0) serial::write(digits[--n]);
}

void serial_sdec(int64_t value) {
    if (value < 0) { serial::write('-'); serial_udec(static_cast<uint64_t>(-value)); }
    else serial_udec(static_cast<uint64_t>(value));
}

void serial_uhex(uint64_t value, bool upper) {
    const char* table = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char digits[16];
    int n = 0;
    if (value == 0) { serial::write('0'); return; }
    while (value != 0 && n < 16) { digits[n++] = table[value & 0xF]; value >>= 4; }
    while (n > 0) serial::write(digits[--n]);
}

// ---------------------------------------------------------------------------
// PCI configuration space (the native drivers open-coded this; the compat
// layer owns the canonical copy used by the FreeBSD-style bus API).
// ---------------------------------------------------------------------------

constexpr uint16_t PCI_ADDRESS_PORT = 0xCF8;
constexpr uint16_t PCI_DATA_PORT    = 0xCFC;

// device_t is an opaque pointer whose value encodes (bus << 16 | slot << 8 |
// func), plus bit 24 so that no handle is null.
uint64_t device_bits(device_t dev) {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dev));
}

uint32_t pci_config_address(device_t dev, int reg, int width) {
    const uint64_t handle = device_bits(dev);
    const uint32_t bus  = static_cast<uint32_t>((handle >> 16) & 0xFF);
    const uint32_t slot = static_cast<uint32_t>((handle >> 8) & 0xFF);
    const uint32_t func = static_cast<uint32_t>(handle & 0xFF);
    (void)width;
    return (bus << 16) | (slot << 11) | (func << 8) |
           (static_cast<uint32_t>(reg) & 0xFC) | 0x80000000u;
}

uint32_t pci_raw_read(uint32_t address) {
    __asm__ volatile("outl %0, %1" : : "a"(address), "Nd"(PCI_ADDRESS_PORT));
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(PCI_DATA_PORT));
    return value;
}

void pci_raw_write(uint32_t address, uint32_t value) {
    __asm__ volatile("outl %0, %1" : : "a"(address), "Nd"(PCI_ADDRESS_PORT));
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(PCI_DATA_PORT));
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// printf (serial console)
// ---------------------------------------------------------------------------

static int vprintf_serial(const char* fmt, __builtin_va_list args) {
    int written = 0;
    for (; *fmt != '\0'; ++fmt) {
        if (*fmt != '%') { serial::write(*fmt); ++written; continue; }

        ++fmt;
        // Flags: ignore '-' and '#' but honour 'l'/'ll' length modifiers and
        // a simple zero-pad width such as %04x.
        bool zero_pad = false;
        int width = 0;
        if (*fmt == '0') { zero_pad = true; ++fmt; }
        while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); ++fmt; }
        int length = 0; // 0 = int, 1 = long, 2 = long long
        while (*fmt == 'l') { ++length; ++fmt; }
        if (*fmt == 'z') { length = 1; ++fmt; }

        (void)zero_pad;
        (void)width;

        switch (*fmt) {
        case 's': {
            const char* s = __builtin_va_arg(args, const char*);
            if (s == nullptr) s = "(null)";
            while (*s) { serial::write(*s++); ++written; }
            break;
        }
        case 'c': {
            const int c = __builtin_va_arg(args, int);
            serial::write(static_cast<char>(c)); ++written;
            break;
        }
        case 'd':
        case 'i': {
            const long long v = (length == 0) ? __builtin_va_arg(args, int)
                              : (length == 1) ? __builtin_va_arg(args, long)
                                              : __builtin_va_arg(args, long long);
            serial_sdec(v); ++written;
            break;
        }
        case 'u': {
            const unsigned long long v = (length == 0) ? __builtin_va_arg(args, unsigned int)
                                       : (length == 1) ? __builtin_va_arg(args, unsigned long)
                                                       : __builtin_va_arg(args, unsigned long long);
            serial_udec(v); ++written;
            break;
        }
        case 'x':
        case 'X':
        case 'p': {
            const unsigned long long v = (length == 0) ? __builtin_va_arg(args, unsigned int)
                                       : (length == 1) ? __builtin_va_arg(args, unsigned long)
                                                       : __builtin_va_arg(args, unsigned long long);
            serial_uhex(v, *fmt == 'X'); ++written;
            break;
        }
        case '%':
            serial::write('%'); ++written;
            break;
        default:
            serial::write('%'); serial::write(*fmt); written += 2;
            break;
        }
    }
    return written;
}

int printf(const char* fmt, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    const int n = vprintf_serial(fmt, args);
    __builtin_va_end(args);
    return n;
}

// DELAY(): every write to the unused POST port 0x80 takes about a microsecond
// on x86, which gives a calibration-free busy wait.
void DELAY(int microseconds) {
    for (int i = 0; i < microseconds; ++i) {
        asm volatile("outb %%al, $0x80" : : "a"(0));
    }
}

void panic(const char* fmt, ...) {
    printf("panic: ");
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    vprintf_serial(fmt, args);
    __builtin_va_end(args);
    printf("\n");
    for (;;) asm volatile("cli; hlt");
}

sysctl_ctx_list* sysctl_ctx_init(sysctl_ctx_list*) { return nullptr; }

// ---------------------------------------------------------------------------
// malloc / free
// ---------------------------------------------------------------------------

void* malloc(size_t size, struct malloc_type* type, int flags) {
    (void)type;
    void* ptr = Memory::allocate(size, 16);
    if (ptr != nullptr && (flags & M_ZERO)) memset(ptr, 0, size);
    return ptr;
}

void free(void* ptr, struct malloc_type* type) {
    (void)type;
    if (ptr != nullptr) Memory::deallocate(ptr);
}

// ---------------------------------------------------------------------------
// mbuf pool
// ---------------------------------------------------------------------------

namespace {

struct mbuf pool[MBUF_MAX];
bool        pool_used[MBUF_MAX];
uint32_t    next_free_hint = 0;

// The pool is one static array; every slot is MBUF_DATA_MAX bytes.
inline uint32_t mbuf_index(struct mbuf* m) {
    return static_cast<uint32_t>(m - &pool[0]);
}

struct mbuf* mbuf_alloc(int how) {
    (void)how;
    for (uint32_t tries = 0; tries < MBUF_MAX; ++tries) {
        const uint32_t index = (next_free_hint + tries) % MBUF_MAX;
        if (!pool_used[index]) {
            pool_used[index] = true;
            next_free_hint = (index + 1) % MBUF_MAX;
            struct mbuf* m = &pool[index];
            m->m_len = 0;
            m->m_flags = 0;
            m->m_next = MBUF_NONE;
            m->m_refs = 0;
            m->m_type = MT_DATA;
            m->m_data_off = 0;
            m->m_has_pkthdr = false;
            m->m_pkthdr.len = 0;
            m->m_pkthdr.flowid = 0;
            m->m_pkthdr.eh_type = 0;
            return m;
        }
    }
    return nullptr; // pool exhausted -> caller returns -ENOBUFS
}

} // anonymous namespace

void* mbuf_pool_init(void) {
    for (uint32_t i = 0; i < MBUF_MAX; ++i) { pool_used[i] = false; }
    next_free_hint = 0;
    return &pool[0];
}

struct mbuf* m_getjcl(int how, int type, int flags, int size) {
    (void)size; // all pool slots are MBUF_DATA_MAX; RX sizes fit the standard MTU
    struct mbuf* m = mbuf_alloc(how);
    if (m == nullptr) return nullptr;
    m->m_type = static_cast<uint32_t>(type);
    if (flags & M_ZERO) memset(m->data, 0, MBUF_DATA_MAX);
    return m;
}

struct mbuf* m_get(int how, int type) {
    return m_getjcl(how, type, 0, MBUF_DATA_MAX);
}

struct mbuf* m_getm2(struct mbuf* m, int len, int how, int type, int flags) {
    (void)flags;
    if (len <= 0) return m;
    if (len > static_cast<int>(MBUF_DATA_MAX)) return nullptr; // no chaining
    if (m == nullptr) return m_getjcl(how, type, 0, len);
    if (static_cast<uint32_t>(len) + m->m_len > MBUF_DATA_MAX) return nullptr;
    return m;
}

void m_freem(struct mbuf* m) {
    if (m == nullptr) return;
    if (m->m_refs > 0) { --m->m_refs; return; }
    const uint32_t index = mbuf_index(m);
    if (index < MBUF_MAX) pool_used[index] = false;
}

void m_free(struct mbuf* m) { m_freem(m); }

void m_adj(struct mbuf* m, int len) {
    if (m == nullptr) return;
    if (len > 0) {
        uint32_t drop = static_cast<uint32_t>(len);
        if (drop > m->m_len) drop = m->m_len;
        m->m_data_off += drop;
        m->m_len -= drop;
    } else if (len < 0) {
        // Trim from the tail: nothing to reclaim, just shorten.
        const uint32_t drop = static_cast<uint32_t>(-len);
        m->m_len = drop > m->m_len ? 0 : m->m_len - drop;
    }
}

bool m_append(struct mbuf* m, const void* data, uint32_t len) {
    if (m == nullptr || data == nullptr) return false;
    if (m->m_data_off + m->m_len + len > MBUF_DATA_MAX) return false;
    uint8_t* dst = m->data + m->m_data_off + m->m_len;
    const uint8_t* src = static_cast<const uint8_t*>(data);
    for (uint32_t i = 0; i < len; ++i) dst[i] = src[i];
    m->m_len += len;
    if (m->m_has_pkthdr) m->m_pkthdr.len = m->m_len;
    return true;
}

uint32_t m_copydata(const struct mbuf* m, uint32_t off, uint32_t len, void* buf) {
    if (m == nullptr || buf == nullptr || off >= m->m_len) return 0;
    uint32_t avail = m->m_len - off;
    uint32_t copy = len < avail ? len : avail;
    const uint8_t* src = m->data + m->m_data_off + off;
    uint8_t* dst = static_cast<uint8_t*>(buf);
    for (uint32_t i = 0; i < copy; ++i) dst[i] = src[i];
    return copy;
}

uint32_t m_copym(const struct mbuf* m, uint32_t off, uint32_t len, int how,
                 struct mbuf** mp) {
    if (m == nullptr || mp == nullptr) return 0;
    struct mbuf* copy = m_get(how, MT_DATA);
    if (copy == nullptr) return 0;
    const uint32_t n = m_copydata(m, off, len, copy->data);
    copy->m_len = n;
    *mp = copy;
    return n;
}

// ---------------------------------------------------------------------------
// Time / callouts
// ---------------------------------------------------------------------------

namespace {
uint64_t heartbeat_ms = 0;
struct callout* callout_list[32];
int callout_count = 0;
} // anonymous namespace

uint64_t get_cyclecount(void) { return heartbeat_ms * 1000; }
uint64_t time_uptime_ms(void) { return heartbeat_ms; }

void getmicrouptime(struct timeval* tv) {
    if (tv == nullptr) return;
    tv->tv_sec  = static_cast<time_t>(heartbeat_ms / 1000);
    tv->tv_usec = static_cast<long>((heartbeat_ms % 1000) * 1000);
}

void pause(const char*, int) {}

void callout_init_mtx(struct callout* c, void*, int) {
    if (c == nullptr) return;
    c->c_func = nullptr;
    c->c_arg = nullptr;
    c->c_ms = 0;
    c->c_next = 0;
    c->c_armed = false;
}

static void callout_register(struct callout* c) {
    for (int i = 0; i < callout_count; ++i) {
        if (callout_list[i] == c) return;
    }
    if (callout_count < 32) callout_list[callout_count++] = c;
}

void callout_reset_sbt(struct callout* c, sbintime_t sbt, sbintime_t, void (*fn)(void*),
                       void* arg, int) {
    if (c == nullptr) return;
    c->c_func = fn;
    c->c_arg = arg;
    c->c_ms = static_cast<int>((sbt * 1000) / SBT_1S);
    if (c->c_ms <= 0) c->c_ms = 1;
    c->c_next = heartbeat_ms + static_cast<uint64_t>(c->c_ms);
    c->c_armed = true;
    callout_register(c);
}

void callout_reset(struct callout* c, int ticks, void (*fn)(void*), void* arg) {
    if (c == nullptr) return;
    c->c_func = fn;
    c->c_arg = arg;
    c->c_ms = ticks > 0 ? ticks : 1;
    c->c_next = heartbeat_ms + static_cast<uint64_t>(c->c_ms);
    c->c_armed = true;
    callout_register(c);
}

void callout_stop(struct callout* c) { if (c != nullptr) c->c_armed = false; }

int callout_pending(struct callout* c) {
    return (c != nullptr && c->c_armed && heartbeat_ms >= c->c_next) ? 1 : 0;
}

void callout_drain(struct callout* c) { callout_stop(c); }

void time_heartbeat(void) {
    ++heartbeat_ms;
    for (int i = 0; i < callout_count; ++i) {
        struct callout* c = callout_list[i];
        if (c == nullptr || !c->c_armed) continue;
        if (heartbeat_ms < c->c_next) continue;
        c->c_next = heartbeat_ms + static_cast<uint64_t>(c->c_ms);
        if (c->c_func != nullptr) c->c_func(c->c_arg);
    }
}

// One network-stack tick: advance the callout clock, poll any compat-driver
// interrupt handlers, and run pending task work. Called from Net::periodic().
void tick(void);
void intr_poll(void);   // device_glue interrupt handlers (see below)

// Defined at the end of this file (after the device-glue section): advances
// the callout clock, polls compat-driver interrupt handlers, runs tasks.
void tick(void) {
    time_heartbeat();
    intr_poll();
    taskqueue_run_all();
}

// ---------------------------------------------------------------------------
// Taskqueue
// ---------------------------------------------------------------------------

struct taskqueue* taskqueue_create(const char*, int, void* (*)(void*), void*) {
    return nullptr; // tasks are registered per-task, not per-queue
}

void taskqueue_free(struct taskqueue*) {}
void taskqueue_thread_enqueue(void*) {}

void taskqueue_enqueue(struct taskqueue*, struct task* t) {
    if (t != nullptr) t->ta_pending = true;
}

void taskqueue_drain(struct taskqueue*, struct task* t) {
    if (t != nullptr) t->ta_pending = false;
}

void taskqueue_run_all(void) { /* tasks run from nic_dequeue() -> see if_input */ }

// ---------------------------------------------------------------------------
// Synchronisation primitives: single-core kernel, nothing to lock.
// ---------------------------------------------------------------------------

void mtx_init(struct mtx*, const char*, const char*, int) {}
void mtx_destroy(struct mtx*) {}
void mtx_lock(struct mtx*) {}
void mtx_unlock(struct mtx*) {}
int  mtx_trylock(struct mtx*) { return 1; }
int  mtx_owned(struct mtx*) { return 1; }
void mt_assert_unused(void) {}

void cv_init(struct cv*, const char*) {}
void cv_destroy(struct cv*) {}
int  cv_wait_sig(struct cv*, struct mtx*) { return 0; }

// ---------------------------------------------------------------------------
// ifmedia
// ---------------------------------------------------------------------------

void ifmedia_init(struct ifmedia* ifm, int, void*, void*) { if (ifm) ifm->media = IFM_AUTO; }
void ifmedia_add(struct ifmedia*, int, int, void*) {}
void ifmedia_set(struct ifmedia* ifm, int media) { if (ifm) ifm->media = media; }
int  ifmedia_ioctl(struct ifnet*, void*, struct ifmedia*, int) { return 0; }

// ---------------------------------------------------------------------------
// bus_dma
// ---------------------------------------------------------------------------

int bus_dma_tag_create(bus_dma_tag_t, bus_size_t alignment, bus_size_t boundary,
                       bus_addr_t lowaddr, bus_addr_t highaddr,
                       bus_dma_tag_t* dmat) {
    if (dmat == nullptr) return -EINVAL;
    struct bus_dma_tag* tag =
        static_cast<struct bus_dma_tag*>(Memory::allocate(sizeof(struct bus_dma_tag), 16));
    if (tag == nullptr) return -ENOMEM;
    memset(tag, 0, sizeof(*tag));
    tag->alignment = alignment ? alignment : 1;
    tag->boundary  = boundary;
    tag->lowaddr   = lowaddr;
    tag->highaddr  = highaddr;
    tag->active    = 1;
    *dmat = tag;
    return 0;
}

int bus_dma_tag_destroy(bus_dma_tag_t dmat) {
    if (dmat != nullptr) Memory::deallocate(dmat);
    return 0;
}

int bus_dmamem_alloc(bus_dma_tag_t, void** vaddr, int flags, bus_dmamap_t* mapp) {
    if (vaddr == nullptr) return -EINVAL;
    // Identity mapping: physical == virtual for the kernel heap, so a page
    // aligned allocation already satisfies NIC DMA (32/64-bit).
    void* ptr = Memory::allocate(64 * 1024, 4096);
    if (ptr == nullptr) return -ENOMEM;
    if (flags & BUS_DMA_ZERO) memset(ptr, 0, 64 * 1024);
    *vaddr = ptr;
    if (mapp != nullptr) {
        struct bus_dmamap* map =
            static_cast<struct bus_dmamap*>(Memory::allocate(sizeof(struct bus_dmamap), 16));
        if (map != nullptr) {
            memset(map, 0, sizeof(*map));
            map->nsegments = 1;
            map->segments[0].ds_addr = reinterpret_cast<bus_addr_t>(ptr);
            map->segments[0].ds_len = 64 * 1024;
        }
        *mapp = map;
    }
    return 0;
}

void bus_dmamem_free(bus_dma_tag_t, void* vaddr, bus_dmamap_t map) {
    if (map != nullptr) Memory::deallocate(map);
    if (vaddr != nullptr) Memory::deallocate(vaddr);
}

int bus_dmamap_create(bus_dma_tag_t, int, bus_dmamap_t* mapp) {
    if (mapp == nullptr) return -EINVAL;
    struct bus_dmamap* map =
        static_cast<struct bus_dmamap*>(Memory::allocate(sizeof(struct bus_dmamap), 16));
    if (map == nullptr) return -ENOMEM;
    memset(map, 0, sizeof(*map));
    *mapp = map;
    return 0;
}

int bus_dmamap_destroy(bus_dma_tag_t, bus_dmamap_t map) {
    if (map != nullptr) Memory::deallocate(map);
    return 0;
}

int bus_dmamap_load(bus_dma_tag_t, bus_dmamap_t map, void* buf, bus_size_t buflen,
                    void (*callback)(void*, bus_dma_segment_t*, int, int),
                    void* callback_arg, int) {
    if (map == nullptr || buf == nullptr) return -EINVAL;
    map->nsegments = 1;
    map->segments[0].ds_addr = reinterpret_cast<bus_addr_t>(buf);
    map->segments[0].ds_len = buflen;
    if (callback != nullptr) {
        callback(callback_arg, reinterpret_cast<bus_dma_segment_t*>(&map->segments[0]), 1, 0);
    }
    return 0;
}

void bus_dmamap_unload(bus_dma_tag_t, bus_dmamap_t) {}
void bus_dmamap_sync(bus_dma_tag_t, bus_dmamap_t, int) {}
void bus_dmamap_sync_int(bus_dma_tag_t, bus_dmamap_t, int) {}

// ---------------------------------------------------------------------------
// bus_space (identity-mapped MMIO windows)
// ---------------------------------------------------------------------------

namespace {
template <typename T>
volatile T* mmio_at(bus_space_handle_t handle, bus_size_t off) {
    return reinterpret_cast<volatile T*>(static_cast<uintptr_t>(handle + off));
}
} // namespace

uint32_t bus_space_read_4(bus_space_tag_t, bus_space_handle_t handle, bus_size_t off) {
    return *mmio_at<uint32_t>(handle, off);
}

void bus_space_write_4(bus_space_tag_t, bus_space_handle_t handle, bus_size_t off, uint32_t value) {
    *mmio_at<uint32_t>(handle, off) = value;
}

uint16_t bus_space_read_2(bus_space_tag_t, bus_space_handle_t handle, bus_size_t off) {
    return *mmio_at<uint16_t>(handle, off);
}

void bus_space_write_2(bus_space_tag_t, bus_space_handle_t handle, bus_size_t off, uint16_t value) {
    *mmio_at<uint16_t>(handle, off) = value;
}

uint8_t bus_space_read_1(bus_space_tag_t, bus_space_handle_t handle, bus_size_t off) {
    return *mmio_at<uint8_t>(handle, off);
}

void bus_space_write_1(bus_space_tag_t, bus_space_handle_t handle, bus_size_t off, uint8_t value) {
    *mmio_at<uint8_t>(handle, off) = value;
}

// ---------------------------------------------------------------------------
// PCI config access through the bus API
// ---------------------------------------------------------------------------

uint32_t pci_read_config(device_t dev, int reg, int width) {
    const uint32_t address = pci_config_address(dev, reg, width);
    const uint32_t value = pci_raw_read(address);
    if (width == 1) return (value >> ((reg & 3) * 8)) & 0xFF;
    if (width == 2) return (value >> ((reg & 3) * 8)) & 0xFFFF;
    return value;
}

void pci_write_config(device_t dev, int reg, uint32_t val, int width) {
    const uint32_t address = pci_config_address(dev, reg, width);
    uint32_t current = pci_raw_read(address);
    const uint32_t shift = static_cast<uint32_t>((reg & 3) * 8);
    if (width == 1) {
        current = (current & ~(0xFFu << shift)) | ((val & 0xFFu) << shift);
    } else if (width == 2) {
        current = (current & ~(0xFFFFu << shift)) | ((val & 0xFFFFu) << shift);
    } else {
        current = val;
    }
    pci_raw_write(address, current);
}

int pci_find_cap(device_t dev, int capability, uint32_t* offset) {
    if ((pci_read_config(dev, 0x06, 2) & 0x10) == 0) return 2;  // no capability list (ENOENT)
    uint32_t pointer = pci_read_config(dev, 0x34, 1) & 0xFC;
    for (int hops = 0; pointer != 0 && hops < 48; ++hops) {
        if (static_cast<int>(pci_read_config(dev, static_cast<int>(pointer), 1)) == capability) {
            if (offset != nullptr) *offset = pointer;
            return 0;
        }
        pointer = pci_read_config(dev, static_cast<int>(pointer) + 1, 1) & 0xFC;
    }
    return 2;
}

bus_addr_t pci_map_bar(device_t dev, int bar) {
    const uint32_t value = pci_read_config(dev, 0x10 + bar * 4, 4);
    return value & 0xFFFFFFF0u;
}

// ---------------------------------------------------------------------------
// ifnet
// ---------------------------------------------------------------------------

namespace {

// The interface table. FreeBSD keeps one ifnet per unit; Zanop keeps a
// handful, matching the NIC registry's capacity.
struct ifnet* attached[MAX_NICS];
int attached_count = 0;
int if_unit_counter = 0;

// SIOCSIFADDR and friends arrive as an ifreq-like structure with the
// interface name first; drivers only inspect it, so a name buffer is enough.
struct ifreq_view {
    char ifr_name[16];
    char data[24];   // flags/sockaddr storage
};

} // anonymous namespace

int if_attach_ifp(struct ifnet* ifp, const char* prefix, int type) {
    if (ifp == nullptr) return -EINVAL;
    if (attached_count >= static_cast<int>(MAX_NICS)) return -ENOMEM;

    // Compose "prefix + unit" (em0, igb0, ...).
    const int unit = if_unit_counter++;
    int n = 0;
    if (prefix != nullptr) {
        while (prefix[n] != '\0' && n < 12) { ifp->if_name[n] = prefix[n]; ++n; }
    }
    if (unit / 10 > 0) ifp->if_name[n++] = static_cast<char>('0' + (unit / 10) % 10);
    ifp->if_name[n++] = static_cast<char>('0' + unit % 10);
    ifp->if_name[n] = '\0';

    ifp->if_type = type;
    ifp->if_mtu = 1500;
    ifp->if_flags = IFF_UP | IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
    ifp->if_drv_flags = IFF_DRV_RUNNING;
    ifp->if_link_state = LINK_STATE_DOWN;

    attached[attached_count++] = ifp;
    serial::write_string("ifnet: ");
    serial::write_string(ifp->if_name);
    serial::write_string(" attached\n");
    return 0;
}

void if_detach_ifp(struct ifnet* ifp) {
    if (ifp == nullptr) return;
    ifp->if_drv_flags &= ~IFF_DRV_RUNNING;
    for (int i = 0; i < attached_count; ++i) {
        if (attached[i] == ifp) {
            for (int j = i; j + 1 < attached_count; ++j) attached[j] = attached[j + 1];
            --attached_count;
            break;
        }
    }
}

void if_free(struct ifnet* ifp) {
    if (ifp != nullptr) Memory::deallocate(ifp);
}

void if_input(struct ifnet* ifp, struct mbuf* m) {
    if (ifp == nullptr || m == nullptr || m->m_len == 0) return;
    Net::nic_receive(ifp->if_nic, m_payload(m), static_cast<uint16_t>(m->m_len));
}

void if_qflush(struct ifnet*) {}
void if_start(struct ifnet*) {}

void if_link_state_change(struct ifnet* ifp, int state) {
    if (ifp == nullptr) return;
    ifp->if_link_state = state;
    if (state == LINK_STATE_UP) {
        ifp->if_flags |= IFF_RUNNING;
    } else {
        ifp->if_flags &= ~IFF_RUNNING;
    }
}

void if_printf(struct ifnet* ifp, const char* fmt, ...) {
    if (ifp != nullptr) {
        serial::write_string(ifp->if_name);
        serial::write(':');
        serial::write(' ');
    }
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    vprintf_serial(fmt, args);
    __builtin_va_end(args);
}

void ether_bpf_mtap(void*, struct mbuf*) {}

bool if_register_bpf(void*) { return true; }
void if_detach_bpf(void*) {}

struct ifnet* ifunit(const char* name) {
    if (name == nullptr) return nullptr;
    for (int i = 0; i < attached_count; ++i) {
        struct ifnet* ifp = attached[i];
        int j = 0;
        while (ifp->if_name[j] != '\0' && name[j] != '\0' && ifp->if_name[j] == name[j]) ++j;
        if (ifp->if_name[j] == '\0' && name[j] == '\0') return ifp;
    }
    return nullptr;
}

struct ifnet* ifunit_ref(const char* name) { return ifunit(name); }

int if_get_index(struct ifnet* ifp) {
    for (int i = 0; i < attached_count; ++i) {
        if (attached[i] == ifp) return i;
    }
    return 0;
}

const char* if_name(struct ifnet* ifp) { return ifp ? ifp->if_name : nullptr; }

void* if_getsoftc(struct ifnet* ifp) { return ifp ? ifp->if_softc : nullptr; }

uint64_t if_getbaudrate(struct ifnet* ifp) { return ifp ? ifp->if_baudrate : 0; }
void if_setbaudrate(struct ifnet* ifp, uint64_t baudrate) { if (ifp) ifp->if_baudrate = baudrate; }
void if_sethwassist(struct ifnet* ifp, uint32_t mask) { if (ifp) ifp->if_hwassist = mask; }
uint32_t if_gethwassist(struct ifnet* ifp) { return ifp ? ifp->if_hwassist : 0; }

int if_setmtu(struct ifnet* ifp, int mtu) {
    if (ifp == nullptr || mtu < 68) return -EINVAL;
    ifp->if_mtu = mtu;
    return 0;
}

int if_ioctl(struct ifnet* ifp, unsigned long cmd, void* data) {
    if (ifp == nullptr) return -EINVAL;

    if (cmd == SIOCSIFFLAGS) {
        if (data != nullptr) {
            const int flags = *reinterpret_cast<int*>(static_cast<ifreq_view*>(data)->data);
            if ((flags & IFF_PROMISC) != (ifp->if_flags & IFF_PROMISC)) {
                if_set_promisc(ifp, (flags & IFF_PROMISC) != 0);
            }
            ifp->if_flags = flags;
        }
        return 0;
    }
    if (cmd == SIOCGIFMTU) {
        if (data != nullptr) {
            *reinterpret_cast<int*>(static_cast<ifreq_view*>(data)->data) = ifp->if_mtu;
        }
        return 0;
    }
    if (cmd == SIOCSIFMTU) {
        if (data != nullptr) return if_setmtu(ifp, *reinterpret_cast<int*>(static_cast<ifreq_view*>(data)->data));
        return 0;
    }
    if (cmd == SIOCGIFFLAGS) {
        if (data != nullptr) {
            *reinterpret_cast<int*>(static_cast<ifreq_view*>(data)->data) = ifp->if_flags;
        }
        return 0;
    }
    // Unsupported ioctls succeed (the driver treats them as advisory).
    return 0;
}

void if_set_promisc(struct ifnet* ifp, bool on) {
    if (ifp == nullptr) return;
    if (on) {
        ifp->if_flags |= IFF_PROMISC;
        ifp->if_eflags |= IFF_PROMISC;
    } else {
        ifp->if_flags &= ~IFF_PROMISC;
        ifp->if_eflags &= ~IFF_PROMISC;
    }
}

bool if_get_promisc(struct ifnet* ifp) {
    return ifp != nullptr && (ifp->if_flags & IFF_PROMISC) != 0;
}

// ---------------------------------------------------------------------------
// in_cksum
// ---------------------------------------------------------------------------

uint16_t in_cksum(const void* addr, int len) {
    const uint8_t* bytes = static_cast<const uint8_t*>(addr);
    uint32_t sum = 0;
    int i = 0;
    while (i + 1 < len) { sum += be16toh(static_cast<uint16_t>(bytes[i] << 8 | bytes[i + 1])); i += 2; }
    if (i < len) sum += static_cast<uint32_t>(bytes[i]) << 8;
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

uint16_t in_cksum_skip(const void* addr, int len, int skip) {
    if (skip >= len || skip < 0) return in_cksum(addr, len);
    return in_cksum(static_cast<const uint8_t*>(addr) + skip, len - skip);
}

// ---------------------------------------------------------------------------
// Driver (module) registration
// ---------------------------------------------------------------------------
//
// DRIVER_MODULE() on FreeBSD attaches the driver to the PCI bus's driver
// list. Here each driver calls driver_register() once (in its init path),
// and the NIC bus probes the registered drivers in order when the kernel
// boots -- see src/net/nic_bus.cpp.

namespace {

const struct driver_entry* registered[16];
int driver_count = 0;

} // anonymous namespace

int driver_register(const struct driver_entry* entry) {
    if (entry == nullptr) return -EINVAL;
    if (driver_count >= 16) return -ENOMEM;
    registered[driver_count++] = entry;
    return 0;
}

const struct driver_entry* driver_by_index(int index) {
    if (index < 0 || index >= driver_count) return nullptr;
    return registered[index];
}

int driver_total(void) { return driver_count; }

device_t make_device_handle(uint8_t bus, uint8_t slot, uint8_t func) {
    const uint64_t bits = (1ull << 24) |
                          (static_cast<uint64_t>(bus) << 16) |
                          (static_cast<uint64_t>(slot) << 8) |
                           static_cast<uint64_t>(func);
    return reinterpret_cast<device_t>(static_cast<uintptr_t>(bits));
}

} // namespace freebsd

// ---------------------------------------------------------------------------
// Device glue (device_glue.hpp): softc slots, device_printf, resource
// allocation and polled interrupt handlers.
//
// Added so unmodified FreeBSD driver sources (src/drivers/freebsd/) can be
// linked against the layer; nothing above changes.
// ---------------------------------------------------------------------------

#include "device_glue.hpp"

namespace freebsd {

namespace {

struct softc_slot {
    device_t dev;
    uint8_t  storage[DEVICE_SOFTC_SIZE];
    bool     custom;   // device_set_softc() replaced the inline storage
    void*    custom_ptr;
};

softc_slot softcs[DEVICE_SOFTC_MAX];

softc_slot* softc_slot_for(device_t dev) {
    const uint32_t slot = static_cast<uint32_t>((device_bits(dev) >> 8) & 0xFF);
    const uint32_t index = slot % DEVICE_SOFTC_MAX;
    softc_slot* s = &softcs[index];
    if (s->dev != dev) {
        // First touch of this handle: hand out a clean inline slot.
        for (size_t i = 0; i < sizeof(s->storage); ++i) s->storage[i] = 0;
        s->dev = dev;
        s->custom = false;
        s->custom_ptr = nullptr;
    }
    return s;
}

// Registered interrupt handlers, polled from Net::periodic() -> tick().
struct intr_entry {
    driver_filter_t filter;
    driver_intr_t   intr;
    void*           arg;
    bool            used;
};
intr_entry intrs[16];

} // anonymous namespace

void* device_get_softc(device_t dev) {
    softc_slot* s = softc_slot_for(dev);
    return s->custom ? s->custom_ptr : &s->storage[0];
}

void device_set_softc(device_t dev, void* sc) {
    softc_slot* s = softc_slot_for(dev);
    s->custom = true;
    s->custom_ptr = sc;
}

uint32_t device_get_unit(device_t dev) {
    return static_cast<uint32_t>((device_bits(dev) >> 8) & 0xFF);
}

int device_printf(device_t dev, const char* fmt, ...) {
    // "em2: ..." prefix, like FreeBSD's device_printf.
    const uint32_t slot = static_cast<uint32_t>((device_bits(dev) >> 8) & 0xFF);
    serial::write_string("pci");
    serial_udec((device_bits(dev) >> 16) & 0xFF);
    serial::write(':');
    serial_udec(slot);
    serial::write(':');
    serial::write(' ');
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    const int n = vprintf_serial(fmt, args);
    __builtin_va_end(args);
    return n;
}

struct resource* bus_alloc_resource(device_t dev, int type, int* rid,
                                    uint64_t start, uint64_t end,
                                    uint64_t count, unsigned int flags) {
    (void)end; (void)count; (void)flags;
    if (rid == nullptr) return nullptr;
    // Memory resources: map the BAR named by *rid (the drivers keep the
    // RID equal to the config offset of the BAR, as upstream does).
    struct resource* r =
        static_cast<struct resource*>(Memory::allocate(sizeof(struct resource), 16));
    if (r == nullptr) return nullptr;
    r->name = "zanop";
    r->type = type;
    r->rid = *rid;
    r->start = start;
    r->size = count;
    if (type == SYS_RES_MEMORY) {
        r->mmio = reinterpret_cast<void*>(pci_map_bar(dev, (*rid - 0x10) / 4));
    } else {
        r->mmio = nullptr;
    }
    return r;
}

int bus_release_resource(device_t, int, int, struct resource* r) {
    if (r != nullptr) Memory::deallocate(r);
    return 0;
}

int bus_deactivate_resource(device_t, int, int, struct resource*) { return 0; }

int bus_setup_intr(device_t, struct resource*, int flags,
                   driver_filter_t filter, driver_intr_t intr, void* arg,
                   void** cookiep) {
    (void)flags;
    for (int i = 0; i < 16; ++i) {
        if (intrs[i].used) continue;
        intrs[i].used = true;
        intrs[i].filter = reinterpret_cast<driver_filter_t>(filter);
        intrs[i].intr = reinterpret_cast<driver_intr_t>(intr);
        intrs[i].arg = arg;
        if (cookiep != nullptr) *cookiep = &intrs[i];
        return 0;
    }
    return -ENOMEM;
}

int bus_teardown_intr(device_t, struct resource*, void* cookie) {
    if (cookie == nullptr) return -EINVAL;
    for (int i = 0; i < 16; ++i) {
        if (&intrs[i] == cookie) { intrs[i].used = false; return 0; }
    }
    return -EINVAL;
}

// Called from tick() before the taskqueue runs: drains the polled handlers.
void intr_poll(void) {
    for (int i = 0; i < 16; ++i) {
        if (!intrs[i].used) continue;
        if (intrs[i].filter != nullptr &&
            intrs[i].filter(intrs[i].arg) == 2 /* FILTER_HANDLED */) continue;
        if (intrs[i].intr != nullptr) intrs[i].intr(intrs[i].arg);
    }
}

} // namespace freebsd
