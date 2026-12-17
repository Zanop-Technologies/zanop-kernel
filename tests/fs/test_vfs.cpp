// SPDX-License-Identifier: AGPL-3.0-or-later
// Host unit tests for the VFS core (src/fs/vfs.cpp): block-device registry,
// driver registry/probing, mount table, path routing and normalisation.
// A tiny in-memory filesystem ("memfs") stands in for a real driver.
#include <cassert>
#include <cstdio>
#include <cstring>

#include "../../src/fs/vfs.hpp"

using namespace VFS;

namespace {

// ---- fake block device ------------------------------------------------------
struct Disk {
    unsigned char sectors[16][512];
    unsigned reads = 0, writes = 0;
};

bool disk_read(void* ctx, u64 lba, u32 count, u8* buffer) {
    Disk* disk = static_cast<Disk*>(ctx);
    if (lba + count > 16) return false;
    ++disk->reads;
    std::memcpy(buffer, disk->sectors[lba], count * 512u);
    return true;
}

bool disk_write(void* ctx, u64 lba, u32 count, const u8* buffer) {
    Disk* disk = static_cast<Disk*>(ctx);
    if (lba + count > 16) return false;
    ++disk->writes;
    std::memcpy(disk->sectors[lba], buffer, count * 512u);
    return true;
}

int add_disk(const char* name, Disk& disk, const char* magic, u64 start_lba = 0,
             bool read_only = false) {
    std::memset(disk.sectors, 0, sizeof(disk.sectors));
    if (magic != nullptr) std::memcpy(disk.sectors[start_lba], magic, std::strlen(magic));
    BlockDevice device{};
    std::strncpy(device.name, name, sizeof(device.name) - 1);
    device.sector_size = 512;
    device.sector_count = 16 - start_lba;
    device.start_lba = start_lba;
    device.read_only = read_only;
    device.ctx = &disk;
    device.read = disk_read;
    device.write = disk_write;
    return register_block_device(device);
}

// ---- memfs: a flat in-memory filesystem used as a stand-in driver ----------
struct Node {
    bool used;
    bool dir;
    char path[PATH_MAX_LEN];
    unsigned char data[128];
    usize size;
    u16 mode;
};
struct MemFs {
    bool used;
    int device;
    const char* tag;
    Node nodes[16];
    unsigned syncs = 0;
};
MemFs memfs_pool[4];
unsigned memfs_unmounts = 0;

Node* find_node(MemFs* fs, const char* path) {
    for (Node& node : fs->nodes) {
        if (node.used && std::strcmp(node.path, path) == 0) return &node;
    }
    return nullptr;
}
Node* new_node(MemFs* fs, const char* path, bool dir) {
    for (Node& node : fs->nodes) {
        if (node.used) continue;
        node = Node{};
        node.used = true;
        node.dir = dir;
        node.mode = dir ? 0755 : 0644;
        std::strcpy(node.path, path);
        return &node;
    }
    return nullptr;
}

template <const char* Magic>
bool memfs_probe(int device) {
    u8 sector[512];
    if (!device_read(device, 0, 1, sector)) return false;
    return std::memcmp(sector, Magic, std::strlen(Magic)) == 0;
}

Error memfs_mount(int device, bool, void** out) {
    for (MemFs& fs : memfs_pool) {
        if (fs.used) continue;
        fs = MemFs{};
        fs.used = true;
        fs.device = device;
        new_node(&fs, "/", true);
        *out = &fs;
        return Error::Ok;
    }
    return Error::TooMany;
}
Error memfs_unmount(void* fs) {
    static_cast<MemFs*>(fs)->used = false;
    ++memfs_unmounts;
    return Error::Ok;
}
Error memfs_stat(void* fs, const char* path, Stat& out) {
    Node* node = find_node(static_cast<MemFs*>(fs), path);
    if (node == nullptr) return Error::NotFound;
    out = Stat{node->size, node->mode, 0, 0, node->dir};
    return Error::Ok;
}
Error memfs_readdir(void* fs, const char* path, usize index, DirEntry& out) {
    MemFs* mem = static_cast<MemFs*>(fs);
    Node* dir = find_node(mem, path);
    if (dir == nullptr) return Error::NotFound;
    if (!dir->dir) return Error::NotDirectory;
    char dir_prefix[PATH_MAX_LEN];
    std::snprintf(dir_prefix, sizeof(dir_prefix), "%s%s", path, std::strcmp(path, "/") == 0 ? "" : "/");
    const usize prefix = std::strlen(dir_prefix);
    usize seen = 0;
    for (Node& node : mem->nodes) {
        if (!node.used || std::strncmp(node.path, dir_prefix, prefix) != 0) continue;
        const char* tail = node.path + prefix;
        if (*tail == '\0' || std::strchr(tail, '/') != nullptr) continue;
        if (seen++ != index) continue;
        std::strcpy(out.name, tail);
        out.is_directory = node.dir;
        return Error::Ok;
    }
    return Error::NotFound;
}
Error memfs_read(void* fs, const char* path, u64 offset, void* buffer, usize length, usize& got) {
    Node* node = find_node(static_cast<MemFs*>(fs), path);
    if (node == nullptr) return Error::NotFound;
    if (node->dir) return Error::IsDirectory;
    if (offset >= node->size) return Error::Ok;
    got = length < node->size - offset ? length : node->size - offset;
    std::memcpy(buffer, node->data + offset, got);
    return Error::Ok;
}
Error memfs_write(void* fs, const char* path, u64 offset, const void* data, usize length,
                  usize& put) {
    MemFs* mem = static_cast<MemFs*>(fs);
    Node* node = find_node(mem, path);
    if (node == nullptr) node = new_node(mem, path, false);
    if (node == nullptr) return Error::NoSpace;
    if (node->dir) return Error::IsDirectory;
    if (offset + length > sizeof(node->data)) return Error::NoSpace;
    std::memcpy(node->data + offset, data, length);
    if (offset + length > node->size) node->size = offset + length;
    put = length;
    return Error::Ok;
}
Error memfs_mkdir(void* fs, const char* path) {
    MemFs* mem = static_cast<MemFs*>(fs);
    if (find_node(mem, path) != nullptr) return Error::Exists;
    return new_node(mem, path, true) != nullptr ? Error::Ok : Error::NoSpace;
}
Error memfs_unlink(void* fs, const char* path) {
    Node* node = find_node(static_cast<MemFs*>(fs), path);
    if (node == nullptr) return Error::NotFound;
    if (node->dir) return Error::IsDirectory;
    node->used = false;
    return Error::Ok;
}
Error memfs_sync(void* fs) {
    ++static_cast<MemFs*>(fs)->syncs;
    return Error::Ok;
}

constexpr char MAGIC_A[] = "MEMA";
constexpr char MAGIC_B[] = "MEMB";

FsOps make_ops(const char* name, bool (*probe)(int)) {
    FsOps ops{};
    ops.name = name;
    ops.probe = probe;
    ops.mount = memfs_mount;
    ops.unmount = memfs_unmount;
    ops.stat = memfs_stat;
    ops.readdir = memfs_readdir;
    ops.read = memfs_read;
    ops.write = memfs_write;
    ops.mkdir = memfs_mkdir;
    ops.unlink = memfs_unlink;
    ops.sync = memfs_sync;
    return ops;                    // truncate/rmdir/chmod/chown/statfs left unsupported
}
FsOps ops_a = make_ops("memA", memfs_probe<MAGIC_A>);
FsOps ops_b = make_ops("memB", memfs_probe<MAGIC_B>);

void fresh() {
    reset_for_tests();
    for (MemFs& fs : memfs_pool) fs = MemFs{};
    memfs_unmounts = 0;
}

bool normalizes_to(const char* input, const char* expected) {
    char out[PATH_MAX_LEN];
    return normalize_path(input, out, sizeof(out)) == Error::Ok && std::strcmp(out, expected) == 0;
}

// ---- tests ------------------------------------------------------------------

void test_normalize() {
    assert(normalizes_to("/", "/"));
    assert(normalizes_to("//", "/"));
    assert(normalizes_to("/a/b/c", "/a/b/c"));
    assert(normalizes_to("/a//b///c/", "/a/b/c"));
    assert(normalizes_to("/a/./b/.", "/a/b"));
    assert(normalizes_to("/a/b/../c", "/a/c"));
    assert(normalizes_to("/a/b/../../..", "/"));          // clamped at the root
    assert(normalizes_to("/../../x", "/x"));
    assert(normalizes_to("/.hidden/..x/x..", "/.hidden/..x/x.."));

    char out[PATH_MAX_LEN];
    assert(normalize_path("relative", out, sizeof(out)) == Error::Invalid);
    assert(normalize_path("", out, sizeof(out)) == Error::Invalid);
    assert(normalize_path(nullptr, out, sizeof(out)) == Error::Invalid);
    assert(normalize_path("/abc", out, 3) == Error::NameTooLong);   // does not fit
    char longname[NAME_MAX_LEN + 8];
    longname[0] = '/';
    std::memset(longname + 1, 'x', NAME_MAX_LEN + 5);
    longname[NAME_MAX_LEN + 6] = '\0';
    assert(normalize_path(longname, out, sizeof(out)) == Error::NameTooLong);
}

void test_block_devices() {
    fresh();
    Disk disk;
    const int id = add_disk("sda", disk, nullptr);
    assert(id >= 0 && block_device_count() == 1);
    assert(find_block_device("sda") == id && find_block_device("nope") == -1);
    assert(add_disk("sda", disk, nullptr) < 0);           // duplicate name

    u8 buffer[1024];
    assert(device_read(id, 0, 2, buffer));
    assert(!device_read(id, 15, 2, buffer));              // runs past the end
    assert(!device_read(id, 16, 1, buffer));
    assert(!device_read(id, 0, 0, buffer));
    assert(device_write(id, 3, 1, buffer));
    assert(disk.writes == 1);

    // start_lba is added to every access and shrinks the visible range.
    Disk offset_disk;
    const int part = add_disk("sdb1", offset_disk, "MEMA", 4);
    assert(block_device(part)->sector_count == 12);
    assert(device_read(part, 0, 1, buffer) && std::memcmp(buffer, "MEMA", 4) == 0);

    Disk ro_disk;
    const int ro = add_disk("cdrom", ro_disk, nullptr, 0, true);
    assert(!device_write(ro, 0, 1, buffer) && ro_disk.writes == 0);

    // Registry capacity.
    Disk spare[MAX_BLOCK_DEVICES];
    int added = 0;
    for (usize index = 0; index < MAX_BLOCK_DEVICES; ++index) {
        char name[16];
        std::snprintf(name, sizeof(name), "fill%zu", index);
        if (add_disk(name, spare[index], nullptr) >= 0) ++added;
    }
    assert(block_device_count() == MAX_BLOCK_DEVICES && added == int(MAX_BLOCK_DEVICES) - 3);

    assert(unregister_block_device(id));
    assert(block_device(id) == nullptr && !unregister_block_device(id));

    BlockDevice bad{};
    bad.sector_size = 512;
    bad.sector_count = 4;
    assert(register_block_device(bad) < 0);               // no name, no read hook
}

// A whole disk and a window into it share sectors: mounting both is refused.
void test_overlapping_devices_cannot_both_mount() {
    fresh();
    Disk disk;
    const int whole = add_disk("whole", disk, "MEMA");
    BlockDevice window = *block_device(whole);
    std::strncpy(window.name, "window", sizeof(window.name) - 1);
    window.start_lba = 1;
    window.sector_count = 15;
    const int part = register_block_device(window);
    Disk other;
    const int apart = add_disk("apart", other, "MEMA");
    assert(whole >= 0 && part >= 0 && apart >= 0);
    assert(register_filesystem(&ops_a) == Error::Ok);
    assert(mount(whole, "/") == Error::Ok);
    assert(mount(part, "/mnt") == Error::Busy);             // same sectors
    assert(mount(apart, "/mnt") == Error::NotFound);        // unrelated disk passes the overlap check
    assert(unmount("/") == Error::Ok);
    assert(mount(part, "/", "memA") == Error::Ok);          // free again after unmount
}

void test_driver_registry() {
    fresh();
    assert(register_filesystem(&ops_a) == Error::Ok);
    assert(register_filesystem(&ops_a) == Error::Exists);
    assert(register_filesystem(nullptr) == Error::Invalid);
    FsOps unnamed{};
    assert(register_filesystem(&unnamed) == Error::Invalid);
    FsOps incomplete = make_ops("incomplete", nullptr);
    incomplete.mount = nullptr;
    assert(register_filesystem(&incomplete) == Error::Invalid);
    assert(register_filesystem(&ops_b) == Error::Ok);
    assert(filesystem_count() == 2 && filesystem_at(1) == &ops_b && filesystem_at(2) == nullptr);
    assert(find_filesystem("memB") == &ops_b && find_filesystem("zzz") == nullptr);
}

void test_probe_and_mount() {
    fresh();
    Disk disk_a, disk_b, blank;
    const int a = add_disk("a", disk_a, "MEMA");
    const int b = add_disk("b", disk_b, "MEMB");
    const int empty = add_disk("blank", blank, nullptr);
    register_filesystem(&ops_a);
    register_filesystem(&ops_b);

    assert(mount(empty, "/", nullptr) == Error::NoDevice);            // nothing recognises it
    assert(mount(99, "/", nullptr) == Error::NoDevice);               // unknown device
    assert(mount(a, "relative", nullptr) == Error::Invalid);
    assert(mount(a, "/mnt", nullptr) == Error::NotFound);             // "/" must be first

    assert(mount(a, "/", nullptr) == Error::Ok);                      // probes -> memA
    MountInfo info;
    assert(mount_info(0, info) && std::strcmp(info.fstype, "memA") == 0 &&
           std::strcmp(info.target, "/") == 0 && info.device_id == a && !info.read_only);
    assert(!mount_info(1, info));
    assert(mount(b, "/", nullptr) == Error::Exists);                  // root taken
    assert(mount(a, "/x", nullptr) == Error::Busy);                   // device already mounted

    // A forced type skips probing, so a wrong type is caught by the driver, not the VFS.
    assert(mount(b, "/missing", "memB") == Error::NotFound);          // mount point must exist
    assert(mkdir("/mnt") == Error::Ok);
    usize n;
    assert(write("/file", 0, "x", 1, n) == Error::Ok);
    assert(mount(b, "/file", nullptr) == Error::NotDirectory);        // must be a directory
    assert(mount(b, "/mnt", "nonexistent-fs") == Error::NoDevice);
    assert(mount(b, "/mnt", nullptr) == Error::Ok);                   // probes -> memB
    assert(mount_count() == 2);
    assert(mount_info(1, info) && std::strcmp(info.fstype, "memB") == 0);
    assert(!unregister_block_device(b));                              // still mounted
}

void test_routing() {
    fresh();
    Disk root_disk, data_disk, deep_disk;
    const int root = add_disk("root", root_disk, "MEMA");
    const int data = add_disk("data", data_disk, "MEMB");
    const int deep = add_disk("deep", deep_disk, "MEMA");
    register_filesystem(&ops_a);
    register_filesystem(&ops_b);
    assert(mount(root, "/", nullptr) == Error::Ok);
    assert(mkdir("/mnt") == Error::Ok);
    assert(mount(data, "/mnt", nullptr) == Error::Ok);
    assert(mkdir("/mnt/deeper") == Error::Ok);                        // lands on the data volume
    assert(mount(deep, "/mnt/deeper", nullptr) == Error::Ok);

    usize n;
    assert(write("/root.txt", 0, "root", 4, n) == Error::Ok && n == 4);
    assert(write("/mnt/data.txt", 0, "data", 4, n) == Error::Ok);
    assert(write("/mnt/deeper/deep.txt", 0, "deep", 4, n) == Error::Ok);

    // Each file is visible only through its own volume.
    MemFs* root_fs = nullptr;
    MemFs* data_fs = nullptr;
    MemFs* deep_fs = nullptr;
    for (MemFs& fs : memfs_pool) {
        if (!fs.used) continue;
        if (fs.device == root) root_fs = &fs;
        if (fs.device == data) data_fs = &fs;
        if (fs.device == deep) deep_fs = &fs;
    }
    assert(find_node(root_fs, "/root.txt") && !find_node(root_fs, "/mnt/data.txt"));
    assert(find_node(data_fs, "/data.txt") && !find_node(data_fs, "/deeper/deep.txt"));
    assert(find_node(deep_fs, "/deep.txt"));

    char text[8] = {};
    assert(read("/mnt/deeper/deep.txt", 0, text, 4, n) == Error::Ok && n == 4);
    assert(std::strncmp(text, "deep", 4) == 0);
    assert(read("/mnt/deeper/../data.txt", 0, text, 4, n) == Error::Ok);   // ".." re-routes
    assert(std::strncmp(text, "data", 4) == 0);
    assert(read("/mnt//./data.txt", 2, text, 4, n) == Error::Ok && n == 2);

    // A sibling whose name merely starts with a mount point stays on the parent.
    assert(write("/mntx", 0, "z", 1, n) == Error::Ok && find_node(root_fs, "/mntx"));

    // The mount point itself resolves to the mounted volume's root.
    Stat stat_result;
    assert(stat("/mnt", stat_result) == Error::Ok && stat_result.is_directory);
    assert(stat("/mnt/missing", stat_result) == Error::NotFound);

    DirEntry entry;
    assert(readdir("/mnt", 0, entry) == Error::Ok && std::strcmp(entry.name, "deeper") == 0 &&
           entry.is_directory);
    assert(readdir("/mnt", 1, entry) == Error::Ok && std::strcmp(entry.name, "data.txt") == 0);
    assert(readdir("/mnt", 5, entry) == Error::NotFound);
}

void test_unmount() {
    fresh();
    Disk root_disk, data_disk;
    const int root = add_disk("root", root_disk, "MEMA");
    const int data = add_disk("data", data_disk, "MEMB");
    register_filesystem(&ops_a);
    register_filesystem(&ops_b);
    mount(root, "/", nullptr);
    mkdir("/mnt");
    mount(data, "/mnt", nullptr);

    assert(unmount("/") == Error::Busy);                              // nested mount depends on it
    assert(unmount("/nowhere") == Error::NotFound);
    assert(unmount("bad") == Error::Invalid);

    MemFs* data_fs = nullptr;
    for (MemFs& fs : memfs_pool) {
        if (fs.used && fs.device == data) data_fs = &fs;
    }
    assert(unmount("/mnt") == Error::Ok);
    assert(data_fs->syncs == 1 && memfs_unmounts == 1);               // synced before unmount
    assert(mount_count() == 1);
    assert(unregister_block_device(data));                            // free again
    Stat stat_result;
    assert(stat("/mnt", stat_result) == Error::Ok);                   // plain dir on root again
    assert(unmount("/") == Error::Ok && mount_count() == 0);
    assert(stat("/", stat_result) == Error::NotFound);                // nothing mounted
}

void test_guards_and_flags() {
    fresh();
    Disk disk, ro_disk;
    const int rw = add_disk("rw", disk, "MEMA");
    const int ro = add_disk("ro", ro_disk, "MEMB", 0, true);
    register_filesystem(&ops_a);
    register_filesystem(&ops_b);
    assert(mount(rw, "/", nullptr) == Error::Ok);
    assert(mkdir("/ro") == Error::Ok);
    assert(mount(ro, "/ro", nullptr) == Error::Ok);                   // read-only device -> ro mount
    MountInfo info;
    assert(mount_info(1, info) && info.read_only);

    usize n;
    assert(write("/ro/x", 0, "x", 1, n) == Error::ReadOnly);
    assert(mkdir("/ro/d") == Error::ReadOnly);
    assert(unlink("/ro/x") == Error::ReadOnly);
    assert(chmod("/ro/x", 0600) == Error::ReadOnly);
    assert(setxattr("/ro/x", "user.a", "1", 1) == Error::ReadOnly);
    assert(removexattr("/ro/x", "user.a") == Error::ReadOnly);
    assert(sync_all() == Error::Ok);                                  // skips read-only mounts

    // Read-only is also available as a mount flag on a writable device.
    assert(unmount("/ro") == Error::Ok);
    assert(mount(ro, "/ro", nullptr, MOUNT_READ_ONLY) == Error::Ok);

    // Operations the driver left null report Unsupported (not a crash).
    assert(truncate("/anything", 0) == Error::Unsupported);
    assert(rmdir("/anything") == Error::Unsupported);
    assert(chown("/anything", 1, 1) == Error::Unsupported);
    {
        usize xsize = 99;
        char xbuf[4];
        assert(getxattr("/anything", "user.a", xbuf, sizeof(xbuf), xsize) == Error::Unsupported);
        assert(xsize == 0);
        assert(listxattr("/anything", nullptr, 0, xsize) == Error::Unsupported);
        assert(setxattr("/anything", "user.a", "1", 1) == Error::Unsupported);
        assert(removexattr("/anything", "user.a") == Error::Unsupported);
        assert(setxattr("/anything", "user.a", "1", 1, XATTR_CREATE | XATTR_REPLACE) == Error::Invalid);
        assert(setxattr("/anything", nullptr, "1", 1) == Error::Invalid);
        assert(getxattr("/anything", "user.a", nullptr, 4, xsize) == Error::Invalid);
    }
    FsInfo fsinfo;
    assert(statfs("/", fsinfo) == Error::Unsupported);

    // Mount roots cannot be removed or written as files.
    assert(unlink("/ro") == Error::Busy && rmdir("/") == Error::Busy);
    assert(mkdir("/") == Error::Exists);
    assert(write("/", 0, "x", 1, n) == Error::IsDirectory);
    assert(read("/ro/none", 0, nullptr, 4, n) == Error::Invalid);

    // Nothing mounted at all -> clean error, not a crash.
    assert(unmount("/ro") == Error::Ok && unmount("/") == Error::Ok);
    assert(mkdir("/x") == Error::NotFound);
    assert(sync_all() == Error::Ok);

    assert(std::strcmp(error_name(Error::Busy), "busy") == 0);
}

} // namespace

