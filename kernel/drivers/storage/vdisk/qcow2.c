/*
 * Block driver for the QCOW version 2 format
 * Ported from QEMU block/qcow2.c, qcow2-cluster.c, qcow2-refcount.c,
 * qcow2-snapshot.c, qcow2-cache.c and qcow2.h (v11.2.0-rc4), read-only path.
 *
 * Copyright (c) 2004-2006 Fabrice Bellard
 * Copyright (c) 2010 Kevin Wolf <kwolf@redhat.com>
 * Copyright (c) 2018 Virtuozzo International GmbH. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 * SPDX-License-Identifier: MIT
 */
#define TAG "vdisk-qcow2"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/storage/block.h>
#include<kernel/storage/vdisk.h>
#include<kernel/task/sync.h>
#include<compress.h>
#include"vdisk-private.h"

#define QCOW_MAGIC (('Q'<<24)|('F'<<16)|('I'<<8)|0xfb)
#define QCOW_MAX_SNAPSHOTS 65536U
#define QCOW_MAX_CLUSTER_OFFSET ((1ULL<<56)-1)
#define QCOW_MAX_REFTABLE_SIZE (8U<<20)
#define QCOW_MAX_L1_SIZE (32U<<20)
#define QCOW_MAX_SNAPSHOTS_SIZE (4U<<20)
#define QCOW_MAX_SNAPSHOT_EXTRA_DATA 1024U
#define QCOW2_KERNEL_MAX_SNAPSHOTS 4096U
#define QCOW_OFLAG_COPIED (1ULL<<63)
#define QCOW_OFLAG_COMPRESSED (1ULL<<62)
#define QCOW_OFLAG_ZERO (1ULL<<0)
#define L1E_SIZE sizeof(uint64_t)
#define REFTABLE_ENTRY_SIZE sizeof(uint64_t)
#define MIN_CLUSTER_BITS 9U
#define MAX_CLUSTER_BITS 21U
#define QCOW2_COMPRESSED_SECTOR_SIZE 512U
#define MIN_L2_CACHE_SIZE 2U
#define MIN_REFCOUNT_CACHE_SIZE 4U
#define QCOW2_MAX_MEMORY_BYTES (24U<<20)
#define L1E_OFFSET_MASK 0x00fffffffffffe00ULL
#define L2E_OFFSET_MASK 0x00fffffffffffe00ULL
#define REFT_OFFSET_MASK 0xfffffffffffffe00ULL
#define QCOW2_EXT_MAGIC_END 0
#define QCOW2_EXT_MAGIC_BACKING_FORMAT 0xe2792aca
#define QCOW2_EXT_MAGIC_FEATURE_TABLE 0x6803f857
#define QCOW2_EXT_MAGIC_CRYPTO_HEADER 0x0537be77
#define QCOW2_EXT_MAGIC_BITMAPS 0x23852875
#define QCOW2_EXT_MAGIC_DATA_FILE 0x44415441
#define QCOW2_INCOMPAT_DIRTY (1ULL<<0)
#define QCOW2_INCOMPAT_CORRUPT (1ULL<<1)
#define QCOW2_INCOMPAT_DATA_FILE (1ULL<<2)
#define QCOW2_INCOMPAT_COMPRESSION (1ULL<<3)
#define QCOW2_INCOMPAT_EXTL2 (1ULL<<4)
#define QCOW2_INCOMPAT_MASK (QCOW2_INCOMPAT_DIRTY|QCOW2_INCOMPAT_CORRUPT|\
	QCOW2_INCOMPAT_DATA_FILE|QCOW2_INCOMPAT_COMPRESSION|QCOW2_INCOMPAT_EXTL2)
#define QCOW2_COMPAT_LAZY_REFCOUNTS (1ULL<<0)
#define QCOW2_COMPAT_MASK QCOW2_COMPAT_LAZY_REFCOUNTS
#define QCOW2_AUTOCLEAR_BITMAPS (1ULL<<0)
#define QCOW2_AUTOCLEAR_DATA_FILE_RAW (1ULL<<1)
#define QCOW2_AUTOCLEAR_MASK (QCOW2_AUTOCLEAR_BITMAPS|QCOW2_AUTOCLEAR_DATA_FILE_RAW)
#define QCOW2_COMPRESSION_TYPE_ZLIB 0U
#define QCOW2_COMPRESSION_TYPE_ZSTD 1U
#define QCOW2_MAX_RANGES 4096U
#define QCOW2_MAX_SYMLINKS 16U
#define QCOW2_MAX_DECOMPRESS_FRAMES 32U
#define QCOW2_MAX_DECOMPRESS_STEPS (1U<<18)
#define QCOW2_MAX_L1_ENTRIES (1U<<20)

typedef struct cdecl_attr(packed) QCowHeader{
	uint32_t magic;
	uint32_t version;
	uint64_t backing_file_offset;
	uint32_t backing_file_size;
	uint32_t cluster_bits;
	uint64_t size;
	uint32_t crypt_method;
	uint32_t l1_size;
	uint64_t l1_table_offset;
	uint64_t refcount_table_offset;
	uint32_t refcount_table_clusters;
	uint32_t nb_snapshots;
	uint64_t snapshots_offset;
}QCowHeader;

typedef struct cdecl_attr(packed) QCowHeaderV3{
	uint64_t incompatible_features;
	uint64_t compatible_features;
	uint64_t autoclear_features;
	uint32_t refcount_order;
	uint32_t header_length;
}QCowHeaderV3;

typedef struct cdecl_attr(packed) QCowExtension{
	uint32_t magic;
	uint32_t len;
}QCowExtension;

typedef struct cdecl_attr(packed) QCowSnapshotHeader{
	uint64_t l1_table_offset;
	uint32_t l1_size;
	uint16_t id_str_size;
	uint16_t name_size;
	uint32_t date_sec;
	uint32_t date_nsec;
	uint64_t vm_clock_nsec;
	uint32_t vm_state_size;
	uint32_t extra_data_size;
}QCowSnapshotHeader;

typedef struct cdecl_attr(packed) QCowSnapshotExtraData{
	uint64_t vm_state_size_large;
	uint64_t disk_size;
	uint64_t icount;
}QCowSnapshotExtraData;

typedef struct Qcow2CachedTable{
	uint64_t offset;
	uint64_t lru;
	unsigned ref;
	bool valid;
}Qcow2CachedTable;

typedef struct Qcow2Cache{
	Qcow2CachedTable*entries;
	uint8_t*tables;
	size_t slots;
	size_t table_size;
	size_t entries_bytes;
	size_t tables_bytes;
	size_t bytes;
	uint64_t lru;
}Qcow2Cache;

typedef struct QCow2SnapshotMeta{
	uint64_t l1_table_offset;
	uint32_t l1_size;
	size_t id_alloc_size;
	size_t name_alloc_size;
}QCow2SnapshotMeta;

typedef struct QCow2State{
	vdisk_image*image;
	vdisk_source*source;
	uint64_t source_size;
	uint64_t cache_bytes;
	uint32_t qcow_version;
	uint32_t cluster_bits,cluster_size;
	uint32_t l2_bits;
	uint64_t l2_size;
	int refcount_order,refcount_bits;
	uint64_t refcount_max;
	int refcount_block_bits;
	uint64_t refcount_block_size;
	int csize_shift;
	uint64_t csize_mask,cluster_offset_mask;
	uint64_t l1_table_offset;
	uint32_t l1_size;
	uint64_t*l1_table;
	size_t l1_table_bytes;
	uint64_t refcount_table_offset,refcount_table_size;
	uint32_t refcount_table_clusters;
	uint64_t*refcount_table;
	size_t refcount_table_bytes;
	uint64_t snapshots_offset,snapshots_size;
	uint32_t nb_snapshots;
	vdisk_snapshot*snapshots;
	QCow2SnapshotMeta*snapshot_meta;
	size_t snapshots_bytes,snapshot_meta_bytes;
	uint32_t compression_type;
	uint64_t incompatible_features,compatible_features,autoclear_features;
	Qcow2Cache*l2_table_cache;
	Qcow2Cache*refcount_block_cache;
	mutex lock;
	bool dirty;
	size_t memory_used;
	bool memory_limit_exceeded;
}QCow2State;

typedef struct QCow2Range{
	uint64_t start,end;
}QCow2Range;

typedef struct QCow2Ranges{
	QCow2Range*items;
	size_t count,cap;
	size_t limit;
	QCow2State*state;
}QCow2Ranges;

static unsigned long qcow2_live_states;
#ifdef CONFIG_FULL_SELFTEST
static unsigned long qcow2_validation_misses;
#endif

size_t qcow2_live_state_count(void){
	return __atomic_load_n(&qcow2_live_states,__ATOMIC_ACQUIRE);
}

