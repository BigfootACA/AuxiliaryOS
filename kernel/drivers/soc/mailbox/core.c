/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mailbox"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/soc/mailbox.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>

static spinlock mailbox_lock=spinlock_initiator;
static mbox_controller*mailbox_controllers;
static mbox_chan*claim_channel(mbox_client*client,mbox_chan*chan);

static mbox_chan*find_controller_channel(
	device*provider,const uint32_t*args,unsigned count
){
	mbox_controller*controller;
	mbox_chan*chan=NULL;
	if(!provider)return NULL;
	spinlock_lock(&mailbox_lock);
	for(controller=mailbox_controllers;controller;controller=controller->next){
		if(!controller->registered||controller->dev!=provider)continue;
		break;
	}
	spinlock_unlock(&mailbox_lock);
	if(!controller)return NULL;
	if(controller->of_xlate)
		chan=controller->of_xlate(controller,args,count);
	else if(count==1&&args[0]<controller->num_chans)
		chan=&controller->chans[args[0]];
	return chan;
}

static mbox_chan*request_dt_channel(
	device*consumer,mbox_client*client,unsigned index,const char*name,
	bool*parsed
){
	of_phandle_args args;
	device*provider;
	mbox_chan*chan;
	int r;
	if(parsed)*parsed=false;
	if(!consumer||!client)return NULL;
	if(name)r=of_parse_phandle_with_args_by_name(&consumer->of,"mboxes","#mbox-cells","mbox-names",name,&args);
	else r=of_parse_phandle_with_args(&consumer->of,"mboxes","#mbox-cells",(int)index,&args);
	if(r)return NULL;
	if(parsed)*parsed=true;
	provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(!provider||provider->status!=DEVICE_STARTED)return NULL;
	chan=find_controller_channel(provider,args.args,(unsigned)args.args_count);
	return claim_channel(client,chan);
}

int mbox_controller_register(mbox_controller*controller){
	mbox_controller*it;
	unsigned i;
	if(unlikely(!controller||!controller->name||!controller->name[0]||!controller->chans||!controller->num_chans))RET(EINVAL);
	if(unlikely(!controller->ops||!controller->ops->send_data))RET(EINVAL);
	spinlock_lock(&mailbox_lock);
	for(it=mailbox_controllers;it;it=it->next)if(it==controller||strcmp(it->name,controller->name)==0){
		spinlock_unlock(&mailbox_lock);RET(EEXIST);
	}
	spinlock_init(&controller->lock);
	for(i=0;i<controller->num_chans;i++){
		mbox_chan*chan=&controller->chans[i];
		chan->controller=controller;
		chan->index=i;
		chan->allocated=false;
		chan->pending=false;
		chan->pending_cookie=0;
		chan->next_cookie=1;
		chan->last_status=0;
		spinlock_init(&chan->lock);
	}
	controller->next=mailbox_controllers;
	mailbox_controllers=controller;
	controller->registered=true;
	spinlock_unlock(&mailbox_lock);
	return 0;
}

int mbox_controller_unregister(mbox_controller*controller){
	mbox_controller**at;
	unsigned i;
	if(unlikely(!controller))RET(EINVAL);
	spinlock_lock(&mailbox_lock);
	for(at=&mailbox_controllers;*at&&*at!=controller;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&mailbox_lock);
		RET(ENOENT);
	}
	for(i=0;i<controller->num_chans;i++){
		mbox_chan*chan=&controller->chans[i];
		uintn_t flags=spinlock_lock_irqsave(&chan->lock);
		bool allocated=chan->allocated;
		spinlock_unlock_irqrestore(&chan->lock,flags);
		if(allocated){
			spinlock_unlock(&mailbox_lock);RET(EBUSY);
		}
	}
	*at=controller->next;
	controller->next=NULL;
	controller->registered=false;
	spinlock_unlock(&mailbox_lock);
	return 0;
}

mbox_controller*mbox_controller_find(const char*name){
	mbox_controller*controller;
	if(unlikely(!name||!name[0]))return NULL;
	spinlock_lock(&mailbox_lock);
	for(controller=mailbox_controllers;controller&&strcmp(controller->name,name)!=0;controller=controller->next);
	spinlock_unlock(&mailbox_lock);
	return controller;
}

