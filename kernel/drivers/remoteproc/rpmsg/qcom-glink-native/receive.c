#define TAG "qcom-glink"
#include"protocol.h"
static int glink_receive_version_ack(qcom_glink*glink,unsigned version,uint32_t features){
	int r;
	if(version==0)return EPROTONOSUPPORT;
	glink->remote_version = version;
	glink->remote_features = features;
	dev_debug(glink->dev,
		 "GLINK %s remote version %u features %#x acknowledged",
		 glink->label, version, features);
	if(version==GLINK_VERSION_1&&features==glink->features)return 0;
	glink->features&=features;
	r = glink_send_version(glink);
	if (!r)
		dev_debug(glink->dev,
			 "GLINK %s retried version %u features %#lx",
			 glink->label, GLINK_VERSION_1, glink->features);
	return r;
}

static int glink_receive_open(qcom_glink*glink,unsigned rcid,const char*name,size_t length){
	glink_channel*channel;
	glink_channel*other;
	bool new_remote=false;
	int r;
	if(!rcid||rcid>GLINK_CID_MAX||!name||!length||length>GLINK_NAME_SIZE||!memchr(name,0,length)||strnlen(name,length)+1U!=length)return EPROTO;
	if(!(channel=glink_find_channel_name(glink,name))){
		if(!(channel=glink_get_or_add_channel(glink,name)))return errno?:ENOMEM;
		new_remote=true;
	}
	spinlock_lock(&glink->channel_lock);
	other=glink_find_channel_rcid_locked(glink,rcid);
	if(other&&other!=channel){
		spinlock_unlock(&glink->channel_lock);
		return EEXIST;
	}
	if(channel->rcid&&channel->rcid!=rcid){
		spinlock_unlock(&glink->channel_lock);
		return EBUSY;
	}
	channel->rcid=rcid;
	spinlock_unlock(&glink->channel_lock);
	complete_all(&channel->open_request);
	dev_debug(glink->dev,
		 "GLINK %s remote opened channel %s (remote CID %u)",
		 glink->label, name, rcid);
	if(!channel->rpdev&&(r=glink_register_channel_device(channel))!=0){
		if(new_remote){
			spinlock_lock(&glink->channel_lock);
			if(channel->rcid==rcid)channel->rcid=0;
			spinlock_unlock(&glink->channel_lock);
		}
		return r;
	}
	return 0;
}

static int glink_receive_close(qcom_glink*glink,unsigned rcid){
	glink_channel*channel=glink_find_channel_rcid(glink,rcid);
	int first=0,r;
	if(!channel)return ENOENT;
	channel->remote_closing=true;
	if((r=glink_unregister_channel_device(channel))!=0)first=r;
	if((r=glink_send_close_ack(glink,channel))!=0&&!first)first=r;
	spinlock_lock(&glink->channel_lock);
	if(channel->rcid==rcid)channel->rcid=0;
	spinlock_unlock(&glink->channel_lock);
	channel->remote_closing=false;
	if(!channel->lcid)glink_clear_intents(channel);
	dev_debug(glink->dev,
		 "GLINK %s remote closed channel %s (remote CID %u)",
		 glink->label, channel->name, rcid);
	return first;
}

static int glink_receive_close_ack(qcom_glink*glink,unsigned lcid){
	glink_channel*channel=glink_find_channel_lcid(glink,lcid);
	int r=0;
	if(!channel)return ENOENT;
	spinlock_lock(&glink->channel_lock);
	if(channel->lcid==lcid)channel->lcid=0;
	spinlock_unlock(&glink->channel_lock);
	channel->remote_closing=true;
	if(channel->rpdev)r=glink_unregister_channel_device(channel);
	channel->remote_closing=false;
	if(!channel->rcid)glink_clear_intents(channel);
	return r;
}

