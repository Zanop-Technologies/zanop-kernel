// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- hand-written equivalent of the header FreeBSD generates from
// sys/dev/virtio/virtio_if.m: the methods the virtio bus calls on a child
// (device) driver. Both have defaults that return 0.
#ifndef ZANOP_VIRTIO_IF_H
#define ZANOP_VIRTIO_IF_H

#include "zanop_freebsd.h"

inline int VIRTIO_ATTACH_COMPLETED(device_t dev) {
    auto fn = reinterpret_cast<int (*)(device_t)>(device_find_method(dev, "virtio_attach_completed"));
    return fn ? fn(dev) : 0;
}
inline int VIRTIO_CONFIG_CHANGE(device_t dev) {
    auto fn = reinterpret_cast<int (*)(device_t)>(device_find_method(dev, "virtio_config_change"));
    return fn ? fn(dev) : 0;
}

#endif