#ifdef CONFIG_FULL_SELFTEST
static uint64_t qcow2_validation_limit_override;

void qcow2_test_set_validation_limit(uint64_t bytes){
	__atomic_store_n(&qcow2_validation_limit_override,bytes,__ATOMIC_RELEASE);
}

size_t qcow2_validation_refcount_misses(void){
	return __atomic_load_n(&qcow2_validation_misses,__ATOMIC_ACQUIRE);
}
#endif

static const char*const qcow2_aliases[]={"qemu-qcow2","qcow",NULL};
static const char*const qcow2_extensions[]={"qcow2","qcow",NULL};
static const vdisk_format qcow2_format;

_Static_assert(sizeof(QCowHeader)==72,"qcow2 header size");
_Static_assert(sizeof(QCowHeaderV3)==32,"qcow2 v3 tail size");
_Static_assert(sizeof(QCowSnapshotHeader)==40,"qcow2 snapshot header size");
_Static_assert(sizeof(QCowSnapshotExtraData)==24,"qcow2 snapshot extra size");

static bool qcow2_checked_mul(uint64_t a,uint64_t b,uint64_t*out){
	if(a&&b>UINT64_MAX/a)return false;
	*out=a*b;
	return true;
}

static bool qcow2_checked_add(uint64_t a,uint64_t b,uint64_t*out){
	if(a>UINT64_MAX-b)return false;
	*out=a+b;
	return true;
}

static uint64_t qcow2_validation_limit(void){
#ifdef CONFIG_FULL_SELFTEST
	uint64_t override=__atomic_load_n(&qcow2_validation_limit_override,
		__ATOMIC_ACQUIRE);
	if(override)return override;
#endif
	return VDISK_EAGER_VALIDATE_BYTES;
}

