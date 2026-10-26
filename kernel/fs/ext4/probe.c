/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ext4.h"
#include<stdio.h>
#include<kernel/storage/block-registry.h>

int ext_probe(void*source,bool*match){
	gendisk*disk=source;
	if(!disk||!match)return EINVAL;
	*match=false;
	uint64_t generation=blk_disk_media_generation(disk);
	ext_super view={.disk=disk};
	uint8_t magic[2];
	int error=ext_raw_read(&view,1024+56,magic,sizeof(magic));
	if(!error&&generation!=blk_disk_media_generation(disk))error=ESTALE;
	if(!error)*match=ext_get_le16(magic)==EXT_MAGIC;
	return error;
}

int ext_probe_metadata(void*source,fs_volume_metadata*metadata){
	gendisk*disk=source;
	uint8_t super[1024];
	uint64_t generation;
	int error;
	if(!disk||!metadata)return EINVAL;
	memzero(metadata,sizeof(*metadata));
	generation=blk_disk_media_generation(disk);
	ext_super view={.disk=disk};
	if((error=ext_raw_read(&view,1024,super,sizeof(super)))!=0)return error;
	if(generation!=blk_disk_media_generation(disk))return ESTALE;
	if(ext_get_le16(super+56)!=EXT_MAGIC)return ENOENT;
	snprintf(metadata->uuid,sizeof(metadata->uuid),
		"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		super[104],super[105],super[106],super[107],super[108],super[109],
		super[110],super[111],super[112],super[113],super[114],super[115],
		super[116],super[117],super[118],super[119]);
	size_t length=strnlen((const char*)super+120,16);
	while(length&&(super[120+length-1]==' '||!super[120+length-1]))length--;
	memcpy(metadata->label,super+120,length);
	metadata->label[length]=0;
	return 0;
}
