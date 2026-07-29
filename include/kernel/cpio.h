/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ASCII cpio (newc) archives and the initramfs
 *
 */

#ifndef _KERNEL_CPIO_H
#define _KERNEL_CPIO_H
#include<sys/stat.h>
#ifdef __cplusplus
extern "C"{
#endif

#if defined(HAVE_size_t)&&defined(HAVE_bool)&&defined(HAVE_file)
/*
 * kernel/fs/cpio/cpio.c: unpack a newc archive into the tree under root.
 * Missing parent directories are created, so an archive that lists a child
 * before its parent still works.
 */
extern int cpio_extract(file*root,const void*image,size_t size,size_t*count);

// kernel/fs/cpio/cpio.c: does this look like a newc archive?
extern bool cpio_is_valid(const void*image,size_t size);
#endif

#if defined(HAVE_bool)
/*
 * kernel/fs/cpio/initramfs.c: mount a tmpfs as the root and unpack the
 * initrd the bootloader passed in the device tree into it. Returns false
 * when there is no usable initrd, leaving the existing root in place.
 */
extern bool initramfs_load(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
