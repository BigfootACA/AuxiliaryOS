/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Block device publication shared by SD and eMMC cards. */
#define TAG "mmc-block"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/driver.h>
#include<kernel/storage/mmc.h>
#include<kernel/storage/block.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

#define MMC_BLOCK_TRANSFER_SECTORS 64U
#define MMC_BLOCK_MAX_DISKS 256U

typedef struct mmc_card_block{
	mmc_card*card;
	gendisk disk;
	request_queue queue;
	mutex lock;
	uint8_t*buffer;
}mmc_card_block;

static unsigned mmc_block_index;

static unsigned mmc_block_max_sectors(mmc_host*host){
	unsigned sectors=MIN(MMC_BLOCK_TRANSFER_SECTORS,host->max_blk_count);
	/* A zero request-size limit leaves only the block-count limit. */
	if(host->max_req_size)sectors=MIN(sectors,host->max_req_size/512U);
	return sectors;
}

static int mmc_block_crypto_setup(mmc_card_block*block,bio*request,
				  mmc_crypto_ctx*crypto){
	const bio_crypt_ctx*ctx=request->crypt_ctx;
	const blk_crypto_key*key;
	if(!ctx)return 0;
	if(!block->card->host->ops->crypto_prepare)return ENOTSUP;
	key=ctx->bc_key;
	if(!key||!key->crypto_cfg.data_unit_size)return EINVAL;
	if(key->crypto_cfg.dun_bytes>sizeof(crypto->dun))return EINVAL;
	memzero(crypto,sizeof(*crypto));
	crypto->key=key;
	crypto->slot=request->crypt_keyslot;
	crypto->slot_index=blk_crypto_keyslot_index(request->crypt_keyslot);
	crypto->data_unit_size=key->crypto_cfg.data_unit_size;
	crypto->dun_bytes=key->crypto_cfg.dun_bytes;
	memcpy(crypto->dun,ctx->bc_dun,sizeof(crypto->dun));
	crypto->valid=true;
	return 0;
}

static int mmc_block_submit(gendisk*disk,bio*request){
	mmc_card_block*block=disk?disk->private:NULL;
	mmc_crypto_ctx crypto;
	size_t position=0;
	unsigned limit;
	int r=0;
	if(!block||!request||request->bytes%512)return EINVAL;
	if(request->op==BIO_DISCARD||request->op==BIO_SECURE_ERASE){
		uint64_t blocks=request->bytes/512U;
		if(blocks>UINT_MAX){bio_endio(request,E2BIG);return 0;}
		if((r=mutex_lock_uninterruptible(&block->lock)))return r;
		r=mmc_erase_blocks(block->card,request->sector,(unsigned)blocks,
			request->op==BIO_SECURE_ERASE);
		mutex_unlock(&block->lock);
		bio_endio(request,r);
		return 0;
	}
	if(request->op!=BIO_READ){
		bio_endio(request,request->op==BIO_FLUSH?0:EROFS);
		return 0;
	}
	if(!(limit=mmc_block_max_sectors(block->card->host))){bio_endio(request,EINVAL);return 0;}
	if((r=mmc_block_crypto_setup(block,request,&crypto))){
		bio_endio(request,r);
		return 0;
	}
	if(request->crypt_ctx&&(!crypto.data_unit_size||
	   request->bytes%crypto.data_unit_size)){
		bio_endio(request,EINVAL);
		return 0;
	}
	if(request->sector>block->disk.capacity||
	   request->bytes/512>block->disk.capacity-request->sector){
		bio_endio(request,EIO);
		return 0;
	}
	if((r=mutex_lock_uninterruptible(&block->lock)))return r;
	while(position<request->bytes){
		unsigned sectors=MIN((request->bytes-position)/512,limit);
		size_t bytes=sectors*512U,offset=0,copied=0;
		if(request->crypt_ctx){
			/* Split on data-unit boundaries so each DUN stays exact. */
			size_t unit=crypto.data_unit_size;
			if(bytes%unit)bytes-=bytes%unit;
			if(!bytes){r=EINVAL;break;}
			sectors=(unsigned)(bytes/512U);
			crypto.dun[0]=request->crypt_ctx->bc_dun[0];
			crypto.dun[1]=request->crypt_ctx->bc_dun[1];
			mmc_crypto_ctx_advance(&crypto,position);
		}
		if((r=request->crypt_ctx?
		     mmc_read_blocks_crypto(block->card,request->sector+position/512,
					    sectors,block->buffer,&crypto):
		     mmc_read_blocks(block->card,request->sector+position/512,
				     sectors,block->buffer)))break;
		for(size_t i=0;i<request->vec_count&&copied<bytes;i++){
			bio_vec*vec=&request->vecs[i];
			if(position+copied>=offset+vec->len){offset+=vec->len;continue;}
			size_t skip=position+copied-offset;
			size_t part=MIN(bytes-copied,vec->len-skip);
			memcpy((uint8_t*)bio_vec_data(vec)+skip,block->buffer+copied,part);
			copied+=part,offset+=vec->len;
		}
		if(copied!=bytes){r=EIO;break;}
		position+=bytes;
	}
	mutex_unlock(&block->lock);
	bio_endio(request,r);
	return 0;
}

