// SPDX-License-Identifier: AGPL-3.0-or-later
// Host tests for the ext4 VFS driver (src/fs/ext4_vfs.cpp on top of lwext4).
//
// The driver and the lwext4 sources are compiled with the kernel's freestanding
// shim (see the test-ext4 target in the Makefile); this file is the hosted side
// and drives everything through the public VFS API against an in-memory disk.
//
//   test_ext4                    run the self-contained suite
//   test_ext4 --verify-image F   mount a host-made image (mke2fs -d) read-only and
//                                check its contents (see tools/ci-ext4-interop.sh)
//   test_ext4 --modify-image F   mount it read-write (journal replay + journalled
//                                writes), change it, and write it back to F
//   test_ext4 --xattr-image F    set extended attributes on a fresh image, write it back
//   test_ext4 --mkfs-image F MiB format a new MiB-sized image F with lwext4's mkfs
//                                (ext4, journalled; see tools/ci-ext4-interop.sh)
//
// The suite checks lwext4's mkfs output with e2fsck -fn when e2fsck is on the
// PATH (or named by $E2FSCK); without it those checks are skipped and say so.
//   test_ext4 --unmount-image F  write to it, unmount it the way `umount` and
//                                shutdown do, and write it back (for e2fsck -fn)
//   test_ext4 --no-unmount-image F  the same without the unmount (control)
//   test_ext4 --crash-sweep F D  cut the power after every single block write of a
//                                series of journalled operations on F (a mke2fs
//                                image) and check the replay by lwext4 and by
//                                e2fsck; D is a scratch directory for the images
//                                (see tools/ext4-journal-crash.sh)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../../src/fs/ext4_check.hpp"
#include "../../src/fs/ext4_vfs.hpp"
#include "../../src/fs/vfs.hpp"

// The freestanding side allocates through Memory::allocate (kernel heap).
namespace Memory {
void* allocate(unsigned long size, unsigned long align);
void deallocate(void* ptr);
// Tracks live and peak bytes: the kernel heap starts at 100 KiB, is shared by
// everything and grows only as far as free RAM allows, so how much a mounted
// volume holds matters (see write_probe's 60000-byte budget).
unsigned long g_live = 0;
unsigned long g_peak = 0;
unsigned long g_max_request = 0;
void* allocate(unsigned long size, unsigned long) {
    unsigned long* block = static_cast<unsigned long*>(std::malloc(size + 16));
    if (block == nullptr) return nullptr;
    block[0] = size;
    if (size > g_max_request) g_max_request = size;
    if (std::getenv("ZT_TRACE_ALLOC") && size >= 1000) std::printf("  alloc %lu\n", size);
    std::memset(block + 2, 0xA5, size);   // poison: uninitialised reads must not go unnoticed
    g_live += size;
    if (g_live > g_peak) g_peak = g_live;
    return block + 2;
}
void deallocate(void* ptr) {
    if (ptr == nullptr) return;
    unsigned long* block = static_cast<unsigned long*>(ptr) - 2;
    g_live -= block[0];
    std::free(block);
}
} // namespace Memory

extern "C" int zt_ext4_mkfs(void* ctx, bool (*read)(void*, uint64_t, uint32_t, uint8_t*),
                            bool (*write)(void*, uint64_t, uint32_t, const uint8_t*),
                            uint64_t sectors, uint32_t sector_size, int fs_type, int journal,
                            uint32_t block_size);
extern "C" int zt_ext4_rename(const char* from, const char* to);

using namespace VFS;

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

#define CHECK_OK(expr)                                                                \
    do {                                                                              \
        ++g_checks;                                                                   \
        const Error e_ = (expr);                                                      \
        if (e_ != Error::Ok) {                                                        \
            ++g_failures;                                                             \
            std::printf("FAIL %s:%d  %s -> %s\n", __FILE__, __LINE__, #expr,         \
                        error_name(e_));                                              \
        }                                                                             \
    } while (0)

