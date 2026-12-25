#define TAG "qcom-glink"
#include"protocol.h"
#include<kernel/core/of.h>

size_t glink_aligned(size_t value){
	return value>SIZE_MAX-7U?0:round_up(value,8U);
}

size_t glink_rx_avail(qcom_glink*glink){
	return glink->rx_pipe->avail(glink->rx_pipe);
}

void glink_rx_peek(qcom_glink*glink,void*data,unsigned offset,size_t count){
	glink->rx_pipe->peek(glink->rx_pipe,data,offset,count);
}

void glink_rx_advance(qcom_glink*glink,size_t count){
	glink->rx_pipe->advance(glink->rx_pipe,count);
}

static size_t glink_tx_avail(qcom_glink*glink){
	return glink->tx_pipe->avail(glink->tx_pipe);
}

static void glink_tx_write(qcom_glink*glink,const void*header,size_t header_length,const void*data,size_t data_length){
	glink->tx_pipe->write(glink->tx_pipe,header,header_length,data,data_length);
}

void glink_tx_kick(qcom_glink*glink){
	glink->tx_pipe->kick(glink->tx_pipe);
}

static int glink_send_read_notify(qcom_glink*glink){
	if(!glink->tx_pipe->write_notify)return ENOSPC;
	if(glink->tx_pipe->write_notify(glink->tx_pipe))return ENOSPC;
	glink_tx_kick(glink);
	return 0;
}