static bool qcow2_memory_reserve(QCow2State*s,size_t bytes){
	size_t used;
	if(!s)return false;
	if(bytes>QCOW2_MAX_MEMORY_BYTES){
		__atomic_store_n(&s->memory_limit_exceeded,true,__ATOMIC_RELEASE);
		return false;
	}
	used=__atomic_load_n(&s->memory_used,__ATOMIC_ACQUIRE);
	for(;;){
		if(used>QCOW2_MAX_MEMORY_BYTES-bytes){
			__atomic_store_n(&s->memory_limit_exceeded,true,
				__ATOMIC_RELEASE);
			return false;
		}
		if(__atomic_compare_exchange_n(&s->memory_used,&used,used+bytes,
		   false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return true;
	}
}

static void*qcow2_memory_alloc(QCow2State*s,size_t bytes,bool clear){
	void*ptr;
	if(!qcow2_memory_reserve(s,bytes))return NULL;
	ptr=clear?zalloc(bytes):malloc(bytes);
	if(!ptr)__atomic_sub_fetch(&s->memory_used,bytes,__ATOMIC_ACQ_REL);
	return ptr;
}

static void*qcow2_memory_realloc(QCow2State*s,void*ptr,size_t old_bytes,
	size_t new_bytes){
	void*next;
	if(!qcow2_memory_reserve(s,new_bytes))return NULL;
	next=realloc(ptr,new_bytes);
	if(!next){
		__atomic_sub_fetch(&s->memory_used,new_bytes,__ATOMIC_ACQ_REL);
		return NULL;
	}
	__atomic_sub_fetch(&s->memory_used,old_bytes,__ATOMIC_ACQ_REL);
	return next;
}

static void qcow2_memory_free(QCow2State*s,void*ptr,size_t bytes){
	if(!ptr)return;
	free(ptr);
	if(s)__atomic_sub_fetch(&s->memory_used,bytes,__ATOMIC_ACQ_REL);
}

static int qcow2_memory_error(const QCow2State*s){
	return s&&__atomic_load_n(&s->memory_limit_exceeded,
		__ATOMIC_ACQUIRE)?EFBIG:ENOMEM;
}

static int qcow2_read_source(QCow2State*s,uint64_t offset,void*buff,
	size_t length){
	int r;
	if(!s||(!buff&&length))return EINVAL;
	if(!length)return 0;
	if(offset>s->source_size||length>s->source_size-offset)return EUCLEAN;
	r=vdisk_source_read(s->source,offset,buff,length);
	if(!r)return 0;
	if(r==ENOMEM||r==EACCES||r==EOVERFLOW)return r;
	return EUCLEAN;
}

static size_t qcow2_cache_per_slot(size_t table_size){
	return table_size+sizeof(Qcow2CachedTable);
}

static void qcow2_budget_add(uint64_t*used,uint64_t bytes);

static bool qcow2_budget_can_add(const uint64_t*used,uint64_t bytes){
	uint64_t limit=qcow2_validation_limit();
	return used&&*used<limit&&bytes<=limit-*used;
}

static Qcow2Cache*qcow2_cache_create(QCow2State*s,size_t slots,
	size_t table_size){
	Qcow2Cache*c;
	if(!s||!slots||!table_size||slots>SIZE_MAX/table_size||
	   slots>SIZE_MAX/sizeof(Qcow2CachedTable))return NULL;
	if(!(c=qcow2_memory_alloc(s,sizeof(*c),true)))return NULL;
	c->slots=slots;
	c->table_size=table_size;
	c->entries_bytes=slots*sizeof(*c->entries);
	c->tables_bytes=slots*table_size;
	c->bytes=c->tables_bytes+c->entries_bytes;
	if(!(c->entries=qcow2_memory_alloc(s,c->entries_bytes,true))||
	   !(c->tables=qcow2_memory_alloc(s,c->tables_bytes,false))){
		qcow2_memory_free(s,c->entries,c->entries_bytes);
		qcow2_memory_free(s,c,sizeof(*c));
		return NULL;
	}
	return c;
}

static void qcow2_cache_destroy(QCow2State*s,Qcow2Cache*c){
	if(!c)return;
	qcow2_memory_free(s,c->entries,c->entries_bytes);
	qcow2_memory_free(s,c->tables,c->tables_bytes);
	qcow2_memory_free(s,c,sizeof(*c));
}

static void*qcow2_cache_table(Qcow2Cache*c,size_t index){
	return c->tables+index*c->table_size;
}

static int qcow2_cache_get(QCow2State*s,Qcow2Cache*c,uint64_t offset,
	void**out,uint64_t*budget){
	size_t free_index=SIZE_MAX;
	uint64_t oldest=UINT64_MAX;
	Qcow2CachedTable*entry;
	bool refcount_budget;
	int r;
	if(!s||!c||!out)return EINVAL;
	refcount_budget=budget&&c==s->refcount_block_cache;
	*out=NULL;
	for(size_t i=0;i<c->slots;i++){
		entry=c->entries+i;
		if(entry->valid&&entry->offset==offset){
			entry->lru=++c->lru;
			entry->ref++;
			*out=qcow2_cache_table(c,i);
			return 0;
		}
	}
	for(size_t i=0;i<c->slots;i++){
		entry=c->entries+i;
		if(!entry->valid){
			free_index=i;
			break;
		}
		if(!entry->ref&&entry->lru<oldest){
			oldest=entry->lru;
			free_index=i;
		}
	}
	if(free_index==SIZE_MAX)return ENOMEM;
	if(refcount_budget&&!qcow2_budget_can_add(budget,c->table_size))
		return EAGAIN;
	entry=c->entries+free_index;
	entry->valid=false;
	entry->ref=0;
	if((r=qcow2_read_source(s,offset,qcow2_cache_table(c,free_index),
	   c->table_size)))return r;
	if(budget){
		qcow2_budget_add(budget,c->table_size);
#ifdef CONFIG_FULL_SELFTEST
		if(refcount_budget)
			__atomic_add_fetch(&qcow2_validation_misses,1,__ATOMIC_ACQ_REL);
#endif
	}
	entry->offset=offset;
	entry->valid=true;
	entry->ref=1;
	entry->lru=++c->lru;
	*out=qcow2_cache_table(c,free_index);
	return 0;
}

static void qcow2_cache_put(Qcow2Cache*c,void*table){
	ptrdiff_t delta;
	size_t index;
	if(!c||!table)return;
	delta=(const uint8_t*)table-c->tables;
	if(delta<0||(size_t)delta%c->table_size)return;
	index=(size_t)delta/c->table_size;
	if(index>=c->slots)return;
	if(c->entries[index].ref)c->entries[index].ref--;
}

static uint64_t qcow2_get_refcount_raw(const QCow2State*s,
	const uint8_t*block,uint64_t index){
	switch(s->refcount_order){
		case 0:return (block[index/8]>>(index%8))&1U;
		case 1:return (block[index/4]>>(2*(index%4)))&0x3U;
		case 2:return (block[index/2]>>(4*(index%2)))&0xfU;
		case 3:return block[index];
		case 4:return be16toh(((const uint16_t*)block)[index]);
		case 5:return be32toh(((const uint32_t*)block)[index]);
		case 6:return be64toh(((const uint64_t*)block)[index]);
		default:return 0;
	}
}

static int qcow2_get_refcount_locked(QCow2State*s,uint64_t cluster_index,
	uint64_t*refcount,uint64_t*budget){
	uint64_t table_index,block_offset,block_index;
	void*block=NULL;
	int r;
	if(!s||!refcount)return EINVAL;
	*refcount=0;
	table_index=cluster_index>>s->refcount_block_bits;
	if(table_index>=s->refcount_table_size)return 0;
	block_offset=s->refcount_table[table_index]&REFT_OFFSET_MASK;
	if(!block_offset)return 0;
	if(block_offset&(s->cluster_size-1))return EUCLEAN;
	if(block_offset>=s->source_size||
	   s->cluster_size>s->source_size-block_offset)return EUCLEAN;
	if((r=qcow2_cache_get(s,s->refcount_block_cache,block_offset,&block,
	   budget)))
		return r;
	block_index=cluster_index&(s->refcount_block_size-1);
	*refcount=qcow2_get_refcount_raw(s,block,block_index);
	qcow2_cache_put(s->refcount_block_cache,block);
	return 0;
}

static int qcow2_validate_table(QCow2State*s,uint64_t offset,
	uint64_t entries,size_t entry_len,uint64_t max_bytes,const char*name){
	uint64_t bytes,end;
	if(entry_len&&entries>max_bytes/entry_len){
		log_debug("%s too large",name);
		return EINVAL;
	}
	if(!qcow2_checked_mul(entries,entry_len,&bytes)||
	   !qcow2_checked_add(offset,bytes,&end)||end>INT64_MAX||
	   (offset&(s->cluster_size-1))){
		log_debug("%s offset invalid",name);
		return EINVAL;
	}
	if(end>s->source_size){
		log_debug("%s exceeds image",name);
		return EUCLEAN;
	}
	return 0;
}

// an entry counts whole sectors, so it can cover one sector more than a cluster
static size_t qcow2_compressed_limit(const QCow2State*s){
	return (size_t)s->cluster_size+QCOW2_COMPRESSED_SECTOR_SIZE;
}

static int qcow2_parse_compressed_l2_entry(QCow2State*s,uint64_t l2_entry,
	uint64_t*coffset,uint64_t*csize){
	uint64_t nb_csectors,bytes,low;
	if(!(l2_entry&QCOW_OFLAG_COMPRESSED))return EINVAL;
	if(l2_entry&QCOW_OFLAG_COPIED)return EUCLEAN;
	*coffset=l2_entry&s->cluster_offset_mask;
	nb_csectors=((l2_entry>>s->csize_shift)&s->csize_mask)+1U;
	if(!qcow2_checked_mul(nb_csectors,QCOW2_COMPRESSED_SECTOR_SIZE,&bytes))
		return EUCLEAN;
	low=*coffset&(QCOW2_COMPRESSED_SECTOR_SIZE-1U);
	if(bytes<=low)return EUCLEAN;
	bytes-=low;
	if(!bytes||bytes>qcow2_compressed_limit(s))return EUCLEAN;
	if(*coffset>=s->source_size)return EUCLEAN;
	// the last sectors may reach past the end of the file, as QEMU allows
	*csize=MIN(bytes,s->source_size-*coffset);
	return 0;
}

static int qcow2_decompress_cluster(QCow2State*s,const void*input,
	size_t input_size,void*output,uint64_t*budget){
	compressor*codec;
	size_t in_pos=0,out_pos=0;
	unsigned frames=0,steps=0;
	int r;
	if(s->compression_type==QCOW2_COMPRESSION_TYPE_ZLIB)
		codec=compressor_get_by_name("deflate");
	else if(s->compression_type==QCOW2_COMPRESSION_TYPE_ZSTD)
		codec=compressor_get_by_name("zstd");
	else return EINVAL;
	if(!codec)return ENOTSUP;
	while(out_pos<s->cluster_size){
		compressor_options options;
		compressor_io io;
		compressor_stream*stream=NULL;
		bool frame_done=false;
		size_t frame_out=s->cluster_size-out_pos;
		size_t frame_in_before=in_pos,frame_out_before=out_pos;
		if(frames++>=QCOW2_MAX_DECOMPRESS_FRAMES)return EUCLEAN;
		if(in_pos>=input_size)return EUCLEAN;
		if(s->compression_type==QCOW2_COMPRESSION_TYPE_ZSTD&&
		   in_pos&&!(in_pos+4<=input_size&&!memcmp((const uint8_t*)input+
		   in_pos,"\x28\xb5\x2f\xfd",4)))return EUCLEAN;
		if((r=compressor_options_init(codec,&options)))return r;
		options.output_limit=frame_out;
		options.window_limit=8U<<20;
		options.memory_limit=16U<<20;
		options.flags=COMPRESSOR_F_SINGLE_MEMBER;
		memzero(&io,sizeof(io));
		io.input=(const uint8_t*)input+in_pos;
		io.input_size=input_size-in_pos;
		io.output=(uint8_t*)output+out_pos;
		io.output_size=frame_out;
		if((r=compressor_stream_open(codec,COMPRESSOR_OP_DECOMPRESS,
		   &options,&stream)))return r==ENOMEM?ENOMEM:EUCLEAN;
		for(;;){
			compressor_step step;
			size_t in_before=io.input_used,out_before=io.output_used;
			if(steps++>=QCOW2_MAX_DECOMPRESS_STEPS){r=EUCLEAN;break;}
			r=compressor_stream_process(stream,&io,&step);
			if(!r&&(step==COMPRESSOR_STEP_DONE||step==COMPRESSOR_STEP_MEMBER)){
				frame_done=true;
				break;
			}
			if(!r&&step==COMPRESSOR_STEP_OUTPUT)continue;
			if(!r&&step==COMPRESSOR_STEP_INPUT){
				r=compressor_stream_finish(stream,&io,&step);
				if(!r&&(step==COMPRESSOR_STEP_DONE||
				   step==COMPRESSOR_STEP_MEMBER)){
					frame_done=true;
					break;
				}
				r=EUCLEAN;
				break;
			}
			if(r)break;
			if(io.input_used==in_before&&io.output_used==out_before){
				r=EUCLEAN;
				break;
			}
		}
		compressor_stream_close(stream);
		out_pos+=io.output_used;
		in_pos+=io.input_used;
		if(r){
			if(r==ENOMEM)return ENOMEM;
			return EUCLEAN;
		}
		if(!frame_done||out_pos>s->cluster_size||in_pos>input_size)
			return EUCLEAN;
		if(out_pos==frame_out_before)return EUCLEAN;
		if(in_pos==frame_in_before&&out_pos==frame_out_before)return EUCLEAN;
		if(budget)qcow2_budget_add(budget,s->cluster_size);
	}
	return 0;
}

static int qcow2_ranges_add(QCow2Ranges*ranges,uint64_t start,uint64_t end){
	size_t lo=0,hi;
	if(!ranges||start>=end)return 0;
	hi=ranges->count;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		if(ranges->items[mid].end<=start)lo=mid+1;
		else hi=mid;
	}
	if(lo<ranges->count&&ranges->items[lo].start<end)return EUCLEAN;
	if(ranges->count>=ranges->limit)return EFBIG;
	if(ranges->count==ranges->cap){
		size_t cap=ranges->cap?ranges->cap*2:16;
		QCow2Range*items;
		if(cap>ranges->limit)cap=ranges->limit;
		items=qcow2_memory_realloc(ranges->state,ranges->items,
			ranges->cap*sizeof(*items),cap*sizeof(*items));
		if(!items)return ranges->state->memory_limit_exceeded?EFBIG:ENOMEM;
		ranges->items=items;
		ranges->cap=cap;
	}
	if(lo<ranges->count)memmove(ranges->items+lo+1,ranges->items+lo,
		(ranges->count-lo)*sizeof(*ranges->items));
	ranges->items[lo]=(QCow2Range){.start=start,.end=end};
	ranges->count++;
	return 0;
}

static bool qcow2_ranges_overlap(const QCow2Ranges*ranges,uint64_t start,
	uint64_t end){
	size_t lo=0,hi;
	if(!ranges||start>=end)return false;
	hi=ranges->count;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		if(ranges->items[mid].end<=start)lo=mid+1;
		else hi=mid;
	}
	return lo<ranges->count&&ranges->items[lo].start<end;
}

static void qcow2_budget_add(uint64_t*used,uint64_t bytes){
	uint64_t limit=qcow2_validation_limit();
	if(!used)return;
	if(*used>=limit||bytes>=limit-*used)
		*used=limit;
	else *used+=bytes;
}

