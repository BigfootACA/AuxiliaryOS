/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat.h"
#include<kernel/storage/block-registry.h>

int fat_probe(void*source,bool*match){
	gendisk*disk=source;
	if(!disk||!match)return EINVAL;
	*match=false;
	uint64_t generation=blk_disk_media_generation(disk);
	fat_super view={.disk=disk};
	uint8_t boot[BLOCK_SECTOR_SIZE];
	int error=fat_raw_read(&view,0,boot,sizeof(boot));
	if(error)return error;
	if(generation!=blk_disk_media_generation(disk))return ESTALE;
	uint16_t sector=fat_get_le16(boot+11),reserved=fat_get_le16(boot+14);
	unsigned cluster=boot[13];
	*match=boot[510]==0x55&&boot[511]==0xaa&&sector>=512&&sector<=4096&&!(sector&(sector-1))&&
		cluster&&!(cluster&(cluster-1))&&reserved&&boot[16];
	return 0;
}
