// SPDX-License-Identifier: AGPL-3.0-or-later
// Host tests for the MBR/GPT partition table parser (src/fs/partition.cpp).
// Disk images are built in memory; the GPT CRCs are computed here with the
// parser's crc32(), which is itself checked against the standard test vector.

#include "fs/partition.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace FS::Partitions;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (!(cond)) {                                                                \
            ++g_failures;                                                             \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
        }                                                                             \
    } while (0)

struct Disk {
    std::vector<uint8_t> bytes;
    int reads = 0;
    long fail_lba = -1;            // reading this sector fails

    explicit Disk(uint64_t sectors) : bytes(sectors * SECTOR_SIZE, 0) {}
    uint64_t sectors() const { return bytes.size() / SECTOR_SIZE; }
    uint8_t* sector(uint64_t lba) { return bytes.data() + lba * SECTOR_SIZE; }
};

bool disk_read(void* ctx, u64 lba, u8* buffer) {
    Disk* disk = static_cast<Disk*>(ctx);
    ++disk->reads;
    if (lba >= disk->sectors() || static_cast<long>(lba) == disk->fail_lba) return false;
    std::memcpy(buffer, disk->sector(lba), SECTOR_SIZE);
    return true;
}

void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void put64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void boot_signature(Disk& disk, uint64_t lba) {
    disk.sector(lba)[510] = 0x55;
    disk.sector(lba)[511] = 0xAA;
}

void mbr_entry(Disk& disk, uint64_t lba, int slot, uint8_t type, uint32_t start, uint32_t count,
               uint8_t status = 0) {
    uint8_t* e = disk.sector(lba) + 446 + slot * 16;
    e[0] = status;
    e[4] = type;
    put32(e + 8, start);
    put32(e + 12, count);
    boot_signature(disk, lba);
}

bool read(Disk& disk, Table& table) {
    return read_table(disk_read, &disk, disk.sectors(), table);
}

// ---- GPT image builder -------------------------------------------------------

const uint8_t BASIC_DATA[16] = {   // EBD0A0A2-B9E5-4433-87C0-68B6B72699C7
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
    0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7,
};

struct GptPart {
    const uint8_t* type;
    uint64_t first;
    uint64_t last;
};

constexpr uint32_t GPT_ENTRIES = 128;
constexpr uint32_t GPT_ENTRY_SIZE = 128;
constexpr uint64_t GPT_ARRAY_SECTORS = GPT_ENTRIES * GPT_ENTRY_SIZE / SECTOR_SIZE;   // 32

// Writes the entry array at `array_lba` and a header at `header_lba`.
void write_gpt_copy(Disk& disk, uint64_t header_lba, uint64_t alternate, uint64_t array_lba,
                    const std::vector<GptPart>& parts) {
    std::vector<uint8_t> array(GPT_ENTRIES * GPT_ENTRY_SIZE, 0);
    for (size_t i = 0; i < parts.size(); ++i) {
        uint8_t* e = array.data() + i * GPT_ENTRY_SIZE;
        std::memcpy(e, parts[i].type, 16);
        e[16] = static_cast<uint8_t>(i + 1);                    // unique GUID: anything non-zero
        put64(e + 32, parts[i].first);
        put64(e + 40, parts[i].last);
    }
    std::memcpy(disk.sector(array_lba), array.data(), array.size());

    uint8_t* h = disk.sector(header_lba);
    std::memset(h, 0, SECTOR_SIZE);
    std::memcpy(h, "EFI PART", 8);
    put32(h + 8, 0x00010000);
    put32(h + 12, 92);
    put64(h + 24, header_lba);
    put64(h + 32, alternate);
    put64(h + 40, 34);                                          // first usable
    put64(h + 48, disk.sectors() - 34);                         // last usable
    put64(h + 72, array_lba);
    put32(h + 80, GPT_ENTRIES);
    put32(h + 84, GPT_ENTRY_SIZE);
    put32(h + 88, crc32(0, array.data(), array.size()));
    put32(h + 16, crc32(0, h, 92));
}

