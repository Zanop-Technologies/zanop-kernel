#include "nic.hpp"
#include "../drivers/serial.hpp"

// NIC registry: the one place the network stack learns about interfaces.
//
// Interfaces are registered once at boot by each driver's init path. The
// stack sends/receives exclusively through the primary interface (the first
// registered NIC whose present() is true). FreeBSD-compatible drivers push
// received frames into a small per-NIC ring via nic_receive(), drained here.

namespace Net {

namespace {

Nic registry[MAX_NICS];
size_t registry_count = 0;
int    primary_index = -1;

// Bounded per-NIC receive queue for drivers that deliver frames from
// interrupt/task context (FreeBSD if_input). Small: the poll loop drains it
// every pass.
constexpr size_t RX_QUEUE_DEPTH = 32;
constexpr size_t RX_QUEUE_FRAME = 1600;

struct RxQueue {
    uint8_t  frames[RX_QUEUE_DEPTH][RX_QUEUE_FRAME];
    uint16_t lengths[RX_QUEUE_DEPTH];
    size_t   head;
    size_t   tail;
    size_t   count;
    uint64_t dropped;
};

RxQueue rx_queues[MAX_NICS];

bool nic_usable(size_t index) {
    if (index >= registry_count) return false;
    const Nic& nic = registry[index];
    return nic.present != nullptr && nic.present();
}

void update_primary() {
    // Keep the current primary if it is still usable; otherwise pick the
    // first usable interface in registration order.
    if (primary_index >= 0 && nic_usable(static_cast<size_t>(primary_index))) {
        return;
    }
    primary_index = -1;
    for (size_t i = 0; i < registry_count; ++i) {
        if (nic_usable(i)) { primary_index = static_cast<int>(i); return; }
    }
}

} // anonymous namespace

int register_nic(const Nic& nic) {
    if (registry_count >= MAX_NICS) {
        serial::write_string("nic: registry full, interface dropped\n");
        return -1;
    }
    const int index = static_cast<int>(registry_count);
    registry[registry_count] = nic;
    rx_queues[registry_count] = RxQueue{};
    ++registry_count;
    update_primary();

    serial::write_string("nic: registered ");
    serial::write_string(nic.name ? nic.name : "?");
    serial::write_string(" (");
    serial::write_string(nic.driver ? nic.driver : "?");
    serial::write_string(")\n");
    return index;
}

size_t nic_count() { return registry_count; }

Nic* nic_by_index(size_t index) {
    if (index >= registry_count) return nullptr;
    return &registry[index];
}

Nic* nic_by_name(const char* name) {
    if (name == nullptr) return nullptr;
    for (size_t i = 0; i < registry_count; ++i) {
        const char* candidate = registry[i].name;
        if (candidate == nullptr) continue;
        size_t j = 0;
        while (candidate[j] != '\0' && name[j] != '\0' && candidate[j] == name[j]) ++j;
        if (candidate[j] == '\0' && name[j] == '\0') return &registry[i];
    }
    return nullptr;
}

Nic* primary_nic() {
    update_primary();
    if (primary_index < 0) return nullptr;
    return &registry[static_cast<size_t>(primary_index)];
}

// -- stack-facing wrappers --------------------------------------------------

bool nic_present() { return primary_nic() != nullptr; }

const char* nic_name() {
    Nic* nic = primary_nic();
    return nic ? nic->name : nullptr;
}

const char* nic_driver() {
    Nic* nic = primary_nic();
    return nic ? nic->driver : nullptr;
}

const uint8_t* nic_mac() {
    Nic* nic = primary_nic();
    return nic ? nic->mac : nullptr;
}

bool nic_send(const uint8_t* frame, uint16_t len) {
    Nic* nic = primary_nic();
    if (nic == nullptr || nic->send == nullptr) return false;
    return nic->send(frame, len);
}

uint16_t nic_poll(uint8_t* buffer, uint16_t len) {
    Nic* nic = primary_nic();
    if (nic == nullptr) return 0;

    // Frames pushed by a FreeBSD-style driver's if_input() take priority so
    // the driver's own poll_receive() never double-delivers.
    uint16_t queued = nic_dequeue(nic, buffer, len);
    if (queued != 0) return queued;

    if (nic->poll_recv == nullptr) return 0;
    return nic->poll_recv(buffer, len);
}

bool nic_link_up() {
    Nic* nic = primary_nic();
    if (nic == nullptr || nic->link_up == nullptr) return false;
    return nic->link_up();
}

void nic_stats(uint64_t& rx, uint64_t& tx, uint64_t& rx_drop, uint64_t& tx_drop) {
    rx = tx = rx_drop = tx_drop = 0;
    Nic* nic = primary_nic();
    if (nic == nullptr || nic->get_stats == nullptr) return;
    nic->get_stats(rx, tx, rx_drop, tx_drop);
}

bool nic_receive(Nic* nic, const uint8_t* frame, uint16_t len) {
    if (frame == nullptr || len == 0 || len > RX_QUEUE_FRAME) return false;

    size_t index;
    if (nic != nullptr) {
        index = static_cast<size_t>(nic - &registry[0]);
        if (index >= registry_count) return false;
    } else {
        update_primary();
        if (primary_index < 0) return false;
        index = static_cast<size_t>(primary_index);
    }

    RxQueue& q = rx_queues[index];
    if (q.count >= RX_QUEUE_DEPTH) {
        q.dropped++;
        return false;
    }
    uint8_t* slot = q.frames[q.tail];
    for (uint16_t i = 0; i < len; ++i) slot[i] = frame[i];
    q.lengths[q.tail] = len;
    q.tail = (q.tail + 1) % RX_QUEUE_DEPTH;
    q.count++;
    return true;
}

uint16_t nic_dequeue(Nic* nic, uint8_t* buffer, uint16_t buffer_size) {
    if (buffer == nullptr || buffer_size == 0) return 0;

    size_t index;
    if (nic != nullptr) {
        index = static_cast<size_t>(nic - &registry[0]);
        if (index >= registry_count) return 0;
    } else {
        update_primary();
        if (primary_index < 0) return 0;
        index = static_cast<size_t>(primary_index);
    }

    RxQueue& q = rx_queues[index];
    if (q.count == 0) return 0;

    const uint16_t len = q.lengths[q.head];
    const uint16_t copy = len < buffer_size ? len : buffer_size;
    const uint8_t* slot = q.frames[q.head];
    for (uint16_t i = 0; i < copy; ++i) buffer[i] = slot[i];
    q.head = (q.head + 1) % RX_QUEUE_DEPTH;
    q.count--;
    return copy;
}

void nic_init() {
    registry_count = 0;
    primary_index = -1;
    for (size_t i = 0; i < MAX_NICS; ++i) rx_queues[i] = RxQueue{};
}

} // namespace Net
