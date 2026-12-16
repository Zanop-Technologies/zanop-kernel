// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- hand-written equivalent of the header FreeBSD generates from
// sys/dev/virtio/virtio_bus_if.m. Each VIRTIO_BUS_*() call finds the method of
// the same name in the parent bus driver's method table (device_find_method)
// and calls it, as the generated kobj code does. The defaults of the two
// methods the .m file marks DEFAULT are kept.
#ifndef ZANOP_VIRTIO_BUS_IF_H
#define ZANOP_VIRTIO_BUS_IF_H

#include "zanop_freebsd.h"

struct vq_alloc_info;

#ifndef ZANOP_INTR_TYPE_DEFINED
#define ZANOP_INTR_TYPE_DEFINED
enum intr_type { INTR_TYPE_NET_ = INTR_TYPE_NET };
#endif

namespace zanop_virtio_if {
template <typename Fn> inline Fn lookup(device_t dev, const char* name) {
    return reinterpret_cast<Fn>(device_find_method(dev, name));
}
} // namespace zanop_virtio_if

#define ZANOP_VBUS(name, Fn) zanop_virtio_if::lookup<Fn>(dev, "virtio_bus_" name)

inline uint64_t VIRTIO_BUS_NEGOTIATE_FEATURES(device_t dev, uint64_t child_features) {
    auto fn = ZANOP_VBUS("negotiate_features", uint64_t (*)(device_t, uint64_t));
    return fn ? fn(dev, child_features) : 0;
}
inline int VIRTIO_BUS_WITH_FEATURE(device_t dev, uint64_t feature) {
    auto fn = ZANOP_VBUS("with_feature", int (*)(device_t, uint64_t));
    return fn ? fn(dev, feature) : 0;
}
inline int VIRTIO_BUS_ALLOC_VIRTQUEUES(device_t dev, int flags, int nvqs, struct vq_alloc_info* info) {
    auto fn = ZANOP_VBUS("alloc_virtqueues", int (*)(device_t, int, int, struct vq_alloc_info*));
    return fn ? fn(dev, flags, nvqs, info) : ENXIO;
}
inline int VIRTIO_BUS_SETUP_INTR(device_t dev, enum intr_type type) {
    auto fn = ZANOP_VBUS("setup_intr", int (*)(device_t, enum intr_type));
    return fn ? fn(dev, type) : ENXIO;
}
inline void VIRTIO_BUS_STOP(device_t dev) {
    auto fn = ZANOP_VBUS("stop", void (*)(device_t));
    if (fn) fn(dev);
}
inline int VIRTIO_BUS_REINIT(device_t dev, uint64_t features) {
    auto fn = ZANOP_VBUS("reinit", int (*)(device_t, uint64_t));
    return fn ? fn(dev, features) : ENXIO;
}
inline void VIRTIO_BUS_REINIT_COMPLETE(device_t dev) {
    auto fn = ZANOP_VBUS("reinit_complete", void (*)(device_t));
    if (fn) fn(dev);
}
inline void VIRTIO_BUS_NOTIFY_VQ(device_t dev, uint16_t queue) {
    auto fn = ZANOP_VBUS("notify_vq", void (*)(device_t, uint16_t));
    if (fn) fn(dev, queue);
}
inline int VIRTIO_BUS_CONFIG_GENERATION(device_t dev) {      // DEFAULT: 0
    auto fn = ZANOP_VBUS("config_generation", int (*)(device_t));
    return fn ? fn(dev) : 0;
}
inline void VIRTIO_BUS_READ_DEVICE_CONFIG(device_t dev, bus_size_t offset, void* dst, int len) {
    auto fn = ZANOP_VBUS("read_device_config", void (*)(device_t, bus_size_t, void*, int));
    if (fn) fn(dev, offset, dst, len);
}
inline void VIRTIO_BUS_WRITE_DEVICE_CONFIG(device_t dev, bus_size_t offset, void* src, int len) {
    auto fn = ZANOP_VBUS("write_device_config", void (*)(device_t, bus_size_t, void*, int));
    if (fn) fn(dev, offset, src, len);
}
inline void VIRTIO_BUS_POLL(device_t dev) {
    auto fn = ZANOP_VBUS("poll", void (*)(device_t));
    if (fn) fn(dev);
}

#undef ZANOP_VBUS
#endif