#define CHECK_ERR(expr, want)                                                         \
    do {                                                                              \
        ++g_checks;                                                                   \
        const Error e_ = (expr);                                                      \
        if (e_ != (want)) {                                                           \
            ++g_failures;                                                             \
            std::printf("FAIL %s:%d  %s -> %s (wanted %s)\n", __FILE__, __LINE__,    \
                        #expr, error_name(e_), error_name(want));                     \
        }                                                                             \
    } while (0)

// ---- in-memory disk with fault injection -----------------------------------
struct Disk {
    std::vector<uint8_t> bytes;
    uint32_t sector_size = 512;
    long fail_writes_after = -1;   // -1: never; N: the (N+1)th write and later fail
    long fail_reads_after = -1;
    long writes = 0;
    long reads = 0;
    bool failed_any = false;
    // When set, every successful write is appended here (byte offset + data):
    // the crash tests replay a prefix of this log onto the starting image to
    // get the disk as it was when the power went out after that many writes.
    struct Write {
        uint64_t at;
        std::vector<uint8_t> data;
    };
    std::vector<Write>* record = nullptr;
};

bool disk_read(void* ctx, uint64_t lba, uint32_t count, uint8_t* buffer) {
    Disk* disk = static_cast<Disk*>(ctx);
    const uint64_t at = lba * disk->sector_size;
    const uint64_t len = static_cast<uint64_t>(count) * disk->sector_size;
    if (at + len > disk->bytes.size()) return false;
    if (disk->fail_reads_after >= 0 && disk->reads++ >= disk->fail_reads_after) {
        disk->failed_any = true;
        return false;
    }
    std::memcpy(buffer, disk->bytes.data() + at, len);
    return true;
}

bool disk_write(void* ctx, uint64_t lba, uint32_t count, const uint8_t* buffer) {
    Disk* disk = static_cast<Disk*>(ctx);
    const uint64_t at = lba * disk->sector_size;
    const uint64_t len = static_cast<uint64_t>(count) * disk->sector_size;
    if (at + len > disk->bytes.size()) return false;
    if (disk->fail_writes_after >= 0 && disk->writes++ >= disk->fail_writes_after) {
        disk->failed_any = true;
        return false;
    }
    std::memcpy(disk->bytes.data() + at, buffer, len);
    if (disk->record != nullptr) disk->record->push_back({at, std::vector<uint8_t>(buffer, buffer + len)});
    return true;
}

int add_disk(const char* name, Disk& disk, bool read_only = false) {
    BlockDevice device{};
    std::strncpy(device.name, name, sizeof(device.name) - 1);
    device.sector_size = disk.sector_size;
    device.sector_count = disk.bytes.size() / disk.sector_size;
    device.read_only = read_only;
    device.ctx = &disk;
    device.read = disk_read;
    device.write = disk_write;
    return register_block_device(device);
}

// Formats a fresh disk of `megabytes` as ext4 (journalled by default).
void format(Disk& disk, unsigned megabytes, int fs_type = 4, bool journal = true,
            unsigned block_size = 4096) {
    disk.bytes.assign(static_cast<size_t>(megabytes) * 1024 * 1024, 0);
    disk.writes = disk.reads = 0;
    disk.fail_writes_after = disk.fail_reads_after = -1;
    const int rc = zt_ext4_mkfs(&disk, disk_read, disk_write, disk.bytes.size() / disk.sector_size,
                                disk.sector_size, fs_type, journal ? 1 : 0, block_size);
    if (rc != 0) {
        std::printf("FAIL mkfs returned %d\n", rc);
        ++g_failures;
    }
}

// ---- helpers ------------------------------------------------------------------
uint8_t pattern(uint64_t index, unsigned seed) {
    return static_cast<uint8_t>(index * 131u + seed + (index >> 8) * 7u);
}

std::vector<uint8_t> make_data(size_t size, unsigned seed) {
    std::vector<uint8_t> data(size);
    for (size_t i = 0; i < size; ++i) data[i] = pattern(i, seed);
    return data;
}

Error put(const char* path, const std::vector<uint8_t>& data, uint64_t offset = 0) {
    usize done = 0;
    const Error e = write(path, offset, data.data(), data.size(), done);
    if (e != Error::Ok) std::printf("  put %s off=%llu len=%zu -> %s\n", path, (unsigned long long)offset, data.size(), error_name(e));
    if (e == Error::Ok && done != data.size()) return Error::Io;
    return e;
}

bool content_is(const char* path, const std::vector<uint8_t>& expected) {
    Stat st{};
    if (stat(path, st) != Error::Ok || st.size != expected.size()) return false;
    std::vector<uint8_t> got(expected.size() + 1, 0xAA);
    usize done = 0;
    if (read(path, 0, got.data(), got.size(), done) != Error::Ok) return false;
    return done == expected.size() && std::memcmp(got.data(), expected.data(), expected.size()) == 0;
}

std::vector<std::string> list(const char* path) {
    std::vector<std::string> names;
    DirEntry entry{};
    for (usize i = 0;; ++i) {
        const Error e = readdir(path, i, entry);
        if (e != Error::Ok) break;
        names.push_back(std::string(entry.name) + (entry.is_directory ? "/" : ""));
    }
    return names;
}

bool contains(const std::vector<std::string>& names, const std::string& wanted) {
    for (const std::string& name : names) {
        if (name == wanted) return true;
    }
    return false;
}

struct Mounted {
    int id = -1;
    explicit Mounted(Disk& disk, const char* name = "hd0", u32 flags = 0, Error* result = nullptr) {
        id = add_disk(name, disk);
        const Error e = id < 0 ? Error::Invalid : mount(id, "/", "ext4", flags);
        if (result != nullptr) *result = e;
        else CHECK(e == Error::Ok);
        mounted = (e == Error::Ok);
    }
    void finish() {
        if (mounted) {
            CHECK_OK(unmount("/"));
            mounted = false;
        }
        if (id >= 0) {
            CHECK(unregister_block_device(id));
            id = -1;
        }
    }
    ~Mounted() { finish(); }
    bool mounted = false;
};


// ---- on-disk superblock fields (issue #61: what only unmount writes back) ----
constexpr size_t SB = 1024;
uint32_t le32(const Disk& disk, size_t at) {
    const uint8_t* p = disk.bytes.data() + at;
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t sb_free_blocks(const Disk& disk) {
    return le32(disk, SB + 0x0C) | (static_cast<uint64_t>(le32(disk, SB + 0x158)) << 32);
}
uint32_t sb_free_inodes(const Disk& disk) { return le32(disk, SB + 0x10); }
bool sb_needs_recovery(const Disk& disk) { return (disk.bytes[SB + 0x60] & 0x04) != 0; }
bool sb_clean(const Disk& disk) { return (disk.bytes[SB + 0x3A] & 0x01) != 0; }

// The kernel's FS::unmount() (src/fs/fs.cpp): sync every mount, then unmount
// them all, nested ones first. fs.cpp needs the ATA/VGA drivers, so the host
// test drives the same two VFS calls directly.
Error unmount_like_kernel() {
    const Error synced = sync_all();
    const Error unmounted = unmount_all();
    return synced != Error::Ok ? synced : unmounted;
}

// ---- extended attribute helpers -------------------------------------------------
std::string xattr_value(const char* path, const char* name, Error* error = nullptr) {
    usize size = 0;
    Error e = getxattr(path, name, nullptr, 0, size);
    std::string value;
    if (e == Error::Ok) {
        value.assign(size, '\0');
        usize again = 0;
        e = getxattr(path, name, size ? &value[0] : nullptr, size, again);
        if (e == Error::Ok && again != size) e = Error::Io;
    }
    if (error != nullptr) *error = e;
    return e == Error::Ok ? value : std::string("<") + error_name(e) + ">";
}

std::vector<std::string> xattr_names(const char* path) {
    std::vector<std::string> names;
    usize size = 0;
    if (listxattr(path, nullptr, 0, size) != Error::Ok) return {"<error>"};
    std::string buffer(size, '\0');
    usize again = 0;
    if (size != 0 && listxattr(path, &buffer[0], size, again) != Error::Ok) return {"<error>"};
    for (usize at = 0; at < size;) {
        const std::string name(buffer.c_str() + at);
        names.push_back(name);
        at += name.size() + 1;
    }
    return names;
}

Error set_xattr(const char* path, const char* name, const std::string& value, u32 flags = 0) {
    return setxattr(path, name, value.data(), value.size(), flags);
}

std::string text_pattern(size_t size, unsigned seed) {
    std::string text(size, 'a');
    for (size_t i = 0; i < size; ++i) text[i] = static_cast<char>('a' + (i * 7 + seed) % 26);
    return text;
}

// ---- fcheck helpers ------------------------------------------------------------
std::vector<std::string> g_findings;
void collect_finding(const char* line) {
    g_findings.push_back(line);
    if (std::getenv("ZT_SHOW_FCHECK")) std::printf("  fcheck: %s\n", line);
}

FS::Ext4Check::Report run_check(Disk& disk, const char* name = "chk", bool mounted = false) {
    g_findings.clear();
    const int id = add_disk(name, disk, /*read_only=*/true);
    const FS::Ext4Check::Report report = FS::Ext4Check::check(id, collect_finding, mounted);
    CHECK(unregister_block_device(id));
    return report;
}

bool found(const char* needle) {
    for (const std::string& line : g_findings) {
        if (line.find(needle) != std::string::npos) return true;
    }
    return false;
}

// ---- tests ----------------------------------------------------------------------

void test_probe() {
    std::puts("probe");
    Disk disk;
    format(disk, 16);
    int id = add_disk("p0", disk);
    CHECK(id >= 0);
    CHECK(FS::Ext4Vfs::ops.probe(id));
    CHECK(unregister_block_device(id));

    // ext2 and ext3 layouts are accepted too.
    for (int type = 2; type <= 3; ++type) {
        format(disk, 16, type, type == 3);
        id = add_disk("p1", disk);
        CHECK(FS::Ext4Vfs::ops.probe(id));
        CHECK(unregister_block_device(id));
    }

    // Zeroes, noise and a bare magic number are not enough.
    Disk blank;
    blank.bytes.assign(16u << 20, 0);
    id = add_disk("blank", blank);
    CHECK(!FS::Ext4Vfs::ops.probe(id));
    CHECK(unregister_block_device(id));

    Disk noise;
    noise.bytes.resize(16u << 20);
    for (size_t i = 0; i < noise.bytes.size(); ++i) noise.bytes[i] = static_cast<uint8_t>(i * 2654435761u >> 13);
    id = add_disk("noise", noise);
    CHECK(!FS::Ext4Vfs::ops.probe(id));
    CHECK(unregister_block_device(id));

    // FAT data that happens to contain 0xEF53 where the ext magic would be.
    Disk fat;
    fat.bytes.assign(16u << 20, 0);
    fat.bytes[510] = 0x55;
    fat.bytes[511] = 0xAA;
    fat.bytes[1024 + 56] = 0x53;
    fat.bytes[1024 + 57] = 0xEF;
    id = add_disk("fatlike", fat);
    CHECK(!FS::Ext4Vfs::ops.probe(id));
    CHECK(unregister_block_device(id));

    // A real superblock whose claimed size exceeds the device is refused.
    format(disk, 16);
    Disk small;
    small.bytes.assign(disk.bytes.begin(), disk.bytes.begin() + (4u << 20));
    id = add_disk("small", small);
    CHECK(!FS::Ext4Vfs::ops.probe(id));
    CHECK(unregister_block_device(id));

    // Corrupted geometry (inodes_per_group) is refused.
    format(disk, 16);
    disk.bytes[1024 + 40] ^= 0x55;
    id = add_disk("badgeo", disk);
    CHECK(!FS::Ext4Vfs::ops.probe(id));
    CHECK(unregister_block_device(id));

    // Probing never writes.
    format(disk, 16);
    disk.writes = 0;
    disk.fail_writes_after = 0;
    id = add_disk("ro", disk);
    CHECK(FS::Ext4Vfs::ops.probe(id));
    CHECK(!disk.failed_any);
    CHECK(unregister_block_device(id));
}

void test_mount_and_probe_by_vfs() {
    std::puts("mount (probed)");
    Disk disk;
    format(disk, 16);
    const int id = add_disk("m0", disk);
    CHECK_OK(mount(id, "/"));                   // fstype == nullptr: probe order
    MountInfo info{};
    CHECK(mount_info(0, info));
    CHECK(std::strcmp(info.fstype, "ext4") == 0);
    CHECK_ERR(mount(id, "/other"), Error::Busy);   // the device is already mounted
    CHECK_OK(unmount("/"));
    CHECK(unregister_block_device(id));
}

void test_basic_files() {
    std::puts("files");
    Disk disk;
    format(disk, 64);
    Mounted vol(disk);

    Stat st{};
    CHECK_OK(stat("/", st));
    CHECK(st.is_directory);
    CHECK_ERR(stat("/missing", st), Error::NotFound);

    // Sizes around block boundaries, plus a multi-extent file.
    const size_t sizes[] = {0, 1, 511, 512, 4095, 4096, 4097, 8192, 65537, 1u << 20, 3u * (1u << 20) + 17};
    unsigned seed = 1;
    for (size_t size : sizes) {
        const std::string path = "/f" + std::to_string(size);
        const std::vector<uint8_t> data = make_data(size, seed++);
        CHECK_OK(put(path.c_str(), data));
        CHECK(content_is(path.c_str(), data));
        CHECK_OK(stat(path.c_str(), st));
        CHECK(!st.is_directory && st.size == size && st.mode == 0644);
    }

    // Overwrite the middle, keep the ends.
    {
        std::vector<uint8_t> data = make_data(20000, 50);
        CHECK_OK(put("/mid", data));
        const std::vector<uint8_t> patch = make_data(5000, 99);
        CHECK_OK(put("/mid", patch, 7000));
        std::memcpy(data.data() + 7000, patch.data(), patch.size());
        CHECK(content_is("/mid", data));
    }
    // Append.
    {
        std::vector<uint8_t> data = make_data(1000, 60);
        CHECK_OK(put("/app", data));
        const std::vector<uint8_t> more = make_data(3000, 61);
        CHECK_OK(put("/app", more, 1000));
        data.insert(data.end(), more.begin(), more.end());
        CHECK(content_is("/app", data));
    }
    // A write past EOF zero-fills the gap.
    {
        const std::vector<uint8_t> head = make_data(100, 70);
        CHECK_OK(put("/gap", head));
        const std::vector<uint8_t> tail = make_data(100, 71);
        CHECK_OK(put("/gap", tail, 10000));
        std::vector<uint8_t> expect = head;
        expect.resize(10000, 0);
        expect.insert(expect.end(), tail.begin(), tail.end());
        CHECK(content_is("/gap", expect));
    }
    // Reads: at EOF, past EOF, short tail.
    {
        std::vector<uint8_t> buf(64, 0xEE);
        usize done = 99;
        CHECK_OK(read("/f4096", 4096, buf.data(), buf.size(), done));
        CHECK(done == 0);
        CHECK_OK(read("/f4096", 99999, buf.data(), buf.size(), done));
        CHECK(done == 0);
        CHECK_OK(read("/f4096", 4090, buf.data(), buf.size(), done));
        CHECK(done == 6);
        CHECK(std::memcmp(buf.data(), make_data(4096, 6).data() + 4090, 6) == 0);
    }
    // Truncate: shrink, then grow with zeros, then to zero.
    {
        std::vector<uint8_t> data = make_data(30000, 80);
        CHECK_OK(put("/t", data));
        CHECK_OK(truncate("/t", 12345));
        data.resize(12345);
        CHECK(content_is("/t", data));
        CHECK_OK(truncate("/t", 40000));
        data.resize(40000, 0);
        CHECK(content_is("/t", data));
        CHECK_OK(truncate("/t", 0));
        CHECK(content_is("/t", {}));
    }
    // Errors.
    {
        CHECK_ERR(truncate("/nope", 0), Error::NotFound);
        CHECK_OK(mkdir("/dir"));
        CHECK_ERR(truncate("/dir", 0), Error::IsDirectory);
        std::vector<uint8_t> buf(8);
        usize done = 0;
        CHECK_ERR(read("/dir", 0, buf.data(), buf.size(), done), Error::IsDirectory);
        CHECK_ERR(read("/nope", 0, buf.data(), buf.size(), done), Error::NotFound);
        CHECK_ERR(write("/dir", 0, buf.data(), buf.size(), done), Error::IsDirectory);
        CHECK_ERR(write("/nodir/file", 0, buf.data(), buf.size(), done), Error::NotFound);
        CHECK_ERR(write("/f1/file", 0, buf.data(), buf.size(), done), Error::NotDirectory);
        CHECK(!content_is("/nodir/file", {}));
    }
}

void test_directories() {
    std::puts("directories");
    Disk disk;
    format(disk, 64);
    Mounted vol(disk);

    CHECK_OK(mkdir("/a"));
    CHECK_OK(mkdir("/a/b"));
    CHECK_OK(mkdir("/a/b/c"));
    CHECK_ERR(mkdir("/a"), Error::Exists);
    CHECK_ERR(mkdir("/"), Error::Exists);
    CHECK_ERR(mkdir("/x/y"), Error::NotFound);
    CHECK_OK(put("/a/b/c/leaf", make_data(10, 1)));
    CHECK_ERR(mkdir("/a/b/c/leaf"), Error::Exists);
    CHECK_ERR(mkdir("/a/b/c/leaf/sub"), Error::NotDirectory);

    Stat st{};
    CHECK_OK(stat("/a/b", st));
    CHECK(st.is_directory);

    CHECK_ERR(rmdir("/a/b"), Error::NotEmpty);
    CHECK_ERR(rmdir("/a/b/c"), Error::NotEmpty);
    CHECK_ERR(rmdir("/a/b/c/leaf"), Error::NotDirectory);
    CHECK_ERR(rmdir("/"), Error::Busy);       // a mount root, refused by the VFS
    CHECK_ERR(rmdir("/nope"), Error::NotFound);
    CHECK_ERR(unlink("/a"), Error::IsDirectory);
    CHECK_ERR(unlink("/nope"), Error::NotFound);

    CHECK_OK(unlink("/a/b/c/leaf"));
    CHECK_ERR(stat("/a/b/c/leaf", st), Error::NotFound);
    CHECK_OK(rmdir("/a/b/c"));
    CHECK_OK(rmdir("/a/b"));
    CHECK_OK(rmdir("/a"));
    CHECK_ERR(stat("/a", st), Error::NotFound);

    // Many entries: enough to leave the single-block linear directory format.
    CHECK_OK(mkdir("/many"));
    const int count = 600;
    for (int i = 0; i < count; ++i) {
        const std::string path = "/many/entry_with_a_longish_name_" + std::to_string(i);
        CHECK_OK(put(path.c_str(), make_data(static_cast<size_t>(i % 50), static_cast<unsigned>(i))));
    }
    CHECK_OK(mkdir("/many/subdir"));
    std::vector<std::string> names = list("/many");
    CHECK(names.size() == static_cast<size_t>(count) + 1);
    CHECK(contains(names, "subdir/"));
    CHECK(contains(names, "entry_with_a_longish_name_599"));
    for (int i = 0; i < count; i += 37) {
        const std::string path = "/many/entry_with_a_longish_name_" + std::to_string(i);
        CHECK(content_is(path.c_str(), make_data(static_cast<size_t>(i % 50), static_cast<unsigned>(i))));
    }
    // Random-access readdir (not just sequential) must agree with a fresh scan.
    DirEntry entry{};
    CHECK_OK(readdir("/many", 5, entry));
    const std::string fifth = entry.name;
    CHECK_OK(readdir("/many", 6, entry));
    CHECK_OK(readdir("/many", 5, entry));
    CHECK(fifth == entry.name);
    CHECK_ERR(readdir("/many", 100000, entry), Error::NotFound);
    CHECK_ERR(readdir("/nope", 0, entry), Error::NotFound);
    CHECK_ERR(readdir("/many/entry_with_a_longish_name_1", 0, entry), Error::NotDirectory);

    // Remove most, the listing shrinks accordingly.
    for (int i = 0; i < count; ++i) {
        if (i % 10 == 0) continue;
        const std::string path = "/many/entry_with_a_longish_name_" + std::to_string(i);
        CHECK_OK(unlink(path.c_str()));
    }
    names = list("/many");
    CHECK(names.size() == static_cast<size_t>(count / 10) + 1);
    CHECK_ERR(rmdir("/many"), Error::NotEmpty);
}

void test_metadata() {
    std::puts("metadata");
    Disk disk;
    format(disk, 32);
    Mounted vol(disk);

    CHECK_OK(put("/m", make_data(10, 1)));
    Stat st{};
    CHECK_OK(stat("/m", st));
    CHECK(st.mode == 0644);
    CHECK_OK(chmod("/m", 0600));
    CHECK_OK(stat("/m", st));
    CHECK(st.mode == 0600);
    CHECK_OK(chmod("/m", 07755));          // only the permission bits survive
    CHECK_OK(stat("/m", st));
    CHECK(st.mode == 0755);
    CHECK_OK(chown("/m", 1000, 2000));
    CHECK_OK(stat("/m", st));
    CHECK(st.uid == 1000 && st.gid == 2000);
    CHECK_OK(chown("/m", 65535, 65534));
    CHECK_OK(stat("/m", st));
    CHECK(st.uid == 65535 && st.gid == 65534);
    CHECK_ERR(chmod("/nope", 0644), Error::NotFound);
    CHECK_ERR(chown("/nope", 1, 1), Error::NotFound);
    CHECK_OK(mkdir("/d"));
    CHECK_OK(chmod("/d", 0700));
    CHECK_OK(stat("/d", st));
    CHECK(st.is_directory && st.mode == 0700);

    // statfs: space is consumed and returned.
    FsInfo before{}, during{}, after{};
    CHECK_OK(statfs("/", before));
    CHECK(before.total_bytes > 0 && before.free_bytes > 0 && before.free_bytes <= before.total_bytes);
    CHECK_OK(put("/space", make_data(2u << 20, 3)));
    CHECK_OK(statfs("/", during));
    CHECK(during.free_bytes + (2u << 20) <= before.free_bytes + (256u << 10));
    CHECK(during.free_bytes < before.free_bytes);
    CHECK_OK(unlink("/space"));
    CHECK_OK(statfs("/", after));
    CHECK(after.free_bytes + (256u << 10) >= before.free_bytes);
    CHECK_OK(sync_all());
}

void test_persistence() {
    std::puts("persistence");
    Disk disk;
    format(disk, 64);
    const std::vector<uint8_t> big = make_data(2u << 20, 5);
    const std::vector<uint8_t> small = make_data(777, 6);
    {
        Mounted vol(disk);
        CHECK_OK(mkdir("/keep"));
        CHECK_OK(put("/keep/big", big));
        CHECK_OK(put("/small", small));
        CHECK_OK(chmod("/small", 0640));
        CHECK_OK(chown("/small", 42, 43));
        CHECK_OK(put("/gone", small));
        CHECK_OK(unlink("/gone"));
    }
    // Same bytes, new mount: everything is on the "disk", not in caches.
    {
        Mounted vol(disk);
        CHECK(content_is("/keep/big", big));
        CHECK(content_is("/small", small));
        Stat st{};
        CHECK_OK(stat("/small", st));
        CHECK(st.mode == 0640 && st.uid == 42 && st.gid == 43);
        CHECK_ERR(stat("/gone", st), Error::NotFound);
    }
    // Read-only mount sees the data and refuses every mutation.
    {
        Error result = Error::Ok;
        Mounted vol(disk, "hd0", MOUNT_READ_ONLY, &result);
        CHECK(result == Error::Ok);
        CHECK(content_is("/small", small));
        usize done = 0;
        CHECK_ERR(write("/small", 0, small.data(), small.size(), done), Error::ReadOnly);
        CHECK_ERR(write("/new", 0, small.data(), small.size(), done), Error::ReadOnly);
        CHECK_ERR(truncate("/small", 0), Error::ReadOnly);
        CHECK_ERR(mkdir("/dir"), Error::ReadOnly);
        CHECK_ERR(unlink("/small"), Error::ReadOnly);
        CHECK_ERR(rmdir("/keep"), Error::ReadOnly);
        CHECK_ERR(chmod("/small", 0600), Error::ReadOnly);
        CHECK_ERR(chown("/small", 1, 1), Error::ReadOnly);
        CHECK(content_is("/small", small));
    }
    // A read-only block device forces a read-only mount.
    {
        const int id = add_disk("hd1", disk, /*read_only=*/true);
        CHECK_OK(mount(id, "/", "ext4"));
        usize done = 0;
        CHECK_ERR(write("/x", 0, small.data(), small.size(), done), Error::ReadOnly);
        CHECK_OK(unmount("/"));
        CHECK(unregister_block_device(id));
    }
}

void test_unclean_volume() {
    std::puts("unclean volume flag");
    Disk disk;
    format(disk, 16);
    // INCOMPAT_RECOVER set: an unclean volume. Mounting it read-only would
    // serve pre-crash metadata with no warning, so it must be refused. (The
    // journal replay itself needs a journalled image; tools/ci-ext4-interop.sh
    // covers that with mke2fs.)
    disk.bytes[1024 + 96] |= 0x04;
    {
        Error result = Error::Ok;
        Mounted vol(disk, "hd0", MOUNT_READ_ONLY, &result);
        CHECK(result == Error::ReadOnly);
        CHECK(mount_count() == 0);
    }
    CHECK(disk.bytes[1024 + 96] & 0x04);   // the refused mount left it untouched
    disk.bytes[1024 + 96] &= static_cast<uint8_t>(~0x04);
    Mounted vol(disk, "hd0", MOUNT_READ_ONLY);
}

void test_no_journal_volumes() {
    std::puts("volumes without a journal");
    // ext4 formatted without a journal, and ext2, which never has one: both
    // must mount read-write (ext4_recover() answers ENOTSUP for them).
    for (int type = 2; type <= 4; ++type) {
        Disk disk;
        format(disk, 16, type, /*journal=*/false);
        const std::vector<uint8_t> data = make_data(9000, static_cast<unsigned>(type));
        {
            Mounted vol(disk);
            CHECK_OK(put("/n", data));
        }
        Mounted vol(disk);
        CHECK(content_is("/n", data));
    }
}

void test_mount_table_limits() {
    std::puts("mount limits");
    constexpr int VOLUMES = FS::Ext4Vfs::MAX_VOLUMES;
    static_assert(VOLUMES >= 8, "at least 8 ext4 volumes can be mounted at once");
    std::vector<Disk> disks(VOLUMES + 1);
    std::vector<int> ids;
    for (int i = 0; i <= VOLUMES; ++i) {
        format(disks[i], 8);
        const std::string name = "v" + std::to_string(i);
        ids.push_back(add_disk(name.c_str(), disks[i]));
        CHECK(ids.back() >= 0);
    }
    const unsigned long heap_before = Memory::g_live;
    CHECK_OK(mount(ids[0], "/", "ext4"));
    CHECK_OK(mkdir("/mnt"));
    std::vector<std::string> targets;
    for (int i = 1; i <= VOLUMES; ++i) {
        targets.push_back("/mnt/v" + std::to_string(i));
        CHECK_OK(mkdir(targets.back().c_str()));
    }
    for (int i = 1; i < VOLUMES; ++i) CHECK_OK(mount(ids[i], targets[i - 1].c_str(), "ext4"));
    CHECK(mount_count() == static_cast<usize>(VOLUMES));
    // Every lwext4 slot is taken: one more volume is refused by the driver.
    CHECK_ERR(mount(ids[VOLUMES], targets[VOLUMES - 1].c_str(), "ext4"), Error::TooMany);
    CHECK_ERR(mount(ids[0], targets[VOLUMES - 1].c_str(), "ext4"), Error::Busy);   // same device twice

    // Each volume gets its own files ("/zN/" mount points do not alias).
    for (int i = 1; i < VOLUMES; ++i) {
        const std::string file = targets[i - 1] + "/file";
        CHECK_OK(put(file.c_str(), make_data(100 + i, i)));
    }
    for (int i = 1; i < VOLUMES; ++i) {
        const std::string file = targets[i - 1] + "/file";
        CHECK(content_is(file.c_str(), make_data(100 + i, i)));
    }
    // The kernel heap is 100 KiB. Every volume keeps up to
    // CONFIG_BLOCK_DEV_CACHE_SIZE blocks cached, so with all of them in use
    // only the volume last touched may hold its cache: what stays allocated
    // must not grow with the number of mounted volumes.
    const unsigned long held = Memory::g_live - heap_before;
    if (held > 48ul * 1024) std::printf("  heap held by %d used volumes: %lu bytes\n", VOLUMES, held);
    CHECK(held <= 48ul * 1024);
    Stat st{};
    CHECK_ERR(stat("/file", st), Error::NotFound);            // routed to the right volume

    CHECK_OK(unmount(targets[0].c_str()));
    CHECK_OK(mount(ids[VOLUMES], targets[VOLUMES - 1].c_str(), "ext4"));   // the slot is free again
    CHECK_OK(put((targets[VOLUMES - 1] + "/last").c_str(), make_data(10, 99)));
    CHECK(content_is((targets[VOLUMES - 1] + "/last").c_str(), make_data(10, 99)));
    for (int i = 2; i <= VOLUMES; ++i) {
        CHECK_OK(unmount(targets[i - 1].c_str()));
    }
    CHECK_OK(unmount("/"));

    // Remounted, every volume still has its own file.
    CHECK_OK(mount(ids[3], "/", "ext4"));
    CHECK(content_is("/file", make_data(103, 3)));
    CHECK_OK(unmount("/"));
    for (int id : ids) CHECK(unregister_block_device(id));
    CHECK(mount_count() == 0);
}

void test_unmount_all() {
    std::puts("unmount all (umount / shutdown path)");
    Disk root, inner;
    format(root, 16);
    format(inner, 8);
    const int ir = add_disk("ur", root), ii = add_disk("ui", inner);
    CHECK_OK(mount(ir, "/", "ext4"));
    CHECK_OK(mkdir("/mnt"));
    CHECK_OK(mount(ii, "/mnt", "ext4"));
    CHECK_OK(put("/big", make_data(3u << 20, 31)));
    CHECK_OK(mkdir("/d"));
    for (int i = 0; i < 20; ++i) {
        const std::string name = "/d/f" + std::to_string(i);
        CHECK_OK(put(name.c_str(), make_data(static_cast<size_t>(i) * 100, static_cast<unsigned>(i))));
    }
    CHECK_OK(put("/mnt/inner", make_data(1u << 20, 32)));
    FsInfo live_root{}, live_inner{};
    CHECK_OK(statfs("/", live_root));
    CHECK_OK(statfs("/mnt", live_inner));
    const uint64_t block_size = 4096;
    // While mounted the on-disk superblock still holds the counts from mount
    // time: only unmount writes them back. That was the bug.
    CHECK(sb_free_blocks(root) * block_size != live_root.free_bytes);

    CHECK_OK(unmount_like_kernel());
    CHECK(mount_count() == 0);
    CHECK(sb_free_blocks(root) * block_size == live_root.free_bytes);
    CHECK(sb_free_blocks(inner) * block_size == live_inner.free_bytes);
    CHECK(sb_clean(root) && sb_clean(inner));
    CHECK(!sb_needs_recovery(root) && !sb_needs_recovery(inner));
    CHECK_OK(unmount_like_kernel());            // nothing mounted: a no-op

    // Remounting finds the same counts and the files.
    CHECK_OK(mount(ir, "/", "ext4"));
    FsInfo again{};
    CHECK_OK(statfs("/", again));
    CHECK(again.free_bytes == live_root.free_bytes);
    CHECK(content_is("/big", make_data(3u << 20, 31)));
    CHECK(content_is("/d/f19", make_data(1900, 19)));
    CHECK_OK(unmount_like_kernel());
    CHECK(unregister_block_device(ir));
    CHECK(unregister_block_device(ii));
}

void test_full_disk() {
    std::puts("full disk");
    Disk disk;
    format(disk, 8);
    Mounted vol(disk);
    FsInfo info{};
    CHECK_OK(statfs("/", info));

    // Fill the volume with files until a write fails with NoSpace.
    std::vector<std::string> files;
    const std::vector<uint8_t> chunk = make_data(256u << 10, 9);
    Error last = Error::Ok;
    for (int i = 0; i < 200 && last == Error::Ok; ++i) {
        const std::string path = "/fill" + std::to_string(i);
        last = put(path.c_str(), chunk);
        if (last == Error::Ok) files.push_back(path);
    }
    CHECK(last == Error::NoSpace);
    CHECK(!files.empty());
    if (files.empty()) return;

    // The failed create must not leave a husk behind, and earlier files are intact.
    Stat st{};
    const std::string failed = "/fill" + std::to_string(files.size());
    std::vector<std::string> names = list("/");
    CHECK(!contains(names, failed.substr(1)) || stat(failed.c_str(), st) == Error::Ok);
    for (const std::string& path : files) {
        CHECK(content_is(path.c_str(), chunk));
    }

    // Space comes back after deleting, and the volume is usable again.
    CHECK_OK(unlink(files.back().c_str()));
    CHECK_OK(put("/again", make_data(100 << 10, 11)));
    CHECK(content_is("/again", make_data(100 << 10, 11)));
}

void test_io_errors() {
    std::puts("I/O errors");
    Disk disk;
    format(disk, 16);
    {
        Mounted vol(disk);
        CHECK_OK(put("/ok", make_data(5000, 1)));
        disk.fail_writes_after = 0;     // the medium disappears
        disk.writes = 0;
        usize done = 0;
        const std::vector<uint8_t> data = make_data(50000, 2);
        const Error e = write("/doomed", 0, data.data(), data.size(), done);
        CHECK(e != Error::Ok);
        CHECK(disk.failed_any);
        disk.fail_writes_after = -1;
        // Unmount completes (does not wedge) whatever the earlier failure was.
        const Error unmounted = unmount("/");
        (void)unmounted;
        CHECK(mount_count() == 0);
        vol.mounted = false;
    }
    // Unreadable device at mount time.
    {
        disk.fail_reads_after = 0;
        disk.reads = 0;
        const int id = add_disk("hd9", disk);
        const Error e = mount(id, "/", "ext4");
        CHECK(e != Error::Ok);
        CHECK(mount_count() == 0);
        disk.fail_reads_after = -1;
        CHECK(unregister_block_device(id));
    }
    // After all that, the same driver slot still mounts a good disk.
    Disk good;
    format(good, 16);
    Mounted vol(good);
    CHECK_OK(put("/fine", make_data(10, 1)));
}

void test_fcheck_crc() {
    std::puts("fcheck checksums");
    // Standard check values: CRC-32C and CRC-16/ARC of "123456789". ext4 stores
    // CRC-32C without the final inversion, so the check value is its complement.
    const char* digits = "123456789";
    CHECK(~FS::Ext4Check::crc32c(~0u, digits, 9) == 0xE3069283u);
    CHECK(FS::Ext4Check::crc16(0, digits, 9) == 0xBB3D);
}

// Offset of group `group`'s descriptor in a 1 KiB-block image (table in block 2).
size_t desc_at(const Disk& disk, unsigned group) {
    const uint8_t* sb = disk.bytes.data() + 1024;
    const bool wide = (sb[0x60] & 0x80) != 0;                     // INCOMPAT_64BIT
    const unsigned desc_size = wide ? static_cast<unsigned>(sb[0xFE] | (sb[0xFF] << 8)) : 32;
    return 2048 + group * desc_size;
}

void test_fcheck() {
    std::puts("fcheck");
    // lwext4's mkfs with 1 KiB blocks makes a consistent volume (gdt_csum for
    // ext4). (With 4 KiB blocks it records the free count of a full group for
    // a short last group, which fcheck reports, as e2fsck does.)
    for (int type = 2; type <= 4; ++type) {
        Disk disk;
        format(disk, 16, type, false, 1024);
        const FS::Ext4Check::Report r = run_check(disk);
        CHECK(r.superblock_found);
        CHECK(r.errors == 0 && r.warnings == 0);
        CHECK(r.block_size == 1024);
        CHECK(r.groups == 2 && r.groups_checked == 2);
        CHECK(r.blocks_total == 16384);
        CHECK(r.blocks_free > 0 && r.blocks_free < r.blocks_total);
        CHECK(r.inodes_free > 0 && r.inodes_free < r.inodes_total);
        CHECK(std::strcmp(r.checksum, type == 4 ? "crc16 (gdt_csum)" : "none") == 0);
    }

    Disk disk;
    format(disk, 16, 4, false, 1024);
    // The driver's writes keep it consistent, checked while mounted (the block
    // cache is write-through) and after the unmount.
    {
        Mounted vol(disk);
        CHECK_OK(mkdir("/d"));
        for (int i = 0; i < 20; ++i) {
            const std::string name = "/d/f" + std::to_string(i);
            CHECK_OK(put(name.c_str(), make_data(static_cast<size_t>(i) * 3000, static_cast<unsigned>(i))));
        }
        CHECK_OK(put("/big", make_data(3u << 20, 9)));
        CHECK_OK(unlink("/d/f3"));
        const FS::Ext4Check::Report live = run_check(disk, "live", /*mounted=*/true);
        CHECK(live.errors == 0 && live.warnings == 0);
        // Read as an unmounted volume, the on-disk superblock lags behind.
        const FS::Ext4Check::Report lagging = run_check(disk, "live");
        CHECK(lagging.errors == 0 && lagging.warnings >= 1);
        CHECK(found("not cleanly unmounted"));
        FS::Ext4Vfs::VolumeStats stats{};
        CHECK_OK(FS::Ext4Vfs::volume_stats(vol.id, stats));
        CHECK(stats.blocks_free == live.blocks_free);
        CHECK(stats.inodes_free == live.inodes_free);
    }
    const FS::Ext4Check::Report after = run_check(disk);
    CHECK(after.errors == 0 && after.warnings == 0);
    const std::vector<uint8_t> good = disk.bytes;

    // A changed descriptor no longer matches its checksum.
    disk.bytes[desc_at(disk, 1) + 0x0C] ^= 0x01;   // bg_free_blocks_count
    FS::Ext4Check::Report r = run_check(disk);
    CHECK(r.errors >= 1);
    CHECK(found("group 1: descriptor checksum"));
    disk.bytes = good;

    // A bitmap that disagrees with its descriptor (checksum still fine).
    {
        const uint32_t bitmap = static_cast<uint32_t>(disk.bytes[desc_at(disk, 0)]) |
                                (static_cast<uint32_t>(disk.bytes[desc_at(disk, 0) + 1]) << 8) |
                                (static_cast<uint32_t>(disk.bytes[desc_at(disk, 0) + 2]) << 16);
        uint8_t& last = disk.bytes[static_cast<size_t>(bitmap) * 1024 + 1000];   // near the end: free
        CHECK(last == 0);
        last = 0x01;
    }
    r = run_check(disk);
    CHECK(r.errors == 1);
    CHECK(found("group 0: descriptor says"));
    CHECK(found("bitmap has"));
    disk.bytes = good;

    // A wrong superblock free count is a warning (e2fsck fixes it quietly).
    disk.bytes[1024 + 0x0C] ^= 0x02;
    r = run_check(disk);
    CHECK(r.errors == 0 && r.warnings == 1);
    CHECK(found("free blocks, groups add up to"));
    disk.bytes = good;

    // Impossible geometry stops the check at the superblock.
    disk.bytes[1024 + 0x28] ^= 0x01;           // s_inodes_per_group
    r = run_check(disk);
    CHECK(r.errors == 1 && r.groups_checked == 0);
    disk.bytes = good;

    // A recovery flag and the error state are reported as warnings.
    disk.bytes[1024 + 0x60] |= 0x04;
    disk.bytes[1024 + 0x3A] |= 0x02;
    r = run_check(disk);
    CHECK(r.errors == 0 && r.warnings == 2);
    CHECK(found("journal needs recovery"));
    disk.bytes = good;

    // No ext superblock at all.
    disk.bytes[1024 + 0x38] = 0;
    r = run_check(disk);
    CHECK(!r.superblock_found && r.errors == 1);
    CHECK(found("no ext2/3/4 superblock"));
    disk.bytes = good;

    // Unknown device, unreadable device.
    g_findings.clear();
    r = FS::Ext4Check::check(99, collect_finding);
    CHECK(!r.superblock_found && r.errors == 1 && found("no such device"));
    disk.fail_reads_after = 0;
    r = run_check(disk);
    CHECK(r.errors == 1 && found("cannot read the superblock"));
    disk.fail_reads_after = -1;
    disk.reads = 0;

    // Many broken groups: every one is counted, only the first few printed.
    Disk wide;
    format(wide, 64, 4, false, 1024);           // 8 groups
    for (unsigned group = 0; group < 8; ++group) wide.bytes[desc_at(wide, group) + 0x1E] ^= 0xFF;
    r = run_check(wide);
    CHECK(r.errors == 8 && r.groups_checked == 8);
    CHECK(found("more group findings not shown") == false);   // 8 fit
    for (unsigned group = 0; group < 8; ++group) wide.bytes[desc_at(wide, group) + 0x0E] ^= 0x01;
    r = run_check(wide);
    CHECK(r.errors >= 16);
    CHECK(found("more group findings not shown"));
}



// A disk that dies under a mounted ext4 root: the unmount reports the error
// but still releases the mount, so "/" is not left pointing at a volume the
// driver has already torn down (and `mount <disk>` can replace it).
void test_unmount_dead_disk() {
    std::puts("unmount on a dead disk");
    Disk disk;
    format(disk, 16);
    Mounted vol(disk);
    CHECK_OK(put("/ok", make_data(5000, 1)));
    disk.fail_writes_after = 0;
    disk.writes = 0;
    CHECK(unmount("/") != Error::Ok);
    CHECK(mount_count() == 0);
    vol.mounted = false;
    disk.fail_writes_after = -1;
    Stat st{};
    CHECK_ERR(stat("/", st), Error::NotFound);
    // The device is free again: it mounts, and its earlier data is there.
    vol.finish();
    Mounted again(disk);
    CHECK(content_is("/ok", make_data(5000, 1)));
}

// fcheck on a journalled volume while it is mounted and being written to
// (the kernel's default ext4 root), and after the unmount.
void test_fcheck_journal_live() {
    std::puts("fcheck on a mounted journalled volume");
    Disk disk;
    format(disk, 16, 4, /*journal=*/true, 1024);
    {
        Mounted vol(disk);
        CHECK_OK(mkdir("/d"));
        for (int i = 0; i < 20; ++i) {
            const std::string name = "/d/f" + std::to_string(i);
            CHECK_OK(put(name.c_str(), make_data(static_cast<size_t>(i) * 3000, static_cast<unsigned>(i))));
        }
        CHECK_OK(put("/big", make_data(3u << 20, 9)));
        CHECK_OK(unlink("/d/f3"));
        const FS::Ext4Check::Report live = run_check(disk, "live", /*mounted=*/true);
        CHECK(live.errors == 0 && live.warnings == 0);
    }
    const FS::Ext4Check::Report after = run_check(disk);
    CHECK(after.errors == 0 && after.warnings == 0);
}

// A superblock whose blocks-per-group is tiny claims a huge number of groups
// on a big disk. Their descriptor table cannot fit a group, so fcheck refuses
// the geometry instead of walking every one of them.
void test_fcheck_group_bound() {
    std::puts("fcheck group count bound");
    Disk disk;
    disk.bytes.assign(64u << 20, 0);
    const uint32_t blocks = 64u << 10;                 // 1 KiB blocks
    const uint32_t per_group = 8;
    const uint32_t groups = (blocks - 1 + per_group - 1) / per_group;
    uint8_t* sb = disk.bytes.data() + 1024;
    auto put32 = [](uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i)); };
    put32(sb + 0x00, groups);                          // s_inodes_count: one per group
    put32(sb + 0x04, blocks);
    put32(sb + 0x14, 1);                               // s_first_data_block
    put32(sb + 0x20, per_group);
    put32(sb + 0x28, 1);                               // s_inodes_per_group
    sb[0x38] = 0x53; sb[0x39] = 0xEF;
    put32(sb + 0x4C, 1);                               // s_rev_level
    for (uint32_t group = 0; group < groups; ++group) {
        uint8_t* desc = disk.bytes.data() + 2048 + static_cast<size_t>(group) * 32;
        put32(desc + 0, 3); put32(desc + 4, 4); put32(desc + 8, 5);
    }
    const FS::Ext4Check::Report r = run_check(disk);
    CHECK(r.superblock_found);
    CHECK(r.errors == 1 && r.groups_checked == 0);
    CHECK(found("do not fit a group"));
}

