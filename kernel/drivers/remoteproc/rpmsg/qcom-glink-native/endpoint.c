#define TAG "qcom-glink"
#include"protocol.h"

static int glink_wait(completion*event,uint64_t timeout){
	int r;
	do{
		r=wait_for_completion_timeout(event,timeout);
	}while(r==EINTR);
	return r;
}

static glink_intent*glink_take_remote_intent(glink_channel*channel,size_t length){
	glink_intent*selected=NULL;
	list*entry;
	spinlock_lock(&channel->intent_lock);
	for(entry=channel->remote_intents;entry;entry=entry->next){
		glink_intent*intent=container_of(entry,glink_intent,node);
		if(intent->in_use||intent->size<length)continue;
		if(!selected||intent->size<selected->size)selected=intent;
		if(intent->size==length)break;
	}
	if(selected)selected->in_use=true;
	spinlock_unlock(&channel->intent_lock);
	return selected;
}

static void glink_release_remote_intent(glink_channel*channel,glink_intent*intent){
	if(!intent)return;
	spinlock_lock(&channel->intent_lock);
	intent->in_use=false;
	spinlock_unlock(&channel->intent_lock);
	complete_all(&channel->intent_available);
}

int glink_request_remote_intent(glink_channel *channel, size_t length)
{
	qcom_glink*glink=channel->glink;
	glink_intent*available;
	int result,r;
	if (length > GLINK_MAX_MESSAGE_SIZE)
		return EMSGSIZE;
	if((r=mutex_lock(&channel->intent_request_lock))!=0)return r;
	dev_debug(glink->dev,
		 "GLINK %s channel %s requesting remote intent size %zu",
		 glink->label, channel->name, length);
	completion_reinit(&channel->intent_request_ack);
	completion_reinit(&channel->intent_available);
	__atomic_store_n(&channel->intent_request_result,-1,__ATOMIC_RELEASE);
	spinlock_lock(&channel->intent_lock);
	channel->intent_request_pending = true;
	spinlock_unlock(&channel->intent_lock);
	if((r=glink_send_simple(glink,GLINK_CMD_RX_INTENT_REQ,channel->lcid,(uint32_t)length,true))!=0)goto out;
	if((r=glink_wait(&channel->intent_request_ack,GLINK_TX_WAIT_MS))!=0)goto out;
	if(glink->abort_tx){
		r=ECANCELED;
		goto out;
	}
	result=__atomic_load_n(&channel->intent_request_result,__ATOMIC_ACQUIRE);
	if(result<=0){
		r=result==0?EAGAIN:EPROTO;
		goto out;
	}
	available=glink_take_remote_intent(channel,length);
	if(!available){
		if((r=glink_wait(&channel->intent_available,GLINK_TX_WAIT_MS))!=0)goto out;
	}else glink_release_remote_intent(channel,available);
	r=glink->abort_tx?ECANCELED:0;
	out:
	spinlock_lock(&channel->intent_lock);
	channel->intent_request_pending = false;
	spinlock_unlock(&channel->intent_lock);
	mutex_unlock(&channel->intent_request_lock);
	return r;
}

int glink_send_data(glink_channel *channel, const void *data, size_t length,
		    bool wait)
{
	qcom_glink*glink=channel->glink;
	glink_intent*intent=NULL;
	size_t offset=0;
	uint32_t intent_id=0;
	int r;
	if(!data&&length)return EINVAL;
	if(length>GLINK_MAX_MESSAGE_SIZE)return EMSGSIZE;
	if(!channel->endpoint_active||!channel->lcid)return ENOTCONN;
	if(!glink->intentless){
		while(!(intent=glink_take_remote_intent(channel,length))){
			if(!wait)return EAGAIN;
			if((r=glink_request_remote_intent(channel,length))!=0)return r;
		}
		intent_id=intent->id;
	}
	do{
		glink_data_header header;
		size_t remaining=length-offset;
		size_t chunk=wait?MIN(remaining,GLINK_MAX_CHUNK_SIZE):remaining;
		header.message.command=glink_cpu_to_le16(offset?GLINK_CMD_TX_DATA_CONT:GLINK_CMD_TX_DATA);
		header.message.param1=glink_cpu_to_le16(channel->lcid);
		header.message.param2=glink_cpu_to_le32(intent_id);
		header.chunk_size=glink_cpu_to_le32((uint32_t)chunk);
		header.left_size=glink_cpu_to_le32((uint32_t)(remaining-chunk));
		if((r=glink_tx(glink,&header,sizeof(header),chunk?(const uint8_t*)data+offset:NULL,chunk,wait))!=0){
			glink_release_remote_intent(channel,intent);
			return r;
		}
		offset+=chunk;
	}while(offset<length);
	return 0;
}