/* Controllers report received data and sent messages from their interrupts, which take chan->lock. */
static mbox_chan*claim_channel(mbox_client*client,mbox_chan*chan){
	uintn_t flags;
	int r;
	if(unlikely(!client||!chan||!chan->controller||!chan->controller->registered))return NULL;
	spinlock_lock(&mailbox_lock);
	flags=spinlock_lock_irqsave(&chan->lock);
	if(chan->allocated){
		spinlock_unlock_irqrestore(&chan->lock,flags);
		spinlock_unlock(&mailbox_lock);
		return NULL;
	}
	chan->allocated=true;
	chan->client=client;
	chan->next_cookie=1;
	chan->pending=false;
	client->chan=chan;
	if(!client->dev)client->dev=chan->dev?:chan->controller->dev;
	spinlock_unlock_irqrestore(&chan->lock,flags);
	spinlock_unlock(&mailbox_lock);
	if(chan->controller->ops->startup){
		r=chan->controller->ops->startup(chan);
		if(r){
			spinlock_lock(&mailbox_lock);
			flags=spinlock_lock_irqsave(&chan->lock);
			chan->allocated=false;
			chan->client=NULL;
			if(client->chan==chan)client->chan=NULL;
			spinlock_unlock_irqrestore(&chan->lock,flags);
			spinlock_unlock(&mailbox_lock);
			return NULL;
		}
	}
	return chan;
}

mbox_chan*mbox_request_channel(mbox_client*client,unsigned index){
	mbox_controller*controller;
	if(unlikely(!client))return NULL;
	spinlock_lock(&mailbox_lock);
	for(controller=mailbox_controllers;controller;controller=controller->next)
		if(controller->registered&&index<controller->num_chans)break;
	if(!controller){
		spinlock_unlock(&mailbox_lock);
		return NULL;
	}
	/* claim_channel performs the locked ownership transition. */
	spinlock_unlock(&mailbox_lock);
	return claim_channel(client,&controller->chans[index]);
}

mbox_chan*mbox_request_channel_by_index(
	device*consumer,mbox_client*client,unsigned index
){
	mbox_chan*chan;
	if(unlikely(!client))return NULL;
	if(!client->dev)client->dev=consumer;
	if(consumer){
		bool parsed;
		chan=request_dt_channel(consumer,client,index,NULL,&parsed);
		if(parsed)return chan;
	}
	return mbox_request_channel(client,index);
}

mbox_chan*mbox_request_channel_by_name(
	device*consumer,mbox_client*client,const char*name
){
	mbox_controller*controller;
	unsigned i;
	if(unlikely(!client||!name||!name[0]))return NULL;
	if(!client->dev)client->dev=consumer;
	if(consumer){
		bool parsed;
		mbox_chan*chan=request_dt_channel(consumer,client,0,name,&parsed);
		if(parsed)return chan;
	}
	spinlock_lock(&mailbox_lock);
	for(controller=mailbox_controllers;controller;controller=controller->next){
		if(!controller->registered)continue;
		for(i=0;i<controller->num_chans;i++)
			if(controller->chans[i].name&&strcmp(controller->chans[i].name,name)==0)break;
		if(i<controller->num_chans)break;
	}
	if(!controller){
		spinlock_unlock(&mailbox_lock);
		return NULL;
	}
	spinlock_unlock(&mailbox_lock);
	return claim_channel(client,&controller->chans[i]);
}

mbox_chan*mbox_request_channel_by_spec(mbox_client*client,const mbox_spec*spec){
	mbox_controller*controller;
	mbox_chan*chan;
	if(unlikely(!client||!spec))return NULL;
	controller=spec->controller;
	if(unlikely(!controller||!controller->registered||spec->args_count>MBOX_MAX_ARGS))return NULL;
	if(controller->of_xlate)chan=controller->of_xlate(controller,spec->args,spec->args_count);
	else if(spec->args_count==1&&spec->args[0]<controller->num_chans)
		chan=&controller->chans[spec->args[0]];
	else chan=NULL;
	return claim_channel(client,chan);
}

void mbox_free_channel(mbox_chan*chan){
	mbox_client*client;
	uintn_t flags;
	if(!chan||!chan->controller)return;
	spinlock_lock(&mailbox_lock);
	flags=spinlock_lock_irqsave(&chan->lock);
	if(!chan->allocated||chan->pending){
		spinlock_unlock_irqrestore(&chan->lock,flags);
		spinlock_unlock(&mailbox_lock);
		return;
	}
	client=chan->client;
	chan->client=NULL;
	chan->allocated=false;
	if(client&&client->chan==chan)client->chan=NULL;
	spinlock_unlock_irqrestore(&chan->lock,flags);
	spinlock_unlock(&mailbox_lock);
	if(chan->controller->ops->shutdown)chan->controller->ops->shutdown(chan);
}

static int mailbox_error(int status){
	return status>0?-status:status;
}

