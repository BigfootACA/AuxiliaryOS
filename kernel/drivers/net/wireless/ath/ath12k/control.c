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

int ath12k_transport_command(struct ath12k_pci*ar,const struct ath12k_wmi_command*c,
	const struct ath12k_wmi_expect*reply){
	struct ath12k_transport*t=ar?ar->transport:NULL;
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
		if(reply){
			completion_reinit(&t->command_done);
			t->reply=*reply,t->command_result=EINPROGRESS,t->command_pending=true;
		}
		r=ath12k_htc_send(t,ATH12K_HTC_WMI,c->data,c->length);
		if(r)t->command_pending=false;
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
	mutex_unlock(&t->command_lock);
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
	if(event==0x7006){
		unsigned cookie,index;
		if((r=ath12k_wmi_find(data,length,ATH12K_WMI_TAG_MGMT_COMPLETE,&value,&bytes)))return r;
		if(bytes<20||!t->management)return EBADMSG;
		cookie=get32(value),index=cookie&((1U<<t->management->index_bits)-1);
		if(index>=t->management->count||get32(value+8)>3)return EBADMSG;
		struct ath12k_packet*p=&t->management->packet[index];
		if((r=ath12k_packet_complete(t->management,cookie,p->dma)))return r;
		t->mgmt_completed++;
		if(get32(value+4))t->mgmt_failed++;
		*handled=true;
	}else if(t->command_pending&&event==t->reply.event){
		const struct ath12k_wmi_expect*e=&t->reply;
		if((r=ath12k_wmi_find(data,length,e->tag,&value,&bytes)))return r;
		if(bytes<e->minimum)return EBADMSG;
		if(get32(value+e->id_offset)!=e->id)return 0;
		t->command_result=e->status_offset!=UINT_MAX&&get32(value+e->status_offset)?EREMOTEIO:0;
		t->command_pending=false;
		complete(&t->command_done);
		*handled=true;
	}
	return 0;
}
