#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include "../../src/fs/fatfs_vfs.hpp"
#include "../../src/fs/vfs.hpp"

namespace Memory {
void* allocate(std::size_t size, std::size_t);
void deallocate(void*);
void* allocate(std::size_t size, std::size_t) { return std::malloc(size); }
void deallocate(void* pointer) { std::free(pointer); }
}

namespace {

struct SparseDisk {
    VFS::u64 sectors;
    std::unordered_map<VFS::u32, std::array<VFS::u8, 512>> written;
};

bool read_disk(void* context, VFS::u64 lba, VFS::u32 count, VFS::u8* buffer) {
    auto& disk = *static_cast<SparseDisk*>(context);
    if (lba > disk.sectors || count > disk.sectors - lba) return false;
    for (VFS::u32 sector = 0; sector < count; ++sector) {
        const auto found = disk.written.find(static_cast<VFS::u32>(lba + sector));
        VFS::u8* destination = buffer + static_cast<std::size_t>(sector) * 512;
        if (found == disk.written.end()) {
            std::memset(destination, 0, 512);
        } else {
            std::memcpy(destination, found->second.data(), 512);
        }
    }
    return true;
}

bool write_disk(void* context, VFS::u64 lba, VFS::u32 count,
                const VFS::u8* buffer) {
    auto& disk = *static_cast<SparseDisk*>(context);
    if (lba > disk.sectors || count > disk.sectors - lba) return false;
    for (VFS::u32 sector = 0; sector < count; ++sector) {
        auto& destination = disk.written[static_cast<VFS::u32>(lba + sector)];
        std::memcpy(destination.data(),
                    buffer + static_cast<std::size_t>(sector) * 512, 512);
    }
    return true;
}

int add_disk(const char* name, SparseDisk& disk) {
    VFS::BlockDevice device{};
    std::strncpy(device.name, name, sizeof(device.name) - 1);
    device.sector_size = 512;
    device.sector_count = disk.sectors;
    device.ctx = &disk;
    device.read = read_disk;
    device.write = write_disk;
    return VFS::register_block_device(device);
}

VFS::u16 le16(const VFS::u8* bytes) {
    return static_cast<VFS::u16>(bytes[0] | (bytes[1] << 8));
}

VFS::u32 le32(const VFS::u8* bytes) {
    return static_cast<VFS::u32>(bytes[0]) |
           (static_cast<VFS::u32>(bytes[1]) << 8) |
           (static_cast<VFS::u32>(bytes[2]) << 16) |
           (static_cast<VFS::u32>(bytes[3]) << 24);
}

void check_fat_type(int id, bool fat32) {
    assert(FS::FatVfs::format(id));
    VFS::u8 boot[512];
    assert(VFS::device_read(id, 0, 1, boot));
    assert(boot[510] == 0x55 && boot[511] == 0xAA);
    assert(le16(boot + 11) == 512);
    assert(FS::FatVfs::ops.probe(id));
    const VFS::u32 total_sectors =
        le16(boot + 19) != 0 ? le16(boot + 19) : le32(boot + 32);
    const VFS::u32 fat_sectors =
        fat32 ? le32(boot + 36) : le16(boot + 22);
    const VFS::u32 root_sectors =
        (static_cast<VFS::u32>(le16(boot + 17)) * 32 + 511) / 512;
    assert(boot[13] != 0);
    const VFS::u32 clusters =
        (total_sectors - le16(boot + 14) - boot[16] * fat_sectors -
         root_sectors) / boot[13];
    if (fat32) {
        assert(le16(boot + 22) == 0);
        assert(le32(boot + 36) != 0);
        assert(le32(boot + 44) >= 2);
        assert(std::memcmp(boot + 82, "FAT32   ", 8) == 0);
        assert(clusters > 65525);
    } else {
        assert(le16(boot + 22) != 0);
        assert(le16(boot + 17) != 0);
        assert(clusters > 4085 && clusters <= 65525);
    }
}

} // namespace

int main() {
    SparseDisk fat16{32768, {}};
    SparseDisk fat32{6 * 1024 * 1024, {}};
    const int fat16_id = add_disk("fat16", fat16);
    const int fat32_id = add_disk("fat32", fat32);
    assert(fat16_id >= 0 && fat32_id >= 0);
    check_fat_type(fat16_id, false);
    check_fat_type(fat32_id, true);
    std::puts("FatFs FAT16/FAT32 formatting and probe passed");
}
