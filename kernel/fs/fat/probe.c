/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat.h"
#include<stdio.h>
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

typedef struct fat_probe_layout{
	uint16_t bps,reserved,root_entries;
	uint8_t spc,fats,active_fat;
	uint32_t total,spf,clusters,first_root,first_data,max_cluster;
	bool fat32;
}fat_probe_layout;

static int fat_probe_parse(const uint8_t*boot,fat_probe_layout*layout){
	uint32_t root_sectors,data_sectors;
	layout->bps=fat_get_le16(boot+11),layout->spc=boot[13];
	layout->reserved=fat_get_le16(boot+14),layout->fats=boot[16];
	layout->root_entries=fat_get_le16(boot+17);
	layout->total=fat_get_le16(boot+19)?:fat_get_le32(boot+32);
	layout->spf=fat_get_le16(boot+22)?:fat_get_le32(boot+36);
	if(layout->bps<512||layout->bps>4096||(layout->bps&(layout->bps-1))||
		!layout->spc||(layout->spc&(layout->spc-1))||layout->spc>128||
		!layout->reserved||!layout->fats||!layout->total||!layout->spf)return EINVAL;
	root_sectors=((uint32_t)layout->root_entries*32U+(layout->bps-1))/layout->bps;
	if((uint64_t)layout->reserved+(uint64_t)layout->fats*layout->spf+
		root_sectors>=layout->total)return EINVAL;
	data_sectors=layout->total-(layout->reserved+
		(uint32_t)layout->fats*layout->spf+root_sectors);
	layout->clusters=data_sectors/layout->spc;
	if(!layout->clusters)return EINVAL;
	layout->fat32=layout->clusters>=65525;
	layout->active_fat=0;
	if(layout->fat32){
		if(layout->root_entries||fat_get_le16(boot+22))return EINVAL;
		uint16_t flags=fat_get_le16(boot+40);
		if(flags&0x0080U)layout->active_fat=(uint8_t)(flags&0x000fU);
		if(layout->active_fat>=layout->fats)return EINVAL;
	}else if(!layout->root_entries||!fat_get_le16(boot+22))return EINVAL;
	layout->first_root=layout->reserved+(uint32_t)layout->fats*layout->spf;
	layout->first_data=layout->first_root+root_sectors;
	if(layout->fat32)layout->max_cluster=MIN(layout->clusters+1U,0x0fffffefU);
	else if(layout->clusters<4085)layout->max_cluster=MIN(layout->clusters+1U,0x0fefU);
	else layout->max_cluster=MIN(layout->clusters+1U,0xffefU);
	return 0;
}

static int fat_probe_group_label(
	fat_super*sb,uint64_t offset,uint32_t bytes,char*label,size_t size,bool*found,bool*end
){
	uint8_t buffer[BLOCK_SECTOR_SIZE];
	for(uint32_t done=0;done<bytes;done+=sizeof(buffer)){
		size_t chunk=MIN((uint32_t)sizeof(buffer),bytes-done);
		size_t length=11;
		int r;
		if((r=fat_raw_read(sb,offset+done,buffer,chunk))!=0)return r;
		for(size_t i=0;i+FAT_DIRENT_SIZE<=chunk;i+=FAT_DIRENT_SIZE){
			const uint8_t*entry=buffer+i;
			if(!entry[0]){
				*end=true;
				return 0;
			}
			if(entry[0]==0xe5U)continue;
			if((entry[11]&0x3fU)==FAT_ATTR_LFN)continue;
			if((entry[11]&(FAT_ATTR_VOLUME|FAT_ATTR_DIRECTORY))!=FAT_ATTR_VOLUME)
				continue;
			if(entry[20]||entry[21]||entry[26]||entry[27])continue;
			while(length&&entry[length-1]==' ')length--;
			if(length>=size)return ENOSPC;
			memcpy(label,entry,length),label[length]=0;
			if(label[0]==0x05)label[0]=(char)0xe5;
			*found=true;
			return 0;
		}
	}
	return 0;
}

static int fat_probe_root_label(
	fat_super*sb,const fat_probe_layout*layout,const uint8_t*boot,
	char*label,size_t size,bool*found
){
	uint32_t cluster,next,bytes;
	bool end=false;
	uint64_t offset;
	int r;
	if(!layout->fat32)
		return fat_probe_group_label(sb,(uint64_t)layout->first_root*layout->bps,
			(uint32_t)layout->root_entries*32U,label,size,found,&end);
	cluster=fat_get_le32(boot+44)&0x0fffffffU;
	if(cluster<2||cluster>layout->max_cluster)return 0;
	bytes=(uint32_t)layout->spc*layout->bps;
	for(unsigned loops=0;loops<100U&&cluster>=2&&cluster<=layout->max_cluster;loops++){
		offset=((uint64_t)layout->first_data+
			(uint64_t)(cluster-2U)*layout->spc)*layout->bps;
		if((r=fat_probe_group_label(sb,offset,bytes,label,size,found,&end))!=0)return r;
		if(*found||end)return 0;
		if((r=fat_entry_get(sb,cluster,&next))!=0)return r;
		if(next>=0x0ffffff8U||next==cluster)break;
		cluster=next;
	}
	return 0;
}

int fat_probe_metadata(void*source,fs_volume_metadata*metadata){
	gendisk*disk=source;
	uint8_t boot[BLOCK_SECTOR_SIZE];
	fat_probe_layout layout;
	uint64_t generation;
	unsigned serial,label;
	bool found=false;
	const uint8_t*bytes;
	size_t length;
	int error;
	if(!disk||!metadata)return EINVAL;
	memzero(metadata,sizeof(*metadata));
	generation=blk_disk_media_generation(disk);
	fat_super view={.disk=disk,.media_generation=generation};
	if((error=fat_raw_read(&view,0,boot,sizeof(boot)))!=0)return error;
	if(generation!=blk_disk_media_generation(disk))return ESTALE;
	if(boot[510]!=0x55||boot[511]!=0xaa||!boot[16])return ENOENT;
	if((error=fat_probe_parse(boot,&layout))!=0)return ENOENT;
	view.kind=layout.fat32?FAT_KIND_32:layout.clusters<4085U?FAT_KIND_12:FAT_KIND_16;
	view.bytes_per_sector=layout.bps;
	view.first_fat_sector=layout.reserved;
	view.sectors_per_fat=layout.spf;
	view.active_fat=layout.active_fat;
	view.max_cluster=layout.max_cluster;
	if((error=fat_probe_root_label(&view,&layout,boot,
		metadata->label,sizeof(metadata->label),&found))!=0)goto out;
	if(layout.fat32)serial=67,label=71;
	else serial=39,label=43;
	if(boot[serial-1]==0x28U||boot[serial-1]==0x29U){
		bytes=boot+serial;
		snprintf(metadata->uuid,sizeof(metadata->uuid),"%02X%02X-%02X%02X",
			bytes[3],bytes[2],bytes[1],bytes[0]);
	}
	if(!found&&boot[serial-1]==0x29U&&memcmp(boot+label,"NO NAME    ",11U)){
		length=11;
		while(length&&(boot[label+length-1]==' '||!boot[label+length-1]))length--;
		memcpy(metadata->label,boot+label,length);
		metadata->label[length]=0;
	}
	error=metadata->uuid[0]||metadata->label[0]?0:ENOENT;
out:
	if(generation!=blk_disk_media_generation(disk))error=ESTALE;
	if(error)memzero(metadata,sizeof(*metadata));
	return error;
}