static int qcow2_parse_header(QCow2State*s,uint64_t*backing_offset,
	uint64_t*backing_size,uint64_t*header_length_out,uint64_t*size_out){
	QCowHeader h;
	QCowHeaderV3 h3;
	uint64_t header_length,virtual_size=0;
	uint32_t version,cluster_bits,refcount_order=4;
	uint64_t incompatible=0,compatible=0,autoclear=0;
	uint32_t compression=QCOW2_COMPRESSION_TYPE_ZLIB;
	int r;
	memzero(&h,sizeof(h));
	memzero(&h3,sizeof(h3));
	if(s->source_size<sizeof(h))return EINVAL;
	if((r=qcow2_read_source(s,0,&h,sizeof(h))))return EINVAL;
	if(be32toh(h.magic)!=QCOW_MAGIC)return EINVAL;
	version=be32toh(h.version);
	if(version<2||version>3)return EINVAL;
	cluster_bits=be32toh(h.cluster_bits);
	if(cluster_bits<MIN_CLUSTER_BITS||cluster_bits>MAX_CLUSTER_BITS)
		return EINVAL;
	s->qcow_version=version;
	s->cluster_bits=cluster_bits;
	s->cluster_size=1U<<cluster_bits;
	virtual_size=be64toh(h.size);
	if(!virtual_size||virtual_size%BLOCK_SECTOR_SIZE||
	   virtual_size>INT64_MAX)return EINVAL;
	if(be32toh(h.crypt_method)!=0)return EINVAL;
	if(version==2){
		header_length=sizeof(h);
		refcount_order=4;
	}else{
		if(s->source_size<sizeof(h)+sizeof(h3))return EINVAL;
		if((r=qcow2_read_source(s,sizeof(h),&h3,sizeof(h3))))return EINVAL;
		incompatible=be64toh(h3.incompatible_features);
		compatible=be64toh(h3.compatible_features);
		autoclear=be64toh(h3.autoclear_features);
		refcount_order=be32toh(h3.refcount_order);
		header_length=be32toh(h3.header_length);
		if(header_length<104||header_length>s->cluster_size||
		   header_length>s->source_size)return EINVAL;
		if(header_length>104){
			uint8_t type;
			if((r=qcow2_read_source(s,104,&type,1)))return EINVAL;
			compression=type;
		}
	}
	if(incompatible&~QCOW2_INCOMPAT_MASK)return EINVAL;
	if(incompatible&QCOW2_INCOMPAT_CORRUPT)return EUCLEAN;
	if(incompatible&QCOW2_INCOMPAT_DATA_FILE)return EINVAL;
	if(incompatible&QCOW2_INCOMPAT_EXTL2)return EINVAL;
	if(compression==QCOW2_COMPRESSION_TYPE_ZLIB){
		if(incompatible&QCOW2_INCOMPAT_COMPRESSION)return EINVAL;
	}else if(compression==QCOW2_COMPRESSION_TYPE_ZSTD){
		if(!(incompatible&QCOW2_INCOMPAT_COMPRESSION))return EINVAL;
		if(!compressor_get_by_name("zstd"))return EINVAL;
	}else return EINVAL;
	if(refcount_order>6)return EINVAL;
	s->incompatible_features=incompatible;
	s->compatible_features=compatible;
	s->autoclear_features=autoclear;
	s->compression_type=compression;
	s->dirty=!!(incompatible&QCOW2_INCOMPAT_DIRTY);
	s->refcount_order=refcount_order;
	s->refcount_bits=1<<refcount_order;
	s->refcount_max=UINT64_C(1)<<(s->refcount_bits-1);
	s->refcount_max+=s->refcount_max-1;
	s->refcount_block_bits=(int)s->cluster_bits-(s->refcount_order-3);
	if(s->refcount_block_bits<0||s->refcount_block_bits>63)return EUCLEAN;
	s->refcount_block_size=UINT64_C(1)<<s->refcount_block_bits;
	s->l2_bits=s->cluster_bits-3U;
	s->l2_size=UINT64_C(1)<<s->l2_bits;
	s->csize_shift=62-(s->cluster_bits-8U);
	s->csize_mask=(UINT64_C(1)<<(s->cluster_bits-8U))-1U;
	s->cluster_offset_mask=UINT64_C(1)<<s->csize_shift;
	s->cluster_offset_mask--;
	s->l1_size=be32toh(h.l1_size);
	s->l1_table_offset=be64toh(h.l1_table_offset);
	s->refcount_table_offset=be64toh(h.refcount_table_offset);
	s->refcount_table_clusters=be32toh(h.refcount_table_clusters);
	s->refcount_table_size=0;
	s->snapshots_offset=be64toh(h.snapshots_offset);
	s->nb_snapshots=be32toh(h.nb_snapshots);
	*backing_offset=be64toh(h.backing_file_offset);
	*backing_size=be32toh(h.backing_file_size);
	*header_length_out=header_length;
	*size_out=virtual_size;
	return 0;
}

static int qcow2_read_extensions(QCow2State*s,uint64_t start,uint64_t end,
	char*backing_format,size_t backing_format_size){
	uint64_t offset=start;
	while(offset<end){
		QCowExtension ext;
		uint32_t magic,len;
		uint64_t next;
		if(offset>s->source_size||sizeof(ext)>s->source_size-offset)
			return EUCLEAN;
		if(qcow2_read_source(s,offset,&ext,sizeof(ext)))return EUCLEAN;
		offset+=sizeof(ext);
		magic=be32toh(ext.magic);
		len=be32toh(ext.len);
		if(magic==QCOW2_EXT_MAGIC_END)return len?EINVAL:0;
		if(!qcow2_checked_add(offset,len,&next)||next>end||
		   next>s->source_size)return EINVAL;
		switch(magic){
			case QCOW2_EXT_MAGIC_BACKING_FORMAT:{
				char temp[VDISK_FORMAT_MAX];
				if(len>=backing_format_size)return EINVAL;
				if(qcow2_read_source(s,offset,temp,len))return EUCLEAN;
				if(memchr(temp,0,len))return EINVAL;
				memcpy(backing_format,temp,len);
				backing_format[len]=0;
				break;
			}
			case QCOW2_EXT_MAGIC_CRYPTO_HEADER:
				return EINVAL;
			case QCOW2_EXT_MAGIC_BITMAPS:
				if(len!=24)return EINVAL;
				break;
			default:
				break;
		}
		offset+=((uint64_t)len+7)&~UINT64_C(7);
	}
	return 0;
}

static void qcow2_free_snapshots(QCow2State*s){
	if(!s)return;
	for(uint32_t i=0;s->snapshots&&s->snapshot_meta&&
	   i<s->nb_snapshots;i++){
		QCow2SnapshotMeta*meta=s->snapshot_meta+i;
		qcow2_memory_free(s,s->snapshots[i].id_str,
			meta->id_alloc_size);
		qcow2_memory_free(s,s->snapshots[i].name,
			meta->name_alloc_size);
	}
	qcow2_memory_free(s,s->snapshots,s->snapshots_bytes);
	s->snapshots=NULL;
	s->snapshots_bytes=0;
	qcow2_memory_free(s,s->snapshot_meta,s->snapshot_meta_bytes);
	s->snapshot_meta=NULL;
	s->snapshot_meta_bytes=0;
	s->nb_snapshots=0;
}