// ---- regression tests for review findings -----------------------------------

unsigned lax_unlinks = 0, lax_rmdirs = 0;
Error lax_unlink(void*, const char*) { ++lax_unlinks; return Error::Ok; }   // no dir check
Error lax_rmdir(void*, const char*) { ++lax_rmdirs; return Error::Ok; }
Error failing_sync(void*) { return Error::Io; }
// Releases the volume like memfs, but reports that its last write-back failed.
Error failing_unmount(void* fs) { memfs_unmount(fs); return Error::Io; }
Error failing_mount(int, bool, void**) { return Error::Invalid; }

void test_register_validation() {
    fresh();
    Disk disk;
    std::memset(disk.sectors, 0, sizeof(disk.sectors));
    BlockDevice device{};
    device.sector_size = 512;
    device.sector_count = 16;
    device.ctx = &disk;
    device.read = disk_read;

    // Name filling the whole array with no NUL: rejected, no out-of-bounds walk.
    std::memset(device.name, 'n', sizeof(device.name));
    assert(register_block_device(device) < 0);
    assert(block_device_count() == 0);

    // A well-formed name at the maximum length (NAME_MAX_LEN - 1) is accepted.
    std::memset(device.name, 'n', sizeof(device.name) - 1);
    device.name[sizeof(device.name) - 1] = '\0';
    assert(register_block_device(device) >= 0);
    assert(register_block_device(device) < 0);            // exact duplicate

    // start_lba + sector_count must not overflow.
    std::strcpy(device.name, "ovf");
    device.start_lba = ~static_cast<u64>(0) - 4;
    device.sector_count = 16;
    assert(register_block_device(device) < 0);
    device.start_lba = ~static_cast<u64>(0) - 16;          // exactly fits
    assert(register_block_device(device) >= 0);
}