int glink_handle_intent_request(qcom_glink *glink, unsigned int rcid,
				size_t size)
{
	glink_channel*channel=glink_find_channel_rcid(glink,rcid);
	glink_intent*intent=NULL;
	int r=0;
	if(!channel||!channel->lcid)return ENOENT;
	dev_debug(glink->dev,
		 "GLINK %s channel %s received RX_INTENT_REQ size %zu",
		 glink->label, channel->name, size);
	if(size&&size<=GLINK_MAX_MESSAGE_SIZE)
		intent=glink_alloc_local_intent(channel,size,false);
	if(intent&&(r=glink_advertise_intent(glink,channel,intent))!=0){
		spinlock_lock(&channel->intent_lock);
		(void)list_obj_strip(&channel->local_intents,&intent->node);
		spinlock_unlock(&channel->intent_lock);
		glink_free_intent(intent),intent=NULL;
	}
	if(glink_send_simple(glink,GLINK_CMD_RX_INTENT_REQ_ACK,channel->lcid,intent?1U:0U,true)!=0&&!r)r=EIO;
	dev_debug(glink->dev,
		 "GLINK %s channel %s answered RX_INTENT_REQ with intent %u grant %u",
		 glink->label, channel->name, intent ? intent->id : 0U,
		 intent ? 1U : 0U);
	return r;
}

static int glink_send_rx_done(qcom_glink*glink,glink_channel*channel,glink_intent*intent){
	unsigned command=intent->reuse?GLINK_CMD_RX_DONE_W_REUSE:GLINK_CMD_RX_DONE;
	int r=glink_send_simple(glink,command,channel->lcid,intent->id,true);
	spinlock_lock(&channel->intent_lock);
	if(intent->queued_done){
		(void)list_obj_strip(&channel->done_intents,&intent->done_node);
		intent->queued_done=false;
	}
	if(intent->reuse)intent->offset=0;
	spinlock_unlock(&channel->intent_lock);
	if(!intent->reuse)glink_free_intent(intent);
	return r;
}

static void glink_process_deferred(qcom_glink*glink,glink_deferred*deferred){
	int r=0;
	switch(deferred->command){
		case GLINK_CMD_VERSION:
			r=glink_receive_version(glink,deferred->param1,deferred->param2);
			break;
		case GLINK_CMD_VERSION_ACK:
			r=glink_receive_version_ack(glink,deferred->param1,deferred->param2);
			break;
		case GLINK_CMD_OPEN:
			r=glink_receive_open(glink,deferred->param1,(const char*)deferred->data,deferred->length);
			break;
		case GLINK_CMD_CLOSE:
			r=glink_receive_close(glink,deferred->param1);
			break;
		case GLINK_CMD_CLOSE_ACK:
			r=glink_receive_close_ack(glink,deferred->param1);
			break;
		case GLINK_CMD_RX_INTENT_REQ:
			r = glink_handle_intent_request(glink, deferred->param1,
							deferred->param2);
			break;
		case GLINK_CMD_INTERNAL_RX_DONE:
			r=glink_send_rx_done(glink,deferred->channel,deferred->intent);
			break;
		default:r=EINVAL;break;
	}
	if(r&&r!=ECANCELED&&r!=ENOENT)dev_warn(glink->dev,"GLINK command %u failed: %s",deferred->command,strerror(r));
}

int glink_worker(void*argument){
	qcom_glink*glink=argument;
	for(;;){
		glink_deferred*deferred;
		int r;
		do{
			r=wait_for_completion_handoff(&glink->deferred_event);
		}while(r==EINTR);
		if(r&&r!=ENOTSUP)break;
		while((deferred=glink_dequeue(glink))){
			if(!glink->stopping)glink_process_deferred(glink,deferred);
			free(deferred);
		}
		if(glink->stopping)break;
	}
	return 0;
}

static int glink_defer_wire(qcom_glink*glink,unsigned command,unsigned param1,uint32_t param2,size_t extra){
	uint8_t data[GLINK_NAME_SIZE];
	size_t padded=glink_aligned(extra);
	int r;
	if((extra&&!padded)||extra>sizeof(data))return EOVERFLOW;
	if(glink_rx_avail(glink)<sizeof(glink_message)+padded)return EAGAIN;
	if(extra)glink_rx_peek(glink,data,sizeof(glink_message),extra);
	if((r=glink_queue(glink,command,param1,param2,data,extra,NULL,NULL))!=0)
		return r;
	glink_rx_advance(glink,sizeof(glink_message)+padded);
	return 0;
}