int mbox_send_message(mbox_chan*chan,const void*message,size_t length){
	mbox_controller*controller;
	uint64_t cookie;
	uintn_t flags;
	int r;
	if(unlikely(!chan||(!message&&length)))return -EINVAL;
	controller=chan->controller;
	if(unlikely(!controller||!controller->registered||!controller->ops->send_data))return -EINVAL;
	flags=spinlock_lock_irqsave(&chan->lock);
	if(!chan->allocated||!chan->client){
		spinlock_unlock_irqrestore(&chan->lock,flags);return -ENODEV;
	}
	if(chan->pending){
		spinlock_unlock_irqrestore(&chan->lock,flags);return -EBUSY;
	}
	cookie=chan->next_cookie++;
	if(!cookie)cookie=chan->next_cookie++;
	chan->pending_cookie=cookie;
	chan->pending_message=(void*)message;
	chan->pending_length=length;
	chan->last_status=0;
	chan->pending=true;
	spinlock_unlock_irqrestore(&chan->lock,flags);
	r=controller->ops->send_data(chan,message,length,cookie);
	if(r){
		int status=mailbox_error(r);
		mbox_chan_txdone_cookie(chan,cookie,status);
		return status;
	}
	return cookie>INT_MAX?INT_MAX:(int)cookie;
}

static int mailbox_complete(mbox_chan*chan,uint64_t cookie,int status){
	mbox_client*client;
	void*message;
	uintn_t flags;
	if(unlikely(!chan))return -EINVAL;
	flags=spinlock_lock_irqsave(&chan->lock);
	if(!chan->pending||(cookie&&chan->pending_cookie!=cookie)){
		spinlock_unlock_irqrestore(&chan->lock,flags);return -ENOENT;
	}
	client=chan->client;
	message=chan->pending_message;
	chan->pending=false;
	chan->pending_message=NULL;
	chan->pending_length=0;
	chan->last_status=status;
	spinlock_unlock_irqrestore(&chan->lock,flags);
	if(client&&client->tx_done)client->tx_done(client,message,status);
	return 0;
}

int mbox_chan_txdone(mbox_chan*chan,int status){
	return mailbox_complete(chan,0,status);
}

int mbox_chan_txdone_cookie(mbox_chan*chan,uint64_t cookie,int status){
	if(!cookie)return -EINVAL;
	return mailbox_complete(chan,cookie,status);
}

int mbox_send_message_wait(
	mbox_chan*chan,const void*message,size_t length,unsigned timeout_ms
){
	uint64_t deadline;
	unsigned spins=0;
	int r,status;
	if(!timeout_ms)timeout_ms=chan&&chan->client&&chan->client->tx_tout_ms?
		chan->client->tx_tout_ms:1000;
	if((r=mbox_send_message(chan,message,length))<0)return r;
	deadline=timer_is_initialized()?timer_read_milliseconds()+timeout_ms:0;
	if(!deadline)spins=timeout_ms>UINT_MAX/1000U?UINT_MAX:
		timeout_ms?timeout_ms*1000U:1000000U;
	for(;;){
		bool pending;
		uintn_t flags=spinlock_lock_irqsave(&chan->lock);
		pending=chan->pending;
		status=chan->last_status;
		spinlock_unlock_irqrestore(&chan->lock,flags);
		if(!pending)return status;
		if(chan->controller->ops->last_tx_done&&chan->controller->ops->last_tx_done(chan)){
			mbox_chan_txdone(chan,0);
			continue;
		}
		if(deadline&&timer_read_milliseconds()>=deadline){
			mbox_chan_txdone(chan,-ETIMEDOUT);
			return -ETIMEDOUT;
		}
		if(!deadline&&!spins--){
			mbox_chan_txdone(chan,-ETIMEDOUT);
			return -ETIMEDOUT;
		}
		if(sched_is_enabled())task_msleep(1);
		else cpu_relax();
	}
}

int mbox_chan_received_data(mbox_chan*chan,const void*message,size_t length){
	mbox_client*client;
	uintn_t flags;
	if(unlikely(!chan||(!message&&length)))return -EINVAL;
	flags=spinlock_lock_irqsave(&chan->lock);
	client=chan->client;
	spinlock_unlock_irqrestore(&chan->lock,flags);
	if(!client||!client->rx_callback)return -ENODEV;
	client->rx_callback(client,message,length);
	return 0;
}

int mbox_chan_peek_data(
	mbox_chan*chan,void*message,size_t length,size_t*received
){
	if(unlikely(!chan||!chan->controller||!chan->controller->ops||!chan->controller->ops->peek_data))return -ENOTSUP;
	return chan->controller->ops->peek_data(chan,message,length,received);
}
