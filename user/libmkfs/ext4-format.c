#include"ext4-grow.h"
#include"formatter.h"
#include<kernel/fs/ext4-profile.h>
#include<time.h>

#define EXT4_FORMAT_BLOCK 4096U
#define EXT4_FORMAT_GROUP 32768U
#define EXT4_FORMAT_INODES 2048U
#define EXT4_FORMAT_INODE_SIZE 256U
#define EXT4_FORMAT_JOURNAL_BLOCKS 1024U

typedef struct ext4_format_state{
	mkfs_disk*disk;
	ext4_grow_geometry geometry;
	uint8_t*descriptors;
	uint64_t root,quota_user,quota_group,journal,dind;
	uint32_t timestamp;
	bool metadata,quota;
}ext4_format_state;

static const ext4_write_profile*format_profile(enum mkfs_fs_profile requested){
	switch(requested){
		case MKFS_FS_PROFILE_EXT4_AUTOINSTALL:return ext4_install_profile();
		case MKFS_FS_PROFILE_ANDROID_STOCK:return ext4_android_profile(EXT4_ANDROID_STOCK);
		case MKFS_FS_PROFILE_ANDROID_METADATA_CSUM:
			return ext4_android_profile(EXT4_ANDROID_METADATA_CSUM);
		default:return NULL;
	}
}

static int format_geometry(ext4_grow_geometry*geometry,uint64_t blocks,
const ext4_write_profile*profile){
	ext4_grow_group layout;
	uint32_t bpg;
	if(!geometry||!profile||!blocks)return EINVAL;
	geometry->compat=profile->compat;
	geometry->incompat=profile->incompat;
	geometry->ro_compat=profile->ro_compat;
	geometry->new_blocks=blocks;
	geometry->inode_size=EXT4_FORMAT_INODE_SIZE;
	geometry->inodes_per_group=EXT4_FORMAT_INODES;
	geometry->desc_size=(profile->incompat&EXT4_PROFILE_INCOMPAT_64BIT)?64:32;
	geometry->old_groups=0;
	for(bpg=EXT4_FORMAT_GROUP;bpg>=8U;bpg-=8U){
		uint64_t groups=div_up(blocks,bpg);
		uint32_t desc_blocks,reserved=0;
		int error;
		if(groups>UINT32_MAX||groups>UINT32_MAX/EXT4_FORMAT_INODES)return EFBIG;
		desc_blocks=(uint32_t)div_up(groups,EXT4_FORMAT_BLOCK/geometry->desc_size);
		if(profile->compat&EXT4_PROFILE_COMPAT_RESIZE_INODE){
			reserved=ext4_profile_reserved_gdt_blocks(EXT4_FORMAT_BLOCK,
				geometry->desc_size,bpg,0,blocks);
			if(!reserved)return EOPNOTSUPP;
		}
		geometry->blocks_per_group=bpg;
		geometry->new_groups=(uint32_t)groups;
		geometry->old_desc_blocks=desc_blocks;
		geometry->new_desc_blocks=desc_blocks;
		geometry->reserved_gdt=(uint16_t)reserved;
		error=mkfs_ext4_growth_group(geometry,(uint32_t)(groups-1U),&layout);
		if(error==EOPNOTSUPP)continue;
		if(error)return error;
		return 0;
	}
	return EOPNOTSUPP;
}

int mkfs_ext4_format_invalidate(mkfs_disk*disk,enum mkfs_fs_profile requested){
	ext4_grow_geometry geometry={0};
	const ext4_write_profile*profile=format_profile(requested);
	int error;
	if(!disk||!profile||disk->bytes%EXT4_FORMAT_BLOCK)return EINVAL;
	error=format_geometry(&geometry,disk->bytes/EXT4_FORMAT_BLOCK,profile);
	if(error)return error;
	return mkfs_invalidate_ext4(disk,EXT4_FORMAT_BLOCK,geometry.blocks_per_group,
		!!(profile->ro_compat&EXT4_PROFILE_RO_SPARSE_SUPER));
}

