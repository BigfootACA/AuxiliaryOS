/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_STORAGE_ZRAM_H
#define KERNEL_STORAGE_ZRAM_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/storage/block.h>

typedef struct zram_device zram_device;

#define ZRAM_MAJOR 243U

typedef struct zram_stats{
	uint64_t orig_data_size;
	uint64_t compr_data_size;
	/* Resident pool, metadata, buffers and codec workspaces owned by zram. */
	uint64_t mem_used_total;
	uint64_t mem_limit;
	uint64_t mem_used_max;
	uint64_t pages_stored;
	uint64_t same_pages;
	uint64_t huge_pages;
	uint64_t failed_reads;
	uint64_t failed_writes;
	uint64_t invalid_io;
	uint64_t notify_free;
}zram_stats;

/* The device owns its page metadata and the backing pool after creation. */
extern int zram_create(const char*name,dev_t dev,size_t bytes,zram_device**out);
extern int zram_destroy(zram_device*zram);
extern int zram_reset(zram_device*zram);
extern int zram_set_mem_limit(zram_device*zram,size_t bytes);
extern size_t zram_disksize(const zram_device*zram);
extern size_t zram_pages(const zram_device*zram);
extern int zram_get_stats(const zram_device*zram,zram_stats*out);
extern bool zram_decompress_ready(const zram_device*zram);
extern size_t zram_decompress_allocations(const zram_device*zram);

/* Page operations are used by the anonymous swap backend. */
extern int zram_store_page(zram_device*zram,size_t index,const void*data);
extern int zram_read_page(zram_device*zram,size_t index,void*data);
extern int zram_clone_page(zram_device*zram,size_t from,size_t to);
extern bool zram_discard_page(zram_device*zram,size_t index);

#endif
