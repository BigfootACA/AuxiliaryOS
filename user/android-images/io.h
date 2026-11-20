/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ANDROID_IMAGE_IO_H
#define ANDROID_IMAGE_IO_H
#include <stdint.h>
#include <stddef.h>
int image_io(int fd, uint64_t at, void *buf, size_t size, int writing);
int image_size(int fd, uint64_t *size, int reset);
#endif
