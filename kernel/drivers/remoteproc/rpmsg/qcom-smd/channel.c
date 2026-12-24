/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMD channel state, packet framing and flow control. */

#define TAG "qcom-smd"
#include"qcom-smd.h"

#define SMD_OPEN_TIMEOUT_MS 1000U

static uint32_t smd_packet_length(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void smd_packet_set_length(void*pointer,size_t length){
	uint8_t*p=pointer;
	p[0]=(uint8_t)length;
	p[1]=(uint8_t)(length>>8);
	p[2]=(uint8_t)(length>>16);
	p[3]=(uint8_t)(length>>24);
}

static qcom_smd_channel_state smd_get_state(qcom_smd_channel*channel,bool remote){
	qcom_smd_channel_state state;
	if(unlikely(!channel))return QCOM_SMD_CHANNEL_CLOSED;
	if(remote)return __atomic_load_n(&channel->remote_state,__ATOMIC_ACQUIRE);
	spinlock_lock(&channel->state_lock);
	state=channel->state;
	spinlock_unlock(&channel->state_lock);
	return state;
}

void qcom_smd_trace(qcom_smd_channel*channel,const char*step){
	if(channel&&channel->edge&&channel->edge->dev)
		device_trace_probe_printf(channel->edge->dev,
			"SMD %s: %s local=%u remote=%u",channel->name,step,
			smd_get_state(channel,false),smd_get_state(channel,true));
}

static bool smd_get_user(qcom_smd_channel*channel){
	bool ok=false;
	if(unlikely(!channel))return false;
	spinlock_lock(&channel->state_lock);
	if(!channel->removing){
		channel->users++;
		ok=true;
	}
	spinlock_unlock(&channel->state_lock);
	return ok;
}

static void smd_put_user(qcom_smd_channel*channel){
	spinlock_lock(&channel->state_lock);
	if(channel->users){
		channel->users--;
		if(!channel->users)wait_queue_wake_all(&channel->drain_event);
	}
	spinlock_unlock(&channel->state_lock);
}

static void smd_signal(qcom_smd_channel*channel){
	if(channel->edge&&channel->edge->signal)channel->edge->signal(channel->edge);
}

static void smd_set_local_state_locked(
	qcom_smd_channel*channel,qcom_smd_channel_state state
){
	bool open=state==QCOM_SMD_CHANNEL_OPENED;
	qcom_smd_info_set(channel,true,SMD_INFO_FDSR,open);
	qcom_smd_info_set(channel,true,SMD_INFO_FCTS,open);
	qcom_smd_info_set(channel,true,SMD_INFO_FCD,open);
	qcom_smd_info_set(channel,true,SMD_INFO_STATE,state);
	qcom_smd_info_set(channel,true,SMD_INFO_FSTATE,1);
	spinlock_lock(&channel->state_lock);
	channel->state=state;
	spinlock_unlock(&channel->state_lock);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	qcom_smd_trace(channel,"state notify begin");
	smd_signal(channel);
	qcom_smd_trace(channel,"state notify end");
	wait_queue_wake_all(&channel->state_event);
	wait_queue_wake_all(&channel->blockread_event);
}

static void smd_reset_locked(qcom_smd_channel*channel){
	qcom_smd_info_set(channel,true,SMD_INFO_STATE,QCOM_SMD_CHANNEL_CLOSED);
	qcom_smd_info_set(channel,true,SMD_INFO_FDSR,0);
	qcom_smd_info_set(channel,true,SMD_INFO_FCTS,0);
	qcom_smd_info_set(channel,true,SMD_INFO_FCD,0);
	qcom_smd_info_set(channel,true,SMD_INFO_FRI,0);
	qcom_smd_info_set(channel,true,SMD_INFO_FHEAD,0);
	qcom_smd_info_set(channel,true,SMD_INFO_FTAIL,0);
	qcom_smd_info_set(channel,true,SMD_INFO_FSTATE,1);
	qcom_smd_info_set(channel,true,SMD_INFO_FBLOCKREADINTR,1);
	qcom_smd_info_set(channel,true,SMD_INFO_HEAD,0);
	qcom_smd_info_set(channel,false,SMD_INFO_TAIL,0);
	spinlock_lock(&channel->state_lock);
	channel->state=QCOM_SMD_CHANNEL_CLOSED;
	channel->packet_size=0;
	spinlock_unlock(&channel->state_lock);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	qcom_smd_trace(channel,"reset notify begin");
	smd_signal(channel);
	qcom_smd_trace(channel,"reset notify end");
	wait_queue_wake_all(&channel->state_event);
	wait_queue_wake_all(&channel->blockread_event);
}

static int smd_refresh_remote(qcom_smd_channel*channel){
	qcom_smd_channel_state remote,local;
	uint32_t value=qcom_smd_info_get(channel,false,SMD_INFO_STATE);
	bool changed,recover=false,close=false;
	if(value>QCOM_SMD_CHANNEL_RESET_OPENING)return EPROTO;
	remote=(qcom_smd_channel_state)value;
	changed=__atomic_exchange_n(&channel->remote_state,remote,__ATOMIC_ACQ_REL)!=remote;
	spinlock_lock(&channel->state_lock);
	local=channel->state;
	spinlock_unlock(&channel->state_lock);
	close=remote==QCOM_SMD_CHANNEL_CLOSED||remote==QCOM_SMD_CHANNEL_CLOSING||
		remote==QCOM_SMD_CHANNEL_RESET;
	recover=remote==QCOM_SMD_CHANNEL_RESET_OPENING&&local==QCOM_SMD_CHANNEL_OPENED;
	if(changed)wait_queue_wake_all(&channel->state_event);
	if(close&&local!=QCOM_SMD_CHANNEL_CLOSED){
		mutex_lock_uninterruptible(&channel->tx_lock);
		smd_set_local_state_locked(channel,QCOM_SMD_CHANNEL_CLOSED);
		mutex_unlock(&channel->tx_lock);
	}else if(recover){
		mutex_lock_uninterruptible(&channel->tx_lock);
		smd_reset_locked(channel);
		smd_set_local_state_locked(channel,QCOM_SMD_CHANNEL_OPENING);
		mutex_unlock(&channel->tx_lock);
	}
	return 0;
}

static int smd_wait_remote(
	qcom_smd_channel*channel,bool first,uint64_t timeout_ms
){
	uint64_t start=timer_read_milliseconds(),elapsed;
	bool recovered=false;
	int r;
	for(;;){
		qcom_smd_channel_state remote=smd_get_state(channel,true);
		if(smd_get_state(channel,false)==QCOM_SMD_CHANNEL_CLOSED)
			return EPIPE;
		if(remote==QCOM_SMD_CHANNEL_OPENED)return 0;
		if(first&&remote==QCOM_SMD_CHANNEL_OPENING)return 0;
		if(remote==QCOM_SMD_CHANNEL_RESET_OPENING){
			if(recovered)return EPROTO;
			recovered=true;
			mutex_lock_uninterruptible(&channel->tx_lock);
			smd_reset_locked(channel);
			smd_set_local_state_locked(channel,QCOM_SMD_CHANNEL_OPENING);
			mutex_unlock(&channel->tx_lock);
		}
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=timeout_ms)return ETIMEDOUT;
		r=wait_event_timeout(&channel->state_event,
			smd_get_state(channel,false)==QCOM_SMD_CHANNEL_CLOSED||
			smd_get_state(channel,true)==QCOM_SMD_CHANNEL_OPENED||
			(first&&smd_get_state(channel,true)==QCOM_SMD_CHANNEL_OPENING)||
			smd_get_state(channel,true)==QCOM_SMD_CHANNEL_RESET_OPENING,
			timeout_ms-elapsed);
		if(r==EINTR)return r;
		if(r==ETIMEDOUT)return ETIMEDOUT;
	}
}

