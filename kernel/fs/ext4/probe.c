/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ext4.h"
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
