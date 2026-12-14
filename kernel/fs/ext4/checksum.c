/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext4 metadata checksums.
 */

#include"ext4.h"

uint32_t ext_crc32c(uint32_t crc,const void*data,size_t length){
	const uint8_t*p=data;
	while(length--){
		crc^=*p++;
		for(unsigned bit=0;bit<8;bit++)
			crc=(crc>>1)^(0x82f63b78U&(0U-(crc&1U)));
	}
	return crc;
}

uint16_t ext_crc16(uint16_t crc,const void*data,size_t length){
	const uint8_t*p=data;
	while(length--){
		crc^=*p++;
		for(unsigned bit=0;bit<8;bit++)
			crc=(crc>>1)^(0xa001U&(0U-(crc&1U)));
	}
	return crc;
}

static bool has_metadata_csum(ext_super*sb){
	return sb->ro_compat&EXT_RO_METADATA_CSUM;
}

static bool has_csum_seed(ext_super*sb){
	return sb->incompat&EXT_INCOMPAT_CSUM_SEED;
}

int ext_xattr_csum_verify(ext_super*sb,uint64_t block,const uint8_t*raw){
	uint8_t block_number[8];
	uint8_t zero[4]={0};
	uint32_t calculated;
	if(unlikely(!sb||!raw||block>=sb->blocks_count))RET(EINVAL);
	if(!has_metadata_csum(sb))return 0;
	ext_put_le64(block_number,block);
	calculated=ext_crc32c(sb->csum_seed,block_number,sizeof(block_number));
	calculated=ext_crc32c(calculated,raw,16);
	calculated=ext_crc32c(calculated,zero,sizeof(zero));
	calculated=ext_crc32c(calculated,raw+20,sb->block_size-20);
	return ext_get_le32(raw+16)==calculated?0:EIO;
}

void ext_xattr_csum_set(ext_super*sb,uint64_t block,uint8_t*raw){
	uint8_t block_number[8];
	uint8_t zero[4]={0};
	uint32_t calculated;
	if(!sb||!raw||!has_metadata_csum(sb)||block>=sb->blocks_count)return;
	ext_put_le64(block_number,block);
	calculated=ext_crc32c(sb->csum_seed,block_number,sizeof(block_number));
	calculated=ext_crc32c(calculated,raw,16);
	calculated=ext_crc32c(calculated,zero,sizeof(zero));
	calculated=ext_crc32c(calculated,raw+20,sb->block_size-20);
	ext_put_le32(raw+16,calculated);
}

static bool extent_csum_offset(ext_node*node,const uint8_t*raw,uint32_t*offset){
	ext_super*sb=node?node->sb:NULL;
	uint32_t entries,max;
	if(unlikely(!sb||!raw))return false;
	entries=ext_get_le16(raw+2);
	max=ext_get_le16(raw+4);
	if(unlikely(ext_get_le16(raw)!=EXT_EXT_MAGIC||!max||entries>max))return false;
	if(unlikely(max>(sb->block_size-12U)/12U))return false;
	*offset=12U+12U*max;
	return *offset+4U<=sb->block_size;
}

int ext_extent_csum_verify(ext_node*node,const uint8_t*raw){
	ext_super*sb=node?node->sb:NULL;
	uint32_t offset;
	if(unlikely(!sb||!raw))RET(EINVAL);
	if(!has_metadata_csum(sb))return 0;
	if(!extent_csum_offset(node,raw,&offset))RET(EIO);
	return ext_crc32c(node->csum_seed,raw,offset)==ext_get_le32(raw+offset)?0:EIO;
}

static bool inode_csum_hi_fits(ext_super*sb,const uint8_t*raw){
	unsigned extra;
	if(sb->inode_size<=EXT_GOOD_OLD_INODE_SIZE||
		sb->inode_size<EXT_GOOD_OLD_INODE_SIZE+2)return false;
	extra=ext_get_le16(raw+128);
	return extra>=EXT_INODE_CSUM_HI+2-EXT_GOOD_OLD_INODE_SIZE&&
		EXT_GOOD_OLD_INODE_SIZE+extra<=sb->inode_size;
}

uint32_t ext_inode_csum_seed(ext_super*sb,uint32_t ino,uint32_t generation){
	uint32_t csum;
	uint8_t value[4];
	if(!has_metadata_csum(sb))return 0;
	ext_put_le32(value,ino);
	csum=ext_crc32c(sb->csum_seed,value,sizeof(value));
	ext_put_le32(value,generation);
	return ext_crc32c(csum,value,sizeof(value));
}

