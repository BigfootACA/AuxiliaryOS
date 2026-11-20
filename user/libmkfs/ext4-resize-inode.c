/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ext4-grow.h"
#include<kernel/fs/ext4-profile.h>

#define EXT4_RESIZE_BLOCK_SIZE 4096U
#define EXT4_RESIZE_POINTERS (EXT4_RESIZE_BLOCK_SIZE/4U)

static uint64_t inode_table_block(const uint8_t*descriptor,uint16_t size){
	uint64_t block=get32(descriptor+8);
	if(size>=64)block|=(uint64_t)get32(descriptor+40)<<32;
	return block;
}

static uint32_t inode_checksum(const ext4_grow_geometry*geometry,uint8_t*inode,bool high){
	uint16_t low_value=get16(inode+124),high_value=high?get16(inode+130):0;
	uint32_t seed=mkfs_ext4_crc32c(~0U,geometry->superblock+104,16);
	uint32_t checksum;
	put16(inode+124,0);
	if(high)put16(inode+130,0);
	seed=mkfs_ext4_inode_seed(seed,7,get32(inode+100));
	checksum=mkfs_ext4_crc32c(seed,inode,geometry->inode_size);
	put16(inode+124,low_value);
	if(high)put16(inode+130,high_value);
	return checksum;
}

static int verify_backup_pointers(mkfs_disk*disk,const ext4_grow_geometry*geometry,
uint32_t primary,uint8_t*buffer){
	uint32_t index=0;
	int error=mkfs_read(disk,(uint64_t)primary*EXT4_RESIZE_BLOCK_SIZE,
		buffer,EXT4_RESIZE_BLOCK_SIZE);
	if(error)return error;
	for(uint32_t group=1;group<geometry->old_groups;group++){
		uint64_t expected;
		if(!mkfs_ext4_growth_has_super(geometry,group))continue;
		if(index>=EXT4_RESIZE_POINTERS)return EOPNOTSUPP;
		expected=(uint64_t)group*geometry->blocks_per_group+primary;
		if(expected>=geometry->old_blocks||expected>UINT32_MAX||
		   get32(buffer+index*4)!=expected)return EINVAL;
		index++;
	}
	for(;index<EXT4_RESIZE_POINTERS;index++)if(get32(buffer+index*4))return EINVAL;
	return 0;
}

static int verify_dind_block(mkfs_disk*disk,const ext4_grow_geometry*geometry,
const uint8_t*descriptors,uint32_t block,uint8_t*bitmap){
	uint32_t group=block/geometry->blocks_per_group;
	uint32_t bit=block%geometry->blocks_per_group;
	uint64_t first=(uint64_t)group*geometry->blocks_per_group;
	uint64_t table_blocks=div_up((uint64_t)geometry->inode_size*geometry->inodes_per_group,
		EXT4_RESIZE_BLOCK_SIZE);
	const uint8_t*owner;
	uint64_t bitmap_block;
	int error;
	if(group>=geometry->old_groups)return EINVAL;
	if(mkfs_ext4_growth_has_super(geometry,group)&&
	   block>=first&&block-first<=geometry->old_desc_blocks+geometry->reserved_gdt)return EINVAL;
	for(uint32_t index=0;index<geometry->old_groups;index++){
		const uint8_t*descriptor=descriptors+(uint64_t)index*geometry->desc_size;
		uint64_t block_bitmap=get32(descriptor),inode_bitmap=get32(descriptor+4);
		uint64_t table=inode_table_block(descriptor,geometry->desc_size);
		if(geometry->desc_size>=64){
			block_bitmap|=(uint64_t)get32(descriptor+32)<<32;
			inode_bitmap|=(uint64_t)get32(descriptor+36)<<32;
		}
		if(block==block_bitmap||block==inode_bitmap||
		   (block>=table&&block-table<table_blocks))return EINVAL;
	}
	owner=descriptors+(uint64_t)group*geometry->desc_size;
	if(get16(owner+18)&2U)return EINVAL;
	bitmap_block=get32(owner);
	if(geometry->desc_size>=64)bitmap_block|=(uint64_t)get32(owner+32)<<32;
	error=mkfs_read(disk,bitmap_block*EXT4_RESIZE_BLOCK_SIZE,bitmap,EXT4_RESIZE_BLOCK_SIZE);
	if(error)return error;
	if(!(bitmap[bit/8]&(1U<<(bit%8))))return EINVAL;
	if(geometry->ro_compat&EXT4_PROFILE_RO_METADATA_CSUM){
		uint32_t expected=get16(owner+24);
		uint32_t actual=mkfs_ext4_crc32c(~0U,geometry->superblock+104,16);
		actual=mkfs_ext4_crc32c(actual,bitmap,div_up(geometry->blocks_per_group,8));
		if(geometry->desc_size>=64)expected|=(uint32_t)get16(owner+56)<<16;
		else actual&=0xffffU;
		if(expected!=actual)return EINVAL;
	}
	return 0;
}

