/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "f2fs.h"

int f2fs_prepare_contents(optical_super*super,struct f2fs_tx*tx,const uint8_t*raw,
	uint32_t ino,f2fs_inode_crypt_ref**ref,blk_crypto_key*key){
	f2fs_volume*volume=f2fs_volume_of(super);
	bool advised;
	int r;
	if(!super||!raw||!ref||!key||!volume)return EINVAL;
	*ref=NULL;
	advised=(raw[2]&4U)!=0;
	if(!S_ISREG(optical_le16(raw)))return EOPNOTSUPP;
	r=tx?f2fs_inode_crypt_get(super,tx,ino,ref):
		f2fs_inode_crypt_from_node(super,NULL,ino,raw,ref);
	if(r==ENODATA)return advised?EUCLEAN:0;
	if(!(volume->feature&F2FS_FEATURE_ENCRYPT))return EUCLEAN;
	if(r)return r;
	if(raw[3]&F2FS_INLINE_DATA||optical_le32(raw+80)&F2FS_COMPR_FL)return EOPNOTSUPP;
	return fscrypt_prepare_blk_key((*ref)->info,key);
}

int f2fs_contents_ctx(fscrypt_inode_info*info,const blk_crypto_key*key,
	uint32_t logical,bio_crypt_ctx*ctx){
	uint8_t iv[16];
	uint64_t first=(uint64_t)logical<<(12-key->data_unit_size_bits);
	int r=fscrypt_generate_iv(info,first,iv);
	/* A hardware-wrapped key is read through its ICE keyslot, not software XTS. */
	const blk_crypto_key*hw=fscrypt_inode_hw_key(info);
	if(!r)*ctx=(bio_crypt_ctx){.bc_key=hw?:key,.bc_dun={optical_le64(iv),optical_le64(iv+8)},
		.software=!hw,.fscrypt_inode=info};
	return r;
}

/* The most blocks one request reads. */
#define CONTENTS_BLOCKS 32U

typedef struct contents_reader{
	f2fs_map_cache map;
	bio_crypt_ctx ctx;
	bio_vec vecs[CONTENTS_BLOCKS];
	unsigned capacity,count;
	uint32_t block;
}contents_reader;

/* Whether next is the data unit right after the blocks that start at first.
 * A number that wraps, as with 32-bit inode hashes, starts another request. */
bool f2fs_contents_follow(const bio_crypt_ctx*first,unsigned blocks,const bio_crypt_ctx*next){
	uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE];
	if(first->bc_key!=next->bc_key)return false;
	memcpy(dun,first->bc_dun,sizeof(dun));
	blk_crypto_dun_increment(dun,(uint64_t)blocks<<(12-first->bc_key->data_unit_size_bits));
	return !memcmp(dun,next->bc_dun,sizeof(dun));
}

static contents_reader*contents_open(f2fs_inode*inode,uint64_t blocks){
	const request_queue*queue=inode->super->disk->queue;
	contents_reader*reader=zalloc(sizeof(*reader));
	if(!reader)return NULL;
	if(queue&&queue->limits.max_segments)blocks=MIN(blocks,(uint64_t)queue->limits.max_segments);
	if(queue&&queue->limits.max_sectors)
		blocks=MIN(blocks,MAX(queue->limits.max_sectors/(F2FS_BLOCK_SIZE/BLOCK_SECTOR_SIZE),(uint64_t)1));
	blocks=MIN(blocks,(uint64_t)CONTENTS_BLOCKS);
	for(;reader->capacity<blocks;reader->capacity++){
		void*page=malloc(F2FS_BLOCK_SIZE);
		if(!page)break;
		reader->vecs[reader->capacity]=(bio_vec){.data=page,.len=F2FS_BLOCK_SIZE};
	}
	if(reader->capacity)return reader;
	free(reader);
	return NULL;
}

static void contents_close(contents_reader*reader){
	if(!reader)return;
	for(unsigned i=0;i<reader->capacity;i++)f2fs_free(reader->vecs[i].data,F2FS_BLOCK_SIZE);
	f2fs_map_cache_drop(&reader->map);
	f2fs_free(reader,sizeof(*reader));
}

/* Collects blocks that are neighbours on the disk and in data unit numbers.
 * No block at all means the first one is a hole. */
static int contents_collect(f2fs_inode*inode,contents_reader*reader,fscrypt_inode_info*info,
	const blk_crypto_key*key,uint64_t logical,uint64_t wanted){
	uint64_t limit=MIN(wanted,(uint64_t)reader->capacity);
	reader->count=0;
	while(reader->count<limit){
		uint64_t at=logical+reader->count;
		bio_crypt_ctx ctx;
		uint32_t block;
		int r;
		if(at>UINT32_MAX)return EFBIG;
		if((r=f2fs_map_block_cached(inode,&reader->map,at,&block)))return r;
		if(!block||block==F2FS_NEW_ADDR)break;
		if(block==F2FS_COMPRESS_ADDR)return EIO;
		if(reader->count&&block!=reader->block+reader->count)break;
		if((r=f2fs_valid_block_cached(inode->super,&reader->map,block))||
			(r=f2fs_contents_ctx(info,key,at,&ctx)))return r;
		if(!reader->count)reader->block=block,reader->ctx=ctx;
		else if(!f2fs_contents_follow(&reader->ctx,reader->count,&ctx))break;
		reader->count++;
	}
	return 0;
}

int f2fs_crypt_read(f2fs_inode*inode,uint64_t offset,void*data,size_t length){
	f2fs_inode_crypt_ref*ref=NULL;
	blk_crypto_key key={0};
	contents_reader*reader=NULL;
	uint8_t*out=data;
	int r=f2fs_prepare_contents(inode->super,NULL,inode->raw,inode->ino,&ref,&key);
	if(!r&&!ref)r=EUCLEAN;
	if(!r&&length&&!(reader=contents_open(inode,(offset%F2FS_BLOCK_SIZE+length-1)/F2FS_BLOCK_SIZE+1)))r=ENOMEM;
	while(!r&&length){
		size_t inside=offset%F2FS_BLOCK_SIZE;
		if((r=contents_collect(inode,reader,ref->info,&key,offset/F2FS_BLOCK_SIZE,
			(inside+length-1)/F2FS_BLOCK_SIZE+1)))break;
		if(reader->count&&(r=f2fs_contents_submit(inode->super,BIO_READ,reader->block,
			reader->vecs,reader->count,&reader->ctx)))break;
		for(unsigned i=0;i<MAX(reader->count,1U);i++){
			size_t n=MIN(length,F2FS_BLOCK_SIZE-inside);
			if(reader->count)memcpy(out,(uint8_t*)reader->vecs[i].data+inside,n);
			else memzero(out,n);
			out+=n;offset+=n;length-=n;inside=0;
		}
	}
	contents_close(reader);
	f2fs_inode_crypt_put(ref);
	f2fs_wipe(&key,sizeof(key));
	return r;
}