int ext_inode_csum_verify(ext_node*node,const uint8_t*raw){
	ext_super*sb=node?node->sb:NULL;
	uint32_t calculated,provided;
	uint16_t dummy=0;
	unsigned offset=EXT_INODE_CSUM_LO;
	if(unlikely(!sb||!raw))RET(EINVAL);
	if(!has_metadata_csum(sb))return 0;
	calculated=ext_crc32c(node->csum_seed,raw,offset);
	calculated=ext_crc32c(calculated,&dummy,sizeof(dummy));
	calculated=ext_crc32c(calculated,raw+offset+2,
		EXT_GOOD_OLD_INODE_SIZE-offset-2);
	if(sb->inode_size>EXT_GOOD_OLD_INODE_SIZE){
		offset=EXT_INODE_CSUM_HI;
		calculated=ext_crc32c(calculated,raw+EXT_GOOD_OLD_INODE_SIZE,
			offset-EXT_GOOD_OLD_INODE_SIZE);
		if(inode_csum_hi_fits(sb,raw)){
			calculated=ext_crc32c(calculated,&dummy,sizeof(dummy));
			offset+=sizeof(dummy);
		}
		calculated=ext_crc32c(calculated,raw+offset,sb->inode_size-offset);
	}else calculated&=0xffffU;
	provided=ext_get_le16(raw+EXT_INODE_CSUM_LO);
	if(sb->inode_size>EXT_GOOD_OLD_INODE_SIZE&&inode_csum_hi_fits(sb,raw))
		provided|=(uint32_t)ext_get_le16(raw+EXT_INODE_CSUM_HI)<<16;
	else calculated&=0xffffU;
	return provided==calculated?0:EIO;
}

void ext_inode_csum_set(ext_node*node,uint8_t*raw){
	ext_super*sb=node?node->sb:NULL;
	uint32_t calculated;
	uint16_t dummy=0;
	unsigned offset=EXT_INODE_CSUM_LO;
	if(!sb||!raw||!has_metadata_csum(sb))return;
	calculated=ext_crc32c(node->csum_seed,raw,offset);
	calculated=ext_crc32c(calculated,&dummy,sizeof(dummy));
	calculated=ext_crc32c(calculated,raw+offset+2,
		EXT_GOOD_OLD_INODE_SIZE-offset-2);
	if(sb->inode_size>EXT_GOOD_OLD_INODE_SIZE){
		offset=EXT_INODE_CSUM_HI;
		calculated=ext_crc32c(calculated,raw+EXT_GOOD_OLD_INODE_SIZE,
			offset-EXT_GOOD_OLD_INODE_SIZE);
		if(inode_csum_hi_fits(sb,raw)){
			calculated=ext_crc32c(calculated,&dummy,sizeof(dummy));
			offset+=sizeof(dummy);
		}
		calculated=ext_crc32c(calculated,raw+offset,sb->inode_size-offset);
	}
	ext_put_le16(raw+EXT_INODE_CSUM_LO,(uint16_t)calculated);
	if(sb->inode_size>EXT_GOOD_OLD_INODE_SIZE&&inode_csum_hi_fits(sb,raw))
		ext_put_le16(raw+EXT_INODE_CSUM_HI,(uint16_t)(calculated>>16));
}

static const uint8_t*dir_tail(ext_super*sb,const uint8_t*raw){
	const uint8_t*tail;
	if(sb->block_size<EXT_DIR_TAIL_SIZE)return NULL;
	tail=raw+sb->block_size-EXT_DIR_TAIL_SIZE;
	if(ext_get_le32(tail)||ext_get_le16(tail+4)!=EXT_DIR_TAIL_SIZE||
		tail[6]||tail[7]!=EXT_DIR_TAIL_TYPE)return NULL;
	return tail;
}

int ext_dir_csum_verify(ext_node*dir,const uint8_t*raw){
	ext_super*sb=dir?dir->sb:NULL;
	const uint8_t*tail;
	if(unlikely(!sb||!raw))RET(EINVAL);
	if(!has_metadata_csum(sb))return 0;
	if(!(tail=dir_tail(sb,raw)))return EIO;
	return ext_crc32c(dir->csum_seed,raw,(size_t)(tail-raw))==
		ext_get_le32(tail+8)?0:EIO;
}

void ext_dir_csum_set(ext_node*dir,uint8_t*raw){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*tail;
	if(!sb||!raw||!has_metadata_csum(sb))return;
	tail=raw+sb->block_size-EXT_DIR_TAIL_SIZE;
	memzero(tail,EXT_DIR_TAIL_SIZE);
	ext_put_le16(tail+4,EXT_DIR_TAIL_SIZE);
	tail[7]=EXT_DIR_TAIL_TYPE;
	ext_put_le32(tail+8,ext_crc32c(dir->csum_seed,raw,
		sb->block_size-EXT_DIR_TAIL_SIZE));
}

