/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * MBR and GPT partition discovery
 *
 */

#include<crc.h>
#include<stdio.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>
#include"block-partition-private.h"

#define GPT_HEADER_MIN_SIZE 92U
#define GPT_ENTRY_MIN_SIZE 128U
#define GPT_MAX_ENTRY_BYTES (16U*1024U*1024U)

static unsigned block_extended_minor;

static uint32_t le32(const uint8_t*p){
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

static uint64_t le64(const uint8_t*p){
	return (uint64_t)le32(p)|(uint64_t)le32(p+4U)<<32;
}

static void store_le32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

static bool bytes_zero(const uint8_t*data,size_t length){
	for(size_t i=0;i<length;i++)if(data[i])return false;
	return true;
}

static bool gpt_name_append(char*name,size_t length,size_t*used,uint32_t codepoint){
	unsigned bytes;
	if(codepoint<=0x7fU)bytes=1;
	else if(codepoint<=0x7ffU)bytes=2;
	else if(codepoint<=0xffffU)bytes=3;
	else bytes=4;
	if(*used+bytes>=length)return false;
	if(bytes==1)name[(*used)++]=(char)codepoint;
	else if(bytes==2){
		name[(*used)++]=(char)(0xc0U|(codepoint>>6));
		name[(*used)++]=(char)(0x80U|(codepoint&0x3fU));
	}else if(bytes==3){
		name[(*used)++]=(char)(0xe0U|(codepoint>>12));
		name[(*used)++]=(char)(0x80U|((codepoint>>6)&0x3fU));
		name[(*used)++]=(char)(0x80U|(codepoint&0x3fU));
	}else{
		name[(*used)++]=(char)(0xf0U|(codepoint>>18));
		name[(*used)++]=(char)(0x80U|((codepoint>>12)&0x3fU));
		name[(*used)++]=(char)(0x80U|((codepoint>>6)&0x3fU));
		name[(*used)++]=(char)(0x80U|(codepoint&0x3fU));
	}
	return true;
}

static void gpt_partition_name(const uint8_t*entry,size_t entry_size,char*name,size_t length){
	size_t units=entry_size>56U?MIN((entry_size-56U)/2U,36U):0,used=0;
	for(size_t index=0;index<units;index++){
		uint32_t codepoint=(uint32_t)entry[56U+index*2U]|(uint32_t)entry[57U+index*2U]<<8;
		if(!codepoint)break;
		if(codepoint>=0xd800U&&codepoint<=0xdbffU&&index+1U<units){
			uint32_t low=(uint32_t)entry[58U+index*2U]|(uint32_t)entry[59U+index*2U]<<8;
			if(low>=0xdc00U&&low<=0xdfffU){
				codepoint=0x10000U+((codepoint-0xd800U)<<10)+(low-0xdc00U);
				index++;
			}else codepoint=0xfffdU;
		}else if(codepoint>=0xdc00U&&codepoint<=0xdfffU)codepoint=0xfffdU;
		if(!gpt_name_append(name,length,&used,codepoint))break;
	}
	name[used]=0;
}

int blk_partition_add(gendisk*d,unsigned index,sector_t start,sector_t count,const char*label,const blk_partition_info*info){
	gendisk*p;
	unsigned extended_minor;
	int used;
	int r;
	if(unlikely(!d||index>=BLOCK_MAX_PARTITIONS||!count))return EINVAL;
	if(d->partitions[index])return EEXIST;
	if(unlikely(start>d->capacity||count>d->capacity-start||d->start_sector>UINT64_MAX-start))return ERANGE;
	if(unlikely(!(p=zalloc(sizeof(*p)))))return ENOMEM;
	used=snprintf(p->name,sizeof(p->name),"%s%u",d->name,index+1U);
	if(unlikely(used<0||(size_t)used>=sizeof(p->name))){
		free(p);
		return ENAMETOOLONG;
	}
	if(index<BLOCK_LEGACY_PARTITIONS)
		p->dev=makedev(major(d->dev),minor(d->dev)+index+1U);
	else{
		extended_minor=__atomic_fetch_add(&block_extended_minor,1U,__ATOMIC_RELAXED);
		p->dev=makedev(BLOCK_EXTENDED_MAJOR,extended_minor);
	}
	if(label)strlcpy(p->part_label,label,sizeof(p->part_label));
	p->partition.number=index+1U;
	p->capacity=count;
	p->start_sector=d->start_sector+start;
	p->logical_block_size=d->logical_block_size;
	p->physical_block_size=d->physical_block_size;
	p->io_align=d->io_align;
	p->minimum_io_size=d->minimum_io_size;
	p->optimal_io_size=d->optimal_io_size;
	if(d->physical_block_size){
		unsigned physical=d->physical_block_size;
		unsigned shift=(unsigned)(start%(physical/BLOCK_SECTOR_SIZE))*BLOCK_SECTOR_SIZE;
		p->alignment_offset=(unsigned)(((uint64_t)d->alignment_offset+physical-shift)%physical);
	}
	p->read_only=d->read_only;
	p->hardware_read_only=d->hardware_read_only;
	p->removable=d->removable;
	p->no_media=d->no_media;
	p->write_caching=d->write_caching;
	p->identity=d->identity;
	if(info)p->partition=*info;
	p->queue=d->queue,p->ops=d->ops,p->private=d->private,p->parent=d;
	d->partitions[index]=p;
	if((r=add_disk(p))!=0){
		d->partitions[index]=NULL;
		free(p);
		return r;
	}
	/* Android dynamic partitions live inside "super"; map them as dm devices. */
	if(label&&!strcmp(label,"super"))(void)dm_android_super_scan(p);
	return 0;
}

static int blk_parse_gpt(gendisk*d,size_t block,sector_t ratio,uint32_t mbr_disk_signature){
	uint8_t*header=NULL,*entries=NULL;
	uint64_t disk_blocks=d->capacity/ratio;
	uint64_t first_usable,last_usable,entry_lba;
	uint32_t header_size,header_crc,entry_count,entry_size,entries_crc;
	size_t entries_bytes,read_bytes;
	unsigned found=0;
	blk_partition_info disk_info={0};
	int first_error=0;
	int r;
	if(unlikely(d->capacity%ratio||disk_blocks<3U))return EINVAL;
	if(unlikely(!(header=malloc(block))))return ENOMEM;
	if((r=blk_read(d,ratio,header,block))!=0)goto out;
	if(memcmp(header,"EFI PART",8U)){
		r=ENOENT;
		goto out;
	}
	header_size=le32(header+12U);
	header_crc=le32(header+16U);
	first_usable=le64(header+40U);
	last_usable=le64(header+48U);
	entry_lba=le64(header+72U);
	entry_count=le32(header+80U);
	entry_size=le32(header+84U);
	entries_crc=le32(header+88U);
	if(
		header_size<GPT_HEADER_MIN_SIZE||header_size>block||le64(header+24U)!=1U||le64(header+32U)>=disk_blocks||
		first_usable>last_usable||last_usable>=disk_blocks||!entry_lba||entry_lba>=disk_blocks||!entry_count||
		entry_size<GPT_ENTRY_MIN_SIZE||(entry_size&7U)
	){
		r=EINVAL;
		goto out;
	}
	store_le32(header+16U,0);
	if(crc32(header,header_size)!=header_crc){
		r=EINVAL;
		goto out;
	}
	if(entry_count>SIZE_MAX/entry_size){
		r=EOVERFLOW;
		goto out;
	}
	entries_bytes=(size_t)entry_count*entry_size;
	if(!entries_bytes||entries_bytes>GPT_MAX_ENTRY_BYTES||entries_bytes>SIZE_MAX-(block-1U)){
		r=E2BIG;
		goto out;
	}
	read_bytes=round_up(entries_bytes,block);
	if(entry_lba>disk_blocks||read_bytes/block>disk_blocks-entry_lba){
		r=ERANGE;
		goto out;
	}
	if(unlikely(!(entries=malloc(read_bytes)))){
		r=ENOMEM;
		goto out;
	}
	if((r=blk_read(d,entry_lba*ratio,entries,read_bytes))!=0)goto out;
	if(crc32(entries,entries_bytes)!=entries_crc){
		r=EINVAL;
		goto out;
	}
	disk_info.scheme=BLK_PARTITION_GPT;
	disk_info.size_lba=disk_blocks;
	disk_info.mbr_disk_signature=mbr_disk_signature;
	memcpy(disk_info.disk_guid,header+56U,sizeof(disk_info.disk_guid));
	spinlock_lock(&d->lifetime_lock);
	d->partition=disk_info;
	spinlock_unlock(&d->lifetime_lock);
	blk_disk_notify_policy_change(d);
	for(unsigned i=0;i<MIN(entry_count,BLOCK_MAX_PARTITIONS);i++){
		const uint8_t*entry=entries+(size_t)i*entry_size;
		char label[FILE_NAME_MAX];
		uint64_t first,last,blocks;
		sector_t start,count;
		blk_partition_info info=disk_info;
		if(bytes_zero(entry,16U))continue;
		first=le64(entry+32U),last=le64(entry+40U);
		if(first<first_usable||first>last||last>last_usable)continue;
		blocks=last-first+1U;
		if(first>UINT64_MAX/ratio||blocks>UINT64_MAX/ratio){
			if(!first_error)first_error=EOVERFLOW;
			continue;
		}
		start=first*ratio,count=blocks*ratio;
		info.number=i+1U;
		info.start_lba=first;
		info.size_lba=blocks;
		memcpy(info.type_guid,entry,sizeof(info.type_guid));
		memcpy(info.unique_guid,entry+16U,sizeof(info.unique_guid));
		info.gpt_attributes=le64(entry+48U);
		memcpy(info.gpt_entry,entry,sizeof(info.gpt_entry));
		gpt_partition_name(entry,entry_size,label,sizeof(label));
		if((r=blk_partition_add(d,i,start,count,label,&info))!=0){
			if(!first_error)first_error=r;
			continue;
		}
		found++;
	}
	r=found?0:first_error?:ENOENT;
out:
	free(entries);
	free(header);
	return r;
}

static int blk_parse_mbr_table(gendisk*d,const uint8_t*sector,sector_t ratio){
	unsigned found=0;
	blk_partition_info disk_info={
		.scheme=BLK_PARTITION_MBR,
		.size_lba=d->capacity/ratio,
		.mbr_disk_signature=le32(sector+440U),
	};
	int first_error=0;
	spinlock_lock(&d->lifetime_lock);
	d->partition=disk_info;
	spinlock_unlock(&d->lifetime_lock);
	blk_disk_notify_policy_change(d);
	for(unsigned i=0;i<4U;i++){
		const uint8_t*entry=sector+446U+i*16U;
		uint64_t logical_start=le32(entry+8U),logical_count=le32(entry+12U);
		sector_t start,count;
		blk_partition_info info=disk_info;
		int r;
		if(!entry[4]||entry[4]==0xeeU||!logical_count)continue;
		if(logical_start>UINT64_MAX/ratio||logical_count>UINT64_MAX/ratio){
			if(!first_error)first_error=EOVERFLOW;
			continue;
		}
		start=logical_start*ratio,count=logical_count*ratio;
		info.number=i+1U;
		info.start_lba=logical_start;
		info.size_lba=logical_count;
		info.mbr_type=entry[4];
		memcpy(info.mbr_entry,entry,sizeof(info.mbr_entry));
		if((r=blk_partition_add(d,i,start,count,NULL,&info))!=0){
			if(!first_error)first_error=r;
			continue;
		}
		found++;
	}
	return found?0:first_error?:ENOENT;
}

static int parse_partitions(gendisk*d){
	uint8_t*sector;
	size_t block;
	sector_t ratio;
	bool protective=false;
	int r;
	if(unlikely(!d||d->parent))RET(EINVAL);
	block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	ratio=block/BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE||!ratio))RET(EINVAL);
	if(unlikely(!(sector=malloc(block))))RET(ENOMEM);
	if(unlikely((r=blk_read(d,0,sector,block))!=0)){
		free(sector);
		return r;
	}
	if(sector[510]!=0x55||sector[511]!=0xaa){
		free(sector);
		return blk_parse_eltorito(d);
	}
	for(unsigned i=0;i<4U;i++)if(sector[446U+i*16U+4U]==0xeeU)protective=true;
	if(protective){
		uint32_t mbr_disk_signature=le32(sector+440U);
		free(sector);
		return blk_parse_gpt(d,block,ratio,mbr_disk_signature);
	}
	r=blk_parse_mbr_table(d,sector,ratio);
	free(sector);
	return r;
}

int blk_parse_partitions(gendisk*d){
	int r;
	if(!d||d->parent)RET(EINVAL);
	if((r=blk_disk_enter_io(d)))return r;
	r=parse_partitions(d);
	blk_disk_exit_io(d);
	return r;
}