void test_mount_diagnostics() {
    std::puts("mount diagnostics and volume stats");
    Disk disk;
    format(disk, 16, 4, true, 1024);
    {
        Mounted vol(disk);
        const FS::Ext4Vfs::MountDiagnostic ok = FS::Ext4Vfs::last_mount_diagnostic();
        CHECK(ok.code == 0 && ok.stage[0] == '\0');
        FS::Ext4Vfs::VolumeStats stats{};
        CHECK_OK(FS::Ext4Vfs::volume_stats(vol.id, stats));
        CHECK(stats.block_size == 1024);
        CHECK(stats.blocks_total == 16384);
        CHECK(stats.blocks_free > 0 && stats.blocks_free < stats.blocks_total);
        CHECK(stats.inodes_total > 0 && stats.inodes_free < stats.inodes_total);
        CHECK(stats.group_count == 2);
        CHECK(!stats.read_only);
        CHECK(stats.volume_name[16] == '\0');
        CHECK_ERR(FS::Ext4Vfs::volume_stats(vol.id + 1, stats), Error::NotFound);
    }
    {
        Mounted vol(disk, "hd0", MOUNT_READ_ONLY);
        FS::Ext4Vfs::VolumeStats stats{};
        CHECK_OK(FS::Ext4Vfs::volume_stats(vol.id, stats));
        CHECK(stats.read_only && !stats.journal);
    }
    FS::Ext4Vfs::VolumeStats stats{};
    CHECK_ERR(FS::Ext4Vfs::volume_stats(0, stats), Error::NotFound);   // nothing mounted

    // A volume that needs recovery, mounted read-only: refused, and the
    // reason is kept.
    disk.bytes[1024 + 96] |= 0x04;
    {
        Error result = Error::Ok;
        Mounted vol(disk, "hd0", MOUNT_READ_ONLY, &result);
        CHECK(result == Error::ReadOnly);
        const FS::Ext4Vfs::MountDiagnostic why = FS::Ext4Vfs::last_mount_diagnostic();
        CHECK(std::strstr(why.stage, "recovery") != nullptr);
    }
    disk.bytes[1024 + 96] &= static_cast<uint8_t>(~0x04);

    // lwext4 itself refusing: an incompat feature it does not know.
    disk.bytes[1024 + 0x60 + 2] |= 0x80;        // bit 23 of s_feature_incompat
    {
        Error result = Error::Ok;
        Mounted vol(disk, "hd0", 0, &result);
        CHECK(result != Error::Ok);
        const FS::Ext4Vfs::MountDiagnostic why = FS::Ext4Vfs::last_mount_diagnostic();
        CHECK(why.code != 0);
        CHECK(std::strcmp(why.stage, "mount") == 0);
    }
    disk.bytes[1024 + 0x60 + 2] &= static_cast<uint8_t>(~0x80);
    {
        Mounted vol(disk);                     // and a good mount clears it
        CHECK(FS::Ext4Vfs::last_mount_diagnostic().code == 0);
    }
}