static void glink_quick_open(qcom_glink*glink,unsigned rcid,const char*name){
	glink_channel*channel,*other;
	if(!rcid||rcid>GLINK_CID_MAX)return;
	spinlock_lock(&glink->channel_lock);
	channel=glink_find_channel_name_locked(glink,name);
	other=glink_find_channel_rcid_locked(glink,rcid);
	if(channel&&(!other||other==channel)&&(!channel->rcid||channel->rcid==rcid))
		channel->rcid=rcid;
	else channel=NULL;
	spinlock_unlock(&glink->channel_lock);
	if(channel)complete_all(&channel->open_request);
}

static int glink_receive_open_ack(qcom_glink*glink,unsigned lcid){
	glink_channel*channel=glink_find_channel_lcid(glink,lcid);
	glink_rx_advance(glink,sizeof(glink_message));
	if(!channel)return ENOENT;
	dev_debug(glink->dev,
		 "GLINK %s channel %s received OPEN_ACK local CID %u",
		 glink->label, channel->name, lcid);
	complete_all(&channel->open_ack);
	return 0;
}

static int glink_receive_intents(qcom_glink*glink,unsigned rcid,uint32_t count,size_t available){
	glink_channel*channel;
	size_t length,aligned;
	unsigned added=0;
	uint32_t first_size = 0, first_id = 0;
	if((size_t)count>(SIZE_MAX-sizeof(glink_message))/8U)return EOVERFLOW;
	length=sizeof(glink_message)+(size_t)count*8U;
	aligned=glink_aligned(length);
	if(!aligned)return EOVERFLOW;
	if(available<aligned)return EAGAIN;
	channel=glink_find_channel_rcid(glink,rcid);
	if(channel){
		for(uint32_t index=0;index<count;index++){
			struct{
				uint32_t size;
				uint32_t id;
			}cdecl_attr_packed pair;
			glink_intent*intent;
			uint32_t size,id;
			glink_rx_peek(glink,&pair,sizeof(glink_message)+index*8U,sizeof(pair));
			size=glink_le32_to_cpu(pair.size);
			id=glink_le32_to_cpu(pair.id);
			if (!index) {
				first_size = size;
				first_id = id;
			}
			if (!size || size > GLINK_MAX_MESSAGE_SIZE)
				continue;
			intent=zalloc(sizeof(*intent));
			if(!intent)break;
			intent->id=id;
			intent->size=size;
			spinlock_lock(&channel->intent_lock);
			if(glink_find_intent(channel->remote_intents,id)){
				spinlock_unlock(&channel->intent_lock);
				free(intent);
				continue;
			}
			list_obj_insert(&channel->remote_intents,&intent->node);
			spinlock_unlock(&channel->intent_lock);
			added++;
		}
		if(added)complete_all(&channel->intent_available);
		dev_debug(glink->dev,
			 "GLINK %s channel %s remote intents: %u received, %u added, first id %u size %u",
			 glink->label, channel->name, count, added, first_id,
			 first_size);
	}
	glink_rx_advance(glink,aligned);
	return channel?0:ENOENT;
}

static int glink_receive_remote_done(qcom_glink*glink,unsigned rcid,uint32_t id,bool reuse){
	glink_channel*channel=glink_find_channel_rcid(glink,rcid);
	glink_intent*intent;
	glink_rx_advance(glink,sizeof(glink_message));
	if(!channel)return ENOENT;
	spinlock_lock(&channel->intent_lock);
	intent=glink_find_intent(channel->remote_intents,id);
	if(!intent){
		spinlock_unlock(&channel->intent_lock);
		return ENOENT;
	}
	intent->in_use=false;
	if(!reuse)(void)list_obj_strip(&channel->remote_intents,&intent->node);
	spinlock_unlock(&channel->intent_lock);
	if(!reuse)free(intent);
	else complete_all(&channel->intent_available);
	return 0;
}