static uint32_t dir_rec_decode(ext_super*sb,uint16_t raw){
	if(sb->block_size<65536)return raw;
	if(raw==0xffff||raw==0)return 65536;
	return (raw&0xfffcU)|((uint32_t)(raw&3U)<<16);
}

static uint32_t dx_count_offset(ext_super*sb,const uint8_t*raw){
	uint32_t rec=dir_rec_decode(sb,ext_get_le16(raw+4));
	if(rec==sb->block_size)return 8;
	if(rec!=12||dir_rec_decode(sb,ext_get_le16(raw+16))!=sb->block_size-12)
		return UINT32_MAX;
	if(ext_get_le32(raw+24)||raw[29]!=8)return UINT32_MAX;
	return 32;
}

int ext_dir_dx_csum_verify(ext_node*dir,const uint8_t*raw){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t zero[4]={0};
	uint32_t offset,limit,count,size,calculated;
	if(unlikely(!sb||!raw))RET(EINVAL);
	if(!has_metadata_csum(sb))return 0;
	if(unlikely((offset=dx_count_offset(sb,raw))==UINT32_MAX||
		offset+4U>sb->block_size))RET(EIO);
	limit=ext_get_le16(raw+offset);
	count=ext_get_le16(raw+offset+2);
	if(unlikely(!limit||!count||count>limit))RET(EIO);
	if(unlikely((uint64_t)offset+(uint64_t)limit*8U!=
		sb->block_size-8U))RET(EIO);
	size=offset+count*8U;
	calculated=ext_crc32c(dir->csum_seed,raw,size);
	calculated=ext_crc32c(calculated,raw+sb->block_size-8U,4);
	calculated=ext_crc32c(calculated,zero,sizeof(zero));
	return ext_get_le32(raw+sb->block_size-4U)==calculated?0:EIO;
}

void ext_super_csum_set(ext_super*sb){
	if(!sb||!has_metadata_csum(sb))return;
	ext_put_le32(sb->raw_super+EXT_SUPER_CSUM_OFF,
		ext_crc32c(~0U,sb->raw_super,EXT_SUPER_CSUM_OFF));
}

uint16_t ext_group_csum(ext_super*sb,uint32_t group,const uint8_t*raw){
	uint32_t csum;
	uint16_t dummy=0;
	uint8_t value[4];
	if(!sb||!raw)return 0;
	if(has_metadata_csum(sb)){
		ext_put_le32(value,group);
		csum=ext_crc32c(sb->csum_seed,value,sizeof(value));
		csum=ext_crc32c(csum,raw,30);
		csum=ext_crc32c(csum,&dummy,sizeof(dummy));
		if(sb->desc_size>32)csum=ext_crc32c(csum,raw+32,sb->desc_size-32);
		return (uint16_t)csum;
	}
	if(sb->ro_compat&EXT_RO_GDT_CSUM){
		uint16_t crc;
		ext_put_le32(value,group);
		crc=ext_crc16(0xffffU,sb->raw_super+104,16);
		crc=ext_crc16(crc,value,sizeof(value));
		crc=ext_crc16(crc,raw,30);
		if(sb->has_64bit&&sb->desc_size>32)
			crc=ext_crc16(crc,raw+32,sb->desc_size-32);
		return crc;
	}
	return 0;
}

int ext_checksum_init(ext_super*sb){
	uint32_t stored;
	if(unlikely(!sb))RET(EINVAL);
	if(!has_metadata_csum(sb)){
		sb->csum_seed=0;
		return 0;
	}
	if(sb->raw_super[EXT_SUPER_CSUM_TYPE_OFF]!=EXT_CSUM_TYPE_CRC32C){
		log_error("unsupported checksum type %u",
			sb->raw_super[EXT_SUPER_CSUM_TYPE_OFF]);
		return ENOTSUP;
	}
	if(has_csum_seed(sb))sb->csum_seed=ext_get_le32(sb->raw_super+
		EXT_SUPER_CSUM_SEED_OFF);
	else sb->csum_seed=ext_crc32c(~0U,sb->raw_super+104,16);
	stored=ext_get_le32(sb->raw_super+EXT_SUPER_CSUM_OFF);
	if(stored!=ext_crc32c(~0U,sb->raw_super,EXT_SUPER_CSUM_OFF))return EIO;
	return 0;
}