void test_driver_misuse() {
    std::puts("driver misuse");
    // Bad sector sizes and unsupported geometry are refused, not mounted.
    Disk disk;
    format(disk, 16);
    disk.sector_size = 512;
    BlockDevice device{};
    std::strncpy(device.name, "odd", sizeof(device.name) - 1);
    device.sector_size = 3000;                       // not a power of two
    device.sector_count = 1000;
    device.ctx = &disk;
    device.read = disk_read;
    device.write = disk_write;
    const int id = register_block_device(device);
    if (id >= 0) {
        CHECK(mount(id, "/", "ext4") != Error::Ok);
        CHECK(unregister_block_device(id));
    }
    CHECK(mount_count() == 0);
}

// ---- metadata_csum_seed (host e2fsprogs) -----------------------------------------
// Finds an e2fsprogs tool on PATH or in the Homebrew keg (e2fsprogs is keg-only
// on macOS). Returns "" if it is not installed.
std::string find_e2fs_tool(const char* name) {
    std::vector<std::string> dirs;
    if (const char* path = std::getenv("PATH")) {
        std::string all(path);
        size_t start = 0;
        for (;;) {
            const size_t colon = all.find(':', start);
            dirs.push_back(all.substr(start, colon - start));
            if (colon == std::string::npos) break;
            start = colon + 1;
        }
    }
    for (const char* dir : {"/opt/homebrew/opt/e2fsprogs/sbin", "/usr/local/opt/e2fsprogs/sbin",
                            "/usr/sbin", "/sbin"})
        dirs.push_back(dir);
    for (const std::string& dir : dirs) {
        const std::string candidate = (dir.empty() ? "." : dir) + "/" + name;
        if (std::FILE* file = std::fopen(candidate.c_str(), "rb")) {
            std::fclose(file);
            return candidate;
        }
    }
    return "";
}

// Runs a shell command and returns its exit code, or -1 if it did not exit
// normally. The wait status is decoded by hand: <sys/wait.h> pulls in
// <unistd.h> on glibc, whose truncate/rmdir/unlink clash with the VFS names
// this file uses unqualified. Both glibc and macOS encode a normal exit as
// (code << 8) with the low 7 bits (the terminating signal) zero.
int run_quiet(const std::string& command) {
    const int status = std::system((command + " >/dev/null 2>&1").c_str());
    if (status == -1 || (status & 0x7f) != 0) return -1;
    return (status >> 8) & 0xff;
}

bool load_file(const char* path, Disk& disk) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    const bool ok = std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) == disk.bytes.size();
    std::fclose(file);
    return ok;
}

bool save_file(const char* path, const Disk& disk) {
    std::FILE* file = std::fopen(path, "wb");
    if (file == nullptr) return false;
    const bool ok = std::fwrite(disk.bytes.data(), 1, disk.bytes.size(), file) == disk.bytes.size();
    return std::fclose(file) == 0 && ok;
}

// e2fsprogs 1.47 turns metadata_csum_seed (incompat 0x2000) on by default. With
// it every metadata checksum starts from s_checksum_seed instead of
// crc32c(~0, uuid). tune2fs -U changes the uuid but keeps the stored seed, so
// after it a driver that still derives the seed from the uuid writes checksums
// e2fsck rejects.
void test_metadata_csum_seed() {
    std::puts("metadata_csum_seed (host mke2fs)");
    const std::string mke2fs = find_e2fs_tool("mke2fs");
    const std::string tune2fs = find_e2fs_tool("tune2fs");
    const std::string e2fsck = find_e2fs_tool("e2fsck");
    if (mke2fs.empty() || tune2fs.empty() || e2fsck.empty()) {
        std::puts("  skipped: e2fsprogs (mke2fs, tune2fs, e2fsck) not installed");
        return;
    }
    const char* tmpdir = std::getenv("TMPDIR");
    std::string image = std::string(tmpdir != nullptr && *tmpdir ? tmpdir : "/tmp") + "/zt_ext4_seed_XXXXXX";
    const int fd = ::mkstemp(&image[0]);
    CHECK(fd >= 0);
    if (fd < 0) return;
    std::fclose(::fdopen(fd, "wb"));

    CHECK(run_quiet(mke2fs + " -q -F -t ext4 -O metadata_csum,metadata_csum_seed '" + image + "' 32M") == 0);
    CHECK(run_quiet(tune2fs + " -U 01234567-89ab-cdef-0123-456789abcdef '" + image + "'") == 0);
    CHECK(run_quiet(e2fsck + " -fn '" + image + "'") == 0);

    Disk disk;
    CHECK(load_file(image.c_str(), disk));
    if (disk.bytes.size() < 2048) {
        std::remove(image.c_str());
        return;
    }
    // The superblock is at byte 1024; features_incompatible is at offset 0x60.
    uint32_t incompat = 0;
    std::memcpy(&incompat, disk.bytes.data() + 1024 + 0x60, sizeof(incompat));
    CHECK((incompat & 0x2000) != 0);

    {
        Mounted vol(disk, "seed");
        CHECK_OK(mkdir("/seeded"));
        CHECK_OK(mkdir("/seeded/empty"));
        CHECK_OK(put("/seeded/big", make_data(3u << 20, 31)));          // extent tree
        for (int i = 0; i < 300; ++i) {                                  // htree directory
            const std::string name = "/seeded/entry_" + std::to_string(i);
            CHECK_OK(put(name.c_str(), make_data(static_cast<size_t>(i * 7), static_cast<unsigned>(i))));
        }
        for (int i = 0; i < 300; i += 3) {
            const std::string name = "/seeded/entry_" + std::to_string(i);
            CHECK_OK(unlink(name.c_str()));
        }
        CHECK_OK(truncate("/seeded/big", 1u << 20));
        // An attribute block: its checksum starts from the stored seed too.
        CHECK_OK(set_xattr("/seeded/entry_1", "user.seeded", text_pattern(600, 3)));
    }
    {
        Mounted vol(disk, "seed", MOUNT_READ_ONLY);
        CHECK(content_is("/seeded/big", make_data(1u << 20, 31)));
        CHECK(content_is("/seeded/entry_299", make_data(299 * 7, 299)));
        CHECK(list("/seeded").size() == 202);   // empty/, big, 200 entries
        CHECK(xattr_value("/seeded/entry_1", "user.seeded") == text_pattern(600, 3));
    }
    CHECK(save_file(image.c_str(), disk));
    const int fsck = run_quiet(e2fsck + " -fn '" + image + "'");
    CHECK(fsck == 0);
    if (fsck != 0) std::printf("  e2fsck -fn %s failed (exit %d); image kept\n", image.c_str(), fsck);
    else std::remove(image.c_str());
}

