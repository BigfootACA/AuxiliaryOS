/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ext4-grow.h"
#include<int128.h>
#include<kernel/fs/ext4-profile.h>

#define EXT4_GROW_BLOCK_SIZE 4096U
#define EXT4_GROW_RESIZE_INODE 0x0010U
#define EXT4_GROW_64BIT 0x0080U
#define EXT4_GROW_METADATA_CSUM 0x0400U

int mkfs_ext4_growth_invalidate(mkfs_disk*disk,
const ext4_grow_geometry*geometry){
	if(!geometry)return EINVAL;
	return mkfs_invalidate_ext4(disk,EXT4_GROW_BLOCK_SIZE,
		geometry->blocks_per_group,
		!!(geometry->ro_compat&EXT4_PROFILE_RO_SPARSE_SUPER));
}

int mkfs_ext4_growth_geometry(mkfs_disk*disk,ext4_grow_geometry*geometry){
	uint8_t*super=geometry->superblock;
	uint64_t old_groups,new_groups,old_desc,new_desc;
	uint32_t desc_per_block;
	int error=mkfs_read(disk,1024,super,1024);
	if(error)return error;
	if(get16(super+56)!=0xef53U)return EINVAL;
	geometry->compat=get32(super+92);
	geometry->incompat=get32(super+96);
	geometry->ro_compat=get32(super+100);
	if(!ext4_write_profile_matches(ext4_install_profile(),geometry->compat,
	   geometry->incompat,geometry->ro_compat)&&
	   !ext4_write_profile_matches(ext4_android_profile(EXT4_ANDROID_STOCK),
	   geometry->compat,geometry->incompat,geometry->ro_compat)&&
	   !ext4_write_profile_matches(ext4_android_profile(EXT4_ANDROID_METADATA_CSUM),
	   geometry->compat,geometry->incompat,geometry->ro_compat))return EOPNOTSUPP;
	if(get32(super+24)!=2||get32(super+20)!=0||get32(super+28)!=2)
		return EOPNOTSUPP;
	if(get16(super+58)!=1)return EINVAL;
	if((geometry->ro_compat&EXT4_GROW_METADATA_CSUM)&&super[0x175]!=1)return EOPNOTSUPP;
	if((geometry->ro_compat&EXT4_GROW_METADATA_CSUM)&&
	   mkfs_ext4_crc32c(~0U,super,1020)!=get32(super+1020))return EINVAL;
	geometry->old_blocks=get32(super+4);
	if(geometry->incompat&EXT4_GROW_64BIT)
		geometry->old_blocks|=(uint64_t)get32(super+0x150)<<32;
	geometry->new_blocks=disk->bytes/EXT4_GROW_BLOCK_SIZE;
	geometry->blocks_per_group=get32(super+32);
	geometry->inodes_per_group=get32(super+40);
	geometry->inode_size=get16(super+88);
	geometry->desc_size=(geometry->incompat&EXT4_GROW_64BIT)?get16(super+254):32;
	geometry->reserved_gdt=get16(super+206);
	if(disk->bytes%EXT4_GROW_BLOCK_SIZE||!geometry->old_blocks||
	   !geometry->blocks_per_group||geometry->blocks_per_group>EXT4_GROW_BLOCK_SIZE*8||
	   geometry->blocks_per_group%8||
	   !geometry->inodes_per_group||geometry->inodes_per_group>EXT4_GROW_BLOCK_SIZE*8||
	   geometry->inodes_per_group%8||
	   geometry->inode_size<128||geometry->inode_size>EXT4_GROW_BLOCK_SIZE||
	   EXT4_GROW_BLOCK_SIZE%geometry->inode_size||geometry->desc_size<32||
	   geometry->desc_size>EXT4_GROW_BLOCK_SIZE||
	   ((geometry->incompat&EXT4_GROW_64BIT)&&geometry->desc_size<64)||
	   EXT4_GROW_BLOCK_SIZE%geometry->desc_size)return EINVAL;
	if(geometry->new_blocks<geometry->old_blocks)return EOPNOTSUPP;
	if(!(geometry->incompat&EXT4_GROW_64BIT)&&geometry->new_blocks>UINT32_MAX)
		return EOPNOTSUPP;
	old_groups=div_up(geometry->old_blocks,geometry->blocks_per_group);
	new_groups=div_up(geometry->new_blocks,geometry->blocks_per_group);
	if(!old_groups||new_groups>UINT32_MAX||
	   new_groups>UINT32_MAX/geometry->inodes_per_group)return EFBIG;
	desc_per_block=EXT4_GROW_BLOCK_SIZE/geometry->desc_size;
	old_desc=div_up(old_groups,desc_per_block);
	new_desc=div_up(new_groups,desc_per_block);
	if(get32(super)!=old_groups*geometry->inodes_per_group)return EINVAL;
	if(!(geometry->compat&EXT4_GROW_RESIZE_INODE)&&geometry->reserved_gdt)return EINVAL;
	if(old_desc+geometry->reserved_gdt>=geometry->blocks_per_group)return EINVAL;
	if(new_desc>old_desc){
		if(!(geometry->compat&EXT4_GROW_RESIZE_INODE)||
		   new_desc-old_desc>geometry->reserved_gdt)return EOPNOTSUPP;
	}
	geometry->old_groups=old_groups;
	geometry->new_groups=new_groups;
	geometry->old_desc_blocks=old_desc;
	geometry->new_desc_blocks=new_desc;
	return 0;
}