static void format_descriptor_count(uint8_t*descriptor,uint16_t size,size_t offset,
uint32_t value){
	put16(descriptor+offset,value);
	if(size>=64)put16(descriptor+(offset==28?50:offset+32),value>>16);
}

static uint32_t format_bitmap_checksum(ext4_format_state*state,const uint8_t*bitmap,
uint32_t bits){
	uint32_t seed=mkfs_ext4_crc32c(~0U,state->geometry.superblock+104,16);
	return mkfs_ext4_crc32c(seed,bitmap,div_up(bits,8));
}

static void format_inode_checksum(ext4_format_state*state,uint32_t number,uint8_t*inode){
	uint32_t seed,checksum;
	if(!state->metadata)return;
	seed=mkfs_ext4_crc32c(~0U,state->geometry.superblock+104,16);
	seed=mkfs_ext4_inode_seed(seed,number,get32(inode+100));
	checksum=mkfs_ext4_crc32c(seed,inode,EXT4_FORMAT_INODE_SIZE);
	put16(inode+124,checksum);
	put16(inode+130,checksum>>16);
}

static int format_inode(ext4_format_state*state,uint32_t number,uint16_t mode,
uint64_t size,uint16_t links,uint32_t sectors,uint32_t flags,uint64_t block,
uint16_t extent_blocks){
	ext4_grow_group layout;
	uint8_t inode[EXT4_FORMAT_INODE_SIZE]={0};
	int error=mkfs_ext4_growth_group(&state->geometry,0,&layout);
	if(error)return error;
	put16(inode,mode);
	put32(inode+4,size);
	put32(inode+8,state->timestamp);
	put32(inode+12,state->timestamp);
	put32(inode+16,state->timestamp);
	put16(inode+26,links);
	put32(inode+28,sectors);
	put32(inode+32,flags);
	put32(inode+108,size>>32);
	put16(inode+128,32);
	put32(inode+144,state->timestamp);
	if(extent_blocks){
		put16(inode+40,0xf30aU);
		put16(inode+42,1);
		put16(inode+44,4);
		put16(inode+56,extent_blocks);
		put16(inode+58,block>>32);
		put32(inode+60,block);
	}else if(block)put32(inode+92,block);
	format_inode_checksum(state,number,inode);
	return mkfs_write(state->disk,layout.inode_table*EXT4_FORMAT_BLOCK+
		(uint64_t)(number-1)*EXT4_FORMAT_INODE_SIZE,inode,sizeof(inode));
}

static int format_root(ext4_format_state*state){
	uint8_t*block=calloc(1,EXT4_FORMAT_BLOCK);
	uint32_t tail=state->metadata?12:0;
	int error;
	if(!block)return ENOMEM;
	put32(block,2);
	put16(block+4,12);
	block[6]=1;block[7]=2;block[8]='.';
	put32(block+12,2);
	put16(block+16,EXT4_FORMAT_BLOCK-12-tail);
	block[18]=2;block[19]=2;block[20]='.';block[21]='.';
	if(tail){
		uint32_t seed=mkfs_ext4_crc32c(~0U,state->geometry.superblock+104,16);
		seed=mkfs_ext4_inode_seed(seed,2,0);
		put16(block+EXT4_FORMAT_BLOCK-8,12);
		block[EXT4_FORMAT_BLOCK-5]=0xde;
		put32(block+EXT4_FORMAT_BLOCK-4,
			mkfs_ext4_crc32c(seed,block,EXT4_FORMAT_BLOCK-12));
	}
	error=mkfs_write(state->disk,state->root*EXT4_FORMAT_BLOCK,block,EXT4_FORMAT_BLOCK);
	free(block);
	if(error)return error;
	return format_inode(state,2,0040755,EXT4_FORMAT_BLOCK,2,8,0x80000U,state->root,1);
}

