#include "nic_bus.hpp"
#include "../compat/freebsd/module.hpp"
#include "../compat/freebsd/bus.hpp"
#include "../drivers/serial.hpp"
#include "../drivers/freebsd/if_rl.hpp"

namespace Net {

namespace {

constexpr uint8_t MAX_PCI_SLOTS = 32;

// Decode a vendor/device pair from configuration offset 0.
// NOTE: the pair lives in ONE dword at offset 0x00 -- vendor in the low 16
// bits, device in the high 16. Reading 0x02 separately is wrong because the
// config port masks the offset with 0xFC.
void read_ids(device_t dev, uint16_t& vendor, uint16_t& device_id) {
    const uint32_t id = pci_read_config(dev, 0x00, 4);
    vendor = static_cast<uint16_t>(id & 0xFFFF);
    device_id = static_cast<uint16_t>(id >> 16);
}

bool driver_matches(const freebsd::driver_entry* entry, uint16_t vendor,
                    uint16_t device_id) {
    if (entry == nullptr || entry->ids == nullptr) return false;
    for (int i = 0; i < entry->nids; ++i) {
        const freebsd::pci_id& id = entry->ids[i];
        if (id.vendor == vendor && id.device == device_id) return true;
    }
    return false;
}

} // anonymous namespace

int nic_bus_probe() {
    int attached = 0;

    // DRIVER_MODULE() equivalents: make the FreeBSD-source drivers known.
    static bool drivers_registered = false;
    if (!drivers_registered) {
        drivers_registered = true;
        if_rl_register();
    }

    for (uint8_t slot = 0; slot < MAX_PCI_SLOTS; ++slot) {
        const device_t dev = freebsd::make_device_handle(0, slot, 0);

        uint16_t vendor = 0;
        uint16_t device_id = 0;
        read_ids(dev, vendor, device_id);
        if (vendor == 0xFFFF) continue;   // no device in this slot

        for (int i = 0; i < freebsd::driver_total(); ++i) {
            const freebsd::driver_entry* entry = freebsd::driver_by_index(i);
            if (!driver_matches(entry, vendor, device_id)) continue;
            if (entry->probe != nullptr && entry->probe(dev) != 0) continue;
            if (entry->attach != nullptr && entry->attach(dev) == 0) {
                ++attached;
            }
            break;   // first matching driver owns the device
        }
    }

    return attached;
}

} // namespace Net