void test_unmount_survives_sync_failure() {
    fresh();
    Disk disk;
    const int id = add_disk("flaky", disk, nullptr);
    FsOps ops = make_ops("flakyfs", nullptr);
    ops.sync = failing_sync;
    register_filesystem(&ops);
    assert(mount(id, "/", "flakyfs") == Error::Ok);
    assert(unmount("/") == Error::Io);                     // sync error is reported ...
    assert(memfs_unmounts == 1);                           // ... but the driver was unmounted
    assert(mount_count() == 0);                            // ... and the slot freed
    assert(unregister_block_device(id));                   // device is no longer stuck
}

void test_unmount_survives_driver_failure() {
    fresh();
    Disk disk;
    const int id = add_disk("dying", disk, nullptr);
    FsOps ops = make_ops("dyingfs", nullptr);
    ops.unmount = failing_unmount;
    register_filesystem(&ops);
    assert(mount(id, "/", "dyingfs") == Error::Ok);
    assert(unmount("/") == Error::Io);                     // the error is reported ...
    assert(mount_count() == 0);                            // ... but the slot is freed
    Stat st{};
    assert(stat("/", st) == Error::NotFound);              // no mount left on a released volume
    assert(mount(id, "/", "dyingfs") == Error::Ok);        // and the device mounts again
    unmount("/");
    assert(unregister_block_device(id));
}