qcom_smd_channel*qcom_smd_channel_create(
	qcom_smd_edge*edge,const char*name,void*info,size_t info_size,bool word,
	void*tx_fifo,void*rx_fifo,size_t fifo_size
){
	qcom_smd_channel*channel;
	size_t length;
	if(unlikely(!name||!*name||!info||!tx_fifo||!rx_fifo||!fifo_size))return NULL;
	length=strlen(name);
	if(length>QCOM_SMD_CHANNEL_NAME_LEN)return NULL;
	channel=zalloc(sizeof(*channel));
	if(!channel)return NULL;
	channel->edge=edge;
	memcpy(channel->name,name,length);
	channel->info=info;
	channel->info_size=info_size;
	channel->tx_fifo=tx_fifo;
	channel->rx_fifo=rx_fifo;
	channel->fifo_size=fifo_size;
	channel->word=word;
	channel->bounce=malloc(fifo_size);
	mutex_init(&channel->tx_lock,"qcom-smd-tx");
	mutex_init(&channel->rx_lock,"qcom-smd-rx");
	spinlock_init(&channel->state_lock);
	channel->state_event=(wait_queue)wait_queue_initiator("qcom-smd-state");
	channel->blockread_event=(wait_queue)wait_queue_initiator("qcom-smd-blockread");
	channel->drain_event=(wait_queue)wait_queue_initiator("qcom-smd-drain");
	if(!channel->bounce||qcom_smd_info_validate(channel)){
		free(channel->bounce);
		free(channel);
		return NULL;
	}
	smd_reset_locked(channel);
	if(edge){
		uintn_t flags=spinlock_lock_irqsave(&edge->lock);
		if(edge->removing){
			spinlock_unlock_irqrestore(&edge->lock,flags);
			free(channel->bounce);
			free(channel);
			return NULL;
		}
		channel->next=edge->channels;
		edge->channels=channel;
		channel->linked=true;
		spinlock_unlock_irqrestore(&edge->lock,flags);
	}
	return channel;
}

