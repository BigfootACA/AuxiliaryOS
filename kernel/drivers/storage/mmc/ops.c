/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synchronous MMC command helpers shared by card types. */
#define TAG "mmc-ops"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/storage/mmc.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>

#ifdef CONFIG_FULL_SELFTEST
static unsigned mmc_request_timeout_ms=MMC_REQUEST_TIMEOUT_MS;
#else
#define mmc_request_timeout_ms MMC_REQUEST_TIMEOUT_MS
#endif

#define MMC_OP_COND_TIMEOUT_MS 1000U
#define MMC_OP_COND_INTERVAL_US 1000U
#define MMC_OP_COND_SPINS 1000000U
#define MMC_SWITCH_ACCESS_WRITE_BYTE 3U

static const uint8_t mmc_tuning_pattern_4bit[]={
	0xff,0x0f,0xff,0x00,0xff,0xcc,0xc3,0xcc,
	0xc3,0x3c,0xcc,0xff,0xfe,0xff,0xfe,0xef,
	0xff,0xdf,0xff,0xdd,0xff,0xfb,0xff,0xfb,
	0xbf,0xff,0x7f,0xff,0x77,0xf7,0xbd,0xef,
	0xff,0xf0,0xff,0xf0,0x0f,0xfc,0xcc,0x3c,
	0xcc,0x33,0xcc,0xcf,0xff,0xef,0xff,0xee,
	0xff,0xfd,0xff,0xfd,0xdf,0xff,0xbf,0xff,
	0xbb,0xff,0xf7,0xff,0xf7,0x7f,0x7b,0xde,
};

static const uint8_t mmc_tuning_pattern_8bit[]={
	0xff,0xff,0x00,0xff,0xff,0xff,0x00,0x00,
	0xff,0xff,0xcc,0xcc,0xcc,0x33,0xcc,0xcc,
	0xcc,0x33,0x33,0xcc,0xcc,0xcc,0xff,0xff,
	0xff,0xee,0xff,0xff,0xff,0xee,0xee,0xff,
	0xff,0xff,0xdd,0xff,0xff,0xff,0xdd,0xdd,
	0xff,0xff,0xff,0xbb,0xff,0xff,0xff,0xbb,
	0xbb,0xff,0xff,0xff,0x77,0xff,0xff,0xff,
	0x77,0x77,0xff,0x77,0xbb,0xdd,0xee,0xff,
	0xff,0xff,0xff,0x00,0xff,0xff,0xff,0x00,
	0x00,0xff,0xff,0xcc,0xcc,0xcc,0x33,0xcc,
	0xcc,0xcc,0x33,0x33,0xcc,0xcc,0xcc,0xff,
	0xff,0xff,0xee,0xff,0xff,0xff,0xee,0xee,
	0xff,0xff,0xff,0xdd,0xff,0xff,0xff,0xdd,
	0xdd,0xff,0xff,0xff,0xbb,0xff,0xff,0xff,
	0xbb,0xbb,0xff,0xff,0xff,0x77,0xff,0xff,
	0xff,0x77,0x77,0xff,0x77,0xbb,0xdd,0xee,
};

typedef struct mmc_sync_request{
	completion done;
	mmc_request request;
	mmc_command command,stop;
	mmc_data data;
	spinlock lock;
	mmc_request*caller;
	unsigned refs;
	int result;
	bool completed;
}mmc_sync_request;

typedef struct mmc_async_sync_request{
	completion done;
	mmc_request request;
	mmc_command cmd,stop;
	mmc_data data;
	void*buffer;
	size_t bytes;
	volatile uint32_t refs;
}mmc_async_sync_request;

static void mmc_sync_put(mmc_sync_request*sync){
	if(sync&&__atomic_sub_fetch(&sync->refs,1,__ATOMIC_ACQ_REL)==0)free(sync);
}

static void mmc_sync_release(mmc_request*request){
	mmc_sync_put(container_of(request,mmc_sync_request,request));
}

static void mmc_sync_done(mmc_request*request){
	mmc_sync_request*sync=container_of(request,mmc_sync_request,request);
	mmc_request*caller;
	int result=0;
	uintn_t flags;
	if(request->cmd&&request->cmd->error)result=request->cmd->error;
	else if(request->data&&request->data->error)result=request->data->error;
	else if(request->stop&&request->stop->error)result=request->stop->error;
	if(request->core_finish)
		request->core_finish(request->core_host,request,!result);
	flags=spinlock_lock_irqsave(&sync->lock);
	sync->result=result;
	sync->completed=true;
	caller=sync->caller;
	sync->caller=NULL;
	if(caller){
		if(caller->cmd)*caller->cmd=sync->command;
		if(caller->data)*caller->data=sync->data;
		if(caller->stop)*caller->stop=sync->stop;
	}
	spinlock_unlock_irqrestore(&sync->lock,flags);
}

