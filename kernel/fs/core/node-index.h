/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_NODE_INDEX_H
#define KERNEL_FS_NODE_INDEX_H
#include<hashmap.h>

/* Driver locks protect this index and its intrusive entries. */
typedef struct fs_node_index{
	hashmap table;
	size_t comparisons;
}fs_node_index;

typedef struct fs_node_entry{
	list hash;
	uint64_t key;
	void*value;
	bool indexed;
}fs_node_entry;

extern void*fs_node_find(fs_node_index*index,uint64_t key);
extern void*fs_node_first(fs_node_index*index);
extern void*fs_node_next(fs_node_index*index,fs_node_entry*entry);
extern int fs_node_insert(fs_node_index*index,fs_node_entry*entry,uint64_t key,void*value);
extern void fs_node_erase(fs_node_index*index,fs_node_entry*entry);
extern void fs_node_index_destroy(fs_node_index*index);
#endif
