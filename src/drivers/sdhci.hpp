#pragma once

#include "../types.hpp"

namespace Drivers {
namespace SDHCI {

struct DeviceInfo {
    std::uint64_t sectors;
    std::uint8_t controller;
    std::uint16_t relative_address;
    bool high_capacity;
};

void init();
std::size_t device_count();
const DeviceInfo* device_info(std::size_t index);
bool read_sectors(std::size_t device, std::uint32_t lba, std::uint32_t count,
                  std::uint8_t* buffer);
bool write_sectors(std::size_t device, std::uint32_t lba, std::uint32_t count,
                   const std::uint8_t* buffer);

} // namespace SDHCI
} // namespace Drivers