static void glink_quiesce_endpoint(rpmsg_endpoint*endpoint){
	glink_channel*channel=container_of(endpoint,glink_channel,endpoint);
	spinlock_lock(&channel->receive_lock);
	channel->endpoint_quiesced=true;
	spinlock_unlock(&channel->receive_lock);
	while(__atomic_load_n(&channel->receive_users,__ATOMIC_ACQUIRE))
		(void)wait_event(&channel->receive_drain,
			!__atomic_load_n(&channel->receive_users,__ATOMIC_ACQUIRE));
}

static void glink_destroy_endpoint(rpmsg_endpoint*endpoint){
	glink_channel*channel;
	qcom_glink*glink;
	bool close;
	if(!endpoint||!(channel=container_of(endpoint,glink_channel,endpoint)))return;
	glink=channel->glink;
	glink_quiesce_endpoint(endpoint);
	spinlock_lock(&channel->receive_lock);
	endpoint->callback=NULL;
	endpoint->flow_callback=NULL;
	endpoint->private=NULL;
	endpoint->rpdev=NULL;
	close=channel->endpoint_active&&!channel->remote_closing&&channel->lcid&&!glink->stopping;
	channel->endpoint_active=false;
	spinlock_unlock(&channel->receive_lock);
	if(close)(void)glink_send_close(glink,channel);
}

static int glink_endpoint_send(rpmsg_endpoint*endpoint,const void*data,size_t length){
	return glink_send_data(container_of(endpoint,glink_channel,endpoint),data,length,true);
}

static int glink_endpoint_sendto(rpmsg_endpoint*endpoint,const void*data,size_t length,uint32_t destination){
	(void)destination;
	return glink_endpoint_send(endpoint,data,length);
}

static int glink_endpoint_trysend(rpmsg_endpoint*endpoint,const void*data,size_t length){
	return glink_send_data(container_of(endpoint,glink_channel,endpoint),data,length,false);
}

static int glink_endpoint_trysendto(rpmsg_endpoint*endpoint,const void*data,size_t length,uint32_t destination){
	(void)destination;
	return glink_endpoint_trysend(endpoint,data,length);
}

static int glink_endpoint_flow_control(rpmsg_endpoint*endpoint,bool pause,uint32_t destination){
	glink_channel*channel=container_of(endpoint,glink_channel,endpoint);
	uint32_t signals=pause?(GLINK_NATIVE_DSR|GLINK_NATIVE_CTS):0;
	(void)destination;
	if(!channel->endpoint_active||!channel->lcid)return ENOTCONN;
	return glink_send_simple(channel->glink,GLINK_CMD_SIGNALS,channel->lcid,signals,true);
}

static int glink_endpoint_get_mtu(rpmsg_endpoint*endpoint,size_t*mtu){
	glink_channel*channel=container_of(endpoint,glink_channel,endpoint);
	if(!mtu)return EINVAL;
	if(!channel->endpoint_active)return ENOTCONN;
	*mtu=GLINK_MAX_MESSAGE_SIZE;
	return 0;
}

static const rpmsg_endpoint_ops glink_endpoint_ops={
	.quiesce=glink_quiesce_endpoint,
	.destroy_ept=glink_destroy_endpoint,
	.send=glink_endpoint_send,
	.sendto=glink_endpoint_sendto,
	.trysend=glink_endpoint_trysend,
	.trysendto=glink_endpoint_trysendto,
	.set_flow_control=glink_endpoint_flow_control,
	.get_mtu=glink_endpoint_get_mtu,
};