void test_xattrs() {
    std::puts("extended attributes");
    Disk disk;
    format(disk, 32);
    FsInfo empty_fs{};
    {
        Mounted vol(disk);
        CHECK_OK(statfs("/", empty_fs));
        CHECK_OK(put("/f", make_data(100, 1)));
        CHECK(xattr_names("/f").empty());

        // Small values live in the inode body.
        CHECK_OK(set_xattr("/f", "user.colour", "blue"));
        CHECK(xattr_value("/f", "user.colour") == "blue");
        CHECK_OK(set_xattr("/f", "user.empty", ""));
        CHECK(xattr_value("/f", "user.empty") == "");
        CHECK_OK(set_xattr("/f", "trusted.t", "1"));
        CHECK_OK(set_xattr("/f", "security.s", "22"));
        std::vector<std::string> names = xattr_names("/f");
        CHECK(names.size() == 4);
        CHECK(contains(names, "user.colour") && contains(names, "user.empty"));
        CHECK(contains(names, "trusted.t") && contains(names, "security.s"));

        // Size query, short buffer, flags, missing names, bad names.
        usize size = 0;
        CHECK_OK(getxattr("/f", "user.colour", nullptr, 0, size));
        CHECK(size == 4);
        char small[2];
        CHECK_ERR(getxattr("/f", "user.colour", small, sizeof(small), size), Error::Range);
        CHECK(size == 4);
        char list_small[4];
        CHECK_ERR(listxattr("/f", list_small, sizeof(list_small), size), Error::Range);
        CHECK_ERR(set_xattr("/f", "user.colour", "red", XATTR_CREATE), Error::Exists);
        CHECK_ERR(set_xattr("/f", "user.nope", "x", XATTR_REPLACE), Error::NoAttribute);
        CHECK_ERR(set_xattr("/f", "user.x", "x", XATTR_CREATE | XATTR_REPLACE), Error::Invalid);
        CHECK_OK(set_xattr("/f", "user.colour", "red", XATTR_REPLACE));
        CHECK(xattr_value("/f", "user.colour") == "red");
        CHECK_OK(set_xattr("/f", "user.new", "n", XATTR_CREATE));
        Error e = Error::Ok;
        xattr_value("/f", "user.missing", &e);
        CHECK(e == Error::NoAttribute);
        xattr_value("/missing", "user.colour", &e);
        CHECK(e == Error::NotFound);
        CHECK_ERR(removexattr("/f", "user.missing"), Error::NoAttribute);
        CHECK_ERR(set_xattr("/f", "unknown.ns", "x"), Error::Unsupported);
        CHECK_ERR(set_xattr("/f", "system.posix_acl_access", "x"), Error::Unsupported);
        CHECK_ERR(set_xattr("/f", "user.", "x"), Error::Invalid);
        CHECK_ERR(set_xattr("/f", ("user." + std::string(256, 'n')).c_str(), "x"), Error::Range);
        CHECK_ERR(set_xattr("/missing", "user.a", "x"), Error::NotFound);
        CHECK_OK(removexattr("/f", "user.new"));
        CHECK_OK(removexattr("/f", "trusted.t"));
        CHECK(xattr_names("/f").size() == 3);

        // More than the inode holds: the rest goes to an attribute block.
        FsInfo before{}, after{};
        CHECK_OK(put("/h", make_data(10, 3)));
        CHECK_OK(statfs("/", before));
        CHECK_OK(set_xattr("/h", "user.small", "s"));
        CHECK_OK(statfs("/", after));
        CHECK(after.free_bytes == before.free_bytes);      // in the inode
        CHECK_OK(set_xattr("/h", "user.large", text_pattern(1000, 9)));
        CHECK_OK(statfs("/", after));
        CHECK(after.free_bytes + 4096 == before.free_bytes);   // one block
        CHECK(xattr_value("/h", "user.large") == text_pattern(1000, 9));
        for (int i = 0; i < 12; ++i) {
            const std::string name = "user.big" + std::to_string(i);
            CHECK_OK(set_xattr("/f", name.c_str(), text_pattern(200, static_cast<unsigned>(i))));
        }
        for (int i = 0; i < 12; ++i) {
            const std::string name = "user.big" + std::to_string(i);
            CHECK(xattr_value("/f", name.c_str()) == text_pattern(200, static_cast<unsigned>(i)));
        }
        CHECK(xattr_names("/f").size() == 15);
        // Grow and shrink values in place, move one between inode and block.
        CHECK_OK(set_xattr("/f", "user.big3", text_pattern(900, 77)));
        CHECK(xattr_value("/f", "user.big3") == text_pattern(900, 77));
        CHECK_OK(set_xattr("/f", "user.big3", "tiny"));
        CHECK(xattr_value("/f", "user.big3") == "tiny");
        CHECK_OK(set_xattr("/f", "user.colour", text_pattern(300, 5)));
        CHECK(xattr_value("/f", "user.colour") == text_pattern(300, 5));
        for (int i = 0; i < 12; ++i) {
            if (i == 3) continue;
            const std::string name = "user.big" + std::to_string(i);
            CHECK(xattr_value("/f", name.c_str()) == text_pattern(200, static_cast<unsigned>(i)));
        }
        // A value that fits nowhere.
        CHECK_ERR(set_xattr("/f", "user.huge", text_pattern(5000, 1)), Error::NoSpace);
        // A size whose padding would wrap around must not reach memcpy.
        CHECK_ERR(setxattr("/f", "user.wrap", "x", static_cast<usize>(-2)), Error::NoSpace);

        // Directories and the root carry attributes too.
        CHECK_OK(mkdir("/d"));
        CHECK_OK(set_xattr("/d", "user.dir", "yes"));
        CHECK(xattr_value("/d", "user.dir") == "yes");
        CHECK_OK(set_xattr("/", "user.root", "r00t"));
        CHECK(xattr_value("/", "user.root") == "r00t");

        // Deleting a file returns its attribute block; a reused inode starts clean.
        CHECK_OK(put("/g", make_data(10, 2)));
        CHECK_OK(set_xattr("/g", "user.block", text_pattern(1500, 3)));
        CHECK_OK(set_xattr("/g", "user.inbody", "i"));
        CHECK_OK(statfs("/", before));
        CHECK_OK(unlink("/g"));
        CHECK_OK(statfs("/", after));
        CHECK(after.free_bytes == before.free_bytes + 2 * 4096);   // data block + attribute block
        CHECK_OK(put("/g2", make_data(10, 2)));
        CHECK(xattr_names("/g2").empty());
    }
    // Everything is on disk.
    {
        Mounted vol(disk);
        CHECK(xattr_value("/f", "user.colour") == text_pattern(300, 5));
        CHECK(xattr_value("/f", "user.empty") == "");
        CHECK(xattr_value("/f", "security.s") == "22");
        CHECK(xattr_value("/f", "user.big11") == text_pattern(200, 11));
        CHECK(xattr_value("/d", "user.dir") == "yes");
        CHECK(xattr_value("/", "user.root") == "r00t");
        CHECK(content_is("/f", make_data(100, 1)));

        // Removing every attribute frees the block again.
        FsInfo before{}, after{};
        CHECK_OK(statfs("/", before));
        for (const std::string& name : xattr_names("/f")) CHECK_OK(removexattr("/f", name.c_str()));
        CHECK(xattr_names("/f").empty());
        CHECK_OK(statfs("/", after));
        CHECK(after.free_bytes > before.free_bytes);
        CHECK_OK(set_xattr("/f", "user.again", "back"));
    }
    // Read-only: readable, not writable.
    {
        Error result = Error::Ok;
        Mounted vol(disk, "hd0", MOUNT_READ_ONLY, &result);
        CHECK(result == Error::Ok);
        CHECK(xattr_value("/f", "user.again") == "back");
        CHECK_ERR(set_xattr("/f", "user.x", "x"), Error::ReadOnly);
        CHECK_ERR(removexattr("/f", "user.again"), Error::ReadOnly);
    }
    // 1 KiB blocks and 128-byte inodes (ext2: no room in the inode at all).
    {
        Disk small;
        format(small, 16, 2, false, 1024);
        Mounted vol(small);
        CHECK_OK(put("/e", make_data(10, 4)));
        CHECK_OK(set_xattr("/e", "user.a", text_pattern(300, 1)));
        CHECK_OK(set_xattr("/e", "user.b", text_pattern(300, 2)));
        CHECK_ERR(set_xattr("/e", "user.c", text_pattern(600, 3)), Error::NoSpace);
        CHECK(xattr_value("/e", "user.a") == text_pattern(300, 1));
        CHECK(xattr_value("/e", "user.b") == text_pattern(300, 2));
        CHECK_OK(removexattr("/e", "user.a"));
        CHECK_OK(set_xattr("/e", "user.c", text_pattern(600, 3)));
        CHECK(xattr_value("/e", "user.c") == text_pattern(600, 3));
    }
    // A corrupt attribute block whose values overlap must be rejected, not
    // edited: removing one value would then free less room than it claims.
    {
        Disk bad;
        format(bad, 16, 2, false, 1024);
        {
            Mounted vol(bad);
            CHECK_OK(put("/c", make_data(10, 4)));
            CHECK_OK(set_xattr("/c", "user.y", text_pattern(200, 1)));   // block offset 824
            CHECK_OK(set_xattr("/c", "user.e", text_pattern(600, 1)));   // block offset 224
        }
        size_t block = 0;
        for (size_t at = 0; at + 1024 <= bad.bytes.size(); at += 1024) {
            uint32_t magic = 0;
            std::memcpy(&magic, bad.bytes.data() + at, sizeof(magic));
            if (magic == 0xEA020000u) block = at;
        }
        CHECK(block != 0);
        if (block != 0) {
            // Entries sort as user.e (at 32), user.y (at 52); e_value_offs is
            // 2 bytes in. Point user.y's value into the middle of user.e's.
            CHECK(bad.bytes[block + 32 + 1] == 1 && bad.bytes[block + 32 + 16] == 'e');
            CHECK(bad.bytes[block + 52 + 1] == 1 && bad.bytes[block + 52 + 16] == 'y');
            const uint16_t overlapping = 228;
            std::memcpy(bad.bytes.data() + block + 52 + 2, &overlapping, sizeof(overlapping));
            Mounted vol(bad);
            CHECK_ERR(set_xattr("/c", "user.e", text_pattern(740, 2)), Error::Io);
            CHECK_ERR(removexattr("/c", "user.e"), Error::Io);
            Error e = Error::Ok;
            xattr_value("/c", "user.y", &e);
            CHECK(e == Error::Io);
            CHECK_OK(unlink("/c"));   // the inode still goes; the block is left alone
        }
    }
}

