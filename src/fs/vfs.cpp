// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- Virtual File System (VFS) core. See vfs.hpp.
//
// Self-contained on purpose (no kernel headers, no libc) so the same file is
// linked into the kernel and into the host unit tests in tests/fs/.

#include "vfs.hpp"

namespace VFS {

namespace {

struct DeviceSlot {
    bool used;
    BlockDevice device;
};

struct MountSlot {
    bool used;
    char target[PATH_MAX_LEN];
    usize target_len;
    const FsOps* ops;
    int device_id;
    void* fs;
    bool read_only;
};

DeviceSlot g_devices[MAX_BLOCK_DEVICES];
MountSlot g_mounts[MAX_MOUNTS];
const FsOps* g_filesystems[MAX_FILESYSTEMS];
usize g_filesystem_count = 0;

usize length_of(const char* text) {
    usize length = 0;
    while (text[length] != '\0') ++length;
    return length;
}

bool equal(const char* left, const char* right) {
    while (*left != '\0' && *left == *right) {
        ++left;
        ++right;
    }
    return *left == *right;
}

// Copies at most capacity-1 characters; returns false when truncated.
bool copy_text(char* destination, usize capacity, const char* source) {
    if (capacity == 0) return false;
    usize index = 0;
    while (source[index] != '\0') {
        if (index + 1 >= capacity) {
            destination[index] = '\0';
            return false;
        }
        destination[index] = source[index];
        ++index;
    }
    destination[index] = '\0';
    return true;
}

// True when a NUL terminator appears within the first `capacity` bytes.
bool is_terminated(const char* text, usize capacity) {
    for (usize index = 0; index < capacity; ++index) {
        if (text[index] == '\0') return true;
    }
    return false;
}

bool device_is_mounted(int id) {
    for (const MountSlot& mount : g_mounts) {
        if (mount.used && mount.device_id == id) return true;
    }
    return false;
}

// True when `id` addresses sectors that an already-mounted device also covers
// (a whole disk and a window into it): same backing context and driver, and
// intersecting ranges once start_lba is applied.
bool overlaps_mounted(int id) {
    const BlockDevice& device = g_devices[id].device;
    for (const MountSlot& mount : g_mounts) {
        if (!mount.used) continue;
        const BlockDevice& other = g_devices[mount.device_id].device;
        if (other.ctx != device.ctx || other.read != device.read) continue;
        if (device.start_lba < other.start_lba + other.sector_count &&
            other.start_lba < device.start_lba + device.sector_count) {
            return true;
        }
    }
    return false;
}

// ---- routing ---------------------------------------------------------------

struct Route {
    MountSlot* mount;
    char relative[PATH_MAX_LEN];   // path inside the mount, "/" = its root
    char absolute[PATH_MAX_LEN];   // normalised input path
};

// True when `path` is `prefix` itself or lies below it, on a component edge.
bool is_under(const char* path, const char* prefix, usize prefix_len) {
    if (prefix_len == 1) return true;                        // "/" owns everything
    for (usize index = 0; index < prefix_len; ++index) {
        if (path[index] != prefix[index]) return false;
    }
    return path[prefix_len] == '\0' || path[prefix_len] == '/';
}

Error route_path(const char* path, Route& route) {
    const Error normalised = normalize_path(path, route.absolute, sizeof(route.absolute));
    if (normalised != Error::Ok) return normalised;

    MountSlot* best = nullptr;
    for (MountSlot& mount : g_mounts) {
        if (!mount.used || !is_under(route.absolute, mount.target, mount.target_len)) continue;
        if (best == nullptr || mount.target_len > best->target_len) best = &mount;
    }
    if (best == nullptr) return Error::NotFound;             // nothing mounted yet
    route.mount = best;

    const char* rest = route.absolute + (best->target_len == 1 ? 0 : best->target_len);
    if (*rest == '\0') {
        route.relative[0] = '/';
        route.relative[1] = '\0';
    } else if (!copy_text(route.relative, sizeof(route.relative), rest)) {
        return Error::NameTooLong;
    }
    return Error::Ok;
}

bool is_root(const Route& route) { return route.relative[0] == '/' && route.relative[1] == '\0'; }

// True when any active mount target is `absolute` or lies below it.
bool has_mount_at_or_below(const char* absolute) {
    const usize length = length_of(absolute);
    for (const MountSlot& mount : g_mounts) {
        if (mount.used && is_under(mount.target, absolute, length)) return true;
    }
    return false;
}

Error check_writable(const Route& route) {
    return route.mount->read_only ? Error::ReadOnly : Error::Ok;
}

} // namespace

// ---- block devices ---------------------------------------------------------

int register_block_device(const BlockDevice& device) {
    if (!is_terminated(device.name, NAME_MAX_LEN)) return -1;   // before any string walk
    if (device.name[0] == '\0' || device.read == nullptr) return -1;
    if (device.sector_size == 0 || device.sector_count == 0) return -1;
    // start_lba + lba must never overflow for any lba < sector_count.
    if (device.start_lba > ~static_cast<u64>(0) - device.sector_count) return -1;
    if (find_block_device(device.name) >= 0) return -1;

    for (usize index = 0; index < MAX_BLOCK_DEVICES; ++index) {
        if (g_devices[index].used) continue;
        g_devices[index].used = true;
        g_devices[index].device = device;
        return static_cast<int>(index);
    }
    return -1;
}

bool unregister_block_device(int id) {
    if (block_device(id) == nullptr || device_is_mounted(id)) return false;
    g_devices[id].used = false;
    return true;
}

const BlockDevice* block_device(int id) {
    if (id < 0 || static_cast<usize>(id) >= MAX_BLOCK_DEVICES || !g_devices[id].used) return nullptr;
    return &g_devices[id].device;
}

int find_block_device(const char* name) {
    if (name == nullptr) return -1;
    for (usize index = 0; index < MAX_BLOCK_DEVICES; ++index) {
        if (g_devices[index].used && equal(g_devices[index].device.name, name)) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

usize block_device_count() {
    usize count = 0;
    for (const DeviceSlot& slot : g_devices) {
        if (slot.used) ++count;
    }
    return count;
}

bool device_read(int id, u64 lba, u32 count, u8* buffer) {
    const BlockDevice* device = block_device(id);
    if (device == nullptr || buffer == nullptr || count == 0) return false;
    if (lba >= device->sector_count || count > device->sector_count - lba) return false;
    return device->read(device->ctx, device->start_lba + lba, count, buffer);
}

bool device_write(int id, u64 lba, u32 count, const u8* buffer) {
    const BlockDevice* device = block_device(id);
    if (device == nullptr || buffer == nullptr || count == 0) return false;
    if (device->read_only || device->write == nullptr) return false;
    if (lba >= device->sector_count || count > device->sector_count - lba) return false;
    return device->write(device->ctx, device->start_lba + lba, count, buffer);
}

// ---- filesystem drivers ----------------------------------------------------

Error register_filesystem(const FsOps* ops) {
    if (ops == nullptr || ops->name == nullptr || ops->name[0] == '\0' ||
        ops->mount == nullptr || ops->unmount == nullptr || ops->stat == nullptr) {
        return Error::Invalid;
    }
    if (find_filesystem(ops->name) != nullptr) return Error::Exists;
    if (g_filesystem_count >= MAX_FILESYSTEMS) return Error::TooMany;
    g_filesystems[g_filesystem_count++] = ops;
    return Error::Ok;
}

const FsOps* find_filesystem(const char* name) {
    if (name == nullptr) return nullptr;
    for (usize index = 0; index < g_filesystem_count; ++index) {
        if (equal(g_filesystems[index]->name, name)) return g_filesystems[index];
    }
    return nullptr;
}

usize filesystem_count() { return g_filesystem_count; }

const FsOps* filesystem_at(usize index) {
    return index < g_filesystem_count ? g_filesystems[index] : nullptr;
}

// ---- path normalisation ----------------------------------------------------

Error normalize_path(const char* path, char* out, usize capacity) {
    if (path == nullptr || out == nullptr || capacity < 2 || path[0] != '/') return Error::Invalid;

    usize used = 0;                                          // length of out, without NUL
    usize index = 0;
    while (path[index] != '\0') {
        while (path[index] == '/') ++index;
        if (path[index] == '\0') break;

        const usize start = index;
        while (path[index] != '\0' && path[index] != '/') ++index;
        const usize length = index - start;

        if (length == 1 && path[start] == '.') continue;
        if (length == 2 && path[start] == '.' && path[start + 1] == '.') {
            while (used > 0 && out[used - 1] != '/') --used;  // drop the last component
            if (used > 0) --used;                             // ... and its slash
            continue;
        }
        if (length >= NAME_MAX_LEN) return Error::NameTooLong;
        if (used + 1 + length + 1 > capacity) return Error::NameTooLong;
        out[used++] = '/';
        for (usize offset = 0; offset < length; ++offset) out[used++] = path[start + offset];
    }
    if (used == 0) out[used++] = '/';
    out[used] = '\0';
    return Error::Ok;
}

// ---- mounts ----------------------------------------------------------------

Error mount(int device_id, const char* target, const char* fstype, u32 flags) {
    const BlockDevice* device = block_device(device_id);
    if (device == nullptr) return Error::NoDevice;
    if (target == nullptr) return Error::Invalid;
    if (device_is_mounted(device_id) || overlaps_mounted(device_id)) return Error::Busy;

    char normal[PATH_MAX_LEN];
    const Error normalised = normalize_path(target, normal, sizeof(normal));
    if (normalised != Error::Ok) return normalised;
    const usize target_len = length_of(normal);

    MountSlot* free_slot = nullptr;
    for (MountSlot& mount : g_mounts) {
        if (!mount.used) {
            if (free_slot == nullptr) free_slot = &mount;
        } else if (equal(mount.target, normal)) {
            return Error::Exists;
        }
    }
    if (free_slot == nullptr) return Error::TooMany;

    const bool is_root_mount = target_len == 1;
    bool any_mounted = false;
    for (const MountSlot& mount : g_mounts) any_mounted = any_mounted || mount.used;
    if (!is_root_mount) {
        if (!any_mounted) return Error::NotFound;            // "/" must come first
        Stat stat_result{};
        const Error found = stat(normal, stat_result);
        if (found != Error::Ok) return found;
        if (!stat_result.is_directory) return Error::NotDirectory;
    }

    const bool read_only = (flags & MOUNT_READ_ONLY) != 0 || device->read_only;
    const FsOps* ops = nullptr;
    void* fs = nullptr;
    if (fstype != nullptr) {
        // An explicit type is trusted: no probing, the driver decides.
        ops = find_filesystem(fstype);
        if (ops == nullptr) return Error::NoDevice;
        const Error mounted = ops->mount(device_id, read_only, &fs);
        if (mounted != Error::Ok) return mounted;
    } else {
        // Try every driver whose probe accepts the device until one mounts.
        Error last = Error::NoDevice;
        for (usize index = 0; index < g_filesystem_count && ops == nullptr; ++index) {
            const FsOps* candidate = g_filesystems[index];
            if (candidate->probe == nullptr || !candidate->probe(device_id)) continue;
            void* candidate_fs = nullptr;
            const Error mounted = candidate->mount(device_id, read_only, &candidate_fs);
            if (mounted == Error::Ok) {
                ops = candidate;
                fs = candidate_fs;
            } else {
                last = mounted;
            }
        }
        if (ops == nullptr) return last;
    }

    free_slot->used = true;
    copy_text(free_slot->target, sizeof(free_slot->target), normal);
    free_slot->target_len = target_len;
    free_slot->ops = ops;
    free_slot->device_id = device_id;
    free_slot->fs = fs;
    free_slot->read_only = read_only;
    return Error::Ok;
}

Error unmount(const char* target) {
    char normal[PATH_MAX_LEN];
    const Error normalised = normalize_path(target, normal, sizeof(normal));
    if (normalised != Error::Ok) return normalised;

    MountSlot* found = nullptr;
    for (MountSlot& mount : g_mounts) {
        if (mount.used && equal(mount.target, normal)) found = &mount;
    }
    if (found == nullptr) return Error::NotFound;

    for (const MountSlot& mount : g_mounts) {
        if (mount.used && &mount != found && is_under(mount.target, found->target, found->target_len)) {
            return Error::Busy;                              // a nested mount depends on it
        }
    }

    // A failing sync or unmount (I/O error, removed medium) must not wedge the
    // mount forever: the driver releases its volume either way (see
    // FsOps::unmount), so the slot is freed too and the first error reported.
    // Keeping the slot would leave a mount whose driver state is gone.
    Error synced = Error::Ok;
    if (!found->read_only && found->ops->sync != nullptr) synced = found->ops->sync(found->fs);
    const Error result = found->ops->unmount(found->fs);
    found->used = false;
    return synced != Error::Ok ? synced : result;
}

Error unmount_all() {
    Error first_failure = Error::Ok;
    for (usize round = 0; round < MAX_MOUNTS; ++round) {
        // A nested mount's target is longer than the target it sits under,
        // so the longest target left never has a mount below it.
        MountSlot* leaf = nullptr;
        for (MountSlot& mount : g_mounts) {
            if (mount.used && (leaf == nullptr || mount.target_len > leaf->target_len)) leaf = &mount;
        }
        if (leaf == nullptr) break;
        Error result = Error::Ok;
        if (!leaf->read_only && leaf->ops->sync != nullptr) result = leaf->ops->sync(leaf->fs);
        const Error unmounted = leaf->ops->unmount(leaf->fs);
        if (result == Error::Ok) result = unmounted;
        leaf->used = false;
        if (result != Error::Ok && first_failure == Error::Ok) first_failure = result;
    }
    return first_failure;
}

usize mount_count() {
    usize count = 0;
    for (const MountSlot& mount : g_mounts) {
        if (mount.used) ++count;
    }
    return count;
}

bool mount_info(usize index, MountInfo& out) {
    usize seen = 0;
    for (const MountSlot& mount : g_mounts) {
        if (!mount.used) continue;
        if (seen++ != index) continue;
        copy_text(out.target, sizeof(out.target), mount.target);
        copy_text(out.fstype, sizeof(out.fstype), mount.ops->name);
        out.device_id = mount.device_id;
        out.read_only = mount.read_only;
        return true;
    }
    return false;
}

// ---- routed operations -----------------------------------------------------

Error stat(const char* path, Stat& out) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    return route.mount->ops->stat(route.mount->fs, route.relative, out);
}

Error readdir(const char* path, usize index, DirEntry& out) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (route.mount->ops->readdir == nullptr) return Error::Unsupported;
    return route.mount->ops->readdir(route.mount->fs, route.relative, index, out);
}

Error read(const char* path, u64 offset, void* buffer, usize length, usize& transferred) {
    transferred = 0;
    if (buffer == nullptr && length != 0) return Error::Invalid;
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (route.mount->ops->read == nullptr) return Error::Unsupported;
    return route.mount->ops->read(route.mount->fs, route.relative, offset, buffer, length, transferred);
}

Error write(const char* path, u64 offset, const void* data, usize length, usize& transferred) {
    transferred = 0;
    if (data == nullptr && length != 0) return Error::Invalid;
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (is_root(route)) return Error::IsDirectory;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->write == nullptr) return Error::Unsupported;
    return route.mount->ops->write(route.mount->fs, route.relative, offset, data, length, transferred);
}