static int glink_receive_intent_ack(qcom_glink*glink,unsigned rcid,bool granted){
	glink_channel*channel=glink_find_channel_rcid(glink,rcid);
	bool pending;
	glink_rx_advance(glink,sizeof(glink_message));
	if(!channel)return ENOENT;
	spinlock_lock(&channel->intent_lock);
	pending = channel->intent_request_pending;
	spinlock_unlock(&channel->intent_lock);
	if (!pending) {
		dev_warn(glink->dev,
			 "ignoring stale GLINK intent request ACK on %s",
			 channel->name);
		return 0;
	}
	dev_debug(glink->dev,
		 "GLINK %s channel %s received RX_INTENT_REQ_ACK granted %u",
		 glink->label, channel->name, granted);
	__atomic_store_n(&channel->intent_request_result,granted?1:0,__ATOMIC_RELEASE);
	complete_all(&channel->intent_request_ack);
	return 0;
}

static bool glink_receive_get(glink_channel*channel){
	bool allowed;
	spinlock_lock(&channel->receive_lock);
	allowed=!channel->endpoint_quiesced;
	if(allowed)__atomic_add_fetch(&channel->receive_users,1,__ATOMIC_ACQUIRE);
	spinlock_unlock(&channel->receive_lock);
	return allowed;
}

static void glink_receive_put(glink_channel*channel){
	if(!__atomic_sub_fetch(&channel->receive_users,1,__ATOMIC_RELEASE))
		wait_queue_wake_all(&channel->receive_drain);
}

static int glink_receive_signals(qcom_glink*glink,unsigned rcid,uint32_t signals){
	glink_channel*channel=glink_find_channel_rcid(glink,rcid);
	rpmsg_flow_callback callback;
	rpmsg_device*rpdev;
	void*private;
	bool enable;
	glink_rx_advance(glink,sizeof(glink_message));
	if(!channel)return ENOENT;
	if(!glink_receive_get(channel))return 0;
	enable=(signals&(GLINK_NATIVE_DSR|GLINK_NATIVE_CTS))!=0;
	spinlock_lock(&channel->receive_lock);
	callback=channel->endpoint.flow_callback;
	rpdev=channel->endpoint.rpdev;
	private=channel->endpoint.private;
	spinlock_unlock(&channel->receive_lock);
	if(callback)(void)callback(rpdev,private,enable);
	glink_receive_put(channel);
	return 0;
}

static int glink_queue_rx_done(qcom_glink*glink,glink_channel*channel,glink_intent*intent){
	int r;
	spinlock_lock(&channel->intent_lock);
	if(intent->queued_done){
		spinlock_unlock(&channel->intent_lock);
		return EALREADY;
	}
	if(!intent->reuse)(void)list_obj_strip(&channel->local_intents,&intent->node);
	intent->queued_done=true;
	list_obj_insert(&channel->done_intents,&intent->done_node);
	spinlock_unlock(&channel->intent_lock);
	r=glink_queue(glink,GLINK_CMD_INTERNAL_RX_DONE,0,0,NULL,0,channel,intent);
	if(r){
		spinlock_lock(&channel->intent_lock);
		if(intent->queued_done){
			(void)list_obj_strip(&channel->done_intents,&intent->done_node);
			intent->queued_done=false;
		}
		if(intent->reuse){
			intent->offset=0;
			intent->remaining=0;
		}
		spinlock_unlock(&channel->intent_lock);
		if(!intent->reuse)glink_free_intent(intent);
	}
	return r;
}