static bool power_of(uint32_t value,uint32_t base){
	if(!value)return false;
	while(value%base==0)value/=base;
	return value==1;
}

bool mkfs_ext4_growth_has_super(const ext4_grow_geometry*geometry,uint32_t group){
	return !(geometry->ro_compat&1U)||group==0||group==1||
		power_of(group,3)||power_of(group,5)||power_of(group,7);
}

int mkfs_ext4_growth_group(const ext4_grow_geometry*geometry,uint32_t group,
ext4_grow_group*layout){
	uint32_t reserved=geometry->reserved_gdt;
	uint64_t remaining,prefix=0,table_blocks;
	bool has_super;
	if(group<geometry->old_groups||group>=geometry->new_groups)return EINVAL;
	memset(layout,0,sizeof(*layout));
	layout->first=(uint64_t)group*geometry->blocks_per_group;
	remaining=geometry->new_blocks-layout->first;
	layout->blocks=remaining<geometry->blocks_per_group?remaining:geometry->blocks_per_group;
	has_super=mkfs_ext4_growth_has_super(geometry,group);
	if(has_super){layout->superblock=layout->first;prefix++;}
	if(has_super){
		if(geometry->compat&EXT4_GROW_RESIZE_INODE)
			reserved-=geometry->new_desc_blocks-geometry->old_desc_blocks;
		layout->descriptor_blocks=geometry->new_desc_blocks+reserved;
		if(layout->descriptor_blocks)layout->descriptors=layout->first+prefix;
		prefix+=layout->descriptor_blocks;
	}
	table_blocks=div_up((uint64_t)geometry->inode_size*geometry->inodes_per_group,
		EXT4_GROW_BLOCK_SIZE);
	if(prefix+2+table_blocks>layout->blocks)return EOPNOTSUPP;
	layout->block_bitmap=layout->first+prefix;
	layout->inode_bitmap=layout->block_bitmap+1;
	layout->inode_table=layout->inode_bitmap+1;
	layout->inode_table_blocks=table_blocks;
	return 0;
}

static uint64_t descriptor_get_block(const uint8_t*descriptor,uint16_t size,size_t offset){
	uint64_t block=get32(descriptor+offset);
	if(size>=64)block|=(uint64_t)get32(descriptor+offset+32)<<32;
	return block;
}