Error truncate(const char* path, u64 size) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (is_root(route)) return Error::IsDirectory;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->truncate == nullptr) return Error::Unsupported;
    return route.mount->ops->truncate(route.mount->fs, route.relative, size);
}

Error mkdir(const char* path) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (is_root(route)) return Error::Exists;                // "/" and mount points
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->mkdir == nullptr) return Error::Unsupported;
    return route.mount->ops->mkdir(route.mount->fs, route.relative);
}

Error unlink(const char* path) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (is_root(route)) return Error::Busy;                  // never remove a mount root
    if (has_mount_at_or_below(route.absolute)) return Error::Busy;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->unlink == nullptr) return Error::Unsupported;
    Stat target{};
    const Error found = route.mount->ops->stat(route.mount->fs, route.relative, target);
    if (found == Error::Ok && target.is_directory) return Error::IsDirectory;
    return route.mount->ops->unlink(route.mount->fs, route.relative);
}

Error rmdir(const char* path) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (is_root(route)) return Error::Busy;
    if (has_mount_at_or_below(route.absolute)) return Error::Busy;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->rmdir == nullptr) return Error::Unsupported;
    return route.mount->ops->rmdir(route.mount->fs, route.relative);
}

Error chmod(const char* path, u16 mode) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->chmod == nullptr) return Error::Unsupported;
    return route.mount->ops->chmod(route.mount->fs, route.relative, mode);
}