rpmsg_endpoint*glink_create_endpoint(rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,const rpmsg_channel_info*info){
	glink_channel*channel=rpdev?rpdev->transport_private:NULL;
	qcom_glink*glink;
	bool remote_open;
	int r;
	if(unlikely(!rpdev||!callback||!info||!channel||strncmp(info->name,channel->name,RPMSG_NAME_SIZE)!=0)){
		SETERR(EINVAL);
		return NULL;
	}
	glink=channel->glink;
	spinlock_lock(&channel->receive_lock);
	if(channel->endpoint_active){
		spinlock_unlock(&channel->receive_lock);
		SETERR(EBUSY);
		return NULL;
	}
	spinlock_unlock(&channel->receive_lock);
	remote_open=channel->rcid!=0;
	if(remote_open&&(r=glink_send_open_ack(glink,channel))!=0)goto fail;
	if(!channel->lcid){
		completion_reinit(&channel->open_ack);
		if(!remote_open)completion_reinit(&channel->open_request);
		if((r=glink_send_open(glink,channel))!=0)goto fail;
	}
	if((r=glink_wait(&channel->open_ack,GLINK_OPEN_TIMEOUT_MS))!=0)goto close;
	if(glink->stopping||glink->abort_tx){
		r=ECANCELED;
		goto close;
	}
	if(!remote_open){
		if((r=glink_wait(&channel->open_request,GLINK_OPEN_TIMEOUT_MS))!=0)goto close;
		if(glink->stopping||glink->abort_tx){
			r=ECANCELED;
			goto close;
		}
		if((r=glink_send_open_ack(glink,channel))!=0)goto close;
	}
	spinlock_lock(&channel->receive_lock);
	channel->endpoint=(rpmsg_endpoint){
		.rpdev=rpdev,
		.callback=callback,
		.private=private,
		.address=RPMSG_ADDR_ANY,
		.ops=&glink_endpoint_ops,
	};
	channel->endpoint_active=true;
	channel->endpoint_quiesced=false;
	spinlock_unlock(&channel->receive_lock);
	return &channel->endpoint;
	close:
	if(channel->lcid)(void)glink_send_close(glink,channel);
	fail:
	SETERR(r);
	return NULL;
}

static int glink_add_and_advertise_intent(glink_channel*channel,size_t size){
	glink_intent*intent=glink_alloc_local_intent(channel,size,true);
	int r;
	if(!intent)return errno?:ENOMEM;
	if((r=glink_advertise_intent(channel->glink,channel,intent))==0)return 0;
	spinlock_lock(&channel->intent_lock);
	(void)list_obj_strip(&channel->local_intents,&intent->node);
	spinlock_unlock(&channel->intent_lock);
	glink_free_intent(intent);
	return r;
}

int glink_announce_create(rpmsg_device*rpdev){
	glink_channel*channel=rpdev?rpdev->transport_private:NULL;
	qcom_glink*glink;
	const fdt32_t*values=NULL;
	fdt tree;
	unsigned groups=1;
	int property_length=0,r;
	if(!channel)return EINVAL;
	glink=channel->glink;
	if(glink->intentless||!channel->endpoint_active)return 0;
	tree=rpdev->of?of_node_get_fdt(rpdev->of):NULL;
	if(tree)values=fdt_getprop(tree,rpdev->of->node,"qcom,intents",&property_length);
	if(values){
		if(property_length<=0||(property_length%(2*(int)sizeof(*values)))!=0)
			return EINVAL;
		groups=(unsigned)property_length/(2U*sizeof(*values));
	}
	for(unsigned group=0;group<groups;group++){
		uint32_t size=values?fdt32_to_cpu(values[group*2U]):
			GLINK_DEFAULT_INTENT_SIZE;
		uint32_t count=values?fdt32_to_cpu(values[group*2U+1U]):
			GLINK_DEFAULT_INTENT_COUNT;
		if(!size||size>GLINK_MAX_MESSAGE_SIZE||count>UINT16_MAX)return EINVAL;
		for(uint32_t index=0;index<count;index++)
			if((r=glink_add_and_advertise_intent(channel,size))!=0)return r;
	}
	return 0;
}

int glink_announce_destroy(rpmsg_device*rpdev){
	return rpdev?0:EINVAL;
}
