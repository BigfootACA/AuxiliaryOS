/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<kernel/task.h>
#include<kernel/mmc.h>
#include<kernel/sync.h>

int mmc_add_host(mmc_host*host){
	if(unlikely(!host||!host->name||!host->name[0]||!host->ops||
		!host->ops->request))RET(EINVAL);
	if(!host->max_blk_size)host->max_blk_size=512;
	if(!host->max_blk_count)host->max_blk_count=1;
	if(!host->bus_width)host->bus_width=1;
	spinlock_init(&host->lock);
	spinlock_lock(&host->lock);
	if(host->registered){spinlock_unlock(&host->lock);RET(EEXIST);}
	host->registered=true;
	spinlock_unlock(&host->lock);
	return 0;
}

int mmc_remove_host(mmc_host*host){
	if(unlikely(!host))RET(EINVAL);
	spinlock_lock(&host->lock);
	if(host->card){spinlock_unlock(&host->lock);RET(EBUSY);}
	host->registered=false;
	spinlock_unlock(&host->lock);
	return 0;
}

int mmc_submit_request(mmc_host*host,mmc_request*mrq){
	int r;
	if(unlikely(!host||!mrq||!host->registered||!host->ops||
		!host->ops->request))RET(EINVAL);
	if(mrq->data&&(!mrq->data->buf||!mrq->data->blocks||!mrq->data->blksz))RET(EINVAL);
	r=host->ops->request(host,mrq);
	return r;
}

int mmc_set_ios(mmc_host*host,unsigned clock,unsigned bus_width,bool power){
	if(unlikely(!host||!host->registered||!host->ops))RET(EINVAL);
	if(unlikely(bus_width!=1&&bus_width!=4&&bus_width!=8))RET(EINVAL);
	if(host->ops->set_ios)return host->ops->set_ios(host,clock,bus_width,power);
	return 0;
}

int mmc_get_cd(mmc_host*host){
	if(unlikely(!host||!host->registered||!host->ops))return -EINVAL;
	return host->ops->get_cd?host->ops->get_cd(host):1;
}

int mmc_get_ro(mmc_host*host){
	if(unlikely(!host||!host->registered||!host->ops))return -EINVAL;
	return host->ops->get_ro?host->ops->get_ro(host):0;
}

mmc_card*mmc_alloc_card(mmc_host*host){
	mmc_card*card;
	if(unlikely(!host||!host->registered))return NULL;
	if(unlikely(!(card=zalloc(sizeof(*card)))))return NULL;
	card->host=host,card->block_size=512;
	spinlock_lock(&host->lock);
	if(host->card){spinlock_unlock(&host->lock);free(card);return NULL;}
	host->card=card;
	spinlock_unlock(&host->lock);
	return card;
}

void mmc_free_card(mmc_card*card){
	mmc_host*host;
	if(!card)return;
	if((host=card->host)!=NULL){
		spinlock_lock(&host->lock);
		if(host->card==card)host->card=NULL;
		spinlock_unlock(&host->lock);
	}
	free(card);
}

typedef struct mmc_sync_request{
	completion done;
	mmc_request*request;
}mmc_sync_request;

static void mmc_sync_done(mmc_request*request){
	mmc_sync_request*sync=request?request->private:NULL;
	if(sync)complete(&sync->done);
}

static int mmc_rw_blocks(mmc_card*card,uint64_t start,unsigned blocks,
	void*buf,bool write){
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
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=write?(blocks>1?25:24):(blocks>1?18:17);
	cmd.arg=(uint32_t)start;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	data=(mmc_data){.buf=buf,.blocks=blocks,.blksz=card->block_size,
		.flags=write?MMC_DATA_WRITE:MMC_DATA_READ};
	stop=(mmc_command){.opcode=12,.flags=MMC_RSP_PRESENT|MMC_RSP_BUSY|MMC_RSP_CRC|MMC_RSP_OPCODE};
	sync=(mmc_sync_request){.request=&request};
	completion_init(&sync.done,"mmc-request");
	request=(mmc_request){.cmd=&cmd,.data=&data,.stop=blocks>1?&stop:NULL,
		.done=mmc_sync_done,.private=&sync};
	r=mmc_submit_request(card->host,&request);
	if(r)return r;
	wait_for_completion(&sync.done);
	if(cmd.error)return cmd.error;
	if(data.error)return data.error;
	if(stop.error)return stop.error;
	return 0;
}

int mmc_read_blocks(mmc_card*card,uint64_t start,unsigned blocks,void*buf){
	return mmc_rw_blocks(card,start,blocks,buf,false);
}

int mmc_write_blocks(mmc_card*card,uint64_t start,unsigned blocks,const void*buf){
	return mmc_rw_blocks(card,start,blocks,(void*)buf,true);
}