int qcom_smd_channel_destroy(qcom_smd_channel*channel){
	qcom_smd_channel**link;
	bool linked;
	if(unlikely(!channel))return EINVAL;
	spinlock_lock(&channel->state_lock);
	if(channel->removing){
		spinlock_unlock(&channel->state_lock);
		return EBUSY;
	}
	channel->removing=true;
	linked=channel->linked;
	spinlock_unlock(&channel->state_lock);
	if(linked&&channel->edge){
		uintn_t flags=spinlock_lock_irqsave(&channel->edge->lock);
		for(link=&channel->edge->channels;*link;link=&(*link)->next)if(*link==channel){
			*link=channel->next;
			break;
		}
		spinlock_unlock_irqrestore(&channel->edge->lock,flags);
	}
	mutex_lock_uninterruptible(&channel->tx_lock);
	smd_set_local_state_locked(channel,QCOM_SMD_CHANNEL_CLOSED);
	mutex_unlock(&channel->tx_lock);
	for(;;){
		wait_event(&channel->drain_event,
			atomic_load_explicit(&channel->users, memory_order_acquire) == 0);
		spinlock_lock(&channel->state_lock);
		if(!channel->users){
			spinlock_unlock(&channel->state_lock);
			break;
		}
		spinlock_unlock(&channel->state_lock);
	}
	free(channel->bounce);
	free(channel);
	return 0;
}

int qcom_smd_channel_open(qcom_smd_channel*channel,uint64_t timeout_ms){
	int r;
	if(!smd_get_user(channel))return ENODEV;
	if(!timeout_ms)timeout_ms=SMD_OPEN_TIMEOUT_MS;
	qcom_smd_trace(channel,"open refresh");
	if((r=smd_refresh_remote(channel)))goto out;
	mutex_lock_uninterruptible(&channel->tx_lock);
	smd_set_local_state_locked(channel,QCOM_SMD_CHANNEL_OPENING);
	mutex_unlock(&channel->tx_lock);
	qcom_smd_trace(channel,"wait for remote opening");
	if((r=smd_wait_remote(channel,true,timeout_ms)))goto close;
	qcom_smd_trace(channel,"remote opening observed");
	mutex_lock_uninterruptible(&channel->tx_lock);
	smd_set_local_state_locked(channel,QCOM_SMD_CHANNEL_OPENED);
	mutex_unlock(&channel->tx_lock);
	qcom_smd_trace(channel,"wait for remote opened");
	if((r=smd_wait_remote(channel,false,timeout_ms)))goto close;
	qcom_smd_trace(channel,"open complete");
	goto out;
close:
	mutex_lock_uninterruptible(&channel->tx_lock);
	smd_set_local_state_locked(channel,QCOM_SMD_CHANNEL_CLOSED);
	mutex_unlock(&channel->tx_lock);
out:
	smd_put_user(channel);
	return r;
}

void qcom_smd_channel_close(qcom_smd_channel*channel){
	if(!smd_get_user(channel))return;
	mutex_lock_uninterruptible(&channel->tx_lock);
	smd_reset_locked(channel);
	mutex_unlock(&channel->tx_lock);
	smd_put_user(channel);
}

int qcom_smd_channel_rx(
	qcom_smd_channel*channel,qcom_smd_rx_callback callback,void*private
){
	uint8_t*payload;
	size_t avail,length,total;
	bool progress=false,notify;
	uint32_t raw;
	int r=0;
	if(!smd_get_user(channel))return ENODEV;
	mutex_lock_uninterruptible(&channel->rx_lock);
	if((r=smd_refresh_remote(channel)))goto out_unlock;
	notify=!qcom_smd_info_get(channel,true,SMD_INFO_FBLOCKREADINTR);
	if(notify)wait_queue_wake_all(&channel->blockread_event);
	avail=qcom_smd_fifo_rx_avail(channel);
	if(avail&&!callback){
		r=EINVAL;
		goto out_unlock;
	}
	qcom_smd_info_set(channel,false,SMD_INFO_FHEAD,0);
	if(smd_get_state(channel,false)!=QCOM_SMD_CHANNEL_OPENED)goto seen;
	for(;;){
		avail=qcom_smd_fifo_rx_avail(channel);
		if(avail<QCOM_SMD_PACKET_HEADER_LEN)break;
		qcom_smd_fifo_peek(channel,&raw,0,sizeof(raw));
		length=(size_t)smd_packet_length(&raw);
		if(qcom_smd_fifo_validate(channel,length,&total)){
			r=EPROTO;
			break;
		}
		if(avail<total)break;
		{
			uint32_t tail=qcom_smd_info_get(channel,false,SMD_INFO_TAIL);
			if(tail+total<=channel->fifo_size)
				payload=channel->rx_fifo+tail+QCOM_SMD_PACKET_HEADER_LEN;
			else{
				qcom_smd_fifo_peek(channel,channel->bounce,0,total);
				payload=channel->bounce+QCOM_SMD_PACKET_HEADER_LEN;
			}
		}
		r=callback(channel,payload,length,private);
		if(r<0)break;
		qcom_smd_fifo_advance_rx(channel,total);
		progress=true;
		r=0;
	}
seen:
	if(progress)qcom_smd_info_set(channel,false,SMD_INFO_FTAIL,1);
	if(!qcom_smd_info_get(channel,false,SMD_INFO_FBLOCKREADINTR)){
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		smd_signal(channel);
	}
	qcom_smd_info_set(channel,false,SMD_INFO_FSTATE,0);
out_unlock:
	mutex_unlock(&channel->rx_lock);
	smd_put_user(channel);
	return r;
}