Error chown(const char* path, u16 uid, u16 gid) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->chown == nullptr) return Error::Unsupported;
    return route.mount->ops->chown(route.mount->fs, route.relative, uid, gid);
}

Error statfs(const char* path, FsInfo& out) {
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (route.mount->ops->statfs == nullptr) return Error::Unsupported;
    return route.mount->ops->statfs(route.mount->fs, out);
}

Error sync_all() {
    Error first_failure = Error::Ok;
    for (MountSlot& mount : g_mounts) {
        if (!mount.used || mount.read_only || mount.ops->sync == nullptr) continue;
        const Error result = mount.ops->sync(mount.fs);
        if (result != Error::Ok && first_failure == Error::Ok) first_failure = result;
    }
    return first_failure;
}

Error getxattr(const char* path, const char* name, void* buffer, usize capacity, usize& size) {
    size = 0;
    if (name == nullptr || (buffer == nullptr && capacity != 0)) return Error::Invalid;
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (route.mount->ops->getxattr == nullptr) return Error::Unsupported;
    return route.mount->ops->getxattr(route.mount->fs, route.relative, name, buffer, capacity, size);
}

Error setxattr(const char* path, const char* name, const void* value, usize size, u32 flags) {
    if (name == nullptr || (value == nullptr && size != 0)) return Error::Invalid;
    if ((flags & ~(XATTR_CREATE | XATTR_REPLACE)) != 0) return Error::Invalid;
    if ((flags & XATTR_CREATE) && (flags & XATTR_REPLACE)) return Error::Invalid;
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->setxattr == nullptr) return Error::Unsupported;
    return route.mount->ops->setxattr(route.mount->fs, route.relative, name, value, size, flags);
}