// Protective MBR plus primary and backup GPT, like sgdisk/sfdisk write them.
void write_gpt(Disk& disk, const std::vector<GptPart>& parts) {
    const uint64_t last = disk.sectors() - 1;
    mbr_entry(disk, 0, 0, MBR_TYPE_PROTECTIVE, 1,
              static_cast<uint32_t>(disk.sectors() - 1));
    write_gpt_copy(disk, 1, last, 2, parts);
    write_gpt_copy(disk, last, 1, last - GPT_ARRAY_SECTORS, parts);
}

// ---- tests -------------------------------------------------------------------

void test_crc32() {
    std::puts("crc32");
    const char* text = "123456789";
    CHECK(crc32(0, reinterpret_cast<const u8*>(text), 9) == 0xCBF43926u);
    // Feeding it in pieces gives the same value.
    const u32 part = crc32(0, reinterpret_cast<const u8*>(text), 4);
    CHECK(crc32(part, reinterpret_cast<const u8*>(text) + 4, 5) == 0xCBF43926u);
    CHECK(crc32(0, nullptr, 0) == 0);
}

void test_no_table() {
    std::puts("no table");
    Table table;
    Disk blank(4096);
    CHECK(!read(blank, table));
    CHECK(table.scheme == Scheme::None && table.count == 0);

    // A boot signature with an empty table is still no table.
    Disk empty(4096);
    boot_signature(empty, 0);
    CHECK(!read(empty, table) && table.scheme == Scheme::None);

    // Boot code in the table area: impossible boot flags.
    Disk code(4096);
    for (int i = 0; i < 446 + 64; ++i) code.sector(0)[i] = static_cast<uint8_t>(i * 37 + 11);
    boot_signature(code, 0);
    CHECK(!read(code, table) && table.count == 0);

    // A FAT boot sector at LBA 1 (Zanop's legacy layout) with an empty LBA 0.
    Disk fat(4096);
    fat.sector(1)[0] = 0xEB; fat.sector(1)[1] = 0x3C; fat.sector(1)[2] = 0x90;
    boot_signature(fat, 1);
    CHECK(!read(fat, table) && table.scheme == Scheme::None);

    // Valid flags, but the entry runs past the end of the disk.
    Disk past(4096);
    mbr_entry(past, 0, 0, MBR_TYPE_LINUX, 2048, 4096);
    CHECK(!read(past, table) && table.count == 0);

    // Overlapping primaries are not a real table either.
    Disk overlap(8192);
    mbr_entry(overlap, 0, 0, MBR_TYPE_LINUX, 2048, 2048);
    mbr_entry(overlap, 0, 1, MBR_TYPE_LINUX, 3000, 1000);
    CHECK(!read(overlap, table) && table.count == 0);

    // Unreadable sector 0 and degenerate arguments.
    Disk broken(4096);
    mbr_entry(broken, 0, 0, MBR_TYPE_LINUX, 2048, 1024);
    broken.fail_lba = 0;
    CHECK(!read(broken, table));
    CHECK(!read_table(nullptr, &broken, broken.sectors(), table));
    CHECK(!read_table(disk_read, &broken, 1, table));
}

void test_mbr() {
    std::puts("mbr");
    Disk disk(65536);
    mbr_entry(disk, 0, 0, 0x0C, 2048, 8192, 0x80);              // FAT32 LBA, bootable
    mbr_entry(disk, 0, 2, MBR_TYPE_LINUX, 10240, 20480);        // slot 3: Linux
    Table table;
    CHECK(read(disk, table));
    CHECK(table.scheme == Scheme::Mbr);
    CHECK(table.count == 2);
    CHECK(table.entries[0].number == 1 && table.entries[0].start_lba == 2048 &&
          table.entries[0].sector_count == 8192 && !table.entries[0].linux_fs &&
          table.entries[0].mbr_type == 0x0C);
    CHECK(table.entries[1].number == 3 && table.entries[1].start_lba == 10240 &&
          table.entries[1].sector_count == 20480 && table.entries[1].linux_fs);
}