// unmount_all() (the `umount` / shutdown path): nested mounts go first, every
// mount is synced, and a failing driver neither stops the others nor keeps
// its slot.
int unmount_order[4];
unsigned unmount_order_len = 0;
Error ordered_unmount(void* fs) {
    if (unmount_order_len < 4) unmount_order[unmount_order_len++] = static_cast<MemFs*>(fs)->device;
    return memfs_unmount(fs);
}
Error ordered_failing_unmount(void* fs) {
    ordered_unmount(fs);
    return Error::Io;
}
void test_unmount_all() {
    fresh();
    unmount_order_len = 0;
    Disk root_disk, mid_disk, deep_disk;
    const int root = add_disk("root", root_disk, nullptr);
    const int mid = add_disk("mid", mid_disk, nullptr);
    const int deep = add_disk("deep", deep_disk, nullptr);
    FsOps good = make_ops("good", nullptr);
    good.unmount = ordered_unmount;
    FsOps bad = make_ops("bad", nullptr);
    bad.unmount = ordered_failing_unmount;
    register_filesystem(&good);
    register_filesystem(&bad);
    assert(mount(root, "/", "good") == Error::Ok);
    assert(mkdir("/mnt") == Error::Ok);
    assert(mount(mid, "/mnt", "bad") == Error::Ok);
    assert(mkdir("/mnt/deep") == Error::Ok);
    assert(mount(deep, "/mnt/deep", "good") == Error::Ok);
    MemFs* root_fs = nullptr;
    for (MemFs& fs : memfs_pool) {
        if (fs.used && fs.device == root) root_fs = &fs;
    }

    assert(unmount_all() == Error::Io);                    // the failure is reported ...
    assert(mount_count() == 0);                            // ... but every slot is free
    assert(unmount_order_len == 3);
    assert(unmount_order[0] == deep && unmount_order[1] == mid && unmount_order[2] == root);
    assert(root_fs->syncs == 1);
    assert(unmount_all() == Error::Ok);                    // nothing left: a no-op
    assert(unregister_block_device(root) && unregister_block_device(mid) &&
           unregister_block_device(deep));
}

