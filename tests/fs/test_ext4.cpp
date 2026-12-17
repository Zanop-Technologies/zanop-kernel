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
//   test_ext4 --mkfs-image F MiB format a new MiB-sized image F with lwext4's mkfs
//                                (ext4, journalled; see tools/ci-ext4-interop.sh)
//
// The suite checks lwext4's mkfs output with e2fsck -fn when e2fsck is on the
// PATH (or named by $E2FSCK); without it those checks are skipped and say so.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../../src/fs/ext4_vfs.hpp"
#include "../../src/fs/vfs.hpp"

// The freestanding side allocates through Memory::allocate (kernel heap).
namespace Memory {
void* allocate(unsigned long size, unsigned long align);
void deallocate(void* ptr);
// Tracks live and peak bytes: the kernel heap is a fixed 100 KiB shared by
// everything, so how much a mounted volume holds matters (see test_heap_budget).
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
    Disk a, b, c;
    format(a, 8);
    format(b, 8);
    format(c, 8);
    const int ia = add_disk("va", a), ib = add_disk("vb", b), ic = add_disk("vc", c);
    CHECK_OK(mount(ia, "/", "ext4"));
    CHECK_OK(mkdir("/mnt"));
    CHECK_OK(mkdir("/mnt/b"));
    CHECK_OK(mount(ib, "/mnt/b", "ext4"));
    CHECK_OK(mkdir("/mnt/c"));
    CHECK_ERR(mount(ic, "/mnt/c", "ext4"), Error::TooMany);   // lwext4 is built for two volumes
    CHECK_ERR(mount(ia, "/mnt/c", "ext4"), Error::Busy);      // same device twice
    CHECK_OK(put("/mnt/b/file", make_data(100, 1)));
    CHECK(content_is("/mnt/b/file", make_data(100, 1)));
    Stat st{};
    CHECK_ERR(stat("/file", st), Error::NotFound);            // routed to the right volume
    CHECK_OK(unmount("/mnt/b"));
    CHECK_OK(mount(ic, "/mnt/c", "ext4"));                    // the slot is free again
    CHECK_OK(unmount("/mnt/c"));
    CHECK_OK(unmount("/"));
    CHECK(unregister_block_device(ia));
    CHECK(unregister_block_device(ib));
    CHECK(unregister_block_device(ic));
    CHECK(mount_count() == 0);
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
    }
    {
        Mounted vol(disk, "seed", MOUNT_READ_ONLY);
        CHECK(content_is("/seeded/big", make_data(1u << 20, 31)));
        CHECK(content_is("/seeded/entry_299", make_data(299 * 7, 299)));
        CHECK(list("/seeded").size() == 202);   // empty/, big, 200 entries
    }
    CHECK(save_file(image.c_str(), disk));
    const int fsck = run_quiet(e2fsck + " -fn '" + image + "'");
    CHECK(fsck == 0);
    if (fsck != 0) std::printf("  e2fsck -fn %s failed (exit %d); image kept\n", image.c_str(), fsck);
    else std::remove(image.c_str());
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

// ---- interop: host-made image ------------------------------------------------
// tools/ci-ext4-interop.sh builds the image with mke2fs -d from a tree holding
//   hello.txt                 "hello from mke2fs\n"
//   dir/nested.bin            200000 bytes of pattern(i, 7)
//   many/f0 .. many/f299      f<i>: i bytes of pattern(j, i)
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
    }
    {
        Mounted vol(disk, "img", MOUNT_READ_ONLY);
        CHECK(content_is("/hello.txt", make_data(5000, 22)));
        CHECK(content_is("/added/big", make_data(1u << 20, 21)));
        CHECK(list("/added").size() == 202);
        CHECK(content_is("/added/file_number_399", make_data(399, 399)));
    }
    std::FILE* out = std::fopen(path, "wb");
    if (out == nullptr) return 2;
    std::fwrite(disk.bytes.data(), 1, disk.bytes.size(), out);
    std::fclose(out);
    std::printf("modify-image: %d checks, %d failures\n", g_checks, g_failures);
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
    if (Memory::g_peak > 60000) { std::printf("FAIL: heap peak %lu exceeds the 60000 byte budget of the 100 KiB kernel heap\n", Memory::g_peak); return 1; }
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
    if (argc == 3 && std::strcmp(argv[1], "--modify-image") == 0) return modify_image(argv[2]);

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
    test_full_disk();
    test_io_errors();
    test_driver_misuse();
    test_metadata_csum_seed();
    test_mkfs_layout();
    test_driver_format();
    test_mkfs_e2fsck();

    std::printf("test_ext4: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