int mkfs_ext4_growth_read_descriptors(mkfs_disk*disk,
const ext4_grow_geometry*geometry,uint8_t**descriptors){
	uint64_t allocation=(uint64_t)geometry->new_desc_blocks*EXT4_GROW_BLOCK_SIZE;
	uint64_t table_blocks=div_up((uint64_t)geometry->inode_size*geometry->inodes_per_group,
		EXT4_GROW_BLOCK_SIZE);
	uint8_t*data;
	int error=0;
	if(allocation>SIZE_MAX)return EFBIG;
	data=calloc(1,(size_t)allocation);
	if(!data)return ENOMEM;
	for(uint32_t index=0;index<geometry->old_desc_blocks;index++){
		uint64_t block=1+(uint64_t)index;
		if(block>=geometry->old_blocks){error=EINVAL;goto done;}
		error=mkfs_read(disk,block*EXT4_GROW_BLOCK_SIZE,
			data+(uint64_t)index*EXT4_GROW_BLOCK_SIZE,EXT4_GROW_BLOCK_SIZE);
		if(error)goto done;
	}
	for(uint32_t group=0;group<geometry->old_groups;group++){
		uint8_t*descriptor=data+(uint64_t)group*geometry->desc_size;
		uint64_t block=descriptor_get_block(descriptor,geometry->desc_size,0);
		uint64_t inode=descriptor_get_block(descriptor,geometry->desc_size,4);
		uint64_t table=descriptor_get_block(descriptor,geometry->desc_size,8);
		uint64_t first=(uint64_t)group*geometry->blocks_per_group;
		uint64_t group_blocks=geometry->old_blocks-first;
		uint32_t free_blocks=get16(descriptor+12),free_inodes=get16(descriptor+14);
		uint16_t flags=get16(descriptor+18);
		if(geometry->desc_size>=64){
			free_blocks|=(uint32_t)get16(descriptor+44)<<16;
			free_inodes|=(uint32_t)get16(descriptor+46)<<16;
		}
		if(group_blocks>geometry->blocks_per_group)group_blocks=geometry->blocks_per_group;
		if(!block||block>=geometry->old_blocks||!inode||inode>=geometry->old_blocks||
		   !table||table>=geometry->old_blocks||table_blocks>geometry->old_blocks-table||
		   block==inode||(block>=table&&block-table<table_blocks)||
		   (inode>=table&&inode-table<table_blocks)||free_blocks>group_blocks||
		   free_inodes>geometry->inodes_per_group||(flags&~7U)){
			error=EINVAL;goto done;
		}
		if(geometry->ro_compat&(EXT4_GROW_METADATA_CSUM|0x10U)){
			uint16_t checksum=mkfs_ext4_group_checksum(geometry->superblock+104,
				!!(geometry->ro_compat&EXT4_GROW_METADATA_CSUM),group,
				descriptor,geometry->desc_size);
			if(checksum!=get16(descriptor+30)){error=EINVAL;goto done;}
		}
	}
	memset(data+(uint64_t)geometry->old_groups*geometry->desc_size,0,
		(size_t)(allocation-(uint64_t)geometry->old_groups*geometry->desc_size));
	*descriptors=data;
	return 0;
done:
	free(data);
	return error;
}

static void descriptor_block(uint8_t*descriptor,uint16_t size,size_t offset,
uint64_t block){
	put32(descriptor+offset,(uint32_t)block);
	if(size>=64)put32(descriptor+offset+32,(uint32_t)(block>>32));
}

static void descriptor_count(uint8_t*descriptor,uint16_t size,size_t offset,
uint32_t count){
	put16(descriptor+offset,(uint16_t)count);
	if(size>=64)put16(descriptor+(offset==28?50:offset+32),(uint16_t)(count>>16));
}

static void bitmap_checksum(const ext4_grow_geometry*geometry,uint8_t*descriptor,
const uint8_t*bitmap,bool inode){
	uint32_t count=inode?geometry->inodes_per_group:geometry->blocks_per_group;
	uint32_t checksum=mkfs_ext4_crc32c(~0U,geometry->superblock+104,16);
	checksum=mkfs_ext4_crc32c(checksum,bitmap,div_up(count,8));
	put16(descriptor+(inode?26:24),checksum);
	if(geometry->desc_size>=64)put16(descriptor+(inode?58:56),checksum>>16);
}

static void reserve_block(uint8_t*bitmap,uint64_t first,uint32_t count,uint64_t block){
	if(block>=first&&block-first<count){
		uint32_t bit=block-first;
		bitmap[bit/8]|=1U<<(bit%8);
	}
}

static int uninitialized_bitmap(const ext4_grow_geometry*geometry,
const uint8_t*descriptors,uint32_t group,uint8_t*bitmap,uint32_t count){
	uint64_t first=(uint64_t)group*geometry->blocks_per_group;
	uint64_t table_blocks=div_up((uint64_t)geometry->inode_size*geometry->inodes_per_group,
		EXT4_GROW_BLOCK_SIZE);
	bool has_super=mkfs_ext4_growth_has_super(geometry,group);
	memset(bitmap,0xff,EXT4_GROW_BLOCK_SIZE);
	for(uint32_t bit=0;bit<count;bit++)bitmap[bit/8]&=~(1U<<(bit%8));
	if(has_super)reserve_block(bitmap,first,count,first);
	if(has_super){
		uint32_t blocks=geometry->old_desc_blocks+geometry->reserved_gdt;
		for(uint32_t index=0;index<blocks;index++)reserve_block(bitmap,first,count,first+1+index);
	}
	for(uint32_t index=0;index<geometry->old_groups;index++){
		const uint8_t*descriptor=descriptors+(uint64_t)index*geometry->desc_size;
		uint64_t block=descriptor_get_block(descriptor,geometry->desc_size,0);
		uint64_t inode=descriptor_get_block(descriptor,geometry->desc_size,4);
		uint64_t table=descriptor_get_block(descriptor,geometry->desc_size,8);
		reserve_block(bitmap,first,count,block);
		reserve_block(bitmap,first,count,inode);
		if(table<first+count&&table+table_blocks>first){
			uint64_t begin=table>first?table:first;
			uint64_t end=table+table_blocks<first+count?table+table_blocks:first+count;
			for(uint64_t block_number=begin;block_number<end;block_number++)
				reserve_block(bitmap,first,count,block_number);
		}
	}
	return 0;
}