static bool smd_send_ready(qcom_smd_channel*channel,size_t total){
	return smd_get_state(channel,false)!=QCOM_SMD_CHANNEL_OPENED||
		smd_get_state(channel,true)!=QCOM_SMD_CHANNEL_OPENED||
		qcom_smd_fifo_tx_avail(channel)>=total;
}

int qcom_smd_channel_send(
	qcom_smd_channel*channel,const void*data,size_t length,bool wait
){
	uint8_t header[QCOM_SMD_PACKET_HEADER_LEN]={0};
	size_t total;
	int r;
	if(!channel||(!data&&length))return EINVAL;
	if((r=qcom_smd_fifo_validate(channel,length,&total)))return r;
	if(!smd_get_user(channel))return ENODEV;
	if(wait)r=mutex_lock(&channel->tx_lock);
	else r=mutex_trylock(&channel->tx_lock);
	if(r){
		if(!wait&&r==EBUSY)r=EAGAIN;
		goto out;
	}
	smd_packet_set_length(header,length);
	for(;;){
		if(smd_get_state(channel,false)!=QCOM_SMD_CHANNEL_OPENED||
			smd_get_state(channel,true)!=QCOM_SMD_CHANNEL_OPENED){
			r=EPIPE;
			goto unlock;
		}
		if(qcom_smd_fifo_tx_avail(channel)>=total)break;
		if(!wait){
			r=EAGAIN;
			goto unlock;
		}
		qcom_smd_info_set(channel,true,SMD_INFO_FBLOCKREADINTR,0);
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		mutex_unlock(&channel->tx_lock);
		r=wait_event(&channel->blockread_event,smd_send_ready(channel,total));
		mutex_lock_uninterruptible(&channel->tx_lock);
		qcom_smd_info_set(channel,true,SMD_INFO_FBLOCKREADINTR,1);
		if(r)goto unlock;
	}
	qcom_smd_info_set(channel,true,SMD_INFO_FTAIL,0);
	qcom_smd_fifo_write_tx(channel,header,sizeof(header));
	if(length)qcom_smd_fifo_write_tx(channel,data,length);
	qcom_smd_info_set(channel,true,SMD_INFO_FHEAD,1);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	smd_signal(channel);
	r=0;
unlock:
	mutex_unlock(&channel->tx_lock);
out:
	smd_put_user(channel);
	return r;
}

size_t qcom_smd_channel_tx_avail(qcom_smd_channel*channel){
	return qcom_smd_fifo_tx_avail(channel);
}

size_t qcom_smd_channel_rx_avail(qcom_smd_channel*channel){
	return qcom_smd_fifo_rx_avail(channel);
}

int qcom_smd_channel_refresh(qcom_smd_channel*channel){
	if(unlikely(!channel))return EINVAL;
	return smd_refresh_remote(channel);
}

void qcom_smd_channel_irq(qcom_smd_channel*channel){
	uint32_t value;
	if(unlikely(!channel))return;
	value=qcom_smd_info_get(channel,false,SMD_INFO_STATE);
	if(value<=QCOM_SMD_CHANNEL_RESET_OPENING&&
		__atomic_exchange_n(&channel->remote_state,
			(qcom_smd_channel_state)value,__ATOMIC_ACQ_REL)!=value)
		wait_queue_wake_all(&channel->state_event);
	if(!qcom_smd_info_get(channel,true,SMD_INFO_FBLOCKREADINTR))
		wait_queue_wake_all(&channel->blockread_event);
}

qcom_smd_channel_state qcom_smd_channel_get_state(
	qcom_smd_channel*channel,bool remote
){
	return smd_get_state(channel,remote);
}
