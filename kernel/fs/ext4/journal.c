/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal JBD2 replay and ordered metadata transactions.
 */

#include"ext4.h"

#define JBD2_MAGIC_NUMBER          0xc03b3998U
#define JBD2_DESCRIPTOR_BLOCK      1U
#define JBD2_COMMIT_BLOCK          2U
#define JBD2_SUPERBLOCK_V1         3U
#define JBD2_SUPERBLOCK_V2         4U
#define JBD2_REVOKE_BLOCK          5U
#define JBD2_FLAG_ESCAPE           1U
#define JBD2_FLAG_SAME_UUID        2U
#define JBD2_FLAG_LAST_TAG         8U
#define JBD2_FEATURE_INCOMPAT_REVOKE 0x1U
#define JBD2_FEATURE_INCOMPAT_64BIT  0x2U
#define JBD2_FEATURE_INCOMPAT_ASYNC  0x4U
#define JBD2_FEATURE_INCOMPAT_CSUM2  0x8U
#define JBD2_FEATURE_INCOMPAT_CSUM3  0x10U
#define JBD2_FEATURE_INCOMPAT_FAST  0x20U
#define JBD2_SUPPORTED_INCOMPAT     (JBD2_FEATURE_INCOMPAT_REVOKE|\
	JBD2_FEATURE_INCOMPAT_64BIT)
#define JOURNAL_SCAN_BLOCKS        EXT4_JOURNAL_SCAN_BLOCKS

typedef struct replay_entry{
	uint64_t home;
	uint32_t log;
	uint32_t sequence;
	uint16_t flags;
}replay_entry;

typedef struct replay_revoke{
	uint64_t block;
	uint32_t sequence;
}replay_revoke;

typedef struct replay_revoke_slot{
	uint64_t block;
	uint32_t sequence;
	bool used;
}replay_revoke_slot;

typedef struct replay_state{
	replay_entry*entries;
	size_t entry_count;
	size_t entry_capacity;
	replay_revoke*revoked;
	size_t revoke_count;
	size_t revoke_capacity;
	replay_revoke_slot*table;
	size_t table_size;
}replay_state;