Error listxattr(const char* path, char* buffer, usize capacity, usize& size) {
    size = 0;
    if (buffer == nullptr && capacity != 0) return Error::Invalid;
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (route.mount->ops->listxattr == nullptr) return Error::Unsupported;
    return route.mount->ops->listxattr(route.mount->fs, route.relative, buffer, capacity, size);
}

Error removexattr(const char* path, const char* name) {
    if (name == nullptr) return Error::Invalid;
    Route route;
    const Error routed = route_path(path, route);
    if (routed != Error::Ok) return routed;
    if (check_writable(route) != Error::Ok) return Error::ReadOnly;
    if (route.mount->ops->removexattr == nullptr) return Error::Unsupported;
    return route.mount->ops->removexattr(route.mount->fs, route.relative, name);
}

const char* error_name(Error error) {
    switch (error) {
        case Error::Ok: return "ok";
        case Error::NotFound: return "not found";
        case Error::Exists: return "already exists";
        case Error::NotDirectory: return "not a directory";
        case Error::IsDirectory: return "is a directory";
        case Error::NotEmpty: return "directory not empty";
        case Error::Invalid: return "invalid argument";
        case Error::Io: return "i/o error";
        case Error::NoSpace: return "no space left";
        case Error::ReadOnly: return "read-only filesystem";
        case Error::Unsupported: return "not supported";
        case Error::Busy: return "busy";
        case Error::NameTooLong: return "name too long";
        case Error::NoDevice: return "no such device or filesystem";
        case Error::TooMany: return "table full";
        case Error::NoAttribute: return "no such attribute";
        case Error::Range: return "buffer too small";
    }
    return "unknown";
}

#ifdef VFS_TESTING
void reset_for_tests() {
    for (DeviceSlot& slot : g_devices) slot.used = false;
    for (MountSlot& mount : g_mounts) mount.used = false;
    for (const FsOps*& ops : g_filesystems) ops = nullptr;
    g_filesystem_count = 0;
}
#endif

} // namespace VFS