int mkfs_ext4_growth_extend_last(mkfs_disk*disk,const ext4_grow_geometry*geometry,
uint8_t*descriptors,uint32_t*added_blocks,bool write_changes){
	uint32_t group=geometry->old_groups-1;
	uint64_t first=(uint64_t)group*geometry->blocks_per_group;
	uint64_t old_count=geometry->old_blocks-first;
	uint64_t new_count=geometry->new_blocks-first;
	uint8_t*descriptor=descriptors+(uint64_t)group*geometry->desc_size,*bitmap;
	uint32_t free_blocks=get16(descriptor+12),counted=0;
	uint16_t flags=get16(descriptor+18);
	int error;
	*added_blocks=0;
	if(new_count>geometry->blocks_per_group)new_count=geometry->blocks_per_group;
	if(new_count<=old_count)return 0;
	if(geometry->desc_size>=64)free_blocks|=(uint32_t)get16(descriptor+44)<<16;
	bitmap=malloc(EXT4_GROW_BLOCK_SIZE);
	if(!bitmap)return ENOMEM;
	if(flags&2U)error=uninitialized_bitmap(geometry,descriptors,group,bitmap,old_count);
	else{
		uint64_t block=descriptor_get_block(descriptor,geometry->desc_size,0);
		error=mkfs_read(disk,block*EXT4_GROW_BLOCK_SIZE,bitmap,EXT4_GROW_BLOCK_SIZE);
		if(!error&&(geometry->ro_compat&EXT4_GROW_METADATA_CSUM)){
			uint32_t expected=get16(descriptor+24);
			uint32_t actual=mkfs_ext4_crc32c(~0U,geometry->superblock+104,16);
			actual=mkfs_ext4_crc32c(actual,bitmap,div_up(geometry->blocks_per_group,8));
			if(geometry->desc_size>=64)expected|=(uint32_t)get16(descriptor+56)<<16;
			else actual&=0xffffU;
			if(expected!=actual)error=EINVAL;
		}
	}
	if(error)goto done;
	for(uint32_t bit=0;bit<old_count;bit++)if(!(bitmap[bit/8]&(1U<<(bit%8))))counted++;
	if(counted!=free_blocks){error=EINVAL;goto done;}
	*added_blocks=new_count-old_count;
	if(!write_changes)goto done;
	for(uint32_t bit=old_count;bit<new_count;bit++)bitmap[bit/8]&=~(1U<<(bit%8));
	descriptor_count(descriptor,geometry->desc_size,12,free_blocks+*added_blocks);
	put16(descriptor+18,flags&~2U);
	if(geometry->ro_compat&EXT4_GROW_METADATA_CSUM)
		bitmap_checksum(geometry,descriptor,bitmap,false);
	if(geometry->ro_compat&(EXT4_GROW_METADATA_CSUM|0x10U))
		put16(descriptor+30,mkfs_ext4_group_checksum(geometry->superblock+104,
			!!(geometry->ro_compat&EXT4_GROW_METADATA_CSUM),group,descriptor,geometry->desc_size));
	disk->old_metadata_dirty=true;
	error=mkfs_write(disk,descriptor_get_block(descriptor,geometry->desc_size,0)*
		EXT4_GROW_BLOCK_SIZE,bitmap,EXT4_GROW_BLOCK_SIZE);
done:
	free(bitmap);
	return error;
}

