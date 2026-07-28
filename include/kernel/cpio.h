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
#ifdef __cplusplus
extern "C"{
#endif

// mode bit tests, the archive stores a POSIX mode
#ifndef S_IFMT
#define S_IFMT   0170000
#define S_IFSOCK 0140000
#define S_IFLNK  0120000
#define S_IFREG  0100000
#define S_IFBLK  0060000
#define S_IFDIR  0040000
#define S_IFCHR  0020000
#define S_IFIFO  0010000
#define S_ISLNK(m)  (((m)&S_IFMT)==S_IFLNK)
#define S_ISREG(m)  (((m)&S_IFMT)==S_IFREG)
#define S_ISDIR(m)  (((m)&S_IFMT)==S_IFDIR)
#define S_ISCHR(m)  (((m)&S_IFMT)==S_IFCHR)
#define S_ISBLK(m)  (((m)&S_IFMT)==S_IFBLK)
#define S_ISFIFO(m) (((m)&S_IFMT)==S_IFIFO)
#define S_ISSOCK(m) (((m)&S_IFMT)==S_IFSOCK)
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
