/* SPDX-License-Identifier: GPL-2.0-only */
/* QMP mailbox shim, as downstream msm_qmp.c. */
#include"qcom-aoss-soc.h"
#include<kernel/task/workqueue.h>

typedef struct qmp_mailbox_channel{
	struct qmp_mailbox*mailbox;
	mbox_chan*chan;
	work_struct work;
	spinlock lock;
	uint64_t cookie;
	bool busy;
	bool assigned;
	char message[QMP_MSG_LEN+1U];
}qmp_mailbox_channel;

struct qmp_mailbox{
	qmp*target;
	mbox_controller controller;
	qmp_mailbox_channel*channels;
	workqueue*workqueue;
	int(*send)(qmp*,const char*);
	spinlock lock;
};

static void qmp_mailbox_work(work_struct*work){
	qmp_mailbox_channel*channel=container_of_work(work,qmp_mailbox_channel,work);
	struct qmp_mailbox*mailbox=channel->mailbox;
	char message[QMP_MSG_LEN+1U];
	uint64_t cookie;
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&channel->lock);
	memcpy(message,channel->message,sizeof(message));
	cookie=channel->cookie;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	r=mailbox->send(mailbox->target,message);
	flags=spinlock_lock_irqsave(&channel->lock);
	channel->busy=false;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	(void)mbox_chan_txdone_cookie(channel->chan,cookie,r>0?-r:r);
}

static int qmp_mailbox_send(mbox_chan*chan,const void*message,size_t length,uint64_t cookie){
	qmp_mailbox_channel*channel=chan->con_priv;
	uintn_t flags;
	bool queued;
	if(!message||!length)return EINVAL;
	if(length>QMP_MSG_LEN||(length==QMP_MSG_LEN&&!memchr(message,0,length)))return EMSGSIZE;
	flags=spinlock_lock_irqsave(&channel->lock);
	if(channel->busy){
		spinlock_unlock_irqrestore(&channel->lock,flags);
		return EBUSY;
	}
	channel->busy=true;
	channel->cookie=cookie;
	memcpy(channel->message,message,length);
	channel->message[length]=0;
	queued=queue_work(channel->mailbox->workqueue,&channel->work);
	if(!queued)channel->busy=false;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return queued?0:ESHUTDOWN;
}

static void qmp_mailbox_shutdown(mbox_chan*chan){
	qmp_mailbox_channel*channel=chan->con_priv;
	struct qmp_mailbox*mailbox=channel->mailbox;
	uintn_t flags;
	cancel_work_sync(&channel->work);
	flags=spinlock_lock_irqsave(&channel->lock);
	channel->busy=false;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	flags=spinlock_lock_irqsave(&mailbox->lock);
	channel->assigned=false;
	spinlock_unlock_irqrestore(&mailbox->lock,flags);
}

static mbox_chan*qmp_mailbox_xlate(mbox_controller*controller,const uint32_t*args,unsigned count){
	struct qmp_mailbox*mailbox=controller->con_priv;
	mbox_chan*chan=NULL;
	uintn_t flags;
	if(!args||count!=1)return NULL;
	flags=spinlock_lock_irqsave(&mailbox->lock);
	for(unsigned i=0;i<controller->num_chans;i++)if(!mailbox->channels[i].assigned){
		mailbox->channels[i].assigned=true;
		chan=&controller->chans[i];
		break;
	}
	spinlock_unlock_irqrestore(&mailbox->lock,flags);
	return chan;
}

static const mbox_chan_ops qmp_mailbox_ops={
	.send_data=qmp_mailbox_send,.shutdown=qmp_mailbox_shutdown,
};

int qmp_mailbox_register(qmp*handle,qmp*target,unsigned channels,int(*send)(qmp*,const char*)){
	struct qmp_mailbox*mailbox;
	mbox_chan*chans;
	int r=ENOMEM;
	if(!handle||!handle->dev||!target||!channels||!send||handle->mailbox)return EINVAL;
	if((size_t)channels>SIZE_MAX/sizeof(*chans)||
		(size_t)channels>SIZE_MAX/sizeof(*mailbox->channels))return EOVERFLOW;
	if(!(mailbox=zalloc(sizeof(*mailbox))))return ENOMEM;
	chans=zalloc(channels*sizeof(*chans));
	mailbox->channels=zalloc(channels*sizeof(*mailbox->channels));
	if(!chans||!mailbox->channels)goto fail;
	mailbox->target=target;
	mailbox->send=send;
	spinlock_init(&mailbox->lock);
	if(!(mailbox->workqueue=alloc_ordered_workqueue(handle->dev->id,0)))goto fail;
	for(unsigned i=0;i<channels;i++){
		qmp_mailbox_channel*channel=&mailbox->channels[i];
		channel->mailbox=mailbox;
		channel->chan=&chans[i];
		INIT_WORK(&channel->work,qmp_mailbox_work);
		spinlock_init(&channel->lock);
		chans[i].con_priv=channel;
	}
	mailbox->controller=(mbox_controller){
		.name=handle->dev->id,.dev=handle->dev,.chans=chans,.num_chans=channels,
		.ops=&qmp_mailbox_ops,.of_xlate=qmp_mailbox_xlate,.con_priv=mailbox,
	};
	if((r=mbox_controller_register(&mailbox->controller)))goto fail;
	handle->forward=target;
	handle->mailbox=mailbox;
	return 0;
fail:
	if(mailbox->workqueue)destroy_workqueue(mailbox->workqueue);
	free(mailbox->channels);
	free(chans);
	free(mailbox);
	return r;
}

int qmp_mailbox_remove(qmp*handle){
	struct qmp_mailbox*mailbox=handle?handle->mailbox:NULL;
	int r;
	if(!mailbox)return EINVAL;
	if((r=mbox_controller_unregister(&mailbox->controller)))return r;
	destroy_workqueue(mailbox->workqueue);
	qmp_put(mailbox->target);
	free(mailbox->controller.chans);
	free(mailbox->channels);
	free(mailbox);
	handle->mailbox=NULL;
	handle->forward=NULL;
	return 0;
}

static int qmp_mailbox_forward(qmp*target,const char*message){
	return qmp_send(target,"%s",message);
}

int qmp_mailbox_probe(qmp*handle){
	fdt tree=of_node_get_fdt(&handle->dev->of);
	qmp*target;
	unsigned channels=0;
	int node,depth=0,count,r;
	for(node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		of_node consumer={.fdt=handle->dev->of.fdt,.node=node};
		of_phandle_args args;
		if(!of_is_enabled(&consumer))continue;
		count=of_count_phandle_with_args(&consumer,"mboxes","#mbox-cells");
		for(int i=0;i<count;i++){
			if(of_parse_phandle_with_args(&consumer,"mboxes","#mbox-cells",i,&args))return EINVAL;
			if(args.node.node==handle->dev->of.node){
				if(channels==UINT_MAX)return EOVERFLOW;
				channels++;
			}
		}
	}
	if(!(target=qmp_get(handle->dev)))return errno?:EPROBE_DEFER;
	r=qmp_mailbox_register(handle,target,channels?:1U,qmp_mailbox_forward);
	if(r)qmp_put(target);
	return r;
}