void test_mbr_logical() {
    std::puts("mbr logical partitions");
    Disk disk(65536);
    mbr_entry(disk, 0, 0, MBR_TYPE_LINUX, 2048, 4096);
    mbr_entry(disk, 0, 1, 0x05, 8192, 40960);                   // extended: 8192..49151
    // EBR 1 at 8192: logical at +2048, next EBR at extended + 8192.
    mbr_entry(disk, 8192, 0, MBR_TYPE_LINUX, 2048, 4096);
    mbr_entry(disk, 8192, 1, 0x05, 8192, 10240);
    // EBR 2 at 16384: logical at +2048, end of chain.
    mbr_entry(disk, 16384, 0, 0x07, 2048, 6144);
    Table table;
    CHECK(read(disk, table));
    CHECK(table.scheme == Scheme::Mbr && table.count == 3);
    CHECK(table.entries[0].number == 1 && table.entries[0].start_lba == 2048);
    CHECK(table.entries[1].number == 5 && table.entries[1].start_lba == 10240 &&
          table.entries[1].sector_count == 4096 && table.entries[1].linux_fs);
    CHECK(table.entries[2].number == 6 && table.entries[2].start_lba == 18432 &&
          table.entries[2].sector_count == 6144 && !table.entries[2].linux_fs);

    // A chain that points backwards stops instead of looping.
    mbr_entry(disk, 16384, 1, 0x05, 0, 2048);
    CHECK(read(disk, table) && table.count == 3);
}

void test_gpt() {
    std::puts("gpt");
    Disk disk(65536);
    write_gpt(disk, {
        { BASIC_DATA, 2048, 4095 },
        { GPT_TYPE_LINUX, 4096, 65535 - 34 },
    });
    Table table;
    CHECK(read(disk, table));
    CHECK(table.scheme == Scheme::Gpt);
    CHECK(!table.gpt_backup_used);
    CHECK(table.count == 2);
    CHECK(table.entries[0].number == 1 && table.entries[0].start_lba == 2048 &&
          table.entries[0].sector_count == 2048 && !table.entries[0].linux_fs);
    CHECK(table.entries[1].number == 2 && table.entries[1].start_lba == 4096 &&
          table.entries[1].sector_count == 65535 - 34 - 4096 + 1 && table.entries[1].linux_fs);
    CHECK(table.entries[1].mbr_type == 0);

    // Empty slots are skipped but keep the numbering of later entries.
    static const uint8_t unused[16] = {};
    Disk gap(65536);
    const std::vector<GptPart> parts = {
        { GPT_TYPE_LINUX, 2048, 4095 },
        { unused, 0, 0 },
        { GPT_TYPE_LINUX, 8192, 10239 },
    };
    write_gpt(gap, parts);
    CHECK(read(gap, table) && table.count == 2);
    CHECK(table.entries[0].number == 1 && table.entries[1].number == 3);

    // An entry outside the usable area is dropped, the rest kept.
    Disk outside(65536);
    write_gpt(outside, {
        { GPT_TYPE_LINUX, 2048, 4095 },
        { GPT_TYPE_LINUX, 10, 20 },                             // inside the primary array
        { GPT_TYPE_LINUX, 9000, 8000 },                         // first > last
    });
    CHECK(read(outside, table) && table.count == 1 && table.entries[0].number == 1);
}