static const block_device_operations mmc_block_ops={.submit=mmc_block_submit};

int mmc_card_block_attach(mmc_card*card){
	mmc_card_block*block;
	mmc_host*host;
	unsigned index;
	int r;
	if(unlikely(!card||!(host=card->host)||card->priv))return EINVAL;
	if(!mmc_block_max_sectors(host))return EINVAL;
	if(!card->capacity)return EINVAL;
	if(!(block=zalloc(sizeof(*block))))return ENOMEM;
	if(!(block->buffer=malloc(MMC_BLOCK_TRANSFER_SECTORS*512U))){
		free(block);
		return ENOMEM;
	}
	block->card=card;
	mutex_init(&block->lock,"mmc-disk");
	blk_queue_init(&block->queue);
	if(host->ops->crypto_profile)
		block->queue.crypto_profile=host->ops->crypto_profile(host);
	index=__atomic_fetch_add(&mmc_block_index,1,__ATOMIC_RELAXED);
	if(index>=MMC_BLOCK_MAX_DISKS){
		free(block->buffer);
		free(block);
		return ENOSPC;
	}
	snprintf(block->disk.name,sizeof(block->disk.name),"mmcblk%u",index);
	block->disk.dev=makedev(179,index*16);
	block->disk.capacity=card->capacity;
	block->disk.logical_block_size=512;
	block->disk.removable=!host->non_removable;
	if(card->discard_support)block->disk.max_discard_sectors=card->capacity;
	if(card->secure_erase_support)
		block->disk.max_secure_erase_sectors=card->capacity;
	block->disk.discard_granularity=card->erase_group_size*512U;
	block->disk.secure_erase_granularity=card->erase_group_size*512U;
	/* Firmware volumes need reads; native card writes are not exposed yet. */
	block->disk.read_only=true,card->read_only=true;
	block->disk.queue=&block->queue;
	block->disk.ops=&mmc_block_ops;
	block->disk.private=block;
	block->disk.controller=host->dev;
	card->priv=block;
	if((r=add_disk(&block->disk))){
		card->priv=NULL;
		free(block->buffer);
		free(block);
		return r;
	}
	dev_info(host->dev,"%s: %llu sectors (read-only)",block->disk.name,
		 (unsigned long long)card->capacity);
	return 0;
}

int mmc_card_block_detach(mmc_card*card){
	mmc_card_block*block;
	int r;
	if(unlikely(!card))return EINVAL;
	if(!(block=card->priv))return 0;
	if((r=del_disk(&block->disk)))return r;
	card->priv=NULL;
	free(block->buffer);
	free(block);
	return 0;
}

static bool mmc_host_dt_bool(mmc_host*host,const char*name){
	device*dev=host?host->dev:NULL;
	fdt tree;
	if(!dev)return false;
	/* A host without firmware bindings has no prohibitive property. */
	if(!(tree=of_node_get_fdt(&dev->of)))return false;
	return fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static int mmc_attach_sd(mmc_card*card){
	int r;
	if((r=mmc_sd_identify(card)))return r;
	return mmc_card_block_attach(card);
}

static int mmc_attach_mmc(mmc_card*card){
	int r;
	if((r=mmc_mmc_identify(card)))return r;
	return mmc_card_block_attach(card);
}

int mmc_attach(mmc_host*host){
	mmc_card*card;
	bool no_sd,no_mmc;
	int r;
	if(unlikely(!host||host->card))return EINVAL;
	if(!host->registered)return ENOENT;
	if(!mmc_block_max_sectors(host))return EINVAL;
	no_sd=mmc_host_dt_bool(host,"no-sd");
	no_mmc=mmc_host_dt_bool(host,"no-mmc");
	if(no_sd&&no_mmc)return ENOTSUP;
	if(!host->non_removable){
		int present=mmc_get_cd(host);
		if(!present)return ENOMEDIUM;
		if(present!=1)return present;
	}
	if(!(card=mmc_alloc_card(host)))return errno?:ENOMEM;
	/* SD first, then eMMC; both attach only after their own identification. */
	r=no_sd?ENOTSUP:mmc_attach_sd(card);
	if(r){
		memzero(card,sizeof(*card));
		card->host=host,card->block_size=512;
		r=no_mmc?ENOTSUP:mmc_attach_mmc(card);
	}
	if(r){
		mmc_free_card(card);
		(void)mmc_set_ios(host,0,1,false);
		return r;
	}
	return 0;
}

int mmc_detach(mmc_host*host){
	mmc_card*card;
	int r;
	if(unlikely(!host))return EINVAL;
	if(!(card=host->card))return 0;
	if((r=mmc_card_block_detach(card)))return r;
	mmc_free_card(card);
	return 0;
}
