/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ASCII cpio archives and the initramfs
 *
 */

#ifndef _KERNEL_CPIO_H
#define _KERNEL_CPIO_H
#include<sys/stat.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct cpio_parser cpio_parser;

#if defined(HAVE_size_t)&&defined(HAVE_bool)&&defined(HAVE_file)
/*
 * kernel/fs/cpio/core.c: unpack a registered archive into the tree under root.
 * Missing parent directories are created, so an archive that lists a child
 * before its parent still works.
 */
extern int cpio_extract(file*root,const void*image,size_t size,size_t*count);

// kernel/fs/cpio/core.c: does this look like a registered archive?
extern bool cpio_is_valid(const void*image,size_t size);

/*
 * kernel/fs/cpio/parser.c: parse an archive fed in arbitrary pieces.
 * begin() starts one segment, feed() consumes bytes it can, and end()
 * reports the entries of that segment. continuous segments may contain
 * several archives separated by padding.
 */
extern cpio_parser*cpio_parser_create(file*root);
extern void cpio_parser_destroy(cpio_parser*parser);
extern int cpio_parser_begin(cpio_parser*parser,bool continuous);
extern int cpio_parser_feed(cpio_parser*parser,const void*buff,size_t len,
	size_t*used);
extern int cpio_parser_end(cpio_parser*parser,size_t*entries);
extern bool cpio_parser_complete(const cpio_parser*parser);
#endif

#if defined(HAVE_bool)
/*
 * kernel/fs/cpio/initramfs.c: unpack the initrd into the existing root.
 * Returns false when there is no usable initrd, leaving the root in place.
 */
extern bool initramfs_load(void);

/* kernel/fs/cpio/initramfs.c: unpack a whole initrd image into root. */
extern int initramfs_extract(file*root,const void*image,size_t size,
	size_t*entries);
#endif

#ifdef __cplusplus
}
#endif
#endif
