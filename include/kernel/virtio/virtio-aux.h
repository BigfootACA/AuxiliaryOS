/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO auxiliary driver internals used by synthetic tests
 */

#ifndef _KERNEL_VIRTIO_AUX_INTERNAL_H
#define _KERNEL_VIRTIO_AUX_INTERNAL_H
#include <stdbool.h>
#include <stddef.h>

struct virtio_device;
struct i2c_adapter;
struct spi_controller;
struct completion;

extern struct i2c_adapter*virtio_i2c_get_adapter(struct virtio_device*vdev);
extern struct spi_controller*virtio_spi_get_controller(struct virtio_device*vdev);
#ifdef CONFIG_FULL_SELFTEST
extern void virtio_i2c_test_set_submit_hook(bool(*hook)(struct virtio_device*vdev,size_t queued));
extern void virtio_i2c_test_set_remove_done(struct completion*done);
#endif

#endif