static uint32_t ext_be32(const void*p){
	const uint8_t*b=p;
	return ((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|
		((uint32_t)b[2]<<8)|b[3];
}

static uint16_t ext_be16(const void*p){
	const uint8_t*b=p;
	return (uint16_t)(((uint16_t)b[0]<<8)|b[1]);
}

static void ext_put_be16(void*p,uint16_t v){
	uint8_t*b=p;
	b[0]=(uint8_t)(v>>8),b[1]=(uint8_t)v;
}

static void ext_put_be32(void*p,uint32_t v){
	uint8_t*b=p;
	b[0]=(uint8_t)(v>>24),b[1]=(uint8_t)(v>>16);
	b[2]=(uint8_t)(v>>8),b[3]=(uint8_t)v;
}

static uint32_t ext_journal_next(ext_super*sb,uint32_t block){
	if(++block>=sb->journal_maxlen)block=sb->journal_first;
	return block;
}

/*
 * The journal inode owns all its blocks, also those past the JBD2 length.
 * Holes there are skipped one by one.  An inode larger than the protection
 * limit is rejected before any unprotected range can reach the allocator.
 */
static uint32_t ext_journal_inode_blocks(ext_super*sb){
	return (uint32_t)MIN(sb->journal->size/sb->block_size,
		(uint64_t)UINT32_MAX);
}

bool ext_journal_scan_limit_ok(ext_super*sb){
	return !sb||!sb->journal||!sb->block_size||
		sb->journal->size/sb->block_size<=JOURNAL_SCAN_BLOCKS;
}

static int ext_journal_map_block(ext_super*sb,uint32_t logical,uint64_t*physical){
	bool unwritten;
	int r;
	if(unlikely((uint64_t)logical*sb->block_size>=sb->journal->size))RET(EIO);
	if(unlikely((r=ext_map_block(sb->journal,logical,false,physical,&unwritten))!=0)){
		log_error("cannot map journal block %u: %s",logical,strerror(r));
		RET(EIO);
	}
	/* Only the log must be written; spare blocks may be sparse or unwritten. */
	if(unlikely(logical<sb->journal_maxlen&&(!*physical||unwritten))){
		log_error("journal block %u is a hole",logical);
		RET(EIO);
	}
	return 0;
}

static int ext_journal_map(ext_super*sb,uint32_t logical,uint64_t*physical){
	if(unlikely(!sb->journal||logical>=sb->journal_maxlen))RET(EIO);
	return ext_journal_map_block(sb,logical,physical);
}

bool ext_journal_block(ext_super*sb,uint64_t block){
	if(!sb||!sb->journal_ranges)return false;
	for(size_t i=0;i<sb->journal_range_count;i++){
		ext_block_range*range=&sb->journal_ranges[i];
		if(block>=range->start&&block-range->start<range->count)return true;
	}
	return false;
}

static int journal_range_add(ext_super*sb,uint64_t physical){
	ext_block_range*last;
	if(sb->journal_range_count){
		last=&sb->journal_ranges[sb->journal_range_count-1];
		if(physical==last->start+last->count){
			last->count++;
			return 0;
		}
	}
	if(sb->journal_range_count>=sb->journal_range_capacity){
		size_t capacity=sb->journal_range_capacity?
			sb->journal_range_capacity*2U:16U;
		ext_block_range*ranges;
		if(capacity>ext_journal_inode_blocks(sb))capacity=ext_journal_inode_blocks(sb);
		if(capacity<=sb->journal_range_count)RET(ENOMEM);
		if(unlikely(!(ranges=realloc(sb->journal_ranges,
			capacity*sizeof(*ranges)))))RET(ENOMEM);
		sb->journal_ranges=ranges;
		sb->journal_range_capacity=capacity;
	}
	sb->journal_ranges[sb->journal_range_count++]=(ext_block_range){
		.start=physical,.count=1,
	};
	return 0;
}

static int ext_journal_cache_ranges(ext_super*sb){
	uint64_t physical;
	int r;
	if(!ext_journal_scan_limit_ok(sb)){
		log_warn("ext4: journal inode exceeds %u-block protection limit; writable mount disabled",
			JOURNAL_SCAN_BLOCKS);
		return EFBIG;
	}
	uint32_t blocks=ext_journal_inode_blocks(sb);
	for(uint32_t logical=0;logical<blocks;logical++){
		if(unlikely((r=ext_journal_map_block(sb,logical,&physical))!=0))return r;
		if(!physical)continue;
		if(unlikely((r=journal_range_add(sb,physical))!=0))return r;
	}
	return 0;
}

static int ext_journal_read(ext_super*sb,uint32_t logical,void*data){
	uint64_t physical;
	int r;
	if((r=ext_journal_map(sb,logical,&physical))!=0)return r;
	if((r=ext_block_read(sb,physical,data))!=0)
		log_error("cannot read journal block %u at %llu: %s",logical,
			(unsigned long long)physical,strerror(r));
	return r;
}

static int ext_journal_write(ext_super*sb,uint32_t logical,const void*data){
	uint64_t physical;
	int r;
	if((r=ext_journal_map(sb,logical,&physical))!=0)return r;
	return ext_block_write_direct(sb,physical,data);
}

static int ext_journal_super_write(ext_super*sb,uint32_t start,uint32_t sequence){
	uint8_t*raw;
	int r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	if((r=ext_journal_read(sb,0,raw))==0){
		ext_put_be32(raw+24,sequence);
		ext_put_be32(raw+28,start);
		ext_put_be32(raw+92,0);
		r=ext_journal_write(sb,0,raw);
	}
	free(raw);
	return r;
}

int ext_journal_clear_errno(ext_super*sb){
	uint8_t*raw;
	int r;
	if(unlikely(!sb||!sb->has_journal))RET(EINVAL);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	if((r=ext_journal_read(sb,0,raw))==0){
		ext_put_be32(raw+32,0);
		r=ext_journal_write(sb,0,raw);
	}
	if(!r)r=ext_flush_media(sb);
	free(raw);
	if(!r)sb->journal_errno=0;
	return r;
}

int ext_journal_open(ext_super*sb,uint32_t inum){
	uint8_t*raw=NULL;
	uint32_t magic,type;
	int r;
	if(unlikely(!sb||!inum))RET(EINVAL);
	if(unlikely((r=ext_node_get(sb,inum,0,NULL,&sb->journal))!=0)){
		log_error("cannot read journal inode %u",inum);
		RET(r);
	}
	if(unlikely(!S_ISREG(sb->journal->mode)||sb->journal->size<sb->block_size)){
		log_error("journal inode has mode %#x size %llu",
			sb->journal->mode,(unsigned long long)sb->journal->size);
		r=EINVAL;
		goto fail;
	}
	sb->journal_maxlen=(uint32_t)MIN(sb->journal->size/sb->block_size,
		(uint64_t)UINT32_MAX);
	if(unlikely(!(raw=malloc(sb->block_size)))){r=ENOMEM;goto fail;}
	if(unlikely((r=ext_journal_read(sb,0,raw))!=0)){
		log_error("cannot read journal superblock: %s",strerror(r));
		goto fail;
	}
	magic=ext_be32(raw);
	type=ext_be32(raw+4);
	if(unlikely(magic!=JBD2_MAGIC_NUMBER||
		(type!=JBD2_SUPERBLOCK_V1&&type!=JBD2_SUPERBLOCK_V2))){
		log_error("journal header magic %#x type %u",magic,type);
		r=EINVAL;
		goto fail;
	}
	sb->journal_block_size=ext_be32(raw+12);
	sb->journal_maxlen=ext_be32(raw+16);
	sb->journal_first=ext_be32(raw+20);
	sb->journal_sequence=ext_be32(raw+24);
	sb->journal_start=ext_be32(raw+28);
	sb->journal_errno=ext_be32(raw+32);
	sb->journal_features=type==JBD2_SUPERBLOCK_V2?ext_be32(raw+40):0;
	if(unlikely(sb->journal_block_size!=sb->block_size||
		!sb->journal_maxlen||sb->journal_maxlen>
		sb->journal->size/sb->block_size||
		sb->journal_first<1||sb->journal_first>=sb->journal_maxlen)){
		log_error("journal geometry block %u maxlen %u first %u size %llu",
			sb->journal_block_size,sb->journal_maxlen,sb->journal_first,
			(unsigned long long)sb->journal->size);
		r=EINVAL;
		goto fail;
	}
	if(unlikely(sb->journal_features&~JBD2_SUPPORTED_INCOMPAT)){
		log_warn("ext4 journal uses unsupported features %#x",
			sb->journal_features);
		r=ENOTSUP;
		goto fail;
	}
	if(type==JBD2_SUPERBLOCK_V2&&
		(ext_be32(raw+36)||ext_be32(raw+44))){
		log_warn("ext4 journal checksum features are not supported");
		r=ENOTSUP;
		goto fail;
	}
	if(type==JBD2_SUPERBLOCK_V2&&ext_be32(raw+64)&&
		memcmp(raw+48,sb->raw_super+104,16))
		log_debug("ext4: journal UUID differs from the filesystem UUID");
	if(unlikely((r=ext_journal_cache_ranges(sb))!=0))goto fail;
	sb->journal_inum=inum;
	sb->has_journal=true;
	free(raw);
	return 0;
fail:
	free(raw);
	ext_journal_release(sb);
	return r;
}

static int replay_add_entry(replay_state*state,uint64_t home,uint32_t log,
uint32_t sequence,uint16_t flags){
	replay_entry*entries;
	size_t capacity;
	if(state->entry_count>=state->entry_capacity){
		capacity=state->entry_capacity?state->entry_capacity*2U:64U;
		if(unlikely(!(entries=realloc(state->entries,capacity*sizeof(*entries)))))
			RET(ENOMEM);
		state->entries=entries,state->entry_capacity=capacity;
	}
	state->entries[state->entry_count++]=(replay_entry){
		.home=home,.log=log,.sequence=sequence,.flags=flags,
	};
	return 0;
}

static int replay_add_revoke(replay_state*state,uint64_t block,uint32_t sequence){
	replay_revoke*revoked;
	size_t capacity;
	if(state->revoke_count>=state->revoke_capacity){
		capacity=state->revoke_capacity?state->revoke_capacity*2U:32U;
		if(unlikely(!(revoked=realloc(state->revoked,capacity*sizeof(*revoked)))))
			RET(ENOMEM);
		state->revoked=revoked,state->revoke_capacity=capacity;
	}
	state->revoked[state->revoke_count++]=(replay_revoke){
		.block=block,.sequence=sequence,
	};
	return 0;
}

static size_t replay_revoke_hash(uint64_t block){
	block^=block>>33;
	block*=0xff51afd7ed558ccdULL;
	block^=block>>33;
	return (size_t)block;
}

static int replay_build_revokes(replay_state*state){
	size_t size=16;
	if(!state->revoke_count)return 0;
	if(state->revoke_count>SIZE_MAX/2U)RET(ENOMEM);
	while(size<state->revoke_count*2U){
		if(size>SIZE_MAX/2U)RET(ENOMEM);
		size<<=1;
	}
	if(unlikely(size>SIZE_MAX/sizeof(*state->table)))RET(ENOMEM);
	if(unlikely(!(state->table=zalloc(size*sizeof(*state->table)))))RET(ENOMEM);
	state->table_size=size;
	for(size_t i=0;i<state->revoke_count;i++){
		replay_revoke*revoked=&state->revoked[i];
		size_t slot=replay_revoke_hash(revoked->block)&(size-1U);
		while(state->table[slot].used&&
			state->table[slot].block!=revoked->block)
			slot=(slot+1U)&(size-1U);
		if(!state->table[slot].used){
			state->table[slot]=(replay_revoke_slot){
				.block=revoked->block,
				.sequence=revoked->sequence,
				.used=true,
			};
		}else if((int32_t)(revoked->sequence-
			state->table[slot].sequence)>0)
			state->table[slot].sequence=revoked->sequence;
	}
	return 0;
}

static bool replay_revoked(const replay_state*state,uint64_t block,
uint32_t sequence){
	size_t mask;
	if(!state->table||!state->table_size)return false;
	mask=state->table_size-1U;
	for(size_t slot=replay_revoke_hash(block)&mask;state->table[slot].used;
		slot=(slot+1U)&mask){
		if(state->table[slot].block==block)
			return (int32_t)(state->table[slot].sequence-sequence)>=0;
	}
	return false;
}

static int replay_descriptor(ext_super*sb,const uint8_t*raw,uint32_t*logical,
uint64_t*consumed,uint64_t usable,replay_state*state){
	uint32_t data=*logical,tag_size=sb->journal_features&
		JBD2_FEATURE_INCOMPAT_64BIT?12U:8U;
	uint32_t sequence=ext_be32(raw+8);
	size_t offset=12,limit=sb->block_size;
	bool last=false;
	while(offset+tag_size<=limit){
		const uint8_t*tag=raw+offset;
		uint16_t flags=ext_be16(tag+6);
		uint64_t home=ext_be32(tag);
		int r;
		if(sb->journal_features&JBD2_FEATURE_INCOMPAT_64BIT)
			home|=(uint64_t)ext_be32(tag+8)<<32;
		if(home>=sb->blocks_count)return EIO;
		if((r=replay_add_entry(state,home,data,sequence,flags))!=0)return r;
		data=ext_journal_next(sb,data);
		if(unlikely(++*consumed>usable))RET(EIO);
		offset+=tag_size;
		if(!(flags&JBD2_FLAG_SAME_UUID)){
			if(offset+16>limit)return EIO;
			offset+=16;
		}
		if(flags&JBD2_FLAG_LAST_TAG){
			last=true;
			break;
		}
	}
	if(!last)return EIO;
	*logical=data;
	return 0;
}

static int replay_revokes(ext_super*sb,const uint8_t*raw,replay_state*state){
	uint32_t count=ext_be32(raw+12),offset=16,record=4;
	uint32_t sequence=ext_be32(raw+8);
	if(count<offset||count>sb->block_size)return EIO;
	if(sb->journal_features&JBD2_FEATURE_INCOMPAT_64BIT)record=8;
	if(unlikely((count-offset)%record))RET(EIO);
	while(offset+record<=count){
		uint64_t block;
		if(record==8)
			block=((uint64_t)ext_be32(raw+offset)<<32)|
				ext_be32(raw+offset+4);
		else block=ext_be32(raw+offset);
		if(replay_add_revoke(state,block,sequence)!=0)return ENOMEM;
		offset+=record;
	}
	return 0;
}

static bool replay_is_super_home(ext_super*sb,uint64_t home){
	return home==(uint64_t)1024/sb->block_size;
}

static int replay_mark_super_error(ext_super*sb,uint8_t*raw,uint64_t home){
	uint64_t sboff=1024;
	size_t inside=(size_t)(sboff%sb->block_size);
	uint32_t ro_compat;
	uint16_t state;
	uint8_t*super;
	if(!replay_is_super_home(sb,home))return 0;
	if(unlikely(inside+1024U>sb->block_size))RET(EIO);
	super=raw+inside;
	if(unlikely(ext_get_le16(super+56)!=EXT_MAGIC))RET(EIO);
	ro_compat=ext_get_le32(super+100);
	if(ro_compat&EXT_RO_METADATA_CSUM){
		if(unlikely(super[EXT_SUPER_CSUM_TYPE_OFF]!=EXT_CSUM_TYPE_CRC32C))
			RET(ENOTSUP);
		if(unlikely(ext_get_le32(super+EXT_SUPER_CSUM_OFF)!=
			ext_crc32c(~0U,super,EXT_SUPER_CSUM_OFF)))RET(EIO);
	}
	state=ext_get_le16(super+58);
	if(state&EXT_ERROR_FS)return 0;
	state|=EXT_ERROR_FS;
	ext_put_le16(super+58,state);
	if(ro_compat&EXT_RO_METADATA_CSUM)
		ext_put_le32(super+EXT_SUPER_CSUM_OFF,
			ext_crc32c(~0U,super,EXT_SUPER_CSUM_OFF));
	return 0;
}

static int replay_apply(ext_super*sb,replay_state*state){
	uint8_t*raw=NULL;
	int r=0;
	if(unlikely((r=replay_build_revokes(state))!=0))return r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	for(size_t i=0;i<state->entry_count;i++){
		replay_entry*entry=&state->entries[i];
		if(replay_revoked(state,entry->home,entry->sequence))continue;
		if(unlikely(ext_journal_block(sb,entry->home))){r=EIO;goto out;}
		if(sb->error_pending&&replay_is_super_home(sb,entry->home)){
			if(unlikely((r=ext_journal_read(sb,entry->log,raw))!=0))goto out;
			if(unlikely((r=replay_mark_super_error(sb,raw,entry->home))!=0))
				goto out;
		}
	}
	for(size_t i=0;i<state->entry_count;i++){
		replay_entry*entry=&state->entries[i];
		if(replay_revoked(state,entry->home,entry->sequence))continue;
		if(unlikely((r=ext_journal_read(sb,entry->log,raw))!=0))break;
		if(entry->flags&JBD2_FLAG_ESCAPE)ext_put_be32(raw,JBD2_MAGIC_NUMBER);
		if(sb->error_pending&&(r=replay_mark_super_error(sb,raw,
			entry->home))!=0)break;
		if(unlikely((r=ext_block_write_direct(sb,entry->home,raw))!=0))break;
	}
	if(!r)r=ext_flush_media(sb);
out:
	free(raw);
	return r;
}

static int replay_preserve_error(ext_super*sb){
	uint8_t*raw=sb->raw_super;
	uint32_t ro_compat;
	uint16_t state;
	int r;
	if(unlikely((r=ext_raw_read(sb,1024,raw,sizeof(sb->raw_super)))!=0))
		return r;
	ro_compat=ext_get_le32(raw+100);
	if(ro_compat&EXT_RO_METADATA_CSUM){
		if(unlikely(raw[EXT_SUPER_CSUM_TYPE_OFF]!=EXT_CSUM_TYPE_CRC32C))
			RET(ENOTSUP);
		if(unlikely(ext_get_le32(raw+EXT_SUPER_CSUM_OFF)!=
			ext_crc32c(~0U,raw,EXT_SUPER_CSUM_OFF)))RET(EIO);
	}
	state=ext_get_le16(raw+58);
	if(state&EXT_ERROR_FS)return 0;
	state|=EXT_ERROR_FS;
	ext_put_le16(raw+58,state);
	if(ro_compat&EXT_RO_METADATA_CSUM)
		ext_put_le32(raw+EXT_SUPER_CSUM_OFF,
			ext_crc32c(~0U,raw,EXT_SUPER_CSUM_OFF));
	if(unlikely((r=ext_raw_write(sb,1024,raw,sizeof(sb->raw_super)))!=0))
		return r;
	return ext_flush_media(sb);
}

int ext_journal_replay(ext_super*sb){
	replay_state state={0};
	uint8_t*raw=NULL;
	uint32_t logical,sequence,next_sequence;
	uint64_t consumed=0,usable;
	size_t committed_entries=0,committed_revokes=0;
	int r=0;
	if(unlikely(!sb||!sb->has_journal))RET(EINVAL);
	if(!sb->journal_start)return 0;
	if(unlikely(sb->journal_start<sb->journal_first||
		sb->journal_start>=sb->journal_maxlen))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	usable=sb->journal_maxlen-sb->journal_first;
	logical=sb->journal_start,sequence=sb->journal_sequence;
	next_sequence=sequence;
	for(;;){
		uint32_t magic,type,seq;
		if(consumed>=usable)break;
		if(unlikely((r=ext_journal_read(sb,logical,raw))!=0))goto out;
		consumed++;
		logical=ext_journal_next(sb,logical);
		magic=ext_be32(raw),type=ext_be32(raw+4),seq=ext_be32(raw+8);
		if(magic!=JBD2_MAGIC_NUMBER||seq!=sequence)break;
		if(type==JBD2_DESCRIPTOR_BLOCK){
			if(unlikely((r=replay_descriptor(sb,raw,&logical,&consumed,
				usable,&state))!=0))
				goto out;
			continue;
		}
		if(type==JBD2_REVOKE_BLOCK){
			if(unlikely((r=replay_revokes(sb,raw,&state))!=0))goto out;
			continue;
		}
		if(type==JBD2_COMMIT_BLOCK){
			committed_entries=state.entry_count;
			committed_revokes=state.revoke_count;
			sequence++;
			next_sequence=sequence;
			continue;
		}
		break;
	}
	if(state.entry_count>committed_entries)state.entry_count=committed_entries;
	if(state.revoke_count>committed_revokes)state.revoke_count=committed_revokes;
	if(state.entry_count&&(r=replay_apply(sb,&state))!=0)goto out;
	if(sb->error_pending&&(r=replay_preserve_error(sb))!=0)goto out;
	sb->journal_sequence=next_sequence;
	sb->journal_start=0;
	r=ext_journal_super_write(sb,0,next_sequence);
	if(!r)r=ext_flush_media(sb);
out:
	free(state.entries);
	free(state.revoked);
	free(state.table);
	free(raw);
	return r;
}

static bool journal_needs_escape(const uint8_t*data){
	return ext_be32(data)==JBD2_MAGIC_NUMBER;
}

static int journal_commit(ext_super*sb){
	uint32_t tag_size=sb->journal_features&JBD2_FEATURE_INCOMPAT_64BIT?12U:8U;
	uint32_t per_block=(sb->block_size-12U)/tag_size;
	uint32_t descriptors=(uint32_t)((sb->tx_count+per_block-1U)/per_block);
	uint32_t need=descriptors+(uint32_t)sb->tx_count+1U;
	uint32_t logical=sb->journal_first,sequence=sb->journal_sequence;
	uint8_t*raw=NULL,*data=NULL;
	int r;
	if(unlikely(!sb->tx_count))return 0;
	if(!per_block)RET(EINVAL);
	if(unlikely(!blk_flush_supported(sb->disk)))RET(EOPNOTSUPP);
	if(need>sb->journal_maxlen-sb->journal_first)RET(ENOSPC);
	if(unlikely(tag_size==8)){
		for(size_t i=0;i<sb->tx_count;i++)
			if(unlikely(sb->tx_blocks[i].block>UINT32_MAX))RET(EFBIG);
	}
	if((r=ext_flush_media(sb))!=0)return r;
	if((r=ext_journal_super_write(sb,sb->journal_first,sequence))!=0)return r;
	if((r=ext_flush_media(sb))!=0)return r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	if(unlikely(!(data=malloc(sb->block_size)))){free(raw);RET(ENOMEM);}
	for(size_t first=0;first<sb->tx_count;first+=per_block){
		size_t count=MIN((size_t)per_block,sb->tx_count-first);
		memzero(raw,sb->block_size);
		ext_put_be32(raw,JBD2_MAGIC_NUMBER);
		ext_put_be32(raw+4,JBD2_DESCRIPTOR_BLOCK);
		ext_put_be32(raw+8,sequence);
		for(size_t i=0;i<count;i++){
			ext_tx_block*tx=&sb->tx_blocks[first+i];
			uint8_t*tag=raw+12+i*tag_size;
			uint16_t flags=JBD2_FLAG_SAME_UUID;
			if(journal_needs_escape(tx->data))flags|=JBD2_FLAG_ESCAPE;
			if(i+1==count)flags|=JBD2_FLAG_LAST_TAG;
			ext_put_be32(tag,(uint32_t)tx->block);
			ext_put_be16(tag+6,flags);
			if(tag_size==12)ext_put_be32(tag+8,(uint32_t)(tx->block>>32));
		}
		if((r=ext_journal_write(sb,logical++,raw))!=0)goto out;
		for(size_t i=0;i<count;i++){
			ext_tx_block*tx=&sb->tx_blocks[first+i];
			if(journal_needs_escape(tx->data)){
				memcpy(data,tx->data,sb->block_size);
				memzero(data,4);
				r=ext_journal_write(sb,logical++,data);
			}else r=ext_journal_write(sb,logical++,tx->data);
			if(r)goto out;
		}
	}
	if((r=ext_flush_media(sb))!=0)goto out;
	memzero(raw,sb->block_size);
	ext_put_be32(raw,JBD2_MAGIC_NUMBER);
	ext_put_be32(raw+4,JBD2_COMMIT_BLOCK);
	ext_put_be32(raw+8,sequence);
	if((r=ext_journal_write(sb,logical++,raw))!=0)goto out;
	if((r=ext_flush_media(sb))!=0)goto out;
	for(size_t i=0;i<sb->tx_count;i++)
		if((r=ext_block_write_direct(sb,sb->tx_blocks[i].block,
			sb->tx_blocks[i].data))!=0)goto out;
	if((r=ext_flush_media(sb))!=0)goto out;
	sequence++;
	if((r=ext_journal_super_write(sb,0,sequence))!=0)goto out;
	r=ext_flush_media(sb);
	sb->journal_sequence=sequence,sb->journal_start=0;
out:
	free(raw);
	free(data);
	if(r)sb->read_only=true;
	return r;
}

static void ext_txn_clear(ext_super*sb){
	for(size_t i=0;i<sb->tx_count;i++)free(sb->tx_blocks[i].data);
	free(sb->tx_blocks);
	sb->tx_blocks=NULL;
	sb->tx_count=0;
	sb->tx_capacity=0;
}

int ext_txn_preflight(ext_super*sb,uint64_t blocks){
	uint64_t total;
	uint32_t tag_size,per_block,descriptors;
	if(unlikely(!sb))RET(EINVAL);
	if(!sb->journal_active)return 0;
	total=blocks+sb->tx_count;
	if(unlikely(total>EXT_TX_MAX_BLOCKS))RET(ENOSPC);
	tag_size=sb->journal_features&JBD2_FEATURE_INCOMPAT_64BIT?12U:8U;
	per_block=(sb->block_size-12U)/tag_size;
	if(unlikely(!per_block))RET(EINVAL);
	descriptors=(uint32_t)((total+per_block-1U)/per_block);
	if(unlikely((uint64_t)descriptors+total+1U>sb->journal_maxlen-sb->journal_first))
		RET(ENOSPC);
	return 0;
}

int ext_txn_begin(ext_super*sb){
	if(unlikely(!sb))RET(EINVAL);
	if(unlikely(sb->txn_depth==UINT_MAX))RET(EOVERFLOW);
	/* Only an I/O error seen inside this transaction excuses its failure. */
	if(!sb->txn_depth){
		sb->io_failed=false;
		sb->txn_undo=false;
		sb->txn_id++;
		memcpy(sb->txn_super,sb->raw_super,sizeof(sb->txn_super));
		sb->txn_free_blocks=sb->free_blocks;
		sb->txn_free_inodes=sb->free_inodes;
	}
	sb->txn_depth++;
	return 0;
}

static bool ext_txn_fatal(int error){
	return error==EIO||error==ESTALE||error==ENOMEDIUM;
}

bool ext_txn_can_undo(const ext_super*sb,int error){
	return sb->journal_active&&sb->txn_depth&&!sb->txn_failed&&!sb->io_failed&&
		!ext_txn_fatal(error)&&error!=EUCLEAN&&error!=EROFS;
}

static void ext_txn_poison(ext_super*sb,const char*reason){
	sb->txn_failed=true;
	sb->read_only=true;
	sb->read_only_reason=reason;
}

/* Its metadata is only in tx_blocks until the commit: drop that and what was cached from it. */
static void ext_txn_undo(ext_super*sb){
	int r;
	ext_txn_clear(sb);
	sb->txn_undo=false;
	if(sb->txn_failed)return;
	memcpy(sb->raw_super,sb->txn_super,sizeof(sb->raw_super));
	sb->free_blocks=sb->txn_free_blocks;
	sb->free_inodes=sb->txn_free_inodes;
	sb->compat=ext_get_le32(sb->raw_super+92);
	sb->incompat=ext_get_le32(sb->raw_super+96);
	sb->ro_compat=ext_get_le32(sb->raw_super+100);
	if(!(r=ext_groups_reload(sb)))r=ext_nodes_reload(sb);
	if(unlikely(r!=0)){
		log_error("ext4: cannot undo a transaction: %s",strerror(r));
		ext_txn_poison(sb,"transaction could not be undone");
	}
}

int ext_txn_commit(ext_super*sb){
	int r=0;
	if(unlikely(!sb||!sb->txn_depth))RET(EINVAL);
	if(unlikely(sb->txn_failed)){
		if(!--sb->txn_depth)ext_txn_clear(sb);
		RET(EIO);
	}
	/* A part that failed inside takes the whole with it. */
	if(unlikely(sb->txn_undo)){
		if(!--sb->txn_depth)ext_txn_undo(sb);
		RET(EIO);
	}
	if(--sb->txn_depth)return 0;
	if(sb->journal_active&&sb->tx_count)r=journal_commit(sb);
	ext_txn_clear(sb);
	if(unlikely(r!=0)){
		sb->read_only=true;
		sb->txn_failed=true;
	}
	return r;
}

void ext_txn_abort(ext_super*sb,int error){
	if(unlikely(!sb||!sb->txn_depth))return;
	if(!sb->txn_failed&&!sb->io_failed&&(error==EIO||error==EUCLEAN))
		sb->corruption_seen=true;
	if(sb->tx_count&&!sb->read_only&&ext_txn_can_undo(sb,error))sb->txn_undo=true;
	else if(ext_txn_fatal(error)||sb->tx_count)
		ext_txn_poison(sb,ext_txn_fatal(error)?
			"transaction aborted after an I/O error":
			"transaction aborted after a partial metadata update");
	if(--sb->txn_depth)return;
	if(sb->txn_undo)ext_txn_undo(sb);
	else ext_txn_clear(sb);
}

void ext_journal_release(ext_super*sb){
	if(!sb)return;
	free(sb->journal_ranges);
	sb->journal_ranges=NULL;
	sb->journal_range_count=0;
	sb->journal_range_capacity=0;
	sb->journal_errno=0;
	if(!sb->journal)return;
	ext_node_unref_locked(sb->journal);
	sb->journal=NULL;
	sb->has_journal=false;
	sb->journal_active=false;
}