static int qcow2_read_snapshots(QCow2State*s,uint64_t virtual_size){
	uint64_t offset=s->snapshots_offset,table_length=0;
	uint32_t count=s->nb_snapshots;
	if(count>SIZE_MAX/sizeof(*s->snapshots)||
	   count>SIZE_MAX/sizeof(*s->snapshot_meta))return EFBIG;
	if(!count){s->snapshots=NULL;s->snapshots_size=0;return 0;}
	if(count>QCOW2_KERNEL_MAX_SNAPSHOTS)return EINVAL;
	s->snapshots_bytes=count*sizeof(*s->snapshots);
	s->snapshot_meta_bytes=count*sizeof(*s->snapshot_meta);
	if(!(s->snapshots=qcow2_memory_alloc(s,s->snapshots_bytes,true)))
		return qcow2_memory_error(s);
	if(!(s->snapshot_meta=qcow2_memory_alloc(s,s->snapshot_meta_bytes,true)))
		return qcow2_memory_error(s);
	for(uint32_t i=0;i<count;i++){
		QCowSnapshotHeader h;
		QCowSnapshotExtraData extra;
		vdisk_snapshot*sn=s->snapshots+i;
		uint64_t id_size,name_size,extra_size,l1_bytes,next;
		int r;
		table_length=(table_length+7)&~UINT64_C(7);
		offset=(offset+7)&~UINT64_C(7);
		if(offset>s->source_size||sizeof(h)>s->source_size-offset)
			return EUCLEAN;
		if((r=qcow2_read_source(s,offset,&h,sizeof(h))))return r;
		offset+=sizeof(h);
		sn->id=i+1;
		s->snapshot_meta[i].l1_table_offset=be64toh(h.l1_table_offset);
		{
			uint32_t l1_size=be32toh(h.l1_size);
			if(l1_size>QCOW_MAX_L1_SIZE/L1E_SIZE)return EINVAL;
			s->snapshot_meta[i].l1_size=l1_size;
			if(l1_size){
				if((r=qcow2_validate_table(s,
				   s->snapshot_meta[i].l1_table_offset,
				   l1_size,L1E_SIZE,QCOW_MAX_L1_SIZE,
				   "snapshot L1 table")))return r;
				if(s->snapshot_meta[i].l1_table_offset<s->cluster_size)
					return EUCLEAN;
			}
			if(!qcow2_checked_mul(l1_size,L1E_SIZE,&l1_bytes))
				return EINVAL;
			sn->disk_size=virtual_size;
		}
		sn->vm_state_size=be32toh(h.vm_state_size);
		sn->date_sec=be32toh(h.date_sec);
		sn->date_nsec=be32toh(h.date_nsec);
		sn->vm_clock_nsec=be64toh(h.vm_clock_nsec);
		sn->extra_data_size=be32toh(h.extra_data_size);
		if(sn->extra_data_size>QCOW_MAX_SNAPSHOT_EXTRA_DATA)return EINVAL;
		id_size=be16toh(h.id_str_size);
		name_size=be16toh(h.name_size);
		extra_size=sn->extra_data_size;
		if(!qcow2_checked_add(offset,extra_size,&next)||next>s->source_size)
			return EUCLEAN;
		if(extra_size){
			size_t known=MIN((size_t)extra_size,sizeof(extra));
			memzero(&extra,sizeof(extra));
			if((r=qcow2_read_source(s,offset,&extra,known)))return r;
			if(extra_size>=8)sn->vm_state_size=be64toh(extra.vm_state_size_large);
			if(extra_size>=16)sn->disk_size=be64toh(extra.disk_size);
			if(extra_size>=24)sn->icount=be64toh(extra.icount);
			else sn->icount=UINT64_MAX;
			offset+=extra_size;
		}else sn->icount=UINT64_MAX;
		if(!qcow2_checked_add(offset,id_size,&next)||next>s->source_size)
			return EUCLEAN;
		s->snapshot_meta[i].id_alloc_size=(size_t)id_size+1;
		if(!(sn->id_str=qcow2_memory_alloc(s,
		   s->snapshot_meta[i].id_alloc_size,false)))
			return qcow2_memory_error(s);
		if(id_size&&(r=qcow2_read_source(s,offset,sn->id_str,id_size)))return r;
		sn->id_str[id_size]=0;
		if(memchr(sn->id_str,0,id_size))return EUCLEAN;
		offset+=id_size;
		if(!qcow2_checked_add(offset,name_size,&next)||next>s->source_size)
			return EUCLEAN;
		s->snapshot_meta[i].name_alloc_size=(size_t)name_size+1;
		if(!(sn->name=qcow2_memory_alloc(s,
		   s->snapshot_meta[i].name_alloc_size,false)))
			return qcow2_memory_error(s);
		if(name_size&&(r=qcow2_read_source(s,offset,sn->name,name_size)))return r;
		sn->name[name_size]=0;
		if(memchr(sn->name,0,name_size))return EUCLEAN;
		offset+=name_size;
		table_length+=sizeof(h)+extra_size+id_size+name_size;
		if(table_length>QCOW_MAX_SNAPSHOTS_SIZE||
		   table_length>QCOW2_KERNEL_MAX_SNAPSHOTS*1024U)return EINVAL;
		if(!qcow2_checked_add(s->snapshots_offset,table_length,&next)||
		   next>s->source_size)return EUCLEAN;
	}
	s->snapshots_size=table_length;
	return 0;
}

static int qcow2_read_l1(QCow2State*s,uint64_t virtual_size){
	uint64_t l1_bytes,required,mask,span,high;
	uint64_t*table;
	int r;
	if(!s->l1_size||s->l1_size>QCOW_MAX_L1_SIZE/L1E_SIZE)return EINVAL;
	if((r=qcow2_validate_table(s,s->l1_table_offset,s->l1_size,L1E_SIZE,
	   QCOW_MAX_L1_SIZE,"Active L1 table")))return r;
	if(s->l1_table_offset<s->cluster_size)return EUCLEAN;
	span=(uint64_t)s->l2_bits+s->cluster_bits;
	if(span>=64)return EINVAL;
	high=UINT64_C(1)<<span;
	mask=high-1;
	if(virtual_size>UINT64_MAX-mask)return EINVAL;
	required=(virtual_size+mask)>>span;
	if(required>QCOW_MAX_L1_SIZE/L1E_SIZE||required>UINT32_MAX)return EINVAL;
	if(s->l1_size<required)return EINVAL;
	if(!qcow2_checked_mul(s->l1_size,L1E_SIZE,&l1_bytes))return EINVAL;
	if(!(table=qcow2_memory_alloc(s,(size_t)l1_bytes,false)))
		return qcow2_memory_error(s);
	if((r=qcow2_read_source(s,s->l1_table_offset,table,(size_t)l1_bytes))){
		qcow2_memory_free(s,table,(size_t)l1_bytes);
		return r;
	}
	for(uint32_t i=0;i<s->l1_size;i++)table[i]=be64toh(table[i]);
	s->l1_table=table;
	s->l1_table_bytes=(size_t)l1_bytes;
	return 0;
}

static int qcow2_read_refcount_table(QCow2State*s,uint32_t table_clusters){
	uint64_t bytes,entries;
	uint64_t*table;
	int r;
	if(!table_clusters)return EINVAL;
	if(!qcow2_checked_mul(table_clusters,s->cluster_size,&bytes)||
	   bytes>QCOW_MAX_REFTABLE_SIZE)return EINVAL;
	if((r=qcow2_validate_table(s,s->refcount_table_offset,
	   table_clusters,s->cluster_size,QCOW_MAX_REFTABLE_SIZE,
	   "Reference count table")))return r;
	if(s->refcount_table_offset<s->cluster_size)return EUCLEAN;
	entries=bytes/REFTABLE_ENTRY_SIZE;
	if(!(table=qcow2_memory_alloc(s,(size_t)bytes,false)))
		return qcow2_memory_error(s);
	if((r=qcow2_read_source(s,s->refcount_table_offset,table,(size_t)bytes))){
		qcow2_memory_free(s,table,(size_t)bytes);
		return r;
	}
	for(uint64_t i=0;i<entries;i++)table[i]=be64toh(table[i]);
	s->refcount_table=table;
	s->refcount_table_size=entries;
	s->refcount_table_bytes=(size_t)bytes;
	for(uint64_t i=0;i<entries;i++){
		uint64_t entry=table[i],offset,end;
		if(!entry)continue;
		if(entry&~REFT_OFFSET_MASK)goto corrupt;
		offset=entry&REFT_OFFSET_MASK;
		if(!offset||(offset&(s->cluster_size-1))||offset<s->cluster_size)
			goto corrupt;
		if(!qcow2_checked_add(offset,s->cluster_size,&end)||
		   end>s->source_size)goto corrupt;
	}
	return 0;
corrupt:
	return EUCLEAN;
}

static int qcow2_read_l2_entry_locked(QCow2State*s,uint64_t offset,
	uint64_t*l2_offset_out,uint64_t*l2_entry_out){
	uint64_t l1_index,l2_offset,l2_index,l2_entry;
	uint64_t*l2_table=NULL;
	int r;
	*l2_offset_out=0;
	*l2_entry_out=0;
	l1_index=offset>>(s->l2_bits+s->cluster_bits);
	if(l1_index>=s->l1_size)return 0;
	{
		uint64_t l1_entry=s->l1_table[l1_index];
		if(l1_entry&~(QCOW_OFLAG_COPIED|L1E_OFFSET_MASK))return EUCLEAN;
		l2_offset=l1_entry&L1E_OFFSET_MASK;
	}
	if(!l2_offset)return 0;
	if(l2_offset&(s->cluster_size-1))return EUCLEAN;
	if(l2_offset<s->cluster_size||l2_offset>=s->source_size||
	   s->cluster_size>s->source_size-l2_offset)return EUCLEAN;
	l2_index=(offset>>s->cluster_bits)&(s->l2_size-1);
	if((r=qcow2_cache_get(s,s->l2_table_cache,l2_offset,
	   (void**)&l2_table,NULL)))
		return r;
	l2_entry=be64toh(l2_table[l2_index]);
	qcow2_cache_put(s->l2_table_cache,l2_table);
	*l2_offset_out=l2_offset;
	*l2_entry_out=l2_entry;
	return 0;
}