// ---- lwext4 mkfs, checked by e2fsck ------------------------------------------
// Reads little-endian fields of the primary superblock of a formatted disk.
uint32_t sb32(const Disk& disk, size_t offset) {
    const uint8_t* p = disk.bytes.data() + 1024 + offset;
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool save_image(const Disk& disk, const std::string& path) {
    std::FILE* out = std::fopen(path.c_str(), "wb");
    if (out == nullptr) return false;
    const bool ok = std::fwrite(disk.bytes.data(), 1, disk.bytes.size(), out) == disk.bytes.size();
    return std::fclose(out) == 0 && ok;
}

// e2fsck to use: $E2FSCK, else the first one found on the PATH or in the usual
// places (Homebrew keeps e2fsprogs off the PATH). Empty when there is none.
std::string find_e2fsck() {
    if (const char* env = std::getenv("E2FSCK")) return env;
    const char* candidates[] = {"e2fsck", "/sbin/e2fsck", "/usr/sbin/e2fsck",
                                "/opt/homebrew/opt/e2fsprogs/sbin/e2fsck",
                                "/usr/local/opt/e2fsprogs/sbin/e2fsck"};
    for (const char* candidate : candidates) {
        const std::string probe = std::string(candidate) + " -V >/dev/null 2>&1";
        if (std::system(probe.c_str()) == 0) return candidate;
    }
    return "";
}

// True when `e2fsck -fn` finds nothing to fix. Prints its report otherwise.
bool e2fsck_clean(const std::string& e2fsck, const std::string& image) {
    const std::string log = image + ".log";
    const std::string cmd = e2fsck + " -fn '" + image + "' >'" + log + "' 2>&1";
    const int status = std::system(cmd.c_str());
    if (status != 0) {
        std::printf("  e2fsck -fn %s failed (status %d):\n", image.c_str(), status);
        const std::string show = "sed 's/^/    /' '" + log + "'";
        std::system(show.c_str());
    }
    std::remove(log.c_str());
    return status == 0;
}

void test_mkfs_layout() {
    std::puts("mkfs layout");
    struct Case { unsigned mib; int type; bool journal; unsigned block; };
    const Case cases[] = {
        {64, 4, true, 4096},   {16, 4, true, 1024},  {8, 4, true, 4096},   {300, 4, true, 4096},
        {200, 4, true, 1024},  {16, 3, true, 4096},  {32, 3, true, 1024},  {16, 2, true, 4096},
        {16, 4, false, 4096},
    };
    for (const Case& c : cases) {
        Disk disk;
        Memory::g_peak = Memory::g_live;
        format(disk, c.mib, c.type, c.journal, c.block);
        // The formatter streams through one block: no large allocations.
        CHECK(Memory::g_peak - Memory::g_live <= 8u * 1024);
        const uint32_t compat = sb32(disk, 92), incompat = sb32(disk, 96), ro = sb32(disk, 100);
        const bool journalled = (compat & 0x4u) != 0;
        CHECK(journalled == (c.journal && c.type != 2));
        CHECK((compat & 0x10u) == 0);                           // no resize inode
        CHECK(sb32(disk, 224) == (journalled ? 8u : 0u));       // s_journal_inum
        CHECK(((incompat & 0x40u) != 0) == (c.type == 4));      // extents on ext4 only
        CHECK(((ro & 0x10u) != 0) == (c.type == 4));            // uninit_bg on ext4 only
        const uint32_t blocks = sb32(disk, 4), free_blocks = sb32(disk, 12);
        CHECK(free_blocks > 0 && free_blocks < blocks);
        CHECK(sb32(disk, 16) == sb32(disk, 0) - 11);            // all but the reserved inodes free
        // The volume mounts and reports the same free space it was made with.
        Mounted vol(disk);
        FsInfo info{};
        CHECK_OK(statfs("/", info));
        CHECK(info.free_bytes == static_cast<uint64_t>(free_blocks) * c.block);
        CHECK(contains(list("/"), "lost+found/"));
    }

    // 4 TiB with 1 KiB blocks: blocks_count is capped at 2^32 - 1 (no 64bit
    // feature), and the group descriptors of that many groups do not fit in a
    // group, so mkfs must refuse before writing anything. (The group count
    // used to be rounded up in 32 bits, wrapped to zero, and mkfs divided by
    // it and then reported success without a superblock.)
    {
        Disk huge;
        huge.bytes.assign(1u << 20, 0);
        huge.fail_writes_after = 0;          // any write is a failure
        const uint64_t sectors = (4ull << 40) / huge.sector_size;
        const int rc = zt_ext4_mkfs(&huge, disk_read, disk_write, sectors, huge.sector_size,
                                    4, 1, 1024);
        CHECK(rc != 0);
        CHECK(!huge.failed_any);
    }
}

// The kernel's path: FS::format_ext4() -> Ext4Vfs::format() on a VFS device.
void test_driver_format() {
    std::puts("driver format");
    Disk disk;
    disk.bytes.assign(600u << 20, 0xC3);   // old contents everywhere: nothing may depend on zeroes
    const int id = add_disk("fmt", disk);
    const uint8_t uuid[16] = {1, 2, 3, 4, 5, 6, 0x47, 8, 0x89, 10, 11, 12, 13, 14, 15, 16};
    Memory::g_peak = Memory::g_live;
    CHECK_OK(FS::Ext4Vfs::format(id, uuid));
    CHECK(Memory::g_peak - Memory::g_live <= 8u * 1024);      // streams: a few KiB at most
    CHECK(std::memcmp(disk.bytes.data() + 1024 + 104, uuid, 16) == 0);
    CHECK(sb32(disk, 24) == 2);                                // 4 KiB blocks above 512 MiB
    CHECK((sb32(disk, 92) & 0x4u) != 0);                       // journalled
    CHECK(FS::Ext4Vfs::ops.probe(id));
    CHECK_OK(mount(id, "/", "ext4"));
    CHECK_ERR(FS::Ext4Vfs::format(id, uuid), Error::Busy);     // never under a mounted volume
    CHECK_OK(put("/after_format", make_data(70000, 4)));
    CHECK(content_is("/after_format", make_data(70000, 4)));
    CHECK_OK(unmount("/"));
    CHECK(unregister_block_device(id));

    // A size limit leaves the rest of the device alone (the kernel keeps the
    // last MiB of a disk for a GPT backup header).
    {
        Disk sized;
        sized.bytes.assign(80u << 20, 0x5A);
        const int sid = add_disk("fmtsize", sized);
        CHECK_OK(FS::Ext4Vfs::format(sid, nullptr, (80u << 20) - (1u << 20)));
        CHECK(static_cast<uint64_t>(sb32(sized, 4)) * (1024u << sb32(sized, 24)) <= (79u << 20));
        bool tail_untouched = true;
        for (size_t i = (79u << 20); i < sized.bytes.size(); ++i) tail_untouched &= sized.bytes[i] == 0x5A;
        CHECK(tail_untouched);
        CHECK(unregister_block_device(sid));
    }

    // Read-only and missing devices are refused without writing.
    const int ro = add_disk("fmtro", disk, /*read_only=*/true);
    CHECK_ERR(FS::Ext4Vfs::format(ro, nullptr), Error::ReadOnly);
    CHECK(unregister_block_device(ro));
    CHECK_ERR(FS::Ext4Vfs::format(12345, nullptr), Error::NoDevice);

    // Too small to hold a volume.
    Disk tiny;
    tiny.bytes.assign(32u << 10, 0);
    const int small = add_disk("fmttiny", tiny);
    CHECK(FS::Ext4Vfs::format(small, nullptr) != Error::Ok);
    CHECK(unregister_block_device(small));

    const std::string e2fsck = find_e2fsck();
    if (!e2fsck.empty()) {
        const char* tmp = std::getenv("TMPDIR");
        const std::string image = std::string(tmp != nullptr && tmp[0] != '\0' ? tmp : "/tmp") +
                                  "/zanop_format_test.img";
        CHECK(save_image(disk, image));
        CHECK(e2fsck_clean(e2fsck, image));
        std::remove(image.c_str());
    }
}

void test_mkfs_e2fsck() {
    std::puts("mkfs vs e2fsck");
    const std::string e2fsck = find_e2fsck();
    if (e2fsck.empty()) {
        std::puts("  SKIPPED: no e2fsck (install e2fsprogs or set $E2FSCK)");
        return;
    }
    struct Case { unsigned mib; int type; bool journal; unsigned block; };
    const Case cases[] = {
        {64, 4, true, 4096},   {16, 4, true, 1024},  {8, 4, true, 4096},   {300, 4, true, 4096},
        {200, 4, true, 1024},  {16, 3, true, 4096},  {32, 3, true, 1024},  {16, 2, true, 4096},
        {16, 4, false, 4096},
    };
    const char* tmp = std::getenv("TMPDIR");
    const std::string image = std::string(tmp != nullptr && tmp[0] != '\0' ? tmp : "/tmp") +
                              "/zanop_mkfs_test.img";
    for (const Case& c : cases) {
        std::printf("  ext%d %u MiB, %u-byte blocks%s\n", c.type, c.mib, c.block,
                    c.journal ? ", journal" : "");
        Disk disk;
        format(disk, c.mib, c.type, c.journal, c.block);
        CHECK(save_image(disk, image));
        CHECK(e2fsck_clean(e2fsck, image));

        // Mount (journal start on ext3/ext4), write across several groups,
        // unmount; the result must still be clean.
        {
            Mounted vol(disk);
            CHECK_OK(mkdir("/docs"));
            CHECK_OK(mkdir("/docs/empty"));
            CHECK_OK(put("/docs/big", make_data(3u << 20, 31)));
            for (int i = 0; i < 150; ++i) {   // past one directory block: htree
                const std::string name = "/docs/file_with_a_long_name_" + std::to_string(i);
                CHECK_OK(put(name.c_str(), make_data(static_cast<size_t>(i * 13), static_cast<unsigned>(i))));
            }
            CHECK_OK(put("/lost+found/x", make_data(10, 1)));
            CHECK_OK(unlink("/lost+found/x"));
            CHECK_OK(unlink("/docs/file_with_a_long_name_7"));
        }
        CHECK(save_image(disk, image));
        CHECK(e2fsck_clean(e2fsck, image));
        {
            Mounted vol(disk, "hd0", MOUNT_READ_ONLY);
            CHECK(content_is("/docs/big", make_data(3u << 20, 31)));
            CHECK(content_is("/docs/file_with_a_long_name_149", make_data(149 * 13, 149)));
        }
    }
    std::remove(image.c_str());
}

// Reads a whole image file into `disk`; false when it cannot be read.
bool load_disk_image(const char* path, Disk& disk) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    const bool ok = std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) == disk.bytes.size();
    std::fclose(file);
    return ok;
}

// fcheck on a host-made image: exit 0 when it reports nothing at all, 1 when
// it reports errors or warnings, 2 when the image cannot be read. With
// --expect-errors the meaning of 0 and 1 is swapped (for corrupted images).
int check_image(const char* path, bool expect_errors) {
    Disk disk;
    if (!load_disk_image(path, disk)) {
        std::printf("cannot read %s\n", path);
        return 2;
    }
    const FS::Ext4Check::Report r = run_check(disk, "img");
    for (const std::string& line : g_findings) std::printf("  %s\n", line.c_str());
    std::printf("fcheck %s: %u errors, %u warnings, %u/%u groups, block size %u, checksums %s, "
                "%llu/%llu blocks free, %u/%u inodes free\n",
                path, r.errors, r.warnings, r.groups_checked, r.groups, r.block_size, r.checksum,
                (unsigned long long)r.blocks_free, (unsigned long long)r.blocks_total,
                r.inodes_free, r.inodes_total);
    const bool clean = r.superblock_found && r.errors == 0 && r.warnings == 0;
    if (expect_errors) return r.errors != 0 ? 0 : 1;
    return clean ? 0 : 1;
}

// ---- interop: host-made image ------------------------------------------------
// tools/ci-ext4-interop.sh builds the image with mke2fs -d from a tree holding
//   hello.txt                 "hello from mke2fs\n"
//   dir/nested.bin            200000 bytes of pattern(i, 7)
//   many/f0 .. many/f299      f<i>: i bytes of pattern(j, i)
// and adds extended attributes with debugfs (text_pattern() values):
//   hello.txt      user.host_small = "hi"                     (in the inode)
//   dir/nested.bin user.host_big = text_pattern(700, 1)       (attribute block)
//   many/f3        security.host = "sec", trusted.host = "tru"
//   many/f1, f2, f4, f5   one shared block (h_refcount 4) with
//                         user.shared = text_pattern(300, 2)
void check_host_xattrs() {
    CHECK(xattr_value("/hello.txt", "user.host_small") == "hi");
    CHECK(xattr_value("/dir/nested.bin", "user.host_big") == text_pattern(700, 1));
    CHECK(xattr_value("/many/f3", "security.host") == "sec");
    CHECK(xattr_value("/many/f3", "trusted.host") == "tru");
    CHECK(xattr_names("/many/f3").size() == 2);
    for (const char* path : {"/many/f1", "/many/f2", "/many/f4", "/many/f5"}) {
        CHECK(xattr_value(path, "user.shared") == text_pattern(300, 2));
        CHECK(xattr_names(path).size() == 1);
    }
    CHECK(xattr_names("/many/f0").empty());
}