static void mmc_async_sync_put(mmc_async_sync_request*sync){
	if(__atomic_sub_fetch(&sync->refs,1,__ATOMIC_ACQ_REL))return;
	free(sync->buffer);
	free(sync);
}

static void mmc_async_sync_done(mmc_request*request){
	mmc_async_sync_request*sync=request?request->private:NULL;
	if(!sync)return;
	mmc_async_sync_put(sync);
}

/* No-cancel hosts must not keep pointers into this caller's stack. */
static int mmc_wait_for_req_no_cancel(mmc_host*host,mmc_request*request){
	mmc_async_sync_request*sync;
	int r,wait_result;
	if(!(sync=zalloc(sizeof(*sync))))return ENOMEM;
	completion_init(&sync->done,"mmc-async-cmd");
	sync->cmd=*request->cmd;
	if(request->stop)sync->stop=*request->stop;
	if(request->data){
		if(request->data->crypto){
			free(sync);
			return ENOTSUP;
		}
		if(request->data->blksz&&
			request->data->blocks>SIZE_MAX/request->data->blksz){
			free(sync);
			return EOVERFLOW;
		}
		sync->bytes=request->data->blocks*request->data->blksz;
		sync->data=*request->data;
		if(sync->bytes){
			if(!request->data->buf||!(sync->buffer=malloc(sync->bytes))){
				free(sync->buffer),free(sync);
				return request->data->buf?ENOMEM:EINVAL;
			}
			if(!(sync->data.flags&MMC_DATA_READ))
				memcpy(sync->buffer,request->data->buf,sync->bytes);
		}
		sync->data.buf=sync->buffer;
	}
	sync->request=*request;
	sync->request.cmd=&sync->cmd;
	sync->request.stop=request->stop?&sync->stop:NULL;
	sync->request.data=request->data?&sync->data:NULL;
	sync->request.done=mmc_async_sync_done;
	sync->request.private=sync;
	sync->request.core_release=&sync->done;
	__atomic_store_n(&sync->refs,2,__ATOMIC_RELEASE);
	if((r=mmc_submit_request(host,&sync->request))){
		mmc_async_sync_put(sync);
		mmc_async_sync_put(sync);
		return r;
	}
	wait_result=wait_for_completion_handoff_timeout(
		&sync->done,mmc_request_timeout_ms
	);
	if(wait_result==ETIMEDOUT){
		r=ETIMEDOUT;
		request->cmd->error=r;
		if(request->data)request->data->error=r;
		if(request->stop)request->stop->error=r;
		log_warn("MMC host %s cannot cancel timed out request",
			host->name?:"?");
	}else{
		/* The host owns an accepted request, so a signal cannot fail it. */
		if(wait_result)while(wait_for_completion_uninterruptible(&sync->done)!=0)task_yield();
		*request->cmd=sync->cmd;
		if(request->data){
			request->data->error=sync->data.error;
			if(sync->bytes&&(sync->data.flags&MMC_DATA_READ))
				memcpy(request->data->buf,sync->buffer,sync->bytes);
		}
		if(request->stop)*request->stop=sync->stop;
		r=request->cmd->error;
		if(!r&&request->data)r=request->data->error;
		if(!r&&request->stop)r=request->stop->error;
	}
	mmc_async_sync_put(sync);
	return r;
}

int mmc_wait_for_req(mmc_host*host,mmc_request*request){
	mmc_sync_request*sync;
	int r,wait_error;
	uintn_t flags;
	if(unlikely(!host||!request||!request->cmd))return EINVAL;
	if(!host->ops||!host->ops->cancel_request)
		return mmc_wait_for_req_no_cancel(host,request);
	if(!(sync=zalloc(sizeof(*sync))))return ENOMEM;
	sync->caller=request,sync->refs=2;
	spinlock_init(&sync->lock);
	sync->request=*request,sync->request.done=mmc_sync_done,sync->request.private=sync;
	sync->request.core_release=&sync->done;
	sync->request.core_release_fn=mmc_sync_release;
	sync->command=*request->cmd,sync->request.cmd=&sync->command;
	if(request->data)sync->data=*request->data,sync->request.data=&sync->data;
	if(request->stop)sync->stop=*request->stop,sync->request.stop=&sync->stop;
	completion_init(&sync->done,"mmc-cmd");
	if((r=mmc_submit_request(host,&sync->request))){
		if(request->core_finish)request->core_finish(host,&sync->request,false);
		if(__atomic_load_n(&sync->refs,__ATOMIC_ACQUIRE)==2)mmc_sync_put(sync);
		mmc_sync_put(sync);
		return r;
	}
	wait_error=wait_for_completion_timeout(&sync->done,MMC_REQUEST_TIMEOUT_MS);
	if(wait_error==ENOTSUP){
		while(wait_for_completion_uninterruptible(&sync->done)){}
		wait_error=0;
	}
	if(!wait_error){
		flags=spinlock_lock_irqsave(&sync->lock);
		r=sync->completed?sync->result:0;
		spinlock_unlock_irqrestore(&sync->lock,flags);
		mmc_sync_put(sync);
		return r;
	}
	r=mmc_cancel_request(host,&sync->request,
		wait_error==ETIMEDOUT?ETIMEDOUT:EINTR);
	if(!r){
		flags=spinlock_lock_irqsave(&sync->lock);
		while(!sync->completed){
			spinlock_unlock_irqrestore(&sync->lock,flags);
			(void)wait_for_completion_uninterruptible(&sync->done);
			flags=spinlock_lock_irqsave(&sync->lock);
		}
		r=sync->result;
		spinlock_unlock_irqrestore(&sync->lock,flags);
		mmc_sync_put(sync);
		return r;
	}
	flags=spinlock_lock_irqsave(&sync->lock);
	sync->caller=NULL;
	spinlock_unlock_irqrestore(&sync->lock,flags);
	mmc_sync_put(sync);
	return r;
}