static int glink_receive_data(qcom_glink*glink,size_t available,unsigned command){
	glink_data_header header;
	glink_channel*channel;
	glink_intent*intent=NULL;
	unsigned rcid;
	uint32_t intent_id,chunk,left;
	size_t packet_length,aligned,total;
	int result=0;
	bool held=false;
	if(available<sizeof(header))return EAGAIN;
	glink_rx_peek(glink,&header,0,sizeof(header));
	rcid=glink_le16_to_cpu(header.message.param1);
	intent_id=glink_le32_to_cpu(header.message.param2);
	chunk=glink_le32_to_cpu(header.chunk_size);
	left=glink_le32_to_cpu(header.left_size);
	if(chunk>GLINK_MAX_MESSAGE_SIZE||left>GLINK_MAX_MESSAGE_SIZE||chunk>GLINK_MAX_MESSAGE_SIZE-left){
		dev_warn(glink->dev,"oversized GLINK data packet");
		return EOVERFLOW;
	}
	packet_length=sizeof(header)+(size_t)chunk;
	aligned=glink_aligned(packet_length);
	if(!aligned)return EOVERFLOW;
	if(available<aligned)return EAGAIN;
	channel=glink_find_channel_rcid(glink,rcid);
	if(!channel){
		result=ENOENT;
		goto advance;
	}
	if(!glink_receive_get(channel))goto advance;
	held=true;
	if(glink->intentless){
		spinlock_lock(&channel->intent_lock);
		intent=channel->buffer;
		if(command==GLINK_CMD_TX_DATA){
			if(intent){
				spinlock_unlock(&channel->intent_lock);
				result=EPROTO;
				goto advance;
			}
			total=(size_t)chunk+left;
			intent=zalloc(sizeof(*intent));
			if(!intent){
				spinlock_unlock(&channel->intent_lock);
				result=ENOMEM;
				goto release;
			}
			if(total)intent->data=malloc(total);
			if(total&&!intent->data){
				free(intent);
				spinlock_unlock(&channel->intent_lock);
				intent=NULL,result=ENOMEM;
				goto release;
			}
			intent->size=total;
			intent->remaining=total;
			channel->buffer=intent;
		}else if(!intent){
			spinlock_unlock(&channel->intent_lock);result=EPROTO;goto advance;
		}
		spinlock_unlock(&channel->intent_lock);
	}else{
		spinlock_lock(&channel->intent_lock);
		intent=glink_find_intent(channel->local_intents,intent_id);
		spinlock_unlock(&channel->intent_lock);
		if(!intent){
			result=ENOENT;
			goto advance;
		}
	}
	if(command==GLINK_CMD_TX_DATA){
		if(intent->offset){
			result=EPROTO;
			goto advance;
		}
		if((size_t)chunk+left>intent->size){
			result=ENOSPC;
			goto advance;
		}
		intent->remaining=(size_t)chunk+left;
	}else if(!intent->offset||intent->remaining!=(size_t)chunk+left){
		result=EPROTO;goto advance;
	}
	if(intent->offset>intent->size||chunk>intent->size-intent->offset){
		result=ENOSPC;goto advance;
	}
	if(chunk)glink_rx_peek(glink,(uint8_t*)intent->data+intent->offset,sizeof(header),chunk);
	intent->offset+=chunk;
	intent->remaining=left;
	if(!left){
		rpmsg_rx_callback callback;
		rpmsg_device*rpdev;
		void*private;
		spinlock_lock(&channel->receive_lock);
		callback=channel->endpoint.callback;
		rpdev=channel->endpoint.rpdev;
		private=channel->endpoint.private;
		spinlock_unlock(&channel->receive_lock);
		if(callback)(void)callback(rpdev,intent->data,intent->offset,private,RPMSG_ADDR_ANY);
		intent->offset=0;
		intent->remaining=0;
		if(glink->intentless){
			spinlock_lock(&channel->intent_lock);
			if(channel->buffer==intent)channel->buffer=NULL;
			spinlock_unlock(&channel->intent_lock);
			glink_free_intent(intent);
		}else result=glink_queue_rx_done(glink,channel,intent);
	}
	advance:
	if(result&&intent){
		if(glink->intentless){
			spinlock_lock(&channel->intent_lock);
			if(channel->buffer==intent)channel->buffer=NULL;
			spinlock_unlock(&channel->intent_lock);
			glink_free_intent(intent);
		}else{
			intent->offset=0;
			intent->remaining=0;
		}
	}
	glink_rx_advance(glink,aligned);
	release:
	if(held)glink_receive_put(channel);
	return result==ENOENT||result==EPROTO||result==ENOSPC?0:result;
}

