/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_KIFS_SOURCE_H
#define KERNEL_FS_KIFS_SOURCE_H

#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/fs/filesystem.h>

typedef struct kifs_node{
	const char*path;
	file_type type;
	const void*data;
	const uint64_t*len;
	size_t size;
	mode_t mode;
	bool root_mask;
	const uint8_t*capability;
	size_t capability_size;
	uid_t uid;
	gid_t gid;
}kifs_node;

static inline size_t kifs_node_size(const kifs_node*node){
	return node?(node->len?(size_t)*node->len:node->size):0;
}

typedef struct kifs_source{
	const char*name;
	int(*init)(void);
	const kifs_node*(*lookup)(const char*path);
	const kifs_node*(*at)(size_t index);
	size_t(*count)(void);
	size_t(*bytes)(void);
}kifs_source;

typedef struct kifs_cpio kifs_cpio;

extern const kifs_source kifs_source_builtin;
extern const kifs_source kifs_source_cpio;
#ifdef CONFIG_KIFS_COMPRESS_ZSTD
int kifs_unpack_zstd(const void *input, size_t input_size, void *output,
		     size_t output_size);
#endif

int kifs_cpio_create(const void*image,size_t size,const char*root,
	kifs_cpio**out);
void kifs_cpio_destroy(kifs_cpio*cpio);
const kifs_node*kifs_cpio_lookup(const kifs_cpio*cpio,const char*path);
const kifs_node*kifs_cpio_at(const kifs_cpio*cpio,size_t index);
size_t kifs_cpio_count(const kifs_cpio*cpio);
size_t kifs_cpio_bytes(const kifs_cpio*cpio);

#endif