int mmc_send_cmd(mmc_host*host,mmc_command*cmd,mmc_data*data){
	mmc_request request={.cmd=cmd,.data=data};
	return mmc_wait_for_req(host,&request);
}

int mmc_go_idle(mmc_host*host){
	mmc_command cmd={.opcode=0,.arg=0,.flags=0};
	int r;
	if(unlikely(!host))return EINVAL;
	/* CMD0 is a broadcast: no card is addressed yet. */
	r=mmc_send_cmd(host,&cmd,NULL);
	usleep(1000);
	return r;
}

int mmc_send_op_cond(mmc_host*host,uint32_t ocr,uint32_t*rocr){
	mmc_command cmd={.opcode=1,.arg=ocr,.flags=MMC_RSP_PRESENT};
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+MMC_OP_COND_TIMEOUT_MS:0;
	unsigned spins=MMC_OP_COND_SPINS;
	bool responded=false;
	int r;
	if(unlikely(!host))return EINVAL;
	for(;;){
		cmd.resp[0]=0,cmd.error=0;
		/* No initial CMD1 reply means no medium; EIO/ENXIO remain host errors. */
		if((r=mmc_send_cmd(host,&cmd,NULL)))
			return r==ETIMEDOUT&&!responded?ENOMEDIUM:r;
		responded=true;
		if(cmd.resp[0]&MMC_OCR_CARD_BUSY)break;
		/* eMMC spec 6.4.3 wants CMD1 resent while the card is idle. */
		if((deadline&&timer_read_milliseconds()>=deadline)||
		   (!deadline&&!spins--))return ETIMEDOUT;
		usleep(MMC_OP_COND_INTERVAL_US);
	}
	if(rocr)*rocr=cmd.resp[0];
	return 0;
}

int mmc_all_send_cid(mmc_host*host,uint32_t*cid){
	mmc_command cmd={
		.opcode=2,.arg=0,
		.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_136,
	};
	int r;
	if(unlikely(!host))return EINVAL;
	if((r=mmc_send_cmd(host,&cmd,NULL)))return r;
	if(cid)memcpy(cid,cmd.resp,sizeof(cmd.resp));
	return 0;
}

int mmc_set_relative_addr(mmc_card*card){
	mmc_command cmd;
	if(unlikely(!card||!card->host))return EINVAL;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=3,cmd.arg=card->rca<<16;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	return mmc_send_cmd(card->host,&cmd,NULL);
}

int mmc_send_csd(mmc_card*card,uint32_t*csd){
	mmc_command cmd;
	int r;
	if(unlikely(!card||!card->host||!csd))return EINVAL;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=9,cmd.arg=card->rca<<16;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_136;
	if((r=mmc_send_cmd(card->host,&cmd,NULL)))return r;
	memcpy(csd,cmd.resp,sizeof(cmd.resp));
	return 0;
}

int mmc_select_card(mmc_card*card){
	mmc_command cmd;
	if(unlikely(!card||!card->host))return EINVAL;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=7,cmd.arg=card->rca<<16;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	return mmc_send_cmd(card->host,&cmd,NULL);
}

int mmc_deselect_cards(mmc_host*host){
	mmc_command cmd={.opcode=7,.arg=0,.flags=MMC_RSP_PRESENT};
	if(unlikely(!host))return EINVAL;
	return mmc_send_cmd(host,&cmd,NULL);
}