static int format_quota(ext4_format_state*state,uint32_t number,uint64_t first,
uint32_t magic){
	uint8_t*data=calloc(2,EXT4_FORMAT_BLOCK);
	int error;
	if(!data)return ENOMEM;
	put32(data,magic);put32(data+4,1);
	put32(data+8,604800);put32(data+12,604800);
	put32(data+20,6);put32(data+28,5);
	for(uint32_t index=1;index<=4;index++)put32(data+index*1024,(index+1));
	put16(data+5120+8,1);
	put64(data+5120+16+24,1);
	put64(data+5120+16+48,EXT4_FORMAT_BLOCK);
	error=mkfs_write(state->disk,first*EXT4_FORMAT_BLOCK,data,EXT4_FORMAT_BLOCK*2);
	free(data);
	if(error)return error;
	return format_inode(state,number,0100600,6144,1,16,0x80010U,first,2);
}

static void put_be32(void*destination,uint32_t value){
	uint8_t*bytes=destination;
	bytes[0]=value>>24;bytes[1]=value>>16;bytes[2]=value>>8;bytes[3]=value;
}

static int format_journal(ext4_format_state*state){
	uint8_t*block=calloc(1,EXT4_FORMAT_BLOCK);
	int error;
	if(!block)return ENOMEM;
	error=mkfs_zero(state->disk,state->journal*EXT4_FORMAT_BLOCK,
		(uint64_t)EXT4_FORMAT_JOURNAL_BLOCKS*EXT4_FORMAT_BLOCK);
	if(error){free(block);return error;}
	put_be32(block,0xc03b3998U);put_be32(block+4,4);
	put_be32(block+12,EXT4_FORMAT_BLOCK);
	put_be32(block+16,EXT4_FORMAT_JOURNAL_BLOCKS);
	put_be32(block+20,1);put_be32(block+24,1);
	memcpy(block+48,state->geometry.superblock+104,16);
	put_be32(block+64,1);
	error=mkfs_write(state->disk,state->journal*EXT4_FORMAT_BLOCK,block,EXT4_FORMAT_BLOCK);
	free(block);
	if(error)return error;
	return format_inode(state,8,0100600,(uint64_t)EXT4_FORMAT_JOURNAL_BLOCKS*
		EXT4_FORMAT_BLOCK,1,EXT4_FORMAT_JOURNAL_BLOCKS*8,0x80000U,
		state->journal,EXT4_FORMAT_JOURNAL_BLOCKS);
}

static int format_resize_inode(ext4_format_state*state){
	ext4_grow_geometry*geometry=&state->geometry;
	uint8_t*dind=NULL,*pointers=NULL;
	uint32_t backups=0;
	int error;
	if(!(geometry->compat&EXT4_PROFILE_COMPAT_RESIZE_INODE))return 0;
	if(!geometry->reserved_gdt)return 0;
	for(uint32_t group=1;group<geometry->new_groups;group++)
		if(mkfs_ext4_growth_has_super(geometry,group))backups++;
	if(backups>EXT4_FORMAT_BLOCK/4)return EOPNOTSUPP;
	dind=calloc(1,EXT4_FORMAT_BLOCK);
	pointers=malloc(EXT4_FORMAT_BLOCK);
	if(!dind||!pointers){error=ENOMEM;goto done;}
	for(uint32_t index=0;index<geometry->reserved_gdt;index++){
		uint32_t desc=geometry->new_desc_blocks+index,primary=1+desc,entry=0;
		put32(dind+(desc%(EXT4_FORMAT_BLOCK/4))*4,primary);
		memset(pointers,0,EXT4_FORMAT_BLOCK);
		for(uint32_t group=1;group<geometry->new_groups;group++){
			uint64_t block;
			if(!mkfs_ext4_growth_has_super(geometry,group))continue;
			block=(uint64_t)group*geometry->blocks_per_group+primary;
			if(block>UINT32_MAX){error=EOPNOTSUPP;goto done;}
			put32(pointers+entry++*4,block);
		}
		error=mkfs_write(state->disk,(uint64_t)primary*EXT4_FORMAT_BLOCK,
			pointers,EXT4_FORMAT_BLOCK);
		if(error)goto done;
	}
	error=mkfs_write(state->disk,state->dind*EXT4_FORMAT_BLOCK,dind,EXT4_FORMAT_BLOCK);
	if(error)goto done;
	error=format_inode(state,7,0100600,4299210752ULL,1,
		(1+geometry->reserved_gdt*(1+backups))*8,0,state->dind,0);
done:
	free(pointers);
	free(dind);
	return error;
}