void test_mount_points_protected() {
    fresh();
    Disk root_disk, data_disk;
    const int root = add_disk("root", root_disk, "MEMA");
    const int data = add_disk("data", data_disk, "MEMB");
    FsOps lax = make_ops("lax", memfs_probe<MAGIC_A>);
    lax.unlink = lax_unlink;
    lax.rmdir = lax_rmdir;
    lax_unlinks = lax_rmdirs = 0;
    register_filesystem(&lax);
    register_filesystem(&ops_b);
    assert(mount(root, "/", "lax") == Error::Ok);
    assert(mkdir("/mnt") == Error::Ok);
    assert(mkdir("/mnt/sub") == Error::Ok);
    assert(mkdir("/plain") == Error::Ok);
    assert(mount(data, "/mnt/sub", "memB") == Error::Ok);

    // Parents of, and the mount point itself, cannot be removed from the parent volume.
    assert(rmdir("/mnt") == Error::Busy);
    assert(rmdir("/mnt/sub") == Error::Busy);
    assert(rmdir("/mnt/../mnt/./sub/") == Error::Busy);    // normalised before checking
    assert(unlink("/mnt") == Error::Busy);
    assert(lax_rmdirs == 0 && lax_unlinks == 0);

    // Unrelated directories are fine, but unlink refuses to delete directories.
    assert(rmdir("/plain") == Error::Ok && lax_rmdirs == 1);
    lax_unlinks = 0;
    assert(unlink("/mnt/sub/../..") == Error::Busy);       // clamps to "/", the root
    assert(mkdir("/dir") == Error::Ok);
    assert(unlink("/dir") == Error::IsDirectory);          // VFS check, driver never called
    assert(lax_unlinks == 0);

    // A sibling with a shared name prefix is not treated as nested.
    assert(mkdir("/mnt2") == Error::Ok);
    assert(rmdir("/mnt2") == Error::Ok);

    // After unmounting, the parent can be removed again.
    assert(unmount("/mnt/sub") == Error::Ok);
    assert(rmdir("/mnt") == Error::Ok);
}

