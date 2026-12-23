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
#include<kernel/storage/block.h>
#include<kernel/storage/mmc.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>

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
	mmc_data caller_data;
	mmc_crypto_ctx crypto;
	blk_crypto_keyslot*keyslot;
	void*bounce;
	size_t bounce_length;
	spinlock lock;
	mmc_request*caller;
	unsigned refs;
	int result;
	bool completed;
}mmc_sync_request;

#ifdef CONFIG_FULL_SELFTEST
void mmc_test_set_alloc_failure(mmc_host*host,bool fail){
	if(host)__atomic_store_n(&host->test_alloc_failure,fail,__ATOMIC_RELEASE);
}

static bool mmc_test_take_alloc_failure(mmc_host*host){
	return host&&__atomic_exchange_n(&host->test_alloc_failure,false,
		__ATOMIC_ACQ_REL);
}
#else
static inline bool mmc_test_take_alloc_failure(mmc_host*host){
	(void)host;
	return false;
}
#endif

static void mmc_sync_destroy(mmc_sync_request*sync){
	if(!sync)return;
	if(sync->keyslot)blk_crypto_put_keyslot(sync->keyslot);
	free(sync->bounce);
	free(sync);
}

static void mmc_sync_put(mmc_sync_request*sync){
	if(sync&&__atomic_sub_fetch(&sync->refs,1,__ATOMIC_ACQ_REL)==0)
		mmc_sync_destroy(sync);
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
		if(!result&&request->data&&sync->bounce&&
			!(sync->data.flags&MMC_DATA_WRITE)&&
			sync->caller_data.buf)
			memcpy(sync->caller_data.buf,sync->bounce,sync->bounce_length);
		if(caller->cmd)*caller->cmd=sync->command;
		if(caller->data){
			mmc_data report=sync->data;
			report.buf=sync->caller_data.buf;
			report.crypto=sync->caller_data.crypto;
			*caller->data=report;
		}
		if(caller->stop)*caller->stop=sync->stop;
	}
	spinlock_unlock_irqrestore(&sync->lock,flags);
}

int mmc_wait_for_req(mmc_host*host,mmc_request*request){
	mmc_sync_request*sync;
	mmc_data*data=NULL;
	size_t length=0;
	int r,wait_error;
	uintn_t flags;
	if(unlikely(!host||!request||!request->cmd))return EINVAL;
	if(!(sync=zalloc(sizeof(*sync))))return ENOMEM;
	sync->caller=request,sync->refs=2;
	spinlock_init(&sync->lock);
	sync->request=*request,sync->request.done=mmc_sync_done,sync->request.private=sync;
	sync->request.core_release=&sync->done;
	sync->request.core_release_fn=mmc_sync_release;
	sync->command=*request->cmd,sync->request.cmd=&sync->command;
	completion_init(&sync->done,"mmc-cmd");
	if(request->data){
		data=request->data;
		sync->data=*data,sync->caller_data=*data;
		if(data->crypto){
			sync->crypto=*data->crypto;
			sync->data.crypto=&sync->crypto;
		}
		sync->request.data=&sync->data;
	}
	if(request->stop)sync->stop=*request->stop,sync->request.stop=&sync->stop;
	if((r=mmc_reserve_host(host,&sync->request))){
		mmc_sync_destroy(sync);
		return r;
	}
	if(request->data){
		if(data->buf&&data->blocks&&data->blksz&&
			data->blocks<=SIZE_MAX/data->blksz){
			length=data->blocks*data->blksz;
			if(length){
				if(mmc_test_take_alloc_failure(host)||
					!(sync->bounce=malloc(length))){
					if(request->core_finish)
						request->core_finish(host,&sync->request,false);
					mmc_release_host(host,&sync->request);
					mmc_sync_destroy(sync);
					return ENOMEM;
				}
				sync->bounce_length=length;
				if(data->flags&MMC_DATA_WRITE)
					memcpy(sync->bounce,data->buf,length);
				sync->data.buf=sync->bounce;
			}
		}
		if(sync->crypto.valid&&sync->crypto.slot&&sync->crypto.key&&
			host->ops->crypto_profile){
			blk_crypto_profile*profile=host->ops->crypto_profile(host);
			if(profile){
				r=blk_crypto_get_keyslot(
					profile,sync->crypto.key,&sync->keyslot);
				if(r){
					if(request->core_finish)
						request->core_finish(host,&sync->request,false);
					mmc_release_host(host,&sync->request);
					mmc_sync_destroy(sync);
					return r;
				}
				sync->crypto.slot=sync->keyslot;
				sync->crypto.slot_index=
					blk_crypto_keyslot_index(sync->keyslot);
			}
		}
		if(sync->crypto.valid&&!host->ops->crypto_prepare){
			if(request->core_finish)
				request->core_finish(host,&sync->request,false);
			mmc_release_host(host,&sync->request);
			mmc_sync_destroy(sync);
			return ENOTSUP;
		}
	}
	if(request->data&&sync->crypto.valid){
		if((r=host->ops->crypto_prepare(host,&sync->request))){
			if(request->core_finish)
				request->core_finish(host,&sync->request,false);
			mmc_release_host(host,&sync->request);
			mmc_sync_destroy(sync);
			return r;
		}
	}
#ifdef CONFIG_FULL_SELFTEST
	if(host->test_before_submit)
		host->test_before_submit(host,&sync->request);
#endif
	if((r=mmc_submit_request(host,&sync->request))){
		if(request->core_finish)request->core_finish(host,&sync->request,false);
		mmc_release_host(host,&sync->request);
		if(__atomic_load_n(&sync->refs,__ATOMIC_ACQUIRE)==2)mmc_sync_put(sync);
		mmc_sync_put(sync);
		return r;
	}
	wait_error=wait_for_completion_timeout(&sync->done,MMC_REQUEST_TIMEOUT_MS);
	if(wait_error==ENOTSUP)
		wait_error=wait_for_completion_cycle_timeout(
			&sync->done,MMC_REQUEST_TIMEOUT_MS);
	if(wait_error==ENOTSUP)wait_error=ETIMEDOUT;
	if(wait_error&&wait_error!=ETIMEDOUT){
		wait_error=wait_for_completion_uninterruptible_timeout(
			&sync->done,MMC_REQUEST_TIMEOUT_MS);
		if(wait_error==ENOTSUP)
			wait_error=wait_for_completion_cycle_timeout(
				&sync->done,MMC_REQUEST_TIMEOUT_MS);
		if(wait_error==ENOTSUP)wait_error=ETIMEDOUT;
	}
	if(!wait_error){
		flags=spinlock_lock_irqsave(&sync->lock);
		r=sync->completed?sync->result:0;
		spinlock_unlock_irqrestore(&sync->lock,flags);
		mmc_sync_put(sync);
		return r;
	}
	r=mmc_cancel_request(host,&sync->request,ETIMEDOUT);
	if(r==ENOTSUP)r=ETIMEDOUT;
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
	/* The deferred request owns every resource the driver can still touch. */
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