int mmc_send_status(mmc_card*card,uint32_t*status){
	mmc_command cmd;
	int r;
	if(unlikely(!card||!card->host))return EINVAL;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=13,cmd.arg=card->rca<<16;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	if((r=mmc_send_cmd(card->host,&cmd,NULL)))return r;
	if(status)*status=cmd.resp[0];
	return 0;
}

/* CMD8 carries a 512-byte EXT_CSD block on eMMC instead of an R7 reply. */
int mmc_send_ext_csd(mmc_card*card,uint8_t*ext_csd){
	mmc_command cmd;
	mmc_data data;
	if(unlikely(!card||!card->host||!ext_csd))return EINVAL;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=8,cmd.arg=0;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	data=(mmc_data){
		.buf=ext_csd,
		.blocks=1,
		.blksz=MMC_EXT_CSD_SIZE,
		.flags=MMC_DATA_READ,
	};
	return mmc_send_cmd(card->host,&cmd,&data);
}

int mmc_send_tuning(mmc_host*host,uint32_t opcode){
	const uint8_t*pattern;
	uint8_t*buffer;
	mmc_command cmd;
	mmc_data data;
	size_t size;
	int r;
	if(unlikely(!host))return EINVAL;
	if(host->ios_bus_width==8)
		pattern=mmc_tuning_pattern_8bit,size=sizeof(mmc_tuning_pattern_8bit);
	else if(host->ios_bus_width==4)
		pattern=mmc_tuning_pattern_4bit,size=sizeof(mmc_tuning_pattern_4bit);
	else return EINVAL;
	if(!(buffer=malloc(size)))return ENOMEM;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=opcode,cmd.arg=0;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	data=(mmc_data){
		.buf=buffer,
		.blocks=1,
		.blksz=size,
		.flags=MMC_DATA_READ,
	};
	r=mmc_send_cmd(host,&cmd,&data);
	if(!r&&memcmp(buffer,pattern,size))r=EIO;
	free(buffer);
	return r;
}

int mmc_app_send_scr(mmc_card*card,uint8_t*scr){
	mmc_command cmd;
	mmc_data data;
	int r;
	if(unlikely(!card||!card->host||!scr))return EINVAL;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=55,cmd.arg=card->rca<<16;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	if((r=mmc_send_cmd(card->host,&cmd,NULL)))return r;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=51,cmd.arg=0;
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	data=(mmc_data){
		.buf=scr,
		.blocks=1,
		.blksz=8,
		.flags=MMC_DATA_READ,
	};
	return mmc_send_cmd(card->host,&cmd,&data);
}

int mmc_sd_switch(mmc_card*card,bool set,unsigned group,uint8_t value,uint8_t*status){
	mmc_command cmd;
	mmc_data data;
	if(unlikely(!card||!card->host||!status||group>5))return EINVAL;
	value&=0xfU;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=6;
	cmd.arg=(set?BIT(31):0)|0x00ffffffU;
	cmd.arg&=~(0xfU<<(group*4));
	cmd.arg|=(uint32_t)value<<(group*4);
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	data=(mmc_data){
		.buf=status,
		.blocks=1,
		.blksz=64,
		.flags=MMC_DATA_READ,
	};
	return mmc_send_cmd(card->host,&cmd,&data);
}

int mmc_poll_for_busy(mmc_card*card,uint32_t timeout_ms){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+timeout_ms:0;
	unsigned spins=MMC_OP_COND_SPINS;
	uint32_t status;
	int r;
	if(unlikely(!card||!timeout_ms))return EINVAL;
	for(;;){
		if((r=mmc_send_status(card,&status)))return r;
		if(status&MMC_STATUS_SWITCH_ERROR)return EBADMSG;
		if(status&MMC_STATUS_READY_FOR_DATA)return 0;
		if((deadline&&timer_read_milliseconds()>=deadline)||
		   (!deadline&&!spins--))return ETIMEDOUT;
		usleep(MMC_OP_COND_INTERVAL_US);
	}
}

int mmc_switch(mmc_card*card,uint8_t index,uint8_t value,uint32_t timeout_ms,bool r1b){
	mmc_command cmd;
	int r;
	if(unlikely(!card||!card->host))return EINVAL;
	memzero(&cmd,sizeof(cmd));
	cmd.opcode=6;
	cmd.arg=(MMC_SWITCH_ACCESS_WRITE_BYTE<<24)|
		((uint32_t)index<<16)|((uint32_t)value<<8);
	cmd.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE;
	if(r1b)cmd.flags|=MMC_RSP_BUSY;
	if((r=mmc_send_cmd(card->host,&cmd,NULL)))return r;
	if(cmd.resp[0]&MMC_STATUS_SWITCH_ERROR)return EBADMSG;
	if(!r1b)return 0;
	return mmc_poll_for_busy(card,timeout_ms);
}