void test_probe_fallback() {
    fresh();
    Disk disk;
    const int id = add_disk("dual", disk, "MEMA");
    FsOps picky = make_ops("picky", memfs_probe<MAGIC_A>);
    picky.mount = failing_mount;                           // probes true, mount rejects
    register_filesystem(&picky);
    register_filesystem(&ops_a);
    assert(mount(id, "/", nullptr) == Error::Ok);          // falls through to memA
    MountInfo info;
    assert(mount_info(0, info) && std::strcmp(info.fstype, "memA") == 0);
    assert(unmount("/") == Error::Ok);

    // Only failing candidates: the driver's error is reported, nothing is mounted.
    fresh();
    const int id2 = add_disk("only", disk, "MEMA");
    FsOps picky2 = make_ops("picky2", memfs_probe<MAGIC_A>);
    picky2.mount = failing_mount;
    register_filesystem(&picky2);
    assert(mount(id2, "/", nullptr) == Error::Invalid);
    assert(mount_count() == 0);
    // An explicit type is not probed and not retried.
    assert(mount(id2, "/", "picky2") == Error::Invalid);
}

void test_mount_info_order_unspecified_but_complete() {
    fresh();
    Disk d0, d1, d2;
    const int root = add_disk("r", d0, "MEMA");
    const int b = add_disk("b", d1, "MEMB");
    const int c = add_disk("c", d2, "MEMB");
    register_filesystem(&ops_a);
    register_filesystem(&ops_b);
    assert(mount(root, "/", nullptr) == Error::Ok);
    assert(mkdir("/b") == Error::Ok && mkdir("/c") == Error::Ok);
    assert(mount(b, "/b", nullptr) == Error::Ok && mount(c, "/c", nullptr) == Error::Ok);
    assert(unmount("/b") == Error::Ok);
    assert(mount(b, "/b", nullptr) == Error::Ok);
    // Every active mount is enumerated exactly once regardless of order.
    bool seen[3] = {false, false, false};
    MountInfo info;
    for (usize index = 0; index < mount_count(); ++index) {
        assert(mount_info(index, info));
        if (std::strcmp(info.target, "/") == 0) seen[0] = true;
        if (std::strcmp(info.target, "/b") == 0) seen[1] = true;
        if (std::strcmp(info.target, "/c") == 0) seen[2] = true;
    }
    assert(seen[0] && seen[1] && seen[2] && mount_count() == 3 && !mount_info(3, info));
}

int main() {
    test_normalize();
    test_block_devices();
    test_driver_registry();
    test_overlapping_devices_cannot_both_mount();
    test_probe_and_mount();
    test_routing();
    test_unmount();
    test_guards_and_flags();
    test_register_validation();
    test_unmount_survives_sync_failure();
    test_unmount_survives_driver_failure();
    test_unmount_all();
    test_mount_points_protected();
    test_probe_fallback();
    test_mount_info_order_unspecified_but_complete();
    std::puts("test_vfs: all tests passed");
    return 0;
}