static int qcow2_validate_meta_refcount(QCow2State*s,uint64_t start,
	uint64_t length,uint64_t*checked){
	uint64_t first,last,end;
	if(!length)return 0;
	if(!qcow2_checked_add(start,length,&end))return EUCLEAN;
	first=start>>s->cluster_bits;
	last=(end-1)>>s->cluster_bits;
	for(uint64_t idx=first;idx<=last;idx++){
		uint64_t rc=0;
		int r;
		if(*checked>=qcow2_validation_limit())return EFBIG;
		r=qcow2_get_refcount_locked(s,idx,&rc,checked);
		if(r==EAGAIN)return EFBIG;
		if(r)return r;
		if(!rc){log_debug("metadata cluster %llu has zero refcount",
			(unsigned long long)idx);return EUCLEAN;}
	}
	return 0;
}

static int qcow2_validate_l2_entry(QCow2State*s,uint64_t l2_entry,
	const QCow2Ranges*metadata,const QCow2Ranges*active_l2,
	uint64_t*checked){
	uint64_t offset,end,rc=0;
	int r;
	if(l2_entry&QCOW_OFLAG_COMPRESSED){
		uint64_t coffset=0,csize=0;
		if((r=qcow2_parse_compressed_l2_entry(s,l2_entry,&coffset,&csize)))
			return r;
		if(!qcow2_checked_add(coffset,csize,&end))return EUCLEAN;
		if(qcow2_ranges_overlap(metadata,coffset,end)||
		   qcow2_ranges_overlap(active_l2,coffset,end))return EUCLEAN;
		r=qcow2_get_refcount_locked(s,coffset>>s->cluster_bits,&rc,checked);
		if(r==EAGAIN)return 0;
		if(r)return r;
		if(!rc)return EUCLEAN;
		return 0;
	}
	if(l2_entry&~(QCOW_OFLAG_COPIED|QCOW_OFLAG_ZERO|L2E_OFFSET_MASK))
		return EUCLEAN;
	if((l2_entry&QCOW_OFLAG_ZERO)&&s->qcow_version<3)return EUCLEAN;
	offset=l2_entry&L2E_OFFSET_MASK;
	if(l2_entry&QCOW_OFLAG_ZERO){
		if(!offset)return 0;
		if(offset&(s->cluster_size-1))return EUCLEAN;
		if(!qcow2_checked_add(offset,s->cluster_size,&end)||
		   end>s->source_size)return EUCLEAN;
		if(qcow2_ranges_overlap(metadata,offset,end)||
		   qcow2_ranges_overlap(active_l2,offset,end))return EUCLEAN;
		r=qcow2_get_refcount_locked(s,offset>>s->cluster_bits,&rc,checked);
		if(r==EAGAIN)return 0;
		if(r)return r;
		if(!rc)return EUCLEAN;
		if((l2_entry&QCOW_OFLAG_COPIED)&&rc!=1)return EUCLEAN;
		return 0;
	}
	if(!offset){
		if(l2_entry)return EUCLEAN;
		return 0;
	}
	if(offset&(s->cluster_size-1))return EUCLEAN;
	if(!qcow2_checked_add(offset,s->cluster_size,&end)||
	   end>s->source_size)return EUCLEAN;
	if(qcow2_ranges_overlap(metadata,offset,end)||
	   qcow2_ranges_overlap(active_l2,offset,end))return EUCLEAN;
	r=qcow2_get_refcount_locked(s,offset>>s->cluster_bits,&rc,checked);
	if(r==EAGAIN)return 0;
	if(r)return r;
	if(!rc)return EUCLEAN;
	if((l2_entry&QCOW_OFLAG_COPIED)&&rc!=1)return EUCLEAN;
	return 0;
}

static int qcow2_eager_validate(QCow2State*s,QCow2Ranges*metadata,
	QCow2Ranges*active_l2,uint64_t*checked){
	uint64_t entries=0,l1_iterations=0;
	uint8_t*compressed=NULL,*decompressed=NULL;
	uint64_t*l2_table=NULL;
	int r=0;
	for(uint32_t i=0;i<s->l1_size;i++){
		uint64_t entry=s->l1_table[i],l2_offset,end;
		if(l1_iterations++>=VDISK_EAGER_VALIDATE_ENTRIES)return EFBIG;
		if(!entry)continue;
		if(entry&~(QCOW_OFLAG_COPIED|L1E_OFFSET_MASK))return EUCLEAN;
		l2_offset=entry&L1E_OFFSET_MASK;
		if(!l2_offset||(l2_offset&(s->cluster_size-1))||
		   l2_offset<s->cluster_size)return EUCLEAN;
		if(!qcow2_checked_add(l2_offset,s->cluster_size,&end)||
		   end>s->source_size)return EUCLEAN;
		if(qcow2_ranges_overlap(metadata,l2_offset,end))return EUCLEAN;
		if((r=qcow2_ranges_add(active_l2,l2_offset,end)))return r;
		if((r=qcow2_validate_meta_refcount(s,l2_offset,s->cluster_size,
		   checked)))return r;
	}
	for(uint32_t i=0;i<s->l1_size;i++){
		uint64_t l1_entry=s->l1_table[i],l2_offset;
		bool stop=false;
		l2_table=NULL;
		if(!l1_entry)continue;
		if(entries>=VDISK_EAGER_VALIDATE_ENTRIES)break;
		l2_offset=l1_entry&L1E_OFFSET_MASK;
		if((r=qcow2_cache_get(s,s->l2_table_cache,l2_offset,
		   (void**)&l2_table,NULL)))return r;
		qcow2_budget_add(checked,s->cluster_size);
		for(uint64_t j=0;j<s->l2_size;j++){
			uint64_t l2_entry;
			if(entries>=VDISK_EAGER_VALIDATE_ENTRIES){
				stop=true;
				break;
			}
			entries++;
			l2_entry=be64toh(l2_table[j]);
			if((r=qcow2_validate_l2_entry(s,l2_entry,metadata,
			   active_l2,checked)))goto fail;
			if(l2_entry&QCOW_OFLAG_COMPRESSED){
				uint64_t coffset=0,csize=0;
				if(*checked>=qcow2_validation_limit())continue;
				if((r=qcow2_parse_compressed_l2_entry(s,l2_entry,
				   &coffset,&csize)))goto fail;
				if(!compressed&&!(compressed=qcow2_memory_alloc(s,
				   qcow2_compressed_limit(s),false)))
					{r=qcow2_memory_error(s);goto fail;}
				if(!decompressed&&!(decompressed=qcow2_memory_alloc(s,
				   s->cluster_size,false)))
					{r=qcow2_memory_error(s);goto fail;}
				if((r=qcow2_read_source(s,coffset,compressed,
				   (size_t)csize)))goto fail;
				if((r=qcow2_decompress_cluster(s,compressed,
				   (size_t)csize,decompressed,checked)))goto fail;
			}
		}
		qcow2_cache_put(s->l2_table_cache,l2_table);
		l2_table=NULL;
		if(stop)break;
	}
	r=0;
	goto out;
fail:
	if(l2_table)qcow2_cache_put(s->l2_table_cache,l2_table);
out:
	qcow2_memory_free(s,compressed,qcow2_compressed_limit(s));
	qcow2_memory_free(s,decompressed,s->cluster_size);
	return r;
}

static int qcow2_validate_snapshot_l1(QCow2State*s,
	const QCow2Ranges*metadata,uint64_t*checked){
	uint64_t entries=0;
	for(uint32_t i=0;i<s->nb_snapshots;i++){
		const QCow2SnapshotMeta*meta=s->snapshot_meta+i;
		uint64_t bytes,*table=NULL;
		int r;
		if(!meta->l1_size)continue;
		if(!qcow2_checked_mul(meta->l1_size,L1E_SIZE,&bytes))return EUCLEAN;
		if(*checked>=qcow2_validation_limit()||
		   bytes>qcow2_validation_limit()-*checked)
			break;
		if(!(table=qcow2_memory_alloc(s,(size_t)bytes,false)))
			return qcow2_memory_error(s);
		if((r=qcow2_read_source(s,meta->l1_table_offset,table,(size_t)bytes))){
			qcow2_memory_free(s,table,(size_t)bytes);
			return r;
		}
		qcow2_budget_add(checked,bytes);
		for(uint32_t j=0;j<meta->l1_size;j++){
			uint64_t entry=be64toh(table[j]),l2_offset,end;
			if(entries>=VDISK_EAGER_VALIDATE_ENTRIES){
				qcow2_memory_free(s,table,(size_t)bytes);
				return 0;
			}
			entries++;
			if(!entry)continue;
			if(entry&~(QCOW_OFLAG_COPIED|L1E_OFFSET_MASK)){
				qcow2_memory_free(s,table,(size_t)bytes);
				return EUCLEAN;
			}
			l2_offset=entry&L1E_OFFSET_MASK;
			if(!l2_offset||(l2_offset&(s->cluster_size-1))||
			   l2_offset<s->cluster_size){
				qcow2_memory_free(s,table,(size_t)bytes);
				return EUCLEAN;
			}
			if(!qcow2_checked_add(l2_offset,s->cluster_size,&end)||
			   end>s->source_size){
				qcow2_memory_free(s,table,(size_t)bytes);
				return EUCLEAN;
			}
			if(qcow2_ranges_overlap(metadata,l2_offset,end)){
				qcow2_memory_free(s,table,(size_t)bytes);
				return EUCLEAN;
			}
		}
		qcow2_memory_free(s,table,(size_t)bytes);
	}
	return 0;
}