void qcom_glink_native_rx(qcom_glink*glink){
	unsigned iterations=0,limit;
	if(unlikely(!glink||glink->stopping))return;
	mem_barrier();
	(void)wait_queue_wake_all(&glink->tx_wait);
	if(glink->rx_pipe->length)limit=(unsigned)MIN(glink->rx_pipe->length/sizeof(glink_message)+1U,UINT_MAX);
	else limit=65536U;
	while(iterations++<limit){
		glink_message message;
		unsigned command,param1;
		uint32_t param2;
		size_t available=glink_rx_avail(glink);
		int r=0;
		if(available<sizeof(message))break;
		glink_rx_peek(glink,&message,0,sizeof(message));
		command=glink_le16_to_cpu(message.command);
		param1=glink_le16_to_cpu(message.param1);
		param2=glink_le32_to_cpu(message.param2);
		switch(command){
			case GLINK_CMD_VERSION:
			case GLINK_CMD_VERSION_ACK:
			case GLINK_CMD_CLOSE:
			case GLINK_CMD_CLOSE_ACK:
			case GLINK_CMD_RX_INTENT_REQ:
				r=glink_defer_wire(glink,command,param1,param2,0);
				break;
			case GLINK_CMD_OPEN:{
				char name[GLINK_NAME_SIZE];
				size_t length=param2&0xffffU;
				if(!length||length>sizeof(name)||available<sizeof(message)+glink_aligned(length)){
					r=length>sizeof(name)?EPROTO:EAGAIN;
					break;
				}
				glink_rx_peek(glink,name,sizeof(message),length);
				if(!memchr(name,0,length)){
					r=EPROTO;
					break;
				}
				glink_quick_open(glink,param1,name);
				r=glink_defer_wire(glink,command,param1,param2,length);
				break;
			}
			case GLINK_CMD_OPEN_ACK:
				r=glink_receive_open_ack(glink,param1);
				break;
			case GLINK_CMD_INTENT:
				r=glink_receive_intents(glink,param1,param2,available);
				break;
			case GLINK_CMD_RX_DONE:
			case GLINK_CMD_RX_DONE_W_REUSE:
				r=glink_receive_remote_done(glink,param1,param2,command==GLINK_CMD_RX_DONE_W_REUSE);
				break;
			case GLINK_CMD_RX_INTENT_REQ_ACK:
				r=glink_receive_intent_ack(glink,param1,param2!=0);
				break;
			case GLINK_CMD_TX_DATA:
			case GLINK_CMD_TX_DATA_CONT:
				r=glink_receive_data(glink,available,command);
				break;
			case GLINK_CMD_READ_NOTIF:
				glink_rx_advance(glink,sizeof(message));
				glink_tx_kick(glink);
				break;
			case GLINK_CMD_SIGNALS:
				r=glink_receive_signals(glink,param1,param2);
				break;
			default:
				dev_warn(glink->dev,"unknown GLINK command %u",command);
				glink_rx_advance(glink,sizeof(message));
				break;
		}
		if(r==EAGAIN||r==ENOMEM)break;
		if(r&&glink_rx_avail(glink)==available){
			dev_warn(glink->dev,"dropping malformed GLINK command %u",command);
			glink_rx_advance(glink,sizeof(message));
		}
		if(r&&r!=ENOENT&&r!=EPROTO)
			dev_warn(glink->dev,"failed to receive GLINK command %u: %s",command,strerror(r));
		mem_barrier();
	}
	if(iterations>limit)dev_warn(glink->dev,"GLINK RX FIFO did not drain");
}