int verify_image(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        std::printf("cannot open %s\n", path);
        return 2;
    }
    Disk disk;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    if (std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) != disk.bytes.size()) return 2;
    std::fclose(file);

    VFS::register_filesystem(&FS::Ext4Vfs::ops);
    Mounted vol(disk, "img", MOUNT_READ_ONLY);
    const std::string hello = "hello from mke2fs\n";
    CHECK(content_is("/hello.txt", std::vector<uint8_t>(hello.begin(), hello.end())));
    CHECK(content_is("/dir/nested.bin", make_data(200000, 7)));
    CHECK(list("/many").size() == 300);
    FsInfo space{};
    CHECK_OK(statfs("/", space));
    CHECK(space.total_bytes > 0 && space.free_bytes > 0 && space.free_bytes <= space.total_bytes);
    for (int i = 0; i < 300; ++i) {
        const std::string name = "/many/f" + std::to_string(i);
        CHECK(content_is(name.c_str(), make_data(static_cast<size_t>(i), static_cast<unsigned>(i))));
    }
    check_host_xattrs();
    vol.finish();
    std::printf("verify-image: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

// Mounts a host-made image read-write, adds, rewrites and removes files, and
// writes the image back for e2fsck. Exercises the journal paths of a real
// mke2fs volume.
int modify_image(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return 2;
    Disk disk;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    if (std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) != disk.bytes.size()) return 2;
    std::fclose(file);

    VFS::register_filesystem(&FS::Ext4Vfs::ops);
    {
        Mounted vol(disk, "img");
        const std::string hello = "hello from mke2fs\n";
        CHECK(content_is("/hello.txt", std::vector<uint8_t>(hello.begin(), hello.end())));
        check_host_xattrs();
        CHECK_OK(mkdir("/added"));
        CHECK_OK(mkdir("/empty"));          // never gets an entry: its checksums must still be right
        CHECK_OK(mkdir("/added/also_empty"));
        CHECK_OK(put("/added/big", make_data(4u << 20, 21)));
        for (int i = 0; i < 400; ++i) {   // grows the directory past one block: htree
            const std::string name = "/added/file_number_" + std::to_string(i);
            CHECK_OK(put(name.c_str(), make_data(static_cast<size_t>(i), static_cast<unsigned>(i))));
        }
        CHECK_OK(put("/hello.txt", make_data(5000, 22)));
        CHECK_OK(unlink("/dir/nested.bin"));
        CHECK_OK(truncate("/added/big", 1u << 20));
        for (int i = 0; i < 400; i += 2) {
            const std::string name = "/added/file_number_" + std::to_string(i);
            CHECK_OK(unlink(name.c_str()));
        }

        // Extended attributes: the host's, then new ones (checked with
        // debugfs ea_list/ea_get and e2fsck by tools/ci-ext4-interop.sh).
        CHECK_OK(unlink("/many/f5"));                    // shared block: one reference less
        CHECK_OK(set_xattr("/many/f2", "user.shared", "changed"));   // leaves the shared block
        CHECK_OK(set_xattr("/many/f4", "user.extra", text_pattern(300, 5)));   // copy-on-write
        CHECK_OK(set_xattr("/hello.txt", "user.host_small", "HI", XATTR_REPLACE));
        CHECK_OK(put("/added/xattrs", make_data(10, 9)));
        CHECK_OK(set_xattr("/added/xattrs", "user.inode", "small"));
        CHECK_OK(set_xattr("/added/xattrs", "user.block", text_pattern(600, 7)));
        CHECK_OK(set_xattr("/added/xattrs", "trusted.t", "x"));
        CHECK_OK(set_xattr("/added/xattrs", "user.gone", text_pattern(100, 8)));
        CHECK_OK(removexattr("/added/xattrs", "user.gone"));
        CHECK_OK(set_xattr("/added", "user.dir", "d"));
    }
    {
        Mounted vol(disk, "img", MOUNT_READ_ONLY);
        CHECK(content_is("/hello.txt", make_data(5000, 22)));
        CHECK(content_is("/added/big", make_data(1u << 20, 21)));
        CHECK(list("/added").size() == 203);   // 200 numbered files, also_empty, big, xattrs
        CHECK(content_is("/added/file_number_399", make_data(399, 399)));
        CHECK(xattr_value("/many/f1", "user.shared") == text_pattern(300, 2));
        CHECK(xattr_value("/many/f2", "user.shared") == "changed");
        CHECK(xattr_value("/many/f4", "user.shared") == text_pattern(300, 2));
        CHECK(xattr_value("/many/f4", "user.extra") == text_pattern(300, 5));
        CHECK(xattr_value("/hello.txt", "user.host_small") == "HI");
        CHECK(xattr_value("/added/xattrs", "user.block") == text_pattern(600, 7));
        CHECK(xattr_names("/added/xattrs").size() == 3);
        CHECK(xattr_value("/added", "user.dir") == "d");
    }
    std::FILE* out = std::fopen(path, "wb");
    if (out == nullptr) return 2;
    std::fwrite(disk.bytes.data(), 1, disk.bytes.size(), out);
    std::fclose(out);
    std::printf("modify-image: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

// Mounts a host-made (mke2fs, journalled) image read-write, writes files and
// directories, then unmounts it the way the kernel's `umount` and shutdown do
// and writes it back; tools/ci-ext4-interop.sh then runs e2fsck -fn on it.
// With `unmount` false the image is written back while still mounted, i.e.
// what a power-off without unmount leaves on the disk (the e2fsck control).
int unmount_image(const char* path, bool unmount) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return 2;
    Disk disk;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    if (std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) != disk.bytes.size()) return 2;
    std::fclose(file);

    VFS::register_filesystem(&FS::Ext4Vfs::ops);
    const int id = add_disk("img", disk);
    CHECK_OK(mount(id, "/", "ext4"));
    CHECK(sb_needs_recovery(disk));             // the journal is running
    CHECK_OK(mkdir("/shutdown"));
    CHECK_OK(put("/shutdown/big", make_data(6u << 20, 41)));
    for (int i = 0; i < 150; ++i) {
        const std::string name = "/shutdown/f" + std::to_string(i);
        CHECK_OK(put(name.c_str(), make_data(static_cast<size_t>(i) * 37, static_cast<unsigned>(i))));
    }
    for (int i = 0; i < 150; i += 3) {
        const std::string name = "/shutdown/f" + std::to_string(i);
        CHECK_OK(unlink(name.c_str()));
    }
    CHECK_OK(unlink("/hello.txt"));
    if (unmount) {
        CHECK_OK(unmount_like_kernel());
        CHECK(mount_count() == 0);
        CHECK(!sb_needs_recovery(disk));
        CHECK(sb_clean(disk));
    }
    std::FILE* out = std::fopen(path, "wb");
    if (out == nullptr) return 2;
    std::fwrite(disk.bytes.data(), 1, disk.bytes.size(), out);
    std::fclose(out);
    std::printf("unmount-image (%s): %d checks, %d failures, sb free blocks %llu inodes %u\n",
                unmount ? "unmounted" : "left mounted", g_checks, g_failures,
                (unsigned long long)sb_free_blocks(disk), sb_free_inodes(disk));
    return g_failures == 0 ? 0 : 1;
}

// ---- journal replay after a crash --------------------------------------------
// A series of journalled operations runs once against a recording disk (every
// block write is logged, see Disk::record). The disk as it would be after a
// power cut following write N is the starting image plus the first N logged
// writes; nothing written later reaches it. For every N:
//   1. lwext4 mounts that image (the driver replays the journal) and the
//      volume must hold the result of every operation that had returned
//      before write N, plus possibly the one in flight, but nothing in
//      between: no operation half-applied;
//   2. after the driver's unmount, e2fsck -fn must find nothing to fix;
//   3. e2fsck replays the journal of the same crashed image instead, must
//      also leave a clean volume, and the driver (read-only) must see exactly
//      the tree lwext4's replay produced.
// The drive has no write cache, so the write order is what reaches the medium.

struct Node {
    bool dir = false;
    std::vector<uint8_t> data;
    bool operator==(const Node& other) const { return dir == other.dir && data == other.data; }
    bool operator!=(const Node& other) const { return !(*this == other); }
};
using Tree = std::map<std::string, Node>;

// Every directory and file of the mounted volume, with file contents.
// lost+found (made by mke2fs, never touched) is left out.
bool read_tree(const std::string& dir, Tree& out) {
    for (const std::string& name : list(dir.c_str())) {
        const bool is_dir = !name.empty() && name.back() == '/';
        const std::string path = (dir == "/" ? "/" : dir + "/") + (is_dir ? name.substr(0, name.size() - 1) : name);
        if (path == "/lost+found") continue;
        Node node;
        node.dir = is_dir;
        if (!is_dir) {
            Stat st{};
            if (stat(path.c_str(), st) != Error::Ok) return false;
            node.data.resize(static_cast<size_t>(st.size));
            usize done = 0;
            if (st.size != 0 && (read(path.c_str(), 0, node.data.data(), node.data.size(), done) != Error::Ok ||
                                 done != st.size)) return false;
        }
        out[path] = node;
        if (is_dir && !read_tree(path, out)) return false;
    }
    return true;
}

void print_tree_diff(const Tree& got, const Tree& want) {
    for (const auto& entry : want) {
        const auto it = got.find(entry.first);
        if (it == got.end()) std::printf("      missing  %s\n", entry.first.c_str());
        else if (it->second.dir != entry.second.dir) std::printf("      type     %s\n", entry.first.c_str());
        else if (it->second != entry.second)
            std::printf("      content  %s (%zu bytes, want %zu)\n", entry.first.c_str(), it->second.data.size(),
                        entry.second.data.size());
    }
    for (const auto& entry : got) {
        if (want.find(entry.first) == want.end()) std::printf("      extra    %s\n", entry.first.c_str());
    }
}

bool save_image(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::FILE* out = std::fopen(path.c_str(), "wb");
    if (out == nullptr) return false;
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size();
    return std::fclose(out) == 0 && ok;
}

bool load_image(const std::string& path, std::vector<uint8_t>& bytes) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return false;
    std::fseek(file, 0, SEEK_END);
    const size_t size = static_cast<size_t>(std::ftell(file));
    if (bytes.size() != size) bytes.resize(size);
    std::fseek(file, 0, SEEK_SET);
    const bool ok = std::fread(bytes.data(), 1, bytes.size(), file) == bytes.size();
    std::fclose(file);
    return ok;
}

// Runs a host tool with its output in `log`; returns its exit status (-1 if it
// did not exit normally).
int run_tool(const std::string& command, const std::string& log) {
    // Decoded by hand: <sys/wait.h> would pull in POSIX truncate/rmdir/unlink,
    // which clash with the VFS functions of the same names on glibc.
    const int status = std::system((command + " >'" + log + "' 2>&1").c_str());
    if (status == -1 || (status & 0x7f) != 0) return -1;
    return (status >> 8) & 0xff;
}

void print_log(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "r");
    if (file == nullptr) return;
    char line[256];
    for (int i = 0; i < 40 && std::fgets(line, sizeof(line), file) != nullptr; ++i) std::printf("      | %s", line);
    std::fclose(file);
}

struct CrashOp {
    const char* name;
    std::function<bool()> run;          // through the driver
    std::function<void(Tree&)> apply;   // the same change, on the model
};

bool op_write(const char* path, const std::vector<uint8_t>& data, uint64_t offset) {
    return put(path, data, offset) == Error::Ok;
}

void model_write(Tree& tree, const std::string& path, const std::vector<uint8_t>& data, size_t offset) {
    Node& node = tree[path];
    if (node.data.size() < offset + data.size()) node.data.resize(offset + data.size(), 0);
    std::memcpy(node.data.data() + offset, data.data(), data.size());
}

void model_rename(Tree& tree, const std::string& from, const std::string& to) {
    tree[to] = tree[from];
    tree.erase(from);
}

// Sets s_sequence, the id of the next journal transaction, in the jbd2
// superblock of a cleanly unmounted image (found by its magic and block type;
// a fresh or cleanly unmounted log holds no other block that starts like it).
// Returns false if there is no such superblock or it has a checksum (which
// this would invalidate).
bool set_journal_sequence(std::vector<uint8_t>& bytes, uint32_t sequence) {
    auto be32 = [&](size_t at) {
        return static_cast<uint32_t>(bytes[at]) << 24 | static_cast<uint32_t>(bytes[at + 1]) << 16 |
               static_cast<uint32_t>(bytes[at + 2]) << 8 | bytes[at + 3];
    };
    size_t found = 0, count = 0;
    for (size_t at = 0; at + 1024 <= bytes.size(); at += 1024) {
        if (be32(at) == 0xC03B3998u && (be32(at + 4) == 3 || be32(at + 4) == 4)) {
            found = at;
            ++count;
        }
    }
    const uint32_t csum_features = 0x8 | 0x10;   // JBD2 incompat CSUM_V2, CSUM_V3
    if (count != 1 || (be32(found + 4) == 4 && (be32(found + 0x28) & csum_features) != 0)) return false;
    for (int i = 0; i < 4; ++i) bytes[found + 24 + i] = static_cast<uint8_t>(sequence >> (24 - 8 * i));
    return true;
}

// How the sweep's starting volume is made (see crash_sweep_once).
enum class SweepStart { First, Warm, Wrap };