static int format_group_zero(ext4_format_state*state,const ext4_grow_group*layout,
uint32_t extra_blocks){
	ext4_grow_geometry*geometry=&state->geometry;
	uint8_t*descriptor=state->descriptors;
	uint8_t*bitmap=malloc(EXT4_FORMAT_BLOCK);
	uint32_t occupied=layout->inode_table-layout->first+layout->inode_table_blocks;
	uint32_t checksum;
	int error;
	if(!bitmap)return ENOMEM;
	error=mkfs_read(state->disk,layout->block_bitmap*EXT4_FORMAT_BLOCK,
		bitmap,EXT4_FORMAT_BLOCK);
	if(error)goto done;
	for(uint32_t bit=occupied;bit<occupied+extra_blocks;bit++)
		bitmap[bit/8]|=1U<<(bit%8);
	format_descriptor_count(descriptor,geometry->desc_size,12,
		layout->blocks-occupied-extra_blocks);
	if(state->metadata){
		checksum=format_bitmap_checksum(state,bitmap,geometry->blocks_per_group);
		put16(descriptor+24,checksum);
		if(geometry->desc_size>=64)put16(descriptor+56,checksum>>16);
	}
	error=mkfs_write(state->disk,layout->block_bitmap*EXT4_FORMAT_BLOCK,bitmap,EXT4_FORMAT_BLOCK);
	if(error)goto done;
	error=mkfs_read(state->disk,layout->inode_bitmap*EXT4_FORMAT_BLOCK,bitmap,EXT4_FORMAT_BLOCK);
	if(error)goto done;
	for(uint32_t bit=0;bit<10;bit++)bitmap[bit/8]|=1U<<(bit%8);
	format_descriptor_count(descriptor,geometry->desc_size,14,geometry->inodes_per_group-10);
	format_descriptor_count(descriptor,geometry->desc_size,16,1);
	format_descriptor_count(descriptor,geometry->desc_size,28,geometry->inodes_per_group-10);
	if(state->metadata){
		checksum=format_bitmap_checksum(state,bitmap,geometry->inodes_per_group);
		put16(descriptor+26,checksum);
		if(geometry->desc_size>=64)put16(descriptor+58,checksum>>16);
	}
	error=mkfs_write(state->disk,layout->inode_bitmap*EXT4_FORMAT_BLOCK,bitmap,EXT4_FORMAT_BLOCK);
	if(error)goto done;
	put16(descriptor+30,mkfs_ext4_group_checksum(geometry->superblock+104,
		state->metadata,0,descriptor,geometry->desc_size));
done:
	free(bitmap);
	return error;
}