int mkfs_ext4_growth_resize_inode(mkfs_disk*disk,const ext4_grow_geometry*geometry,
const uint8_t*descriptors,bool write_changes){
	uint32_t old_reserved=geometry->reserved_gdt;
	uint32_t consumed=geometry->new_desc_blocks-geometry->old_desc_blocks;
	uint32_t new_reserved=old_reserved-consumed,old_backups=0,new_backups=0;
	uint64_t inode_offset,old_sectors,new_sectors;
	uint8_t*inode=NULL,*dind=NULL,*buffer=NULL;
	uint32_t dind_block;
	bool checksum_high;
	int error=0;
	if(!(geometry->compat&EXT4_PROFILE_COMPAT_RESIZE_INODE))return 0;
	if(old_reserved>EXT4_RESIZE_POINTERS||consumed>old_reserved)return EINVAL;
	for(uint32_t group=1;group<geometry->new_groups;group++){
		uint64_t last;
		if(!mkfs_ext4_growth_has_super(geometry,group))continue;
		new_backups++;
		if(group<geometry->old_groups)old_backups++;
		last=(uint64_t)group*geometry->blocks_per_group+geometry->old_desc_blocks+old_reserved;
		if(last>UINT32_MAX||last>=geometry->new_blocks)return EOPNOTSUPP;
	}
	if(new_backups>EXT4_RESIZE_POINTERS)return EOPNOTSUPP;
	old_sectors=(1ULL+(uint64_t)old_reserved*(1ULL+old_backups))*8;
	new_sectors=(1ULL+(uint64_t)new_reserved*(1ULL+new_backups))*8;
	if(old_sectors>UINT32_MAX||new_sectors>UINT32_MAX)return EOPNOTSUPP;
	inode=malloc(geometry->inode_size);
	dind=malloc(EXT4_RESIZE_BLOCK_SIZE);
	buffer=malloc(EXT4_RESIZE_BLOCK_SIZE);
	if(!inode||!dind||!buffer){error=ENOMEM;goto done;}
	inode_offset=inode_table_block(descriptors,geometry->desc_size)*EXT4_RESIZE_BLOCK_SIZE+
		(uint64_t)6*geometry->inode_size;
	error=mkfs_read(disk,inode_offset,inode,geometry->inode_size);
	if(error)goto done;
	if((get16(inode)&0170000)!=0100000||get16(inode+26)!=1||
	   (get32(inode+32)&0x000c0000U)||get32(inode+28)!=old_sectors||get16(inode+116)){
		error=EINVAL;goto done;
	}
	checksum_high=geometry->inode_size>=132&&get16(inode+128)>=4;
	if(geometry->ro_compat&EXT4_PROFILE_RO_METADATA_CSUM){
		uint32_t expected=get16(inode+124),actual=inode_checksum(geometry,inode,checksum_high);
		if(checksum_high)expected|=(uint32_t)get16(inode+130)<<16;
		else actual&=0xffffU;
		if(expected!=actual){error=EINVAL;goto done;}
	}
	for(uint32_t index=0;index<15;index++){
		if(index!=13&&get32(inode+40+index*4)){error=EINVAL;goto done;}
	}
	dind_block=get32(inode+92);
	if(!dind_block||dind_block>=geometry->old_blocks||
	   dind_block<=geometry->old_desc_blocks+old_reserved){error=EINVAL;goto done;}
	error=verify_dind_block(disk,geometry,descriptors,dind_block,buffer);
	if(error)goto done;
	error=mkfs_read(disk,(uint64_t)dind_block*EXT4_RESIZE_BLOCK_SIZE,dind,EXT4_RESIZE_BLOCK_SIZE);
	if(error)goto done;
	for(uint32_t index=0;index<EXT4_RESIZE_POINTERS;index++){
		uint32_t expected=0;
		for(uint32_t offset=0;offset<old_reserved;offset++){
			uint32_t desc=geometry->old_desc_blocks+offset;
			if(desc%EXT4_RESIZE_POINTERS==index)expected=1+desc;
		}
		if(get32(dind+index*4)!=expected){error=EINVAL;goto done;}
	}
	for(uint32_t offset=0;offset<old_reserved;offset++){
		error=verify_backup_pointers(disk,geometry,1+geometry->old_desc_blocks+offset,buffer);
		if(error)goto done;
	}
	if(!write_changes)goto done;
	disk->old_metadata_dirty=true;
	memset(dind,0,EXT4_RESIZE_BLOCK_SIZE);
	for(uint32_t offset=0;offset<new_reserved;offset++){
		uint32_t desc=geometry->new_desc_blocks+offset,primary=1+desc,index=0;
		put32(dind+(desc%EXT4_RESIZE_POINTERS)*4,primary);
		memset(buffer,0,EXT4_RESIZE_BLOCK_SIZE);
		for(uint32_t group=1;group<geometry->new_groups;group++){
			if(!mkfs_ext4_growth_has_super(geometry,group))continue;
			put32(buffer+index*4,(uint64_t)group*geometry->blocks_per_group+primary);
			index++;
		}
		error=mkfs_write(disk,(uint64_t)primary*EXT4_RESIZE_BLOCK_SIZE,buffer,EXT4_RESIZE_BLOCK_SIZE);
		if(error)goto done;
	}
	error=mkfs_write(disk,(uint64_t)dind_block*EXT4_RESIZE_BLOCK_SIZE,dind,EXT4_RESIZE_BLOCK_SIZE);
	if(error)goto done;
	put32(inode+28,new_sectors);
	if(geometry->ro_compat&EXT4_PROFILE_RO_METADATA_CSUM){
		uint32_t checksum=inode_checksum(geometry,inode,checksum_high);
		put16(inode+124,checksum);
		if(checksum_high)put16(inode+130,checksum>>16);
	}
	error=mkfs_write(disk,inode_offset,inode,geometry->inode_size);
done:
	free(buffer);
	free(dind);
	free(inode);
	return error;
}
