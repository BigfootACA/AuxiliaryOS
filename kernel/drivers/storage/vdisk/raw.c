/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vdisk-raw"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<kernel/storage/block.h>
#include<kernel/storage/vdisk.h>
#include"vdisk-private.h"

static const char*const raw_extensions[]={"raw","img","bin",NULL};
static const vdisk_format raw_format;

static int raw_probe(vdisk_source*source,vdisk_probe_result*result){
	(void)source;
	(void)result;
	return ENOENT;
}

static int raw_open(vdisk_source*source,const vdisk_open_options*options,
	vdisk_image**out){
	vdisk_image*image;
	uint64_t size;
	(void)options;
	if(!source||!out)return EINVAL;
	*out=NULL;
	size=vdisk_source_size(source);
	if(!size||size%BLOCK_SECTOR_SIZE||size>INT64_MAX)return EINVAL;
	if(!(image=zalloc(sizeof(*image))))return ENOMEM;
	image->virtual_size=size;
	image->logical_block_size=BLOCK_SECTOR_SIZE;
	image->cluster_size=BLOCK_SECTOR_SIZE;
	image->read_only=true;
	*out=image;
	return 0;
}

static int raw_map(vdisk_image*image,uint64_t offset,vdisk_map*map){
	if(!image||!map)return EINVAL;
	if(offset>=image->virtual_size)return EINVAL;
	map->type=VDISK_MAP_DATA;
	map->offset=offset;
	map->length=MIN(image->virtual_size-offset,(uint64_t)(1U<<20));
	return 0;
}

static const vdisk_format raw_format={
	.name="raw",
	.aliases=NULL,
	.extensions=raw_extensions,
	.capabilities=VDISK_CAP_READ|VDISK_CAP_FLUSH,
	.probe=raw_probe,
	.open=raw_open,
	.close=NULL,
	.map=raw_map,
	.read=NULL,
	.write=NULL,
	.flush=NULL,
	.discard=NULL,
	.inspect=NULL,
};
REGISTER_VDISK_FORMAT(raw_format);
