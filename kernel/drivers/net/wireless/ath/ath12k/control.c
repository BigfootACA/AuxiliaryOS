/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<kernel/task/task-api.h>
#include"transport-internal.h"

static uint32_t get32(const void*data){
	uint32_t value;
	memcpy(&value,data,4);
	return le32toh(value);
}

static bool ready(struct ath12k_transport*t){
	return t->running&&!t->failed&&t->state==ATH12K_TRANSPORT_READY;
}

static bool regulatory_tx(unsigned id){
	return id==ATH12K_WMI_SCAN||id==ATH12K_WMI_VDEV_START||id==ATH12K_WMI_VDEV_RESTART||
		id==ATH12K_WMI_VDEV_UP||id==ATH12K_WMI_MGMT_TX;
}

int ath12k_transport_caps(struct ath12k_pci*ar,struct ath12k_wmi_caps*caps){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	int r;
	if(!caps)return EINVAL;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	r=ready(t)?0:ENOTCONN;
	if(!r)*caps=t->wmi;
	mutex_unlock(&t->lock);
	return r;
}

static int command(struct ath12k_pci*ar,const struct ath12k_wmi_command*c,
	const struct ath12k_wmi_expect*reply,bool consumed){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	struct ath12k_ce_pipe*pipe=NULL;
	uint64_t submitted=0;
	uint64_t deadline=timer_read_milliseconds()+1000;
	int r;
	if(!c||c->length<8||c->length>sizeof(c->data))return EINVAL;
	if(reply&&(!reply->event||reply->minimum<4||reply->minimum>2048||
		reply->id_offset>reply->minimum-4||
		(reply->status_offset!=UINT_MAX&&reply->status_offset>reply->minimum-4)))return EINVAL;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->command_lock)))return r;
	for(;;){
		if((r=mutex_lock(&t->lock)))break;
		if(!ready(t)){mutex_unlock(&t->lock);r=ENOTCONN;break;}
		if(t->reg_blocked&&regulatory_tx(get32(c->data)&0xffffff)){
			mutex_unlock(&t->lock);r=EBUSY;break;
		}
		if(reply){
			completion_reinit(&t->command_done);
			t->reply=*reply,t->command_result=EINPROGRESS,t->command_pending=true;
		}
		r=ath12k_htc_send(t,ATH12K_HTC_WMI,c->data,c->length);
		if(!r&&consumed)for(unsigned i=0;i<ATH12K_HTC_MAX_EP;i++){
			const struct ath12k_htc_endpoint*ep=&t->endpoint[i];
			if(ep->connected&&ep->service==ATH12K_HTC_WMI){
				pipe=&t->pipes[ep->pipe],submitted=pipe->submitted;
				break;
			}
		}
		if(!r&&(get32(c->data)&0xffffff)==ATH12K_WMI_SET_COUNTRY)t->reg_blocked=true;
		if(r)t->command_pending=false;
		if(r==EAGAIN&&timer_read_milliseconds()>=deadline){
			dev_debug(ar->mhi.cntrl_dev,"ath12k transport progress: %llu polls, %llu HTC RX",
				(unsigned long long)t->polls,(unsigned long long)t->htc_received);
			for(unsigned i=0;i<t->config->num_host;i++){
				const struct ath12k_ce_pipe*p=&t->pipes[i];
				if(!p->status.ready)continue;
				dev_debug(ar->mhi.cntrl_dev,"ath12k CE %u RX: posted %u reaped %u consumed %u; status %u produced %u",
					i,p->rx.position,p->rx.reaped,
					le32toh(__atomic_load_n((uint32_t*)p->rx.remote.cpu,__ATOMIC_ACQUIRE)),
					p->status.position,le32toh(__atomic_load_n((uint32_t*)p->status.remote.cpu,__ATOMIC_ACQUIRE)));
			}
			for(unsigned i=0;i<ATH12K_HTC_MAX_EP;i++){
				const struct ath12k_htc_endpoint*ep=&t->endpoint[i];
				if(!ep->connected||ep->service!=ATH12K_HTC_WMI)continue;
				const struct ath12k_ring*ring=&t->pipes[ep->pipe].tx;
				dev_debug(ar->mhi.cntrl_dev,"ath12k WMI command 0x%x backpressure: %u/%u credits, CE %u position %u reaped %u",
					get32(c->data)&0xffffff,ep->credits,ep->limit,ep->pipe,ring->position,ring->reaped);
			}
		}
		mutex_unlock(&t->lock);
		if(r!=EAGAIN||timer_read_milliseconds()>=deadline)break;
		task_msleep(5);
	}
	if(!r&&reply){
		r=wait_for_completion_timeout(&t->command_done,5000);
		mutex_lock_uninterruptible(&t->lock);
		if(!r)r=t->command_result;
		else t->failed=true,t->running=false;
		t->command_pending=false;
		mutex_unlock(&t->lock);
	}
	if(!r&&consumed){
		deadline=timer_read_milliseconds()+1000;
		for(;;){
			mutex_lock_uninterruptible(&t->lock);
			r=!ready(t)?ENOTCONN:!pipe?EPROTO:pipe->completed>=submitted?0:EAGAIN;
			mutex_unlock(&t->lock);
			if(r!=EAGAIN)break;
			if(timer_read_milliseconds()>=deadline){r=ETIMEDOUT;break;}
			task_msleep(1);
		}
	}
	mutex_unlock(&t->command_lock);
	return r;
}