// One sweep from the clean image `fresh` (mke2fs output). With
// SweepStart::Warm the series also runs once on /warm in a session of its own
// before the recorded one (see below); otherwise the recorded session follows
// the setup directly. The two leave different journal and block-cache
// histories behind, and some bugs show only in one of them. SweepStart::Wrap
// is First with the journal's next transaction id set just below 2^32, so the
// ids of the recorded session wrap around to 0 part-way through.
void crash_sweep_once(const std::vector<uint8_t>& fresh, const std::string& work, SweepStart how) {
    const bool warm = how == SweepStart::Warm;
    Disk base;
    base.bytes = fresh;

    // The operations under test, rooted at `at` ("" or "/warm"), through the
    // driver as the kernel issues them. (Rename goes to lwext4 directly: the
    // VFS has none yet; "/z0" is the driver's lwext4 mount point.)
    const std::vector<uint8_t> d_new = make_data(6000, 10), d_app = make_data(7000, 11),
                               d_inner = make_data(20000, 12), d_keep = make_data(100, 13);
    auto make_ops = [&](const std::string& at) {
        const std::string p_new = at + "/new", p_app = at + "/app", p_dir1 = at + "/dir1",
                          p_inner = at + "/dir1/inner", p_old = at + "/old", p_moved = at + "/dir1/moved",
                          p_victim = at + "/victim", p_sub = at + "/dir1/sub", p_new2 = at + "/new2",
                          p_gone = at + "/dir0/gone", p_keep = at + "/keep";
        return std::vector<CrashOp>{
            {"create /new", [=] { return op_write(p_new.c_str(), d_new, 0); },
             [=](Tree& t) { model_write(t, p_new, d_new, 0); }},
            {"append /app", [=] { return op_write(p_app.c_str(), d_app, 1000); },
             [=](Tree& t) { model_write(t, p_app, d_app, 1000); }},
            {"mkdir /dir1", [=] { return mkdir(p_dir1.c_str()) == Error::Ok; },
             [=](Tree& t) { t[p_dir1].dir = true; }},
            {"create /dir1/inner", [=] { return op_write(p_inner.c_str(), d_inner, 0); },
             [=](Tree& t) { model_write(t, p_inner, d_inner, 0); }},
            {"rename /old -> /dir1/moved",
             [=] { return zt_ext4_rename(("/z0" + p_old).c_str(), ("/z0" + p_moved).c_str()) == 0; },
             [=](Tree& t) { model_rename(t, p_old, p_moved); }},
            {"unlink /victim", [=] { return unlink(p_victim.c_str()) == Error::Ok; },
             [=](Tree& t) { t.erase(p_victim); }},
            {"mkdir /dir1/sub", [=] { return mkdir(p_sub.c_str()) == Error::Ok; },
             [=](Tree& t) { t[p_sub].dir = true; }},
            {"rename /new -> /new2",
             [=] { return zt_ext4_rename(("/z0" + p_new).c_str(), ("/z0" + p_new2).c_str()) == 0; },
             [=](Tree& t) { model_rename(t, p_new, p_new2); }},
            {"unlink /dir0/gone", [=] { return unlink(p_gone.c_str()) == Error::Ok; },
             [=](Tree& t) { t.erase(p_gone); }},
            {"append /keep (unaligned)", [=] { return op_write(p_keep.c_str(), d_keep, 5000); },
             [=](Tree& t) { model_write(t, p_keep, d_keep, 5000); }},
            {"rmdir /dir1/sub", [=] { return rmdir(p_sub.c_str()) == Error::Ok; },
             [=](Tree& t) { t.erase(p_sub); }},
        };
    };
    const std::vector<CrashOp> ops = make_ops("");

    // The starting volume. Session 1 lays out the files under / (and under
    // /warm); with `warm`, session 2 runs the whole series on /warm. Both unmount
    // cleanly. Session 2 leaves its transactions in the log in the very
    // shape the recorded run will write them, so a journal that reused
    // transaction ids across sessions would find stale commit blocks lined
    // up with the new transactions (as lwext4 did, see jbd_journal_start()).
    Tree start;
    {
        Mounted vol(base, "setup");
        const struct { const char* path; size_t size; unsigned seed; } files[] = {
            {"/keep", 5000, 1}, {"/app", 1000, 2}, {"/victim", 9000, 3}, {"/old", 3000, 4}, {"/dir0/gone", 100, 5},
        };
        if (warm) {
            CHECK_OK(mkdir("/warm"));
            start["/warm"].dir = true;
        }
        for (const std::string at : {"", "/warm"}) {
            if (!warm && !at.empty()) continue;
            CHECK_OK(mkdir((at + "/dir0").c_str()));
            start[at + "/dir0"].dir = true;
            for (const auto& file : files) {
                CHECK_OK(put((at + file.path).c_str(), make_data(file.size, file.seed)));
                start[at + file.path].data = make_data(file.size, file.seed);
            }
        }
    }
    if (warm) {
        Mounted vol(base, "setup");
        for (const CrashOp& op : make_ops("/warm")) {
            CHECK(op.run());
            op.apply(start);
        }
    }

    if (how == SweepStart::Wrap) {
        // Five transactions before the wrap: it falls among the first operations.
        const bool set = set_journal_sequence(base.bytes, 0xFFFFFFFBu);
        if (!set) std::printf("FAIL cannot find (or cannot change) the journal superblock\n");
        CHECK(set);
    }

    // states[k]: the volume once the first k operations have returned.
    std::vector<Tree> states(1, start);
    for (const CrashOp& op : ops) {
        states.push_back(states.back());
        op.apply(states.back());
    }

    // One recorded run: mount (journal start), the operations, unmount.
    std::vector<Disk::Write> log;
    std::vector<size_t> done_at;       // log size when operation i returned
    {
        Disk live;
        live.bytes = base.bytes;
        live.record = &log;
        Mounted vol(live, "live");
        for (const CrashOp& op : ops) {
            const bool ran = op.run();
            if (!ran) std::printf("FAIL live run: %s\n", op.name);
            CHECK(ran);
            done_at.push_back(log.size());
        }
        Tree tree;
        CHECK(read_tree("/", tree) && tree == states.back());
    }
    const size_t total = log.size();
    if (std::getenv("ZT_CRASH_LOG") != nullptr) {
        size_t next_op = 0;
        for (size_t i = 0; i < total; ++i) {
            while (next_op < done_at.size() && done_at[next_op] == i) std::printf("  -- %s done\n", ops[next_op++].name);
            std::printf("  write %zu: byte %llu block4k %llu len %zu\n", i, (unsigned long long)log[i].at,
                        (unsigned long long)(log[i].at / 4096), log[i].data.size());
        }
    }
    std::printf("crash sweep (%s): %zu operations, %zu block writes (mount, operations, unmount)\n",
                warm ? "after a warm-up session"
                     : how == SweepStart::Wrap ? "transaction ids wrapping past 2^32" : "first session",
                ops.size(), total);

    const std::string img_lwext4 = work + "/crash_lwext4.img", img_e2fsck = work + "/crash_e2fsck.img",
                      tool_log = work + "/tool.log";
    std::vector<uint8_t> image = base.bytes;
    // Allocated once: a 16 MiB vector built and freed per crash point costs
    // seconds in this unoptimised build.
    Disk replayed, by_host;
    replayed.bytes = image;
    by_host.bytes = image;
    int bad_points = 0;
    for (size_t n = 0; n <= total; ++n) {
        if (n > 0) std::memcpy(image.data() + log[n - 1].at, log[n - 1].data.data(), log[n - 1].data.size());
        if (const char* keep = std::getenv("ZT_CRASH_SAVE")) {   // debugging: keep that crashed image
            if (std::strtoul(keep, nullptr, 10) == n) save_image(work + "/crash_" + std::to_string(n) + ".img", image);
        }
        size_t completed = 0;
        while (completed < done_at.size() && done_at[completed] <= n) ++completed;
        const int failures_before = g_failures;
        const bool verbose = bad_points < 8 || std::getenv("ZT_CRASH_VERBOSE") != nullptr;
        auto fail = [&](const char* what) {
            ++g_failures;
            if (verbose) {
                std::printf("FAIL crash after write %zu/%zu (%zu ops done, next: %s): %s\n", n, total, completed,
                            completed < ops.size() ? ops[completed].name : "unmount", what);
            }
        };

        // 1. lwext4 replays the journal when the driver mounts the volume.
        std::memcpy(replayed.bytes.data(), image.data(), image.size());
        Tree by_lwext4;
        bool read_ok = false;
        {
            Error mounted = Error::Ok;
            Mounted vol(replayed, "crash", 0, &mounted);
            ++g_checks;
            if (mounted != Error::Ok) {
                fail("the driver cannot mount (replay) the crashed volume");
                continue;
            }
            read_ok = read_tree("/", by_lwext4);
        }
        ++g_checks;
        if (!read_ok) fail("cannot read the tree back after the replay");
        const bool before = by_lwext4 == states[completed];
        const bool after = completed < ops.size() && by_lwext4 == states[completed + 1];
        ++g_checks;
        if (read_ok && !before && !after) {
            fail("the replayed volume matches neither the state before nor after the operation in flight");
            if (verbose) print_tree_diff(by_lwext4, states[completed]);
        }

        // 2. ... and leaves a volume e2fsck calls clean.
        ++g_checks;
        if (!save_image(img_lwext4, replayed.bytes)) {
            fail("cannot write the image");
        } else if (run_tool("e2fsck -fn '" + img_lwext4 + "'", tool_log) != 0) {
            fail("e2fsck -fn finds errors after the lwext4 replay");
            if (verbose) print_log(tool_log);
        }

        // 3. e2fsck replays the same crashed image; the result must agree.
        ++g_checks;
        bool fixed = false;
        if (!save_image(img_e2fsck, image)) {
            fail("cannot write the image");
        } else {
            const int replay = run_tool("e2fsck -E journal_only -y '" + img_e2fsck + "'", tool_log);
            if (replay != 0 && replay != 1) {
                fail("e2fsck cannot replay the journal");
                if (verbose) print_log(tool_log);
            } else if (run_tool("e2fsck -fn '" + img_e2fsck + "'", tool_log) != 0) {
                fail("e2fsck -fn finds errors after e2fsck's own replay");
                if (verbose) print_log(tool_log);
            } else if (!load_image(img_e2fsck, by_host.bytes)) {
                fail("cannot read the image back");
            } else {
                fixed = true;
            }
        }
        if (fixed) {
            Tree tree;
            Error mounted = Error::Ok;
            {
                Mounted vol(by_host, "fixed", MOUNT_READ_ONLY, &mounted);
                if (mounted == Error::Ok && !read_tree("/", tree)) mounted = Error::Io;
            }
            ++g_checks;
            if (mounted != Error::Ok) {
                fail("the driver cannot read the volume e2fsck replayed");
            } else if (tree != by_lwext4) {
                fail("e2fsck's replay and lwext4's replay disagree");
                if (verbose) print_tree_diff(tree, by_lwext4);
            }
        }
        if (g_failures != failures_before) ++bad_points;
    }
    std::remove(img_lwext4.c_str());
    std::remove(img_e2fsck.c_str());
    std::remove(tool_log.c_str());
    std::printf("crash sweep: %zu crash points, %d bad\n", total + 1, bad_points);
}

int crash_sweep(const char* image_path, const char* work_dir) {
    VFS::register_filesystem(&FS::Ext4Vfs::ops);
    std::vector<uint8_t> fresh;
    if (!load_image(image_path, fresh)) {
        std::printf("cannot read %s\n", image_path);
        return 2;
    }
    crash_sweep_once(fresh, work_dir, SweepStart::First);
    crash_sweep_once(fresh, work_dir, SweepStart::Warm);
    crash_sweep_once(fresh, work_dir, SweepStart::Wrap);
    std::printf("crash-sweep: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

// Sets extended attributes on a fresh host-made image (one made without the
// ext_attr feature, which the driver must then turn on) and writes it back
// for debugfs and e2fsck.
int xattr_image(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return 2;
    Disk disk;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    if (std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) != disk.bytes.size()) return 2;
    std::fclose(file);

    VFS::register_filesystem(&FS::Ext4Vfs::ops);
    {
        Mounted vol(disk, "img");
        CHECK_OK(put("/x", make_data(10, 1)));
        CHECK_OK(set_xattr("/x", "user.a", "1"));
        CHECK_OK(set_xattr("/x", "user.b", text_pattern(300, 4)));
        for (int i = 0; i < 40; ++i) {   // churn: values grow, shrink and move (fits 1 KiB blocks)
            const std::string name = "user.c" + std::to_string(i % 5);
            const size_t size = static_cast<size_t>(10 + (i * 37) % 90);
            CHECK_OK(set_xattr("/x", name.c_str(), text_pattern(size, static_cast<unsigned>(i))));
            if (i % 3 == 0) CHECK_OK(removexattr("/x", name.c_str()));
        }
        CHECK_OK(put("/y", make_data(10, 2)));
        CHECK_OK(set_xattr("/y", "user.only_block", text_pattern(400, 6)));
        CHECK_OK(put("/z", make_data(10, 3)));
        CHECK_OK(set_xattr("/z", "user.tmp", text_pattern(400, 6)));
        CHECK_OK(removexattr("/z", "user.tmp"));   // block allocated, then freed
    }
    std::FILE* out = std::fopen(path, "wb");
    if (out == nullptr) return 2;
    std::fwrite(disk.bytes.data(), 1, disk.bytes.size(), out);
    std::fclose(out);
    std::printf("xattr-image: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

} // namespace

// Probes (and probe-mounts) an image the way FS::init() does for a disk.
int probe_image(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return 2;
    Disk disk;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    if (std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) != disk.bytes.size()) return 2;
    std::fclose(file);
    VFS::register_filesystem(&FS::Ext4Vfs::ops);
    const int id = add_disk("img", disk);
    const bool probed = FS::Ext4Vfs::ops.probe(id);
    std::printf("probe: %s\n", probed ? "accepted" : "REJECTED");
    const Error mounted = mount(id, "/", "ext4");
    std::printf("mount: %s (heap live %lu, peak %lu bytes)\n", error_name(mounted), Memory::g_live, Memory::g_peak);
    if (mounted == Error::Ok) unmount("/");
    return probed && mounted == Error::Ok ? 0 : 1;
}

// Mounts an image read-write and tries to create a file, printing each result,
// then writes the image back to `path`.
int write_probe(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return 2;
    Disk disk;
    std::fseek(file, 0, SEEK_END);
    disk.bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::fseek(file, 0, SEEK_SET);
    if (std::fread(disk.bytes.data(), 1, disk.bytes.size(), file) != disk.bytes.size()) return 2;
    std::fclose(file);
    VFS::register_filesystem(&FS::Ext4Vfs::ops);
    const int id = add_disk("img", disk);
    const Error mounted = mount(id, "/", "ext4");
    std::printf("mount: %s (heap live %lu, peak %lu)\n", error_name(mounted), Memory::g_live, Memory::g_peak);
    if (mounted != Error::Ok) return 1;
    usize done = 0;
    const char text[] = "hello";
    const Error created = write("/write_probe.txt", 0, text, 5, done);
    std::printf("create+write: %s (%zu bytes)\n", error_name(created), done);
    const Error again = write("/write_probe.txt", 0, text, 5, done);
    std::printf("rewrite: %s\n", error_name(again));
    FsInfo info{};
    statfs("/", info);
    std::printf("statfs: total=%llu free=%llu\n", (unsigned long long)info.total_bytes, (unsigned long long)info.free_bytes);
    std::printf("heap: live %lu, peak %lu, largest single request %lu bytes\n", Memory::g_live, Memory::g_peak, Memory::g_max_request);
    std::printf("unmount: %s\n", error_name(unmount("/")));
    if (!save_image(disk, path)) { std::printf("cannot write %s back\n", path); return 2; }
    if (Memory::g_peak > 60000) { std::printf("FAIL: heap peak %lu exceeds the 60000 byte budget (ext4 must fit in the initial 100 KiB kernel heap)\n", Memory::g_peak); return 1; }
    return created == Error::Ok ? 0 : 1;
}

// Formats a new image file with lwext4's mkfs (ext4, journalled, block size
// picked by size), for checks with the reference tools.
int mkfs_image(const char* path, const char* mib) {
    const unsigned megabytes = static_cast<unsigned>(std::strtoul(mib, nullptr, 10));
    if (megabytes == 0) return 2;
    Disk disk;
    format(disk, megabytes, 4, true, 0);
    if (g_failures != 0) return 1;
    return save_image(disk, path) ? 0 : 2;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 4 && std::strcmp(argv[1], "--mkfs-image") == 0) return mkfs_image(argv[2], argv[3]);
    if (argc == 3 && std::strcmp(argv[1], "--write-probe") == 0) return write_probe(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "--probe-image") == 0) return probe_image(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "--verify-image") == 0) return verify_image(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "--check-image") == 0) return check_image(argv[2], false);
    if (argc == 4 && std::strcmp(argv[1], "--check-image") == 0 &&
        std::strcmp(argv[2], "--expect-errors") == 0) return check_image(argv[3], true);
    if (argc == 3 && std::strcmp(argv[1], "--modify-image") == 0) return modify_image(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "--xattr-image") == 0) return xattr_image(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "--unmount-image") == 0) return unmount_image(argv[2], true);
    if (argc == 3 && std::strcmp(argv[1], "--no-unmount-image") == 0) return unmount_image(argv[2], false);
    if (argc == 4 && std::strcmp(argv[1], "--crash-sweep") == 0) return crash_sweep(argv[2], argv[3]);

    CHECK_OK(register_filesystem(&FS::Ext4Vfs::ops));
    test_probe();
    test_mount_and_probe_by_vfs();
    test_basic_files();
    test_directories();
    test_metadata();
    test_persistence();
    test_unclean_volume();
    test_no_journal_volumes();
    test_mount_table_limits();
    test_unmount_all();
    test_full_disk();
    test_io_errors();
    test_driver_misuse();
    test_metadata_csum_seed();
    test_fcheck_crc();
    test_fcheck();
    test_mount_diagnostics();
    test_fcheck_journal_live();
    test_fcheck_group_bound();
    test_unmount_dead_disk();
    test_mkfs_layout();
    test_driver_format();
    test_mkfs_e2fsck();
    test_xattrs();

    std::printf("test_ext4: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
