/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VHDMAP_VHDX_H
#define VHDMAP_VHDX_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct vhdx_info{
	uint64_t disk_size;
	uint64_t file_size;
	uint32_t block_size;
	uint32_t sector_size;
	uint32_t chunk_ratio;
	uint64_t num_blocks;
	uint64_t bat_offset;
	uint32_t bat_length;
	bool has_parent;
}vhdx_info;

typedef int(*vhdx_block_cb)(void*ctx,uint64_t virt_off,uint64_t file_off,
	uint64_t length,bool present);

int vhdx_open(int fd,uint64_t file_size,vhdx_info*out);
int vhdx_for_each_block(int fd,const vhdx_info*info,vhdx_block_cb cb,void*ctx);
int vhdx_read(int fd,const vhdx_info*info,uint64_t offset,void*buf,size_t len);

int vhdx_selftest(void);
#endif
