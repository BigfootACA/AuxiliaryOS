/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm GLINK native transport lifecycle. */

#define TAG "qcom-glink"
#include"protocol.h"

qcom_glink*qcom_glink_native_probe(device*dev,of_node*node,unsigned long features,qcom_glink_pipe*rx,qcom_glink_pipe*tx,bool intentless){
	qcom_glink*glink;
	fdt tree;
	const char*label=NULL;
	int length=0,r;
	if(
		unlikely(
			!dev||!node||!rx||!tx||!tx->length||
			!rx->avail||!rx->peek||!rx->advance||!tx->avail||!tx->write||!tx->kick
		)
	){
		SETERR(EINVAL);
		return NULL;
	}
	glink=zalloc(sizeof(*glink));
	if(!glink)return NULL;
	glink->dev=dev;
	glink->node=node;
	glink->features=features;
	glink->rx_pipe=rx;
	glink->tx_pipe=tx;
	glink->intentless=intentless;
	glink->next_lcid=GLINK_CID_MIN;
	mutex_init(&glink->tx_lock,"glink-tx");
	glink->tx_wait=(wait_queue)wait_queue_initiator("glink-tx");
	spinlock_init(&glink->channel_lock);
	spinlock_init(&glink->deferred_lock);
	glink->deferred=(list_queue)list_queue_initiator;
	completion_init(&glink->deferred_event,"glink-worker");
	tree=of_node_get_fdt(node);
	if(tree){
		label=fdt_getprop(tree,node->node,"label",&length);
		if(!label||length<=0||!memchr(label,0,(size_t)length))label=fdt_get_name(tree,node->node,NULL);
	}
	strlcpy(glink->label,label&&label[0]?label:"qcom-glink",sizeof(glink->label));
	glink->worker=task_create_kernel_ex(glink->label,glink_worker,glink,TASK_PRIORITY_DEFAULT,false);
	if(!glink->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(glink->worker))!=0){
		task_free(glink->worker);
		glink->worker=NULL;
		goto fail;
	}
	if((r=glink_send_version(glink))!=0)goto stop;
	dev_debug(glink->dev,
		 "GLINK %s version %u features %#lx sent",
		 glink->label, GLINK_VERSION_1, glink->features);
	return glink;
stop:{
	int original=r,cleanup;
	glink->stopping=true;
	complete_all(&glink->deferred_event);
	do{
		cleanup=task_join(glink->worker,NULL);
	}while(cleanup==EINTR);
	glink->worker=NULL;
	r=cleanup?:original;
}
fail:
	free(glink);
	SETERR(r);
	return NULL;
}

int qcom_glink_native_remove(qcom_glink*glink){
	list*entry,*next;
	int first=0,r;
	if(unlikely(!glink))return EINVAL;
	spinlock_lock(&glink->deferred_lock);
	glink->stopping=true;
	spinlock_unlock(&glink->deferred_lock);
	glink->abort_tx=true;
	(void)wait_queue_wake_all(&glink->tx_wait);
	spinlock_lock(&glink->channel_lock);
	for(entry=glink->channels;entry;entry=entry->next){
		glink_channel*channel=container_of(entry,glink_channel,node);
		complete_all(&channel->open_ack);
		complete_all(&channel->open_request);
		complete_all(&channel->intent_request_ack);
		complete_all(&channel->intent_available);
	}
	spinlock_unlock(&glink->channel_lock);
	complete_all(&glink->deferred_event);
	if(glink->worker){
		do{
			r=task_join(glink->worker,NULL);
		}while(r==EINTR);
		if(r)return r;
		glink->worker=NULL;
	}
	for(entry=glink->channels;entry;entry=entry->next){
		glink_channel*channel=container_of(entry,glink_channel,node);
		if((r=glink_unregister_channel_device(channel))!=0){
			dev_warn(
				glink->dev,
				"failed to unregister GLINK channel %s: %s",
				channel->name,
				strerror(r)
			);
			if(!first)first=r;
		}
	}
	/* A registered RPMsg endpoint still owns its channel and transport. */
	if(first)return first;
	for(entry=glink->channels;entry;entry=next){
		glink_channel*channel=container_of(entry,glink_channel,node);
		next=entry->next;
		glink_clear_intents(channel);
		free(channel);
	}
	glink->channels=NULL;
	while((entry=list_queue_pop(&glink->deferred))){
		glink_deferred*deferred=container_of(entry,glink_deferred,node);
		free(deferred);
	}
	free(glink);
	return 0;
}
