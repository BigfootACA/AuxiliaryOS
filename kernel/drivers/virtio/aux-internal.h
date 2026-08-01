/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO auxiliary driver internals used by synthetic tests
 */

#ifndef _KERNEL_VIRTIO_AUX_INTERNAL_H
#define _KERNEL_VIRTIO_AUX_INTERNAL_H

struct virtio_device;
struct i2c_adapter;
struct spi_controller;

extern struct i2c_adapter*virtio_i2c_get_adapter(struct virtio_device*vdev);
extern struct spi_controller*virtio_spi_get_controller(struct virtio_device*vdev);

#endif