int mkfs_ext4_growth_init_group(mkfs_disk*disk,const ext4_grow_geometry*geometry,
uint32_t group,uint8_t*descriptor){
	ext4_grow_group layout;
	uint8_t*bitmap;
	uint32_t occupied;
	int error=mkfs_ext4_growth_group(geometry,group,&layout);
	if(error)return error;
	bitmap=malloc(EXT4_GROW_BLOCK_SIZE);
	if(!bitmap)return ENOMEM;
	if(layout.descriptor_blocks){
		error=mkfs_zero(disk,layout.descriptors*EXT4_GROW_BLOCK_SIZE,
			(uint64_t)layout.descriptor_blocks*EXT4_GROW_BLOCK_SIZE);
		if(error)goto done;
	}
	occupied=layout.inode_table-layout.first+layout.inode_table_blocks;
	memset(descriptor,0,geometry->desc_size);
	descriptor_block(descriptor,geometry->desc_size,0,layout.block_bitmap);
	descriptor_block(descriptor,geometry->desc_size,4,layout.inode_bitmap);
	descriptor_block(descriptor,geometry->desc_size,8,layout.inode_table);
	descriptor_count(descriptor,geometry->desc_size,12,layout.blocks-occupied);
	descriptor_count(descriptor,geometry->desc_size,14,geometry->inodes_per_group);
	if(geometry->ro_compat&(EXT4_GROW_METADATA_CSUM|0x10U)){
		descriptor_count(descriptor,geometry->desc_size,28,geometry->inodes_per_group);
		put16(descriptor+18,4);
	}
	memset(bitmap,0xff,EXT4_GROW_BLOCK_SIZE);
	for(uint32_t bit=occupied;bit<layout.blocks;bit++)bitmap[bit/8]&=~(1U<<(bit%8));
	if(geometry->ro_compat&EXT4_GROW_METADATA_CSUM)
		bitmap_checksum(geometry,descriptor,bitmap,false);
	error=mkfs_write(disk,layout.block_bitmap*EXT4_GROW_BLOCK_SIZE,bitmap,EXT4_GROW_BLOCK_SIZE);
	if(error)goto done;
	memset(bitmap,0,EXT4_GROW_BLOCK_SIZE);
	for(uint32_t bit=geometry->inodes_per_group;bit<EXT4_GROW_BLOCK_SIZE*8;bit++)
		bitmap[bit/8]|=1U<<(bit%8);
	if(geometry->ro_compat&EXT4_GROW_METADATA_CSUM)
		bitmap_checksum(geometry,descriptor,bitmap,true);
	error=mkfs_write(disk,layout.inode_bitmap*EXT4_GROW_BLOCK_SIZE,bitmap,EXT4_GROW_BLOCK_SIZE);
	if(error)goto done;
	error=mkfs_zero(disk,layout.inode_table*EXT4_GROW_BLOCK_SIZE,
		(uint64_t)layout.inode_table_blocks*EXT4_GROW_BLOCK_SIZE);
	if(error)goto done;
	if(geometry->ro_compat&(EXT4_GROW_METADATA_CSUM|0x10U))
		put16(descriptor+30,mkfs_ext4_group_checksum(geometry->superblock+104,
			!!(geometry->ro_compat&EXT4_GROW_METADATA_CSUM),group,descriptor,geometry->desc_size));
done:
	free(bitmap);
	return error;
}

int mkfs_ext4_growth_publish(mkfs_disk*disk,const ext4_grow_geometry*geometry,
const uint8_t*descriptors,const uint8_t*superblock){
	uint8_t backup[1024];
	int error;
	disk->old_metadata_dirty=true;
	for(uint32_t group=0;group<geometry->new_groups;group++){
		uint64_t first=(uint64_t)group*geometry->blocks_per_group;
		bool has_super=mkfs_ext4_growth_has_super(geometry,group);
		if(has_super){
			for(uint32_t index=0;index<geometry->new_desc_blocks;index++){
				error=mkfs_write(disk,(first+1+index)*EXT4_GROW_BLOCK_SIZE,
					(void*)(descriptors+(uint64_t)index*EXT4_GROW_BLOCK_SIZE),EXT4_GROW_BLOCK_SIZE);
				if(error)return error;
			}
		}
		if(group&&has_super){
			memcpy(backup,superblock,sizeof(backup));
			put16(backup+90,group);
			if(geometry->ro_compat&EXT4_GROW_METADATA_CSUM)
				put32(backup+1020,mkfs_ext4_crc32c(~0U,backup,1020));
			error=mkfs_write(disk,first*EXT4_GROW_BLOCK_SIZE,backup,sizeof(backup));
			if(error)return error;
		}
	}
	memcpy(backup,superblock,sizeof(backup));
	if(geometry->ro_compat&EXT4_GROW_METADATA_CSUM)
		put32(backup+1020,mkfs_ext4_crc32c(~0U,backup,1020));
	return mkfs_write(disk,1024,backup,sizeof(backup));
}