int mkfs_ext4_format(mkfs_disk*disk,enum mkfs_fs_profile requested){
	ext4_format_state state={.disk=disk};
	ext4_grow_geometry*geometry=&state.geometry;
	ext4_grow_group first,layout;
	const ext4_write_profile*profile=format_profile(requested);
	uint8_t*super=geometry->superblock;
	uint64_t groups,blocks=disk->bytes/EXT4_FORMAT_BLOCK,free_blocks=0,inodes;
	uint32_t extra_blocks;
	int error;
	if(!profile)return EOPNOTSUPP;
	if(disk->bytes%EXT4_FORMAT_BLOCK)return EINVAL;
	if(blocks<2048)return ENOSPC;
	if(blocks>UINT32_MAX)return EFBIG;
	error=format_geometry(geometry,blocks,profile);
	if(error)return error;
	groups=geometry->new_groups;
	inodes=groups*EXT4_FORMAT_INODES;
	state.metadata=!!(profile->ro_compat&EXT4_PROFILE_RO_METADATA_CSUM);
	state.quota=!!(profile->ro_compat&EXT4_PROFILE_RO_QUOTA);
	state.timestamp=(uint32_t)time(NULL);
	put32(super,inodes);put32(super+4,blocks);put32(super+8,blocks/20);
	put32(super+20,0);put32(super+24,2);put32(super+28,2);
	put32(super+32,geometry->blocks_per_group);put32(super+36,geometry->blocks_per_group);
	put32(super+40,geometry->inodes_per_group);put32(super+44,0);
	put32(super+48,state.timestamp);
	put16(super+54,0xffff);put16(super+56,0xef53);put16(super+58,1);put16(super+60,1);
	put32(super+76,1);put32(super+84,11);put16(super+88,geometry->inode_size);
	put32(super+92,profile->compat);put32(super+96,profile->incompat);
	put32(super+100,profile->ro_compat);
	error=mkfs_uuid(super+104);
	if(error)return error;
	put16(super+206,geometry->reserved_gdt);
	put32(super+224,8);
	put16(super+254,geometry->desc_size);
	put32(super+0x108,state.timestamp);
	put16(super+0x15c,32);put16(super+0x15e,32);
	if(profile->incompat&EXT4_PROFILE_INCOMPAT_FLEX_BG)super[0x174]=4;
	if(state.metadata)super[0x175]=1;
	if(state.quota){put32(super+576,3);put32(super+580,4);}
	error=mkfs_ext4_growth_group(geometry,0,&first);
	if(error)return error;
	extra_blocks=1+(state.quota?4:0)+EXT4_FORMAT_JOURNAL_BLOCKS+
		!!geometry->reserved_gdt;
	if(first.inode_table-first.first+first.inode_table_blocks+extra_blocks>first.blocks)
		return ENOSPC;
	state.root=first.inode_table+first.inode_table_blocks;
	state.quota_user=state.root+1;
	state.quota_group=state.quota_user+2;
	state.journal=state.root+1+(state.quota?4:0);
	state.dind=geometry->reserved_gdt?state.journal+EXT4_FORMAT_JOURNAL_BLOCKS:0;
	for(uint32_t group=0;group<geometry->new_groups;group++){
		error=mkfs_ext4_growth_group(geometry,group,&layout);
		if(error)return error;
		free_blocks+=layout.blocks-(layout.inode_table-layout.first)-layout.inode_table_blocks;
	}
	free_blocks-=extra_blocks;
	put32(super+12,free_blocks);put32(super+16,inodes-10);
	if(geometry->desc_size>=64)put32(super+0x158,free_blocks>>32);
	state.descriptors=calloc(geometry->new_desc_blocks,EXT4_FORMAT_BLOCK);
	if(!state.descriptors)return ENOMEM;
	error=mkfs_zero(disk,0,EXT4_FORMAT_BLOCK);
	if(error)goto done;
	for(uint32_t group=0;group<geometry->new_groups;group++){
		error=mkfs_ext4_growth_init_group(disk,geometry,group,
			state.descriptors+(uint64_t)group*geometry->desc_size);
		if(error)goto done;
	}
	error=format_group_zero(&state,&first,extra_blocks);
	if(error)goto done;
	error=format_root(&state);
	if(error)goto done;
	if(state.quota){
		error=format_quota(&state,3,state.quota_user,0xd9c01f11U);
		if(error)goto done;
		error=format_quota(&state,4,state.quota_group,0xd9c01927U);
		if(error)goto done;
	}
	error=format_journal(&state);
	if(error)goto done;
	error=format_resize_inode(&state);
	if(error)goto done;
	error=mkfs_ext4_growth_publish(disk,geometry,state.descriptors,super);
done:
	free(state.descriptors);
	return error;
}