void test_gpt_corrupt_primary() {
    std::puts("gpt with a corrupt primary header");
    Disk disk(65536);
    write_gpt(disk, { { GPT_TYPE_LINUX, 2048, 65535 - 34 } });
    disk.sector(1)[40] ^= 0x01;                                  // flip a bit: header CRC fails
    Table table;
    CHECK(read(disk, table));
    CHECK(table.scheme == Scheme::Gpt && table.gpt_backup_used);
    CHECK(table.count == 1 && table.entries[0].start_lba == 2048 && table.entries[0].linux_fs);

    // Header fine but its entry array damaged: the backup is used too.
    Disk array(65536);
    write_gpt(array, { { GPT_TYPE_LINUX, 2048, 4095 } });
    array.sector(2)[33] ^= 0x10;
    CHECK(read(array, table) && table.gpt_backup_used && table.count == 1 &&
          table.entries[0].start_lba == 2048);

    // Primary header overwritten (e.g. by a FAT boot sector at LBA 1).
    Disk wiped(65536);
    write_gpt(wiped, { { GPT_TYPE_LINUX, 2048, 4095 } });
    std::memset(wiped.sector(1), 0, SECTOR_SIZE);
    CHECK(read(wiped, table) && table.gpt_backup_used && table.count == 1);

    // A header that is valid but claims to live elsewhere is not trusted.
    Disk moved(65536);
    write_gpt(moved, { { GPT_TYPE_LINUX, 2048, 4095 } });
    put64(moved.sector(1) + 24, 7);
    put32(moved.sector(1) + 16, 0);
    put32(moved.sector(1) + 16, crc32(0, moved.sector(1), 92));
    CHECK(read(moved, table) && table.gpt_backup_used);

    // Both copies bad and nothing else in the MBR: no table.
    Disk both(65536);
    write_gpt(both, { { GPT_TYPE_LINUX, 2048, 4095 } });
    both.sector(1)[0] = 'X';
    both.sector(both.sectors() - 1)[0] = 'X';
    CHECK(!read(both, table) && table.scheme == Scheme::None && table.count == 0);

    // Both copies bad, but a hybrid MBR also lists the partition: MBR is used.
    Disk hybrid(65536);
    write_gpt(hybrid, { { GPT_TYPE_LINUX, 2048, 4095 } });
    mbr_entry(hybrid, 0, 0, MBR_TYPE_PROTECTIVE, 1, 2047);
    mbr_entry(hybrid, 0, 1, MBR_TYPE_LINUX, 2048, 2048);
    CHECK(read(hybrid, table) && table.scheme == Scheme::Gpt);  // GPT still wins while valid
    hybrid.sector(1)[0] = 'X';
    hybrid.sector(hybrid.sectors() - 1)[0] = 'X';
    CHECK(read(hybrid, table) && table.scheme == Scheme::Mbr && table.count == 1 &&
          table.entries[0].number == 2 && table.entries[0].start_lba == 2048);

    // An unreadable primary header falls back as well.
    Disk unreadable(65536);
    write_gpt(unreadable, { { GPT_TYPE_LINUX, 2048, 4095 } });
    unreadable.fail_lba = 1;
    CHECK(read(unreadable, table) && table.gpt_backup_used && table.count == 1);
}

void test_gpt_limits() {
    std::puts("gpt limits");
    // More partitions than MAX_PARTITIONS: the first ones are kept.
    std::vector<GptPart> many;
    for (uint64_t i = 0; i < MAX_PARTITIONS + 3; ++i) {
        many.push_back({ GPT_TYPE_LINUX, 2048 + i * 1024, 2048 + i * 1024 + 1023 });
    }
    Disk disk(65536);
    write_gpt(disk, many);
    Table table;
    CHECK(read(disk, table) && table.count == MAX_PARTITIONS);
    CHECK(table.entries[MAX_PARTITIONS - 1].number == MAX_PARTITIONS);

    // GPT signature without a protective MBR entry is not looked at.
    Disk no_pmbr(65536);
    write_gpt(no_pmbr, { { GPT_TYPE_LINUX, 2048, 4095 } });
    std::memset(no_pmbr.sector(0), 0, SECTOR_SIZE);
    CHECK(!read(no_pmbr, table));

    // An absurd entry size is rejected (and the backup has the same problem).
    Disk odd(65536);
    write_gpt(odd, { { GPT_TYPE_LINUX, 2048, 4095 } });
    for (uint64_t lba : { uint64_t(1), odd.sectors() - 1 }) {
        uint8_t* h = odd.sector(lba);
        put32(h + 84, 100);
        put32(h + 16, 0);
        put32(h + 16, crc32(0, h, 92));
    }
    CHECK(!read(odd, table));

    // A tiny disk does not make the parser read out of range.
    Disk tiny(2);
    mbr_entry(tiny, 0, 0, MBR_TYPE_PROTECTIVE, 1, 1);
    CHECK(!read(tiny, table));
}

} // namespace

int main() {
    test_crc32();
    test_no_table();
    test_mbr();
    test_mbr_logical();
    test_gpt();
    test_gpt_corrupt_primary();
    test_gpt_limits();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