static void qcow2_state_cleanup(QCow2State*s){
	if(!s)return;
	qcow2_free_snapshots(s);
	qcow2_memory_free(s,s->l1_table,s->l1_table_bytes);
	s->l1_table=NULL,s->l1_table_bytes=0;
	qcow2_memory_free(s,s->refcount_table,s->refcount_table_bytes);
	s->refcount_table=NULL,s->refcount_table_bytes=0;
	qcow2_cache_destroy(s,s->l2_table_cache);s->l2_table_cache=NULL;
	qcow2_cache_destroy(s,s->refcount_block_cache);
	s->refcount_block_cache=NULL;
}

static void qcow2_state_destroy(QCow2State*s){
	if(!s)return;
	qcow2_state_cleanup(s);
	__atomic_sub_fetch(&qcow2_live_states,1,__ATOMIC_ACQ_REL);
	free(s);
}

static int qcow2_do_open(QCow2State*s,vdisk_image*image){
	uint64_t backing_offset=0,backing_size=0,header_length=0;
	uint64_t virtual_size=0,ext_end=0,validation_bytes=0;
	uint64_t l1_table_bytes=0,refcount_table_bytes=0,l1_bytes=0;
	uint64_t table_end;
	QCow2Ranges metadata={.state=s},active_l2={.state=s};
	size_t per_slot,slots,l2_slots,rc_slots;
	int r;
	if((r=qcow2_parse_header(s,&backing_offset,&backing_size,
	   &header_length,&virtual_size)))return r;
	if(backing_offset){
		if(backing_offset<header_length||backing_offset>s->cluster_size||
		   !backing_size||backing_size>=FILE_PATH_MAX||
		   backing_size>s->cluster_size-backing_offset)return EINVAL;
		if(backing_offset+backing_size>s->source_size)return EUCLEAN;
		ext_end=backing_offset;
	}else ext_end=s->cluster_size;
	if((r=qcow2_read_extensions(s,header_length,ext_end,
	   image->backing_format,sizeof(image->backing_format))))return r;
	if(backing_offset){
		if((r=qcow2_read_source(s,backing_offset,image->backing_file,
		   (size_t)backing_size)))return r;
		image->backing_file[backing_size]=0;
		if(memchr(image->backing_file,0,(size_t)backing_size))return EINVAL;
		image->has_backing=true;
	}
	per_slot=qcow2_cache_per_slot(s->cluster_size);
	if(s->cache_bytes<(MIN_L2_CACHE_SIZE+MIN_REFCOUNT_CACHE_SIZE)*per_slot)
		return EINVAL;
	slots=(size_t)(s->cache_bytes/per_slot);
	{
		uint64_t image_clusters=(s->source_size+s->cluster_size-1)/
			s->cluster_size;
		size_t max_slots=image_clusters>SIZE_MAX?SIZE_MAX:
			(size_t)image_clusters;
		if(max_slots<MIN_L2_CACHE_SIZE+MIN_REFCOUNT_CACHE_SIZE)
			max_slots=MIN_L2_CACHE_SIZE+MIN_REFCOUNT_CACHE_SIZE;
		if(slots>max_slots)slots=max_slots;
	}
	l2_slots=slots*3/4;
	if(l2_slots<MIN_L2_CACHE_SIZE)l2_slots=MIN_L2_CACHE_SIZE;
	rc_slots=slots-l2_slots;
	if(rc_slots<MIN_REFCOUNT_CACHE_SIZE){
		rc_slots=MIN_REFCOUNT_CACHE_SIZE;
		if(l2_slots<=MIN_L2_CACHE_SIZE)return EINVAL;
		l2_slots=slots-rc_slots;
	}
	if(!(s->l2_table_cache=qcow2_cache_create(s,l2_slots,s->cluster_size))||
	   !(s->refcount_block_cache=qcow2_cache_create(s,rc_slots,
	   s->cluster_size)))return qcow2_memory_error(s);
	s->cache_bytes=(l2_slots+rc_slots)*per_slot;
	mutex_init(&s->lock,"vdisk-qcow2");
	if((r=qcow2_read_refcount_table(s,s->refcount_table_clusters)))return r;
	if(s->nb_snapshots){
		if(s->nb_snapshots>QCOW_MAX_SNAPSHOTS||
		   s->nb_snapshots>QCOW2_KERNEL_MAX_SNAPSHOTS)return EINVAL;
		if((r=qcow2_validate_table(s,s->snapshots_offset,s->nb_snapshots,
		   sizeof(QCowSnapshotHeader),QCOW_MAX_SNAPSHOTS_SIZE,
		   "Snapshot table")))return r;
		if(s->snapshots_offset<s->cluster_size)return EUCLEAN;
	}else{
		if(s->snapshots_offset&(s->cluster_size-1))return EINVAL;
		if(s->snapshots_offset>s->source_size)return EUCLEAN;
	}
	if((r=qcow2_read_l1(s,virtual_size)))return r;
	if((r=qcow2_read_snapshots(s,virtual_size)))return r;
	{
		size_t scale=s->cluster_size/BLOCK_SECTOR_SIZE;
		metadata.limit=MIN((size_t)QCOW2_MAX_RANGES*scale,
			(size_t)VDISK_EAGER_VALIDATE_ENTRIES);
		active_l2.limit=metadata.limit;
	}
	if(!qcow2_checked_mul(s->l1_size,L1E_SIZE,&l1_table_bytes)||
	   !qcow2_checked_mul(s->refcount_table_size,REFTABLE_ENTRY_SIZE,
	   &refcount_table_bytes)){r=EUCLEAN;goto out;}
	qcow2_budget_add(&validation_bytes,l1_table_bytes);
	qcow2_budget_add(&validation_bytes,refcount_table_bytes);
	if((r=qcow2_ranges_add(&metadata,0,s->cluster_size)))goto out;
	if(!qcow2_checked_add(s->l1_table_offset,l1_table_bytes,&table_end)){
		r=EUCLEAN;goto out;
	}
	if((r=qcow2_ranges_add(&metadata,s->l1_table_offset,table_end)))
		goto out;
	if(!qcow2_checked_add(s->refcount_table_offset,refcount_table_bytes,
	   &table_end)){r=EUCLEAN;goto out;}
	if((r=qcow2_ranges_add(&metadata,s->refcount_table_offset,table_end)))
		goto out;
	for(uint64_t i=0;i<s->refcount_table_size;i++){
		uint64_t entry=s->refcount_table[i]&REFT_OFFSET_MASK;
		if(!entry)continue;
		if(!qcow2_checked_add(entry,s->cluster_size,&ext_end)){
			r=EUCLEAN;goto out;
		}
		if((r=qcow2_ranges_add(&metadata,entry,ext_end)))goto out;
	}
	if(s->nb_snapshots){
		qcow2_budget_add(&validation_bytes,s->snapshots_size);
		if(!qcow2_checked_add(s->snapshots_offset,s->snapshots_size,&ext_end)){
			r=EUCLEAN;goto out;
		}
		if((r=qcow2_ranges_add(&metadata,s->snapshots_offset,ext_end)))
			goto out;
		for(uint32_t i=0;i<s->nb_snapshots;i++){
			const QCow2SnapshotMeta*meta=s->snapshot_meta+i;
			if(!meta->l1_size)continue;
			if(!qcow2_checked_mul(meta->l1_size,L1E_SIZE,&l1_bytes)){
				r=EUCLEAN;goto out;
			}
			if((r=qcow2_ranges_add(&metadata,meta->l1_table_offset,
			   meta->l1_table_offset+l1_bytes)))goto out;
		}
	}
	if((r=qcow2_validate_meta_refcount(s,0,s->cluster_size,&validation_bytes)))
		goto out;
	if((r=qcow2_validate_meta_refcount(s,s->l1_table_offset,
	   l1_table_bytes,&validation_bytes)))goto out;
	if((r=qcow2_validate_meta_refcount(s,s->refcount_table_offset,
	   refcount_table_bytes,&validation_bytes)))goto out;
	for(uint64_t i=0;i<s->refcount_table_size;i++){
		uint64_t entry=s->refcount_table[i]&REFT_OFFSET_MASK;
		if(!entry)continue;
		if((r=qcow2_validate_meta_refcount(s,entry,s->cluster_size,
		   &validation_bytes)))goto out;
	}
	if(s->nb_snapshots){
		if((r=qcow2_validate_meta_refcount(s,s->snapshots_offset,
		   s->snapshots_size,&validation_bytes)))goto out;
		for(uint32_t i=0;i<s->nb_snapshots;i++){
			const QCow2SnapshotMeta*meta=s->snapshot_meta+i;
			if(!meta->l1_size)continue;
			if((r=qcow2_validate_meta_refcount(s,meta->l1_table_offset,
			   meta->l1_size*L1E_SIZE,&validation_bytes)))goto out;
		}
	}
	if((r=qcow2_eager_validate(s,&metadata,&active_l2,&validation_bytes)))
		goto out;
	if((r=qcow2_validate_snapshot_l1(s,&metadata,&validation_bytes)))
		goto out;
	image->virtual_size=virtual_size;
	image->logical_block_size=BLOCK_SECTOR_SIZE;
	image->cluster_size=s->cluster_size;
	image->read_only=true;
	r=0;
out:
	qcow2_memory_free(s,metadata.items,metadata.cap*sizeof(*metadata.items));
	qcow2_memory_free(s,active_l2.items,
		active_l2.cap*sizeof(*active_l2.items));
	return r;
}