static uint32_t descriptor_get_count(const uint8_t*descriptor,uint16_t size,size_t offset){
	uint32_t count=get16(descriptor+offset);
	if(size>=64)count|=(uint32_t)get16(descriptor+offset+32)<<16;
	return count;
}

int mkfs_ext4_grow(mkfs_disk*disk){
	ext4_grow_geometry geometry={0};
	uint8_t*descriptors=NULL,*super=geometry.superblock;
	uint64_t old_free,old_reserved,new_free,free_sum=0,inode_sum=0,new_reserved;
	uint64_t new_inodes,new_free_inodes;
	uint32_t added=0;
	int error=mkfs_ext4_growth_geometry(disk,&geometry);
	if(error)return error;
	if(geometry.old_blocks==geometry.new_blocks)return 0;
	error=mkfs_ext4_growth_read_descriptors(disk,&geometry,&descriptors);
	if(error)return error;
	old_free=get32(super+12);
	old_reserved=get32(super+8);
	if(geometry.incompat&EXT4_GROW_64BIT){
		old_free|=(uint64_t)get32(super+0x158)<<32;
		old_reserved|=(uint64_t)get32(super+0x154)<<32;
	}
	for(uint32_t group=0;group<geometry.old_groups;group++){
		const uint8_t*descriptor=descriptors+(uint64_t)group*geometry.desc_size;
		free_sum+=descriptor_get_count(descriptor,geometry.desc_size,12);
		inode_sum+=descriptor_get_count(descriptor,geometry.desc_size,14);
	}
	if(old_free!=free_sum||get32(super+16)!=inode_sum||
	   old_reserved>geometry.old_blocks){error=EINVAL;goto done;}
	error=mkfs_ext4_growth_extend_last(disk,&geometry,descriptors,&added,false);
	if(error)goto done;
	new_free=old_free+added;
	for(uint32_t group=geometry.old_groups;group<geometry.new_groups;group++){
		ext4_grow_group layout;
		error=mkfs_ext4_growth_group(&geometry,group,&layout);
		if(error)goto done;
		new_free+=layout.blocks-(layout.inode_table-layout.first)-layout.inode_table_blocks;
	}
	new_inodes=(uint64_t)geometry.new_groups*geometry.inodes_per_group;
	new_free_inodes=inode_sum+(uint64_t)(geometry.new_groups-geometry.old_groups)*
		geometry.inodes_per_group;
	if(new_free>geometry.new_blocks||new_inodes>UINT32_MAX||new_free_inodes>UINT32_MAX){
		error=EFBIG;goto done;
	}
	new_reserved=aux_u128_muldiv_sat_u64(
		old_reserved,geometry.new_blocks,geometry.old_blocks);
	error=mkfs_ext4_growth_resize_inode(disk,&geometry,descriptors,false);
	if(error)goto done;
	error=mkfs_ext4_growth_extend_last(disk,&geometry,descriptors,&added,true);
	if(error)goto done;
	for(uint32_t group=geometry.old_groups;group<geometry.new_groups;group++){
		error=mkfs_ext4_growth_init_group(disk,&geometry,group,
			descriptors+(uint64_t)group*geometry.desc_size);
		if(error)goto done;
	}
	error=mkfs_ext4_growth_resize_inode(disk,&geometry,descriptors,true);
	if(error)goto done;
	put32(super,new_inodes);
	put32(super+4,geometry.new_blocks);
	put32(super+8,new_reserved);
	put32(super+12,new_free);
	put32(super+16,new_free_inodes);
	if(geometry.incompat&EXT4_GROW_64BIT){
		put32(super+0x150,geometry.new_blocks>>32);
		put32(super+0x154,new_reserved>>32);
		put32(super+0x158,new_free>>32);
	}
	if(geometry.compat&EXT4_GROW_RESIZE_INODE)
		put16(super+206,geometry.reserved_gdt-
			(geometry.new_desc_blocks-geometry.old_desc_blocks));
	put32(super+0x248,0);
	if(fsync(disk->fd)<0){
		error=errno;
		goto done;
	}
	error=mkfs_ext4_growth_publish(disk,&geometry,descriptors,super);
done:
	free(descriptors);
	return error;
}