int ath12k_transport_command(struct ath12k_pci*ar,const struct ath12k_wmi_command*c,
	const struct ath12k_wmi_expect*reply){
	return command(ar,c,reply,false);
}

int ath12k_transport_command_sync(struct ath12k_pci*ar,const struct ath12k_wmi_command*c){
	return command(ar,c,NULL,true);
}

int ath12k_transport_regulatory(struct ath12k_pci*ar,unsigned phy,struct ath12k_wmi_reg_domain*domain){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	int r;
	if(!domain||phy>=ATH12K_WMI_MAX_PHYS)return EINVAL;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	r=ready(t)?t->regulatory[phy].generation?0:EAGAIN:ENOTCONN;
	if(!r)*domain=t->regulatory[phy];
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_peer(struct ath12k_pci*ar,unsigned vdev,const uint8_t address[6],bool create,
	struct ath12k_peer_map*peer){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	struct ath12k_wmi_command command;
	struct ath12k_wmi_expect reply={.event=0x6007,.tag=451,.id=vdev,.status_offset=UINT_MAX,.minimum=12};
	uint32_t words[]={vdev,0,0};
	int r;
	if(!t)return ENOTCONN;
	if(!address||!peer||vdev>255)return EINVAL;
	if(create)r=ath12k_wmi_peer_create(&command,vdev,address);
	else{
		r=ath12k_wmi_command(&command,ATH12K_WMI_PEER_DELETE,ATH12K_WMI_TAG_PEER_DELETE,words,3);
		if(!r)memcpy(command.data+12,address,6);
	}
	if(r)return r;
	if((r=mutex_lock(&t->lock)))return r;
	if(!ready(t))r=ENOTCONN;
	else if(create&&t->peer_active)r=EBUSY;
	else if(!create&&(!t->peer_active||t->peer.vdev!=vdev||memcmp(t->peer.address,address,6)))r=ENOENT;
	else if(create){
		t->peer=(struct ath12k_peer_map){.vdev=vdev};
		memcpy(t->peer.address,address,6),t->peer_active=true;
	}
	mutex_unlock(&t->lock);
	if(r)return r;
	r=ath12k_transport_command(ar,&command,create?NULL:&reply);
	uint64_t deadline=timer_read_milliseconds()+3000;
	while(!r){
		mutex_lock_uninterruptible(&t->lock);
		if(!ready(t))r=ENOTCONN;
		else if(t->peer.mapped==create){
			*peer=t->peer;
			if(!create)t->peer_active=false;
			mutex_unlock(&t->lock);
			return 0;
		}else if(timer_read_milliseconds()>=deadline)r=ETIMEDOUT;
		mutex_unlock(&t->lock);
		if(!r)task_msleep(5);
	}
	/* An uncertain map/delete must not be reused for another connection. */
	mutex_lock_uninterruptible(&t->lock);
	t->failed=true,t->running=false;
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_reg_applied(struct ath12k_pci*ar,unsigned phy,uint64_t generation){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	int r;
	if(!t)return ENOTCONN;
	if(phy>=ATH12K_WMI_MAX_PHYS||!generation)return EINVAL;
	mutex_lock_uninterruptible(&t->lock);
	r=ready(t)?t->regulatory[phy].generation==generation?0:EAGAIN:ENOTCONN;
	if(!r)t->reg_blocked=false;
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_reorder(struct ath12k_pci*ar,unsigned tid,uint64_t*address){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	int r;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	r=ready(t)?ath12k_dp_reorder(t->dp,tid,address):ENOTCONN;
	if(!r){
		const struct ath12k_dma_buf*b=&t->dp->reorder[t->dp->num_reorder-1];
		const uint32_t*words=b->cpu;
		dev_debug(ar->mhi.cntrl_dev,"ath12k RX queue: tid %u DMA %#llx bytes %zu owned %u snoop %u header %#x number %u flags %#x",
			tid,(unsigned long long)b->dma,b->size,
			dma_is_coherent_allocation(pci_dma_device(ar->pdev),b->dma,b->size),
			dma_is_coherent(pci_dma_device(ar->pdev)),le32toh(words[0]),
			le32toh(words[1]),le32toh(words[2]));
	}
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_replay(struct ath12k_pci*ar,const uint64_t*addresses,bool enable){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	unsigned tid=0,number=0;
	int r;
	if(!addresses)return EINVAL;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->command_lock)))return r;
	for(;tid<ATH12K_DP_PEER_TIDS;tid++){
		uint64_t deadline=timer_read_milliseconds()+1000;
		number=0;
		for(;;){
			mutex_lock_uninterruptible(&t->lock);
			if(!ready(t))r=ENOTCONN;
			else{
				r=number?0:ath12k_dp_replay(t->dp,addresses[tid],enable,&number);
				if(!r)r=ath12k_dp_replay_status(t->dp,number);
				if(r!=EAGAIN)dev_debug(ar->mhi.cntrl_dev,
					"ath12k PN update: tid %u address %llx command %u enable %u size %u PN-valid 0 SVLD 0 status %d",
					tid,(unsigned long long)addresses[tid],number,enable,enable?48:0,r);
			}
			if(r==EAGAIN&&timer_read_milliseconds()>=deadline)r=ETIMEDOUT;
			if(r&&r!=EAGAIN)t->failed=true,t->running=false;
			mutex_unlock(&t->lock);
			if(r!=EAGAIN)break;
			task_msleep(5);
		}
		if(r)break;
	}
	mutex_unlock(&t->command_lock);
	dev_debug(ar->mhi.cntrl_dev,"ath12k peer PN replay %u: %u queues, command %u status %d",
		enable,tid,number,r);
	return r;
}

int ath12k_transport_rx(struct ath12k_pci*ar,
	void(*receive)(void*context,const struct ath12k_rx_info*info),void*context){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	int r;
	if(!t)return ENOTCONN;
	if((r=mutex_lock_uninterruptible(&t->lock)))return r;
	r=t->dp?0:ENOTCONN;
	if(!r)t->dp->receive=receive,t->dp->receive_context=context;
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_transport_mgmt(struct ath12k_pci*ar,unsigned vdev,unsigned frequency,
	const void*data,size_t length){
	struct ath12k_transport*t=ar?ar->transport:NULL;
	struct ath12k_wmi_command command;
	struct ath12k_packet*p;
	int r,cleanup;
	if(!data||vdev>255||length<24||length>2048)return EINVAL;
	if(!t)return ENOTCONN;
	if((r=mutex_lock(&t->lock)))return r;
	if(!ready(t)){r=ENOTCONN;goto out;}
	if(t->reg_blocked){r=EBUSY;goto out;}
	if(!t->management)if((r=ath12k_packets_alloc(ar,32,2048,&t->management)))goto out;
	if((r=ath12k_packet_reserve(t->management,&p))){if(r==ENOSPC)r=EAGAIN;goto out;}
	memcpy(p->cpu,data,length);
	r=ath12k_wmi_mgmt_send(&command,vdev,p->cookie,frequency,p->dma,data,length);
	if(!r)r=ath12k_htc_send(t,ATH12K_HTC_WMI,command.data,command.length);
	/* CE failure after publication can still leave firmware using the payload. */
	if(!r||t->failed){
		cleanup=ath12k_packet_publish(t->management,p->cookie);
		if(cleanup||t->failed){t->failed=true,t->running=false;r=EIO;}else t->mgmt_queued++;
	}else{
		cleanup=ath12k_packet_cancel(t->management,p->cookie);
		if(cleanup)r=cleanup;
	}
out:
	mutex_unlock(&t->lock);
	return r;
}

int ath12k_control_event(struct ath12k_transport*t,const void*data,size_t length,bool*handled){
	const void*value;
	size_t bytes;
	unsigned event;
	int r;
	if(!t||!data||length<4||!handled)return EBADMSG;
	*handled=false;
	event=get32(data)&0xffffff;
	if(event==0x3a003||event==0x3a001){
		struct ath12k_wmi_reg_domain domain;
		if((r=ath12k_wmi_reg_decode(data,length,&domain))){
			t->reg_blocked=true,t->failed=true,t->running=false;
			dev_warn(t->ar->mhi.cntrl_dev,"ath12k regulatory event 0x%x (%zu bytes) rejected: %s",
				event,length,strerror(r));
			for(size_t at=0;at+16<=length;at+=16)
				dev_warn(t->ar->mhi.cntrl_dev,"ath12k regulatory +%03zx: %08x %08x %08x %08x",at,
					get32((const uint8_t*)data+at),get32((const uint8_t*)data+at+4),
					get32((const uint8_t*)data+at+8),get32((const uint8_t*)data+at+12));
			return r;
		}
		domain.generation=t->regulatory[domain.phy].generation+1;
		t->regulatory[domain.phy]=domain;
		if(domain.valid&&(!t->ar->hw->single_pdev||!domain.phy))t->reg_blocked=true;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k regulatory event 0x%x: PHY %u, %u rules, country %c%c, status %u generation %llu",
			event,domain.phy,domain.count,domain.country[0],domain.country[1],domain.status,
			(unsigned long long)domain.generation);
		*handled=true;
	}else if(event==0x7006){
		unsigned cookie,index;
		if((r=ath12k_wmi_find(data,length,ATH12K_WMI_TAG_MGMT_COMPLETE,&value,&bytes)))return r;
		if(bytes<20||!t->management)return EBADMSG;
		cookie=get32(value),index=cookie&((1U<<t->management->index_bits)-1);
		if(index>=t->management->count||get32(value+8)>3)return EBADMSG;
		struct ath12k_packet*p=&t->management->packet[index];
		if((r=ath12k_packet_complete(t->management,cookie,p->dma)))return r;
		unsigned type=get32(p->cpu)&0xfc;
		if(type==0||type==0xb0)
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k MLME TX completion: cookie %u subtype %#x status %u queued/completed/failed %llu/%llu/%llu",
				cookie,type,get32(value+4),(unsigned long long)t->mgmt_queued,
				(unsigned long long)t->mgmt_completed+1,
				(unsigned long long)t->mgmt_failed+!!get32(value+4));
		t->mgmt_completed++;
		if(get32(value+4))t->mgmt_failed++;
		*handled=true;
	}else if(t->command_pending&&event==t->reply.event){
		const struct ath12k_wmi_expect*e=&t->reply;
		if((r=ath12k_wmi_find(data,length,e->tag,&value,&bytes)))return r;
		if(bytes<e->minimum)return EBADMSG;
		unsigned id=get32(value+e->id_offset);
		if(t->diagnostic&&t->probe_wait)
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k progress reply: event %x tag %u id %x expected %x",
				event,e->tag,id,e->id);
		if(id!=e->id)return t->diagnostic&&t->probe_wait?EPROTO:0;
		if(event==0x5003&&e->tag==ATH12K_WMI_TAG_KEY_COMPLETE&&bytes>=24){
			const uint8_t*mac=value+4;
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k key completion: vdev %u peer %02x:%02x:%02x:%02x:%02x:%02x index %u flags %#x status %u",
				get32(value),mac[0],mac[1],mac[2],mac[3],mac[4],mac[5],id,get32(value+16),get32(value+20));
		}
		t->command_result=e->status_offset!=UINT_MAX&&get32(value+e->status_offset)?EREMOTEIO:0;
		t->command_pending=false;
		complete(&t->command_done);
		*handled=true;
	}
	return 0;
}
