/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<kernel/storage/mmc.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>

#define MMC_BUSY_TIMEOUT_MS 10000U
#define MMC_BUSY_FALLBACK_SPINS 1000000U

typedef struct mmc_sync_request{
	completion done;
	mmc_request*request;
}mmc_sync_request;

static void mmc_sync_done(mmc_request*request){
	mmc_sync_request*sync=request?request->private:NULL;
	if(sync)complete(&sync->done);
}

static int mmc_wait_while_busy(mmc_host*host){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+MMC_BUSY_TIMEOUT_MS:0;
	unsigned spins=MMC_BUSY_FALLBACK_SPINS;
	int busy;
	for(;;){
		busy=mmc_card_busy(host);
		if(busy<=0)return busy;
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		task_yield();
	}
}

/*
 * Advance a split request to the next data unit. Bytes must cover whole data
 * units so the keyslot and DUN stay aligned with the BIO.
 */
void mmc_crypto_ctx_advance(mmc_crypto_ctx*ctx,size_t bytes){
	uint64_t units;
	unsigned carry;
	if(!ctx||!ctx->valid||!ctx->data_unit_size)return;
	if(bytes%ctx->data_unit_size)return;
	units=bytes/ctx->data_unit_size;
	if(!units)return;
	ctx->dun[0]+=units;
	carry=ctx->dun[0]<units;
	if(MMC_CRYPTO_DUN_WORDS>1U)ctx->dun[1]+=carry;
}

static int mmc_rw_blocks(
	mmc_card*card,uint64_t start,unsigned blocks,void*buf,bool write,
	mmc_crypto_ctx*crypto
){
	mmc_command cmd,stop;
	mmc_data data;
	mmc_request request;
	mmc_sync_request sync;
	uint64_t bytes;
	int r;
	if(unlikely(!card||!card->host||!card->block_size||!blocks||!buf))RET(EINVAL);
	if(start>UINT32_MAX||blocks>card->host->max_blk_count)RET(EINVAL);
	if((uint64_t)blocks>UINT64_MAX/card->block_size)RET(EOVERFLOW);
	bytes=(uint64_t)blocks*card->block_size;
	if(bytes>SIZE_MAX)RET(EOVERFLOW);
	if(write&&card->read_only)RET(EROFS);
	if(crypto&&crypto->valid){
		/* Never let an encrypted request reach hardware in plaintext. */
		if(!card->host->ops->crypto_prepare)RET(ENOTSUP);
		if(!crypto->data_unit_size||
		   crypto->dun_bytes>sizeof(crypto->dun))RET(EINVAL);
		crypto->valid=true;
	}
	if(card->byte_addressed){
		if(start>UINT32_MAX/card->block_size)RET(EOVERFLOW);
		start*=card->block_size;
	}
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=write?(blocks>1?25:24):(blocks>1?18:17);
	cmd.arg=(uint32_t)start;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	data=(mmc_data){
		.crypto=crypto,
		.buf=buf,
		.blocks=blocks,
		.blksz=card->block_size,
		.flags=write?MMC_DATA_WRITE:MMC_DATA_READ,
	};
	stop=(mmc_command){
		.opcode=12,
		.flags=MMC_RSP_PRESENT|MMC_RSP_BUSY|MMC_RSP_CRC|MMC_RSP_OPCODE,
	};
	sync=(mmc_sync_request){.request=&request};
	completion_init(&sync.done,"mmc-request");
	request=(mmc_request){
		.cmd=&cmd,
		.data=&data,
		.stop=blocks>1?&stop:NULL,
		.done=mmc_sync_done,
		.private=&sync,
	};
	if(crypto&&crypto->valid&&
	   (r=card->host->ops->crypto_prepare(card->host,&request)))return r;
	r=mmc_submit_request(card->host,&request);
	if(!r){
		wait_for_completion(&sync.done);
		if(cmd.error)r=cmd.error;
		else if(data.error)r=data.error;
		else if(stop.error)r=stop.error;
	}
	if(card->host->ops->crypto_finish)
		card->host->ops->crypto_finish(card->host,&request,!r);
	if(r)return r;
	if((write||request.stop)&&card->host->ops->card_busy)
		return mmc_wait_while_busy(card->host);
	return 0;
}

int mmc_read_blocks(mmc_card*card,uint64_t start,unsigned blocks,void*buf){
	return mmc_rw_blocks(card,start,blocks,buf,false,NULL);
}

int mmc_read_blocks_crypto(mmc_card*card,uint64_t start,unsigned blocks,
			   void*buf,mmc_crypto_ctx*crypto){
	return mmc_rw_blocks(card,start,blocks,buf,false,crypto);
}

int mmc_write_blocks(mmc_card*card,uint64_t start,unsigned blocks,const void*buf){
	return mmc_rw_blocks(card,start,blocks,(void*)buf,true,NULL);
}
