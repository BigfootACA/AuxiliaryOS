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
#include<kernel/soc/cpu.h>
#include<kernel/storage/mmc.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>

#define MMC_BUSY_TIMEOUT_MS 10000U
#define MMC_BUSY_FALLBACK_SPINS 1000000U

static void mmc_crypto_finish_request(
	mmc_host*host,mmc_request*request,bool success
){
	if(host&&host->ops->crypto_finish)
		host->ops->crypto_finish(host,request,success);
}

static void mmc_busy_sleep(void){
	if(sched_is_enabled()&&timer_is_initialized()&&task_current()&&
		!cpu_get_current()->atomic_depth)
		task_msleep(1);
	else task_yield_if_safe();
}
static int mmc_wait_while_busy(mmc_host*host){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+MMC_BUSY_TIMEOUT_MS:0;
	unsigned spins=MMC_BUSY_FALLBACK_SPINS;
	int busy;
	for(;;){
		busy=mmc_card_busy(host);
		if(busy<=0)return busy;
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		mmc_busy_sleep();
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
	request=(mmc_request){
		.cmd=&cmd,
		.data=&data,
		.stop=blocks>1?&stop:NULL,
		.core_finish=mmc_crypto_finish_request,
	};
	if(crypto&&crypto->valid&&
		(r=card->host->ops->crypto_prepare(card->host,&request))){
		mmc_crypto_finish_request(card->host,&request,false);
		return r;
	}
	r=mmc_wait_for_req(card->host,&request);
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

int mmc_erase_blocks(mmc_card*card,uint64_t start,unsigned blocks,bool secure){
	mmc_command cmd[3];
	uint64_t last;
	uint32_t argument=secure?0x80000000U:0x00000003U;
	int r;
	if(unlikely(!card||!card->host||!blocks))RET(EINVAL);
	if(unlikely(!card->erase_group_size))RET(ENOTSUP);
	if(unlikely(start>card->capacity||blocks>card->capacity-start))RET(EINVAL);
	if(unlikely(start%card->erase_group_size||blocks%card->erase_group_size))RET(EINVAL);
	if(unlikely(secure?!card->secure_erase_support:!card->discard_support))RET(ENOTSUP);
	if(unlikely(card->read_only))RET(EROFS);
	if(card->byte_addressed){
		if(unlikely(start>UINT32_MAX/card->block_size))RET(EOVERFLOW);
		start*=card->block_size,last=start+(uint64_t)blocks*card->block_size-1U;
	}else last=start+blocks-1U;
	if(unlikely(last>UINT32_MAX))RET(EOVERFLOW);
	memzero(cmd,sizeof(cmd));
	cmd[0]=(mmc_command){.opcode=35,.arg=(uint32_t)start,
		.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
	cmd[1]=(mmc_command){.opcode=36,.arg=(uint32_t)last,
		.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
	cmd[2]=(mmc_command){.opcode=38,.arg=argument,
		.flags=MMC_RSP_PRESENT|MMC_RSP_BUSY|MMC_RSP_CRC|MMC_RSP_OPCODE};
	for(unsigned i=0;i<3U;i++)if((r=mmc_send_cmd(card->host,&cmd[i],NULL))!=0)return r;
	if(card->host->ops->card_busy)return mmc_wait_while_busy(card->host);
	return 0;
}