int glink_tx(qcom_glink*glink,const void*header,size_t header_length,const void*data,size_t data_length,bool wait){
	uint64_t deadline=0;
	size_t total,aligned;
	int r;
	if(unlikely(!glink||(!header&&header_length)||(!data&&data_length)))return EINVAL;
	if(header_length>SIZE_MAX-data_length)return EOVERFLOW;
	total=header_length+data_length;
	aligned=glink_aligned(total);
	if(!aligned||aligned>=glink->tx_pipe->length)return EMSGSIZE;
	if((r=mutex_lock(&glink->tx_lock))!=0)return r;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+GLINK_TX_WAIT_MS;
	while(glink_tx_avail(glink)<aligned){
		if(glink->abort_tx){
			r=ECANCELED;
			goto out;
		}
		if(!wait){
			r=EAGAIN;
			goto out;
		}
		if(!glink->sent_read_notify){
			if((r=glink_send_read_notify(glink))!=0)goto out;
			glink->sent_read_notify=true;
		}
		mutex_unlock(&glink->tx_lock);
		if(deadline&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		r=wait_queue_wait_timeout(&glink->tx_wait,10U);
		if(r&&r!=ENOTSUP)return r;
		if((r=mutex_lock(&glink->tx_lock))!=0)return r;
	}
	glink->sent_read_notify=false;
	glink_tx_write(glink,header,header_length,data,data_length);
	glink_tx_kick(glink);
	r=0;
	out:
	mutex_unlock(&glink->tx_lock);
	return r;
}

glink_channel*glink_find_channel_name_locked(qcom_glink*glink,const char*name){
	list*entry;
	for(entry=glink->channels;entry;entry=entry->next){
		glink_channel*channel=container_of(entry,glink_channel,node);
		if(strcmp(channel->name,name)==0)return channel;
	}
	return NULL;
}

glink_channel*glink_find_channel_lcid_locked(qcom_glink*glink,unsigned lcid){
	list*entry;
	for(entry=glink->channels;entry;entry=entry->next){
		glink_channel*channel=container_of(entry,glink_channel,node);
		if(channel->lcid==lcid)return channel;
	}
	return NULL;
}

glink_channel*glink_find_channel_rcid_locked(qcom_glink*glink,unsigned rcid){
	list*entry;
	for(entry=glink->channels;entry;entry=entry->next){
		glink_channel*channel=container_of(entry,glink_channel,node);
		if(channel->rcid==rcid)return channel;
	}
	return NULL;
}

glink_channel*glink_find_channel_name(qcom_glink*glink,const char*name){
	glink_channel*channel;
	spinlock_lock(&glink->channel_lock);
	channel=glink_find_channel_name_locked(glink,name);
	spinlock_unlock(&glink->channel_lock);
	return channel;
}

glink_channel*glink_find_channel_lcid(qcom_glink*glink,unsigned lcid){
	glink_channel*channel;
	spinlock_lock(&glink->channel_lock);
	channel=glink_find_channel_lcid_locked(glink,lcid);
	spinlock_unlock(&glink->channel_lock);
	return channel;
}

glink_channel*glink_find_channel_rcid(qcom_glink*glink,unsigned rcid){
	glink_channel*channel;
	spinlock_lock(&glink->channel_lock);
	channel=glink_find_channel_rcid_locked(glink,rcid);
	spinlock_unlock(&glink->channel_lock);
	return channel;
}

static glink_channel*glink_alloc_channel(qcom_glink*glink,const char*name){
	glink_channel*channel;
	if(unlikely(!glink||!name||!name[0]||strnlen(name,GLINK_NAME_SIZE)>=GLINK_NAME_SIZE)){
		SETERR(EINVAL);
		return NULL;
	}
	channel=zalloc(sizeof(*channel));
	if(!channel)return NULL;
	channel->glink=glink;
	channel->next_local_intent=1;
	strlcpy(channel->name,name,sizeof(channel->name));
	spinlock_init(&channel->receive_lock);
	channel->receive_drain=(wait_queue)wait_queue_initiator("glink-rx-drain");
	spinlock_init(&channel->intent_lock);
	mutex_init(&channel->intent_request_lock,"glink-intent-request");
	completion_init(&channel->open_ack,"glink-open-ack");
	completion_init(&channel->open_request,"glink-open-request");
	completion_init(&channel->intent_request_ack,"glink-intent-request-ack");
	completion_init(&channel->intent_available,"glink-intent-available");
	return channel;
}

glink_channel*glink_get_or_add_channel(qcom_glink*glink,const char*name){
	glink_channel*channel,*allocated;
	if((channel=glink_find_channel_name(glink,name)))return channel;
	if(!(allocated=glink_alloc_channel(glink,name)))return NULL;
	spinlock_lock(&glink->channel_lock);
	channel=glink_find_channel_name_locked(glink,name);
	if(!channel){
		list_obj_insert(&glink->channels,&allocated->node);
		channel=allocated;
		allocated=NULL;
	}
	spinlock_unlock(&glink->channel_lock);
	free(allocated);
	return channel;
}

static unsigned glink_alloc_lcid(qcom_glink*glink,glink_channel*channel){
	unsigned attempts,id;
	spinlock_lock(&glink->channel_lock);
	for(attempts=0;attempts<GLINK_CID_MAX;attempts++){
		id=glink->next_lcid++;
		if(id<GLINK_CID_MIN||id>GLINK_CID_MAX){
			id=GLINK_CID_MIN;
			glink->next_lcid=GLINK_CID_MIN+1U;
		}
		if(!glink_find_channel_lcid_locked(glink,id)){
			channel->lcid=id;
			spinlock_unlock(&glink->channel_lock);
			return id;
		}
	}
	spinlock_unlock(&glink->channel_lock);
	return 0;
}

glink_intent*glink_find_intent(list*intents,uint32_t id){
	list*entry;
	for(entry=intents;entry;entry=entry->next){
		glink_intent*intent=container_of(entry,glink_intent,node);
		if(intent->id==id)return intent;
	}
	return NULL;
}

static uint32_t glink_alloc_intent_id_locked(glink_channel*channel){
	uint32_t first,id;
	if(channel->next_local_intent==0)channel->next_local_intent=1;
	first=channel->next_local_intent;
	do{
		id=channel->next_local_intent++;
		if(!id)continue;
		if(!glink_find_intent(channel->local_intents,id))return id;
	}while(channel->next_local_intent!=first);
	return 0;
}

glink_intent*glink_alloc_local_intent(glink_channel*channel,size_t size,bool reuse){
	glink_intent*intent;
	uint32_t id;
	if(unlikely(!channel||!size||size>GLINK_MAX_MESSAGE_SIZE)){
		SETERR(EINVAL);
		return NULL;
	}
	intent=zalloc(sizeof(*intent));
	if(!intent)return NULL;
	intent->data=zalloc(size);
	if(!intent->data){
		free(intent);
		return NULL;
	}
	spinlock_lock(&channel->intent_lock);
	id=glink_alloc_intent_id_locked(channel);
	if(id)list_obj_insert(&channel->local_intents,&intent->node);
	spinlock_unlock(&channel->intent_lock);
	if(!id){
		free(intent->data);
		free(intent);
		SETERR(ENOSPC);
		return NULL;
	}
	intent->id=id;
	intent->size=size;
	intent->reuse=reuse;
	return intent;
}

int glink_advertise_intent(qcom_glink*glink,glink_channel*channel,glink_intent*intent){
	struct{
		uint16_t command;
		uint16_t lcid;
		uint32_t count;
		uint32_t size;
		uint32_t id;
	}cdecl_attr_packed message={
		.command=glink_cpu_to_le16(GLINK_CMD_INTENT),
		.lcid=glink_cpu_to_le16(channel->lcid),
		.count=glink_cpu_to_le32(1),
		.size=glink_cpu_to_le32((uint32_t)intent->size),
		.id=glink_cpu_to_le32(intent->id),
	};
	return glink_tx(glink,&message,sizeof(message),NULL,0,true);
}

int glink_send_simple(qcom_glink*glink,unsigned command,unsigned param1,uint32_t param2,bool wait){
	glink_message message={
		.command=glink_cpu_to_le16(command),
		.param1=glink_cpu_to_le16(param1),
		.param2=glink_cpu_to_le32(param2),
	};
	return glink_tx(glink,&message,sizeof(message),NULL,0,wait);
}

int glink_send_version(qcom_glink*glink){
	return glink_send_simple(glink,GLINK_CMD_VERSION,GLINK_VERSION_1,(uint32_t)glink->features,true);
}

int glink_send_version_ack(qcom_glink*glink){
	return glink_send_simple(glink,GLINK_CMD_VERSION_ACK,GLINK_VERSION_1,(uint32_t)glink->features,true);
}

int glink_send_open_ack(qcom_glink*glink,glink_channel*channel){
	dev_debug(glink->dev,
		 "GLINK %s channel %s sending OPEN_ACK remote CID %u",
		 glink->label, channel->name, channel->rcid);
	return glink_send_simple(glink,GLINK_CMD_OPEN_ACK,channel->rcid,0,true);
}

int glink_send_close(qcom_glink*glink,glink_channel*channel){
	return glink_send_simple(glink,GLINK_CMD_CLOSE,channel->lcid,0,true);
}

int glink_send_close_ack(qcom_glink*glink,glink_channel*channel){
	return glink_send_simple(glink,GLINK_CMD_CLOSE_ACK,channel->rcid,0,true);
}

int glink_send_open(qcom_glink*glink,glink_channel*channel){
	uint8_t request[sizeof(glink_message)+GLINK_NAME_SIZE+8U];
	glink_message*message=(glink_message*)request;
	size_t name_length=strlen(channel->name)+1U;
	size_t length=glink_aligned(sizeof(*message)+name_length);
	unsigned lcid;
	int r;
	if(channel->lcid)return EALREADY;
	if(!(lcid=glink_alloc_lcid(glink,channel)))return ENOSPC;
	memzero(request,sizeof(request));
	message->command=glink_cpu_to_le16(GLINK_CMD_OPEN);
	message->param1=glink_cpu_to_le16(lcid);
	message->param2=glink_cpu_to_le32((uint32_t)name_length);
	memcpy(request+sizeof(*message),channel->name,name_length);
	dev_debug(glink->dev,
		 "GLINK %s channel %s sending OPEN local CID %u",
		 glink->label, channel->name, lcid);
	if((r=glink_tx(glink,request,length,NULL,0,true))!=0){
		spinlock_lock(&glink->channel_lock);
		if(channel->lcid==lcid)channel->lcid=0;
		spinlock_unlock(&glink->channel_lock);
	}
	return r;
}

int glink_queue(
	qcom_glink*glink,unsigned command,unsigned param1,uint32_t param2,
	const void*data,size_t length,glink_channel*channel,glink_intent*intent
){
	glink_deferred*deferred;
	if(length>SIZE_MAX-sizeof(*deferred))return EOVERFLOW;
	deferred=zalloc(sizeof(*deferred)+length);
	if(!deferred)return ENOMEM;
	deferred->command=command;
	deferred->param1=param1;
	deferred->param2=param2;
	deferred->channel=channel;
	deferred->intent=intent;
	deferred->length=length;
	if(length)memcpy(deferred->data,data,length);
	spinlock_lock(&glink->deferred_lock);
	if(glink->stopping){
		spinlock_unlock(&glink->deferred_lock);
		free(deferred);
		return ECANCELED;
	}
	list_queue_push(&glink->deferred,&deferred->node);
	spinlock_unlock(&glink->deferred_lock);
	complete(&glink->deferred_event);
	return 0;
}

glink_deferred*glink_dequeue(qcom_glink*glink){
	list*entry;
	spinlock_lock(&glink->deferred_lock);
	entry=list_queue_pop(&glink->deferred);
	spinlock_unlock(&glink->deferred_lock);
	return entry?container_of(entry,glink_deferred,node):NULL;
}

static const rpmsg_device_ops glink_device_ops={
	.create_ept=glink_create_endpoint,
	.announce_create=glink_announce_create,
	.announce_destroy=glink_announce_destroy,
};

static bool glink_channel_property_matches(fdt tree, int node,
					   const char *property,
					   const char *name)
{
	const char *value;
	const char *end;
	int length;

	value = fdt_getprop(tree, node, property, &length);
	if (!value || length <= 0)
		return false;
	end = value + length;
	while (value < end) {
		size_t remaining = (size_t)(end - value);
		size_t current = strnlen(value, remaining);

		if (current == remaining)
			return false;
		if (strcmp(value, name) == 0)
			return true;
		value += current + 1U;
	}
	return false;
}

void glink_match_channel_node(glink_channel*channel){
	qcom_glink*glink=channel->glink;
	fdt tree=glink->node?of_node_get_fdt(glink->node):NULL;
	int child;
	if(!tree)return;
	fdt_for_each_subnode(child,tree,glink->node->node){
		if(!fdt_is_enabled(tree,child))continue;
		if (!glink_channel_property_matches(
			    tree, child, "qcom,glink-channels", channel->name) &&
		    !glink_channel_property_matches(
			    tree, child, "qcom,smd-channels", channel->name))
			continue;
		channel->channel_node=(of_node){
			.fdt=glink->node->fdt,
			.node=child,
		};
		channel->channel_node_valid=true;
		return;
	}
	int parent=of_parent_offset(tree,glink->node->node);
	if(parent<0)return;
	fdt_for_each_subnode(child,tree,parent){
		if(!fdt_is_enabled(tree,child)||
			!glink_channel_property_matches(tree,child,"qcom,glink-edge",glink->label))continue;
		if(!glink_channel_property_matches(tree,child,"rpm-channel-name",channel->name)&&
			!glink_channel_property_matches(tree,child,"qcom,glink-channels",channel->name))continue;
		channel->channel_node=(of_node){.fdt=glink->node->fdt,.node=child};
		channel->channel_node_valid=true;
		return;
	}
}

int glink_register_channel_device(glink_channel*channel){
	rpmsg_device*rpdev;
	int r;
	if(channel->rpdev)return 0;
	rpdev=zalloc(sizeof(*rpdev));
	if(!rpdev)return ENOMEM;
	strlcpy(rpdev->id.name,channel->name,sizeof(rpdev->id.name));
	rpdev->parent=channel->glink->dev;
	rpdev->src=RPMSG_ADDR_ANY;
	rpdev->dst=RPMSG_ADDR_ANY;
	rpdev->ops=&glink_device_ops;
	rpdev->transport_private=channel;
	rpdev->announce=true;
	rpdev->little_endian=true;
	if(!channel->channel_node_valid)glink_match_channel_node(channel);
	if(channel->channel_node_valid)rpdev->of=&channel->channel_node;
	channel->rpdev=rpdev;
	if((r=rpmsg_device_register(rpdev))!=0){
		channel->rpdev=NULL;
		free(rpdev);
		return r;
	}
	return 0;
}

int glink_unregister_channel_device(glink_channel*channel){
	rpmsg_device*rpdev=channel->rpdev;
	int r;
	if(!rpdev)return 0;
	if(rpdev->registered&&(r=rpmsg_device_unregister(rpdev))!=0)return r;
	channel->rpdev=NULL;
	free(rpdev);
	return 0;
}

void glink_free_intent(glink_intent*intent){
	if(!intent)return;
	free(intent->data);
	free(intent);
}

/* A queued RX_DONE names its intent by address: it goes before the intent does. */
static void glink_drop_rx_done(glink_channel*channel){
	qcom_glink*glink=channel->glink;
	list*entry,*next;
	spinlock_lock(&glink->deferred_lock);
	for(entry=glink->deferred.head;entry;entry=next){
		glink_deferred*deferred=container_of(entry,glink_deferred,node);
		next=entry->next;
		if(deferred->command!=GLINK_CMD_INTERNAL_RX_DONE||deferred->channel!=channel)continue;
		list_queue_remove(&glink->deferred,entry);
		free(deferred);
	}
	spinlock_unlock(&glink->deferred_lock);
}

/* Only the worker, which holds no RX_DONE while it closes a channel, or teardown once the worker is gone. */
void glink_clear_intents(glink_channel*channel){
	list*entry,*next;
	glink_drop_rx_done(channel);
	spinlock_lock(&channel->intent_lock);
	for(entry=channel->done_intents;entry;entry=next){
		glink_intent*intent=container_of(entry,glink_intent,done_node);
		next=entry->next;
		intent->queued_done=false;
		if(!intent->reuse)glink_free_intent(intent);
	}
	channel->done_intents=NULL;
	for(entry=channel->local_intents;entry;entry=next){
		glink_intent*intent=container_of(entry,glink_intent,node);
		next=entry->next;
		glink_free_intent(intent);
	}
	channel->local_intents=NULL;
	for(entry=channel->remote_intents;entry;entry=next){
		glink_intent*intent=container_of(entry,glink_intent,node);
		next=entry->next;
		glink_free_intent(intent);
	}
	channel->remote_intents=NULL;
	if(channel->buffer){
		glink_free_intent(channel->buffer);
		channel->buffer=NULL;
	}
	spinlock_unlock(&channel->intent_lock);
}

int glink_receive_version(qcom_glink*glink,unsigned version,uint32_t features){
	int r;
	if(version==0)return EPROTONOSUPPORT;
	glink->remote_version = version;
	glink->remote_features = features;
	if (version == GLINK_VERSION_1)
		glink->features &= features;
	dev_debug(glink->dev,
		 "GLINK %s remote version %u features %#x received",
		 glink->label, version, features);
	r = glink_send_version_ack(glink);
	if (!r)
	dev_debug(glink->dev,
			 "GLINK %s version acknowledged with features %#lx",
			 glink->label, glink->features);
	return r;
}