static int qcow2_probe(vdisk_source*source,vdisk_probe_result*result){
	QCowHeader h;
	if(!source||!result)return EINVAL;
	if(vdisk_source_size(source)<sizeof(h))return ENOENT;
	if(vdisk_source_read(source,0,&h,sizeof(h)))return ENOENT;
	if(be32toh(h.magic)!=QCOW_MAGIC)return ENOENT;
	if(be32toh(h.version)<2||be32toh(h.version)>3)return ENOENT;
	result->format=&qcow2_format;
	result->score=100;
	return 0;
}

static int qcow2_open(vdisk_source*source,const vdisk_open_options*options,
	vdisk_image**out){
	QCow2State*s=NULL;
	vdisk_image*image=NULL;
	int r;
	(void)options;
	if(!(s=zalloc(sizeof(*s)))||!(image=zalloc(sizeof(*image)))){
		free(s);free(image);
		return ENOMEM;
	}
	s->memory_used=sizeof(*s)+sizeof(*image);
	__atomic_add_fetch(&qcow2_live_states,1,__ATOMIC_ACQ_REL);
	s->image=image;
	s->source=source;
	s->source_size=vdisk_source_size(source);
	s->cache_bytes=options&&options->cache_bytes?
		options->cache_bytes:VDISK_DEFAULT_CACHE_BYTES;
	if(s->cache_bytes>VDISK_MAX_CACHE_BYTES){r=EINVAL;goto fail;}
	image->private=s;
	image->format=&qcow2_format;
	if((r=qcow2_do_open(s,image)))goto fail;
	*out=image;
	return 0;
fail:
	free(image);
	qcow2_state_destroy(s);
	return r;
}

static void qcow2_close(vdisk_image*image){
	QCow2State*s=image?image->private:NULL;
	qcow2_state_destroy(s);
	image->private=NULL;
}

static int qcow2_map_locked(QCow2State*s,uint64_t offset,vdisk_map*map){
	uint64_t offset_in_cluster,l2_offset=0,l2_entry=0,host_offset,end;
	uint64_t length;
	int r;
	offset_in_cluster=offset&(s->cluster_size-1);
	length=s->cluster_size-offset_in_cluster;
	if(length>s->image->virtual_size-offset)length=s->image->virtual_size-offset;
	map->offset=0;
	map->length=length;
	if((r=qcow2_read_l2_entry_locked(s,offset,&l2_offset,&l2_entry)))return r;
	if(!l2_offset){
		map->type=VDISK_MAP_UNALLOCATED;
		map->length=MIN(map->length,
			(UINT64_C(1)<<(s->l2_bits+s->cluster_bits))-
			(offset&((UINT64_C(1)<<(s->l2_bits+s->cluster_bits))-1)));
		return 0;
	}
	if(l2_entry&QCOW_OFLAG_COMPRESSED){
		uint64_t coffset=0,csize=0;
		if((r=qcow2_parse_compressed_l2_entry(s,l2_entry,&coffset,&csize)))
			return r;
		map->type=VDISK_MAP_COMPRESSED;
		map->offset=l2_entry;
		return 0;
	}
	if(l2_entry&~(QCOW_OFLAG_COPIED|QCOW_OFLAG_ZERO|L2E_OFFSET_MASK))
		return EUCLEAN;
	if((l2_entry&QCOW_OFLAG_ZERO)&&s->qcow_version<3)return EUCLEAN;
	host_offset=l2_entry&L2E_OFFSET_MASK;
	if(l2_entry&QCOW_OFLAG_ZERO){
		map->type=VDISK_MAP_ZERO;
		if(host_offset){
			if((host_offset&(s->cluster_size-1))||
			   !qcow2_checked_add(host_offset,s->cluster_size,&end)||
			   end>s->source_size)return EUCLEAN;
		}
		return 0;
	}
	if(!host_offset){
		if(l2_entry)return EUCLEAN;
		map->type=VDISK_MAP_UNALLOCATED;
		return 0;
	}
	if((host_offset&(s->cluster_size-1))||
	   !qcow2_checked_add(host_offset,s->cluster_size,&end)||
	   end>s->source_size)return EUCLEAN;
	map->type=VDISK_MAP_DATA;
	map->offset=host_offset+offset_in_cluster;
	return 0;
}

static int qcow2_map(vdisk_image*image,uint64_t offset,vdisk_map*map){
	QCow2State*s=image?image->private:NULL;
	int r;
	if(!s||!map)return EINVAL;
	mutex_lock_uninterruptible(&s->lock);
	r=qcow2_map_locked(s,offset,map);
	mutex_unlock(&s->lock);
	return r;
}

static int qcow2_read(vdisk_image*image,uint64_t offset,void*buff,
	size_t length){
	QCow2State*s=image?image->private:NULL;
	uint64_t cluster_start,l2_offset=0,l2_entry=0,coffset=0,csize=0;
	size_t in_cluster;
	uint8_t*compressed=NULL,*out=NULL;
	int r;
	if(!s||(!buff&&length))return EINVAL;
	cluster_start=offset&~(uint64_t)(s->cluster_size-1);
	in_cluster=(size_t)(offset-cluster_start);
	if(length>s->cluster_size-in_cluster)return EINVAL;
	mutex_lock_uninterruptible(&s->lock);
	r=qcow2_read_l2_entry_locked(s,cluster_start,&l2_offset,&l2_entry);
	mutex_unlock(&s->lock);
	if(r)return r;
	if(!(l2_entry&QCOW_OFLAG_COMPRESSED))return EINVAL;
	if((r=qcow2_parse_compressed_l2_entry(s,l2_entry,&coffset,&csize)))
		return r;
	if(!(compressed=qcow2_memory_alloc(s,(size_t)csize,false))||
	   !(out=qcow2_memory_alloc(s,s->cluster_size,false))){
		r=qcow2_memory_error(s);
		goto out;
	}
	if((r=qcow2_read_source(s,coffset,compressed,(size_t)csize)))goto out;
	if((r=qcow2_decompress_cluster(s,compressed,(size_t)csize,out,NULL)))
		goto out;
	memcpy(buff,out+in_cluster,length);
out:
	qcow2_memory_free(s,compressed,(size_t)csize);
	qcow2_memory_free(s,out,s->cluster_size);
	return r;
}

static int qcow2_flush(vdisk_image*image){
	(void)image;
	return 0;
}

static int qcow2_inspect(vdisk_image*image,vdisk_info*info){
	QCow2State*s=image?image->private:NULL;
	if(!s||!info)return EINVAL;
	info->dirty=s->dirty;
	info->cluster_size=s->cluster_size;
	info->snapshot_count=s->nb_snapshots;
	info->snapshots=s->snapshots;
	info->cache_bytes=s->cache_bytes;
	return 0;
}

static const vdisk_format qcow2_format={
	.name="qcow2",
	.aliases=qcow2_aliases,
	.extensions=qcow2_extensions,
	.capabilities=VDISK_CAP_READ|VDISK_CAP_FLUSH|VDISK_CAP_SNAPSHOTS,
	.probe=qcow2_probe,
	.open=qcow2_open,
	.close=qcow2_close,
	.map=qcow2_map,
	.read=qcow2_read,
	.write=NULL,
	.flush=qcow2_flush,
	.discard=NULL,
	.inspect=qcow2_inspect,
};
REGISTER_VDISK_FORMAT(qcow2_format);
