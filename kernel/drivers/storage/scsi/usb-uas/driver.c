/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 * USB Attached SCSI transport, based on Linux uas.
 */

#define TAG "usb-uas"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/usb/usb.h>
#include<kernel/storage/scsi.h>
#include"uas-protocol.h"
#include"uas-test.h"

#define UAS_SUBCLASS_SCSI       0x06U
#define UAS_PROTOCOL            0x62U
#define UAS_REQUESTED_STREAMS   32U
#define UAS_MAX_SECTORS         128U
#define UAS_STATUS_DRAIN_TIMEOUT_MS 5000U
#define UAS_SCSI_STATUS_GOOD    0x00U
#define UAS_SCSI_STATUS_CHECK   0x02U
#define UAS_SCSI_STATUS_BUSY    0x08U
#define UAS_SCSI_STATUS_RESERVATION_CONFLICT 0x18U
#define UAS_SENSE_KEY_ILLEGAL_REQUEST 0x05U
#define UAS_ASC_MEDIUM_NOT_PRESENT    0x3aU
#define UAS_ASC_LUN_NOT_SUPPORTED     0x25U

typedef struct usb_uas{
	usb_interface*interface;
	usb_endpoint*command;
	usb_endpoint*status;
	usb_endpoint*data_in;
	usb_endpoint*data_out;
	scsi_host*host;
	unsigned streams;
	unsigned next_tag;
	uint64_t active_tags;
	uint64_t quarantined_tags;
#ifdef CONFIG_FULL_SELFTEST
	bool status_delay_test;
	bool status_timeout_urb_seen;
	uint8_t ready_iu_test;
	bool ready_iu_completed;
	bool malformed_status_test;
	bool malformed_status_seen;
	bool malformed_recovered;
	bool late_status_test;
	bool late_status_recovered;
	bool late_status_quarantine_seen;
	bool late_status_drain_active;
	bool late_status_release_violation;
	completion late_status_entered;
	completion late_status_release;
	bool tmf_active;
	bool tmf_seen;
	bool tmf_fail_test;
	bool reset_completion_seen;
	bool reset_callback_host_lock_held;
	bool tmf_hold_test;
	completion tmf_entered;
	completion tmf_release;
	unsigned last_task_tag,last_tmf_tag,last_task_lun,last_tmf_lun;
#endif
	bool failed;
	bool resetting;
	bool recovering;
	task*reset_owner;
	spinlock state_lock;
	completion reset_done;
	unsigned tmf_tag;
}usb_uas;

#define UAS_ACTIVE_TAG_BIT(tag) (1ULL<<((tag)-1U))
static uint16_t uas_get_be16(const void*value);
static void uas_put_be16(void*value,uint16_t data);
static int uas_stream_transfer(usb_uas*uas,usb_endpoint*endpoint,unsigned stream_id,void*data,size_t length,size_t*actual);
extern usb_driver uas_driver;

static unsigned uas_next_tag(unsigned tag,unsigned streams){
	return tag>=streams?1U:tag+1U;
}

static unsigned uas_pick_tag(const usb_uas*uas,unsigned start,unsigned avoid){
	uint64_t used;
	if(unlikely(!uas||!uas->streams||uas->streams>64U))return 0;
	if(start<1U||start>uas->streams)start=1U;
	used=uas->active_tags|uas->quarantined_tags;
	for(unsigned offset=0;offset<uas->streams;offset++){
		unsigned tag=start+offset;
		if(tag>uas->streams)tag-=uas->streams;
		assert(tag>=1U&&tag<=uas->streams&&tag<=64U);
		if(tag!=avoid&&!(used&UAS_ACTIVE_TAG_BIT(tag)))return tag;
	}
	return 0;
}

static int uas_task_management(usb_uas*uas,unsigned task_tag,unsigned function,unsigned lun){
	uas_task_management_iu iu={.id=UAS_IU_TASK_MANAGEMENT};
	uas_response_iu response;
	size_t actual=0;
	unsigned tag;
	int r=EIO;

	if(unlikely(!uas||!uas->interface||!task_tag))RET(EINVAL);
	spinlock_lock(&uas->state_lock);
	if(unlikely(!uas->streams||task_tag>uas->streams||uas->failed)){
		spinlock_unlock(&uas->state_lock);
		return ENODEV;
	}
	tag=uas_pick_tag(uas,uas->tmf_tag,task_tag);
	if(!tag){
		spinlock_unlock(&uas->state_lock);
		return EBUSY;
	}
#ifdef CONFIG_FULL_SELFTEST
	uas->last_task_tag=task_tag;
	uas->last_tmf_tag=tag;
	uas->last_task_lun=lun;
#endif
	uas->tmf_tag=uas_next_tag(tag,uas->streams);
	uas->active_tags|=UAS_ACTIVE_TAG_BIT(tag);
#ifdef CONFIG_FULL_SELFTEST
	 uas->tmf_active=true;
	 uas->tmf_seen=true;
#endif
	spinlock_unlock(&uas->state_lock);
#ifdef CONFIG_FULL_SELFTEST
	spinlock_lock(&uas->state_lock);
	bool hold_tmf=uas->tmf_hold_test;
	spinlock_unlock(&uas->state_lock);
	if(hold_tmf){
		complete(&uas->tmf_entered);
		if(wait_for_completion_timeout(&uas->tmf_release,5000)==ETIMEDOUT)
			r=ETIMEDOUT;
		if(r==ETIMEDOUT)goto done;
	}
#endif
	uas_put_be16(&iu.tag,(uint16_t)tag);
	iu.function=function;
	uas_put_be16(&iu.task_tag,(uint16_t)task_tag);
#ifdef CONFIG_FULL_SELFTEST
	uas->last_tmf_lun=iu.lun[1]=(uint8_t)lun;
#else
	iu.lun[1]=(uint8_t)lun;
#endif
	if((r=uas_stream_transfer(uas,uas->command,0,&iu,sizeof(iu),&actual))!=0)
		goto done;
	if(actual!=sizeof(iu)){r=EPROTO;goto done;}
	memzero(&response,sizeof(response));
	if((r=uas_stream_transfer(uas,uas->status,tag,&response,sizeof(response),&actual))!=0)
		goto done;
	if(actual<sizeof(response)||response.id!=UAS_IU_TASK_RESPONSE||
	   uas_get_be16(&response.tag)!=tag){r=EPROTO;goto done;}
	if(response.response_code==UAS_RESPONSE_OVERLAPPED_TAG)r=EBUSY;
	else if(response.response_code==0||response.response_code==UAS_RESPONSE_TMF_SUCCEEDED)r=0;
	else if(response.response_code==UAS_RESPONSE_INCORRECT_LUN)r=ENODEV;
	else r=response.response_code==UAS_RESPONSE_TMF_FAILED?EIO:EPROTO;
done:
	spinlock_lock(&uas->state_lock);
	uas->active_tags&=~UAS_ACTIVE_TAG_BIT(tag);
#ifdef CONFIG_FULL_SELFTEST
	 uas->tmf_active=false;
#endif
	spinlock_unlock(&uas->state_lock);
	return r;
}

static int uas_rebuild_streams(usb_uas*uas){
	usb_endpoint*stream_endpoints[3];
	int r;
	if(unlikely(!uas||!uas->interface))return ENODEV;
	stream_endpoints[0]=uas->status;
	stream_endpoints[1]=uas->data_in;
	stream_endpoints[2]=uas->data_out;
	/* xHCI reset drops its stream contexts before this rebuild. */
	for(unsigned i=0;i<ARRAY_SIZE(stream_endpoints);i++)
		stream_endpoints[i]->streams=0;
	r=usb_alloc_streams(uas->interface,stream_endpoints,
		ARRAY_SIZE(stream_endpoints),UAS_REQUESTED_STREAMS);
	if(r<0){
		log_warn("UAS stream rebuild failed: %s",strerror(-r));
		return r;
	}
	return r;
}

static int uas_reset_prepare(usb_interface*interface){
	usb_uas*uas=interface?usb_get_intfdata(interface):NULL;
	int r;
	if(unlikely(!uas||uas->interface!=interface))return ENODEV;
	spinlock_lock(&uas->state_lock);
	if(uas->recovering){
		uas->resetting=true;
		completion_reinit(&uas->reset_done);
		spinlock_unlock(&uas->state_lock);
		return 0;
	}
	if(uas->resetting||__atomic_load_n(&uas->active_tags,__ATOMIC_ACQUIRE)||
	   __atomic_load_n(&uas->quarantined_tags,__ATOMIC_ACQUIRE))r=EBUSY;
	else{
		uas->resetting=true;
		__atomic_store_n(&uas->reset_owner,task_current(),__ATOMIC_RELEASE);
		completion_reinit(&uas->reset_done);
		r=0;
	}
	spinlock_unlock(&uas->state_lock);
	return r;
}

static int uas_reset_complete(usb_interface*interface,int status){
	usb_uas*uas=interface?usb_get_intfdata(interface):NULL;
	int r=0;
	bool rebuild=false;
	if(unlikely(!uas||uas->interface!=interface))return ENODEV;
	#ifdef CONFIG_FULL_SELFTEST
	uas->reset_completion_seen=true;
	uas->reset_callback_host_lock_held=uas->host&&mutex_is_locked(&uas->host->lock);
	#endif
	spinlock_lock(&uas->state_lock);
	if(!uas->resetting)goto done;
	if(status){
		uas->streams=0;
		uas->failed=true;
		r=status;
		uas->resetting=false;
		__atomic_store_n(&uas->reset_owner,NULL,__ATOMIC_RELEASE);
	}else rebuild=true;
	if(!rebuild)goto done;
	if((uas->active_tags||uas->quarantined_tags)&&!uas->recovering){
		uas->streams=0;
		uas->failed=true;
		uas->resetting=false;
		__atomic_store_n(&uas->reset_owner,NULL,__ATOMIC_RELEASE);
		r=EBUSY;
		goto done;
	}
	spinlock_unlock(&uas->state_lock);
	r=uas_rebuild_streams(uas);
	spinlock_lock(&uas->state_lock);
	if(r<0){
		uas->streams=0;
		uas->failed=true;
		r=-r;
	}else{
		uas->streams=(unsigned)r;
		uas->active_tags=0;
		uas->quarantined_tags=0;
		uas->next_tag=1;
		uas->tmf_tag=1;
		uas->failed=false;
		r=0;
	}
	uas->resetting=false;
	__atomic_store_n(&uas->reset_owner,NULL,__ATOMIC_RELEASE);
done:
	if(!uas->resetting)
		__atomic_store_n(&uas->reset_owner,NULL,__ATOMIC_RELEASE);
	spinlock_unlock(&uas->state_lock);
	complete(&uas->reset_done);
	return r;
}

static int uas_recover_reset(usb_uas*uas){
	int r;

	if(unlikely(!uas||!uas->interface))return ENODEV;
	spinlock_lock(&uas->state_lock);
	uas->recovering=true;
	__atomic_store_n(&uas->reset_owner,task_current(),__ATOMIC_RELEASE);
	spinlock_unlock(&uas->state_lock);
	r=usb_reset_device(uas->interface->udev);
	spinlock_lock(&uas->state_lock);
	uas->recovering=false;
	if(__atomic_load_n(&uas->reset_owner,__ATOMIC_ACQUIRE)==task_current())
		__atomic_store_n(&uas->reset_owner,NULL,__ATOMIC_RELEASE);
	spinlock_unlock(&uas->state_lock);
	if(r){
		log_warn("UAS device reset failed: %s",strerror(r));
		goto failed;
	}
	spinlock_lock(&uas->state_lock);
	bool failed=uas->failed||!uas->streams;
	spinlock_unlock(&uas->state_lock);
	if(unlikely(failed))goto failed;
	return 0;
failed:
	spinlock_lock(&uas->state_lock);
	uas->streams=0;
	uas->failed=true;
	spinlock_unlock(&uas->state_lock);
	return r?:EIO;
}

static uint16_t uas_get_be16(const void*value){
	const uint8_t*p=value;
	return ((uint16_t)p[0]<<8)|p[1];
}

static void uas_put_be16(void*value,uint16_t data){
	uint8_t*p=value;
	p[0]=(uint8_t)(data>>8),p[1]=(uint8_t)data;
}

static int uas_endpoint_pipe(const usb_endpoint*endpoint){
	size_t offset=0;
	while(endpoint&&offset+sizeof(usb_descriptor_header)<=endpoint->extra_length){
		const usb_descriptor_header*header=(const void*)(endpoint->extra+offset);
		if(header->bLength<sizeof(*header)||header->bLength>endpoint->extra_length-offset)return -EPROTO;
		if(header->bDescriptorType==USB_DT_PIPE_USAGE){
			const uas_pipe_usage_descriptor*usage=(const void*)header;
			if(header->bLength<sizeof(*usage)||usage->pipe_id<UAS_PIPE_COMMAND||usage->pipe_id>UAS_PIPE_DATA_OUT)return -EPROTO;
			return usage->pipe_id;
		}
		offset+=header->bLength;
	}
	return -ENOENT;
}

static void uas_usb_ports(usb_device*device,char*out,size_t size,size_t*used){
	char number[8];
	size_t length=0,at=0;
	if(!device||!out||!size||!used)return;
	if(device->parent)uas_usb_ports(device->parent,out,size,used);
	unsigned value=device->port;
	if(value>=10)number[length++]=(char)('0'+value/10U);
	number[length++]=(char)('0'+value%10U);
	if(*used&&*used+1U<size)out[(*used)++]='.';
	if(*used+length>=size)return;
	at=*used;
	memcpy(out+at,number,length);
	*used+=length,out[*used]=0;
}

static void uas_identity(usb_interface*interface,scsi_host*host){
	usb_device*device=interface?interface->udev:NULL;
	char ports[USB_NAME_SIZE]={0};
	size_t used=0;
	if(!device||!host)return;
	uas_usb_ports(device,ports,sizeof(ports),&used);
	scsi_host_set_usb_path(host,ports,device->configuration_value,interface->number);
	host->local_no=0;
	switch(device->speed){
		case USB_SPEED_LOW:
		case USB_SPEED_FULL:host->usb_revision=1;break;
		case USB_SPEED_HIGH:host->usb_revision=2;break;
		case USB_SPEED_SUPER:
		case USB_SPEED_SUPER_PLUS:host->usb_revision=3;break;
		default:break;
	}
	if(!host->usb_vendor[0])strlcpy(host->usb_vendor,"USB",sizeof(host->usb_vendor));
	if(!host->usb_product[0])strlcpy(host->usb_product,"UAS",sizeof(host->usb_product));
	if(!host->usb_serial[0])strlcpy(host->usb_serial,"AUX-UAS-UNSET",sizeof(host->usb_serial));
}

static int uas_find_endpoints(usb_uas*uas){
	usb_host_interface*alt=uas->interface->cur_altsetting;
	if(!alt)return ENODEV;
	for(unsigned i=0;i<alt->num_endpoints;i++){
		usb_endpoint*endpoint=&alt->endpoints[i];
		int pipe;
		if(usb_endpoint_type(endpoint)!=USB_ENDPOINT_XFER_BULK)continue;
		if((pipe=uas_endpoint_pipe(endpoint))<0)return -pipe;
		switch((unsigned)pipe){
			case UAS_PIPE_COMMAND:
				if(uas->command||usb_endpoint_dir_in(endpoint))return EINVAL;
				uas->command=endpoint;
				break;
			case UAS_PIPE_STATUS:
				if(uas->status||!usb_endpoint_dir_in(endpoint))return EINVAL;
				uas->status=endpoint;
				break;
			case UAS_PIPE_DATA_IN:
				if(uas->data_in||!usb_endpoint_dir_in(endpoint))return EINVAL;
				uas->data_in=endpoint;
				break;
			case UAS_PIPE_DATA_OUT:
				if(uas->data_out||usb_endpoint_dir_in(endpoint))return EINVAL;
				uas->data_out=endpoint;
		}
	}
	return uas->command&&uas->status&&uas->data_in&&uas->data_out?0:ENODEV;
}

static int uas_stream_transfer_timeout(usb_uas*uas,usb_endpoint*endpoint,
	unsigned stream_id,void*data,size_t length,size_t*actual,
	unsigned timeout_ms){
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	usb_init_urb(&urb);
	usb_fill_bulk_urb(&urb,uas->interface->udev,endpoint->desc.bEndpointAddress,data,length,NULL,NULL);
	urb.stream_id=stream_id;
	urb.timeout_ms=timeout_ms;
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
}

static int uas_stream_transfer(usb_uas*uas,usb_endpoint*endpoint,
	unsigned stream_id,void*data,size_t length,size_t*actual){
	return uas_stream_transfer_timeout(uas,endpoint,stream_id,data,length,
		actual,USB_DEFAULT_TIMEOUT_MS);
}

static int uas_drain_status(usb_uas*uas,unsigned tag){
	uas_sense_iu sense;
	size_t actual=0;
	int r;
	uint64_t deadline=timer_read_milliseconds()+UAS_STATUS_DRAIN_TIMEOUT_MS;
#ifdef CONFIG_FULL_SELFTEST
	spinlock_lock(&uas->state_lock);
	bool late_status=uas->late_status_test;
	bool malformed_status=uas->malformed_status_seen;
	bool status_delay=uas->status_delay_test;
	spinlock_unlock(&uas->state_lock);
	if(late_status){
		complete(&uas->late_status_entered);
		if(wait_for_completion_timeout(&uas->late_status_release,5000)==ETIMEDOUT)
			return ETIMEDOUT;
		spinlock_lock(&uas->state_lock);
		uas->late_status_test=false;
		spinlock_unlock(&uas->state_lock);
		return 0;
	}
	if(malformed_status){
		return ETIMEDOUT;
	}
	if(status_delay){
		spinlock_lock(&uas->state_lock);
		uas->status_delay_test=false;
		spinlock_unlock(&uas->state_lock);
		return 0;
	}
#endif
	for(;;){
		uint64_t now=timer_read_milliseconds();
		unsigned timeout;
		if(now>=deadline)return ETIMEDOUT;
		timeout=(unsigned)MIN(deadline-now,(uint64_t)UAS_STATUS_DRAIN_TIMEOUT_MS);
		memzero(&sense,sizeof(sense));
		r=uas_stream_transfer_timeout(uas,uas->status,tag,&sense,
			sizeof(sense),&actual,timeout);
		if(r)return r;
		if(actual<sizeof(uas_iu)||uas_get_be16(&sense.tag)!=tag)return EPROTO;
		if(sense.id==UAS_IU_READ_READY||sense.id==UAS_IU_WRITE_READY)continue;
		if(sense.id==UAS_IU_STATUS||sense.id==UAS_IU_RESPONSE)return 0;
		return EPROTO;
	}
}

static int uas_sense_error(const scsi_command*command){
	unsigned response=command->sense[0]&0x7fU,key,asc;
	if(!command->sense_len)return EIO;
	if(response==0x70U||response==0x71U){
		if(command->sense_len<13U)return EIO;
		key=command->sense[2]&0x0fU,asc=command->sense[12];
	}else if(response==0x72U||response==0x73U){
		if(command->sense_len<3U)return EIO;
		key=command->sense[1]&0x0fU,asc=command->sense[2];
	}else return EIO;
	if(key==UAS_SENSE_KEY_ILLEGAL_REQUEST&&asc==UAS_ASC_LUN_NOT_SUPPORTED)return ENODEV;
	if(asc==UAS_ASC_MEDIUM_NOT_PRESENT)return ENOMEDIUM;
	return EIO;
}

static int uas_receive_status(usb_uas*uas,scsi_command*command,unsigned tag,bool*completed){
	uas_sense_iu sense;
	size_t actual=0;
	unsigned sense_length;
	int r;
	*completed=false;
	for(unsigned attempt=0;attempt<4;attempt++){
		memzero(&sense,sizeof(sense));
	#ifdef CONFIG_FULL_SELFTEST
	spinlock_lock(&uas->state_lock);
	bool status_delay=uas->status_delay_test;
	spinlock_unlock(&uas->state_lock);
	if(status_delay){
		uint8_t discarded[sizeof(sense)];
		size_t discarded_actual=0;
		/* Consume the queued status, then exercise a real HCD timeout. */
		spinlock_lock(&uas->state_lock);
		uas->status_delay_test=false;
		spinlock_unlock(&uas->state_lock);
		r=uas_stream_transfer(uas,uas->status,tag,discarded,
			sizeof(discarded),&discarded_actual);
		if(r)return r;
		spinlock_lock(&uas->state_lock);
		uas->status_timeout_urb_seen=true;
		spinlock_unlock(&uas->state_lock);
		r=uas_stream_transfer_timeout(uas,uas->status,tag,&sense,
			sizeof(sense),&actual,1);
		return r?:ETIMEDOUT;
	}
	if(uas->ready_iu_test){
		sense.id=uas->ready_iu_test;
		uas->ready_iu_test=0;
		uas_put_be16(&sense.tag,(uint16_t)tag);
		actual=sizeof(uas_iu);
		r=0;
	}else if(uas->malformed_status_test){
		uas->malformed_status_test=false;
		sense.id=UAS_IU_STATUS;
		uas_put_be16(&sense.tag,(uint16_t)tag);
		actual=sizeof(uas_iu);
		r=0;
	}else
	#endif
	if((r=uas_stream_transfer(uas,uas->status,tag,&sense,sizeof(sense),&actual))!=0){
		log_warn("uas status transfer error=%d actual=%zu",r,actual);
		return r;
	}
	if(actual<sizeof(uas_iu)||uas_get_be16(&sense.tag)!=tag)return EPROTO;
	if(sense.id==UAS_IU_READ_READY||sense.id==UAS_IU_WRITE_READY){
#ifdef CONFIG_FULL_SELFTEST
		spinlock_lock(&uas->state_lock);
		if(*completed)uas->ready_iu_completed=true;
		spinlock_unlock(&uas->state_lock);
#endif
		continue;
	}
	if(sense.id==UAS_IU_RESPONSE){
		const uas_response_iu*response=(const void*)&sense;
		if(actual<sizeof(*response))return EPROTO;
		*completed=true;
		return response->response_code==UAS_RESPONSE_INCORRECT_LUN?ENODEV:EPROTO;
	}
	if(sense.id!=UAS_IU_STATUS||actual<offsetof(uas_sense_iu,sense))return EPROTO;
	sense_length=uas_get_be16(&sense.sense_length);
	if(sense_length>actual-offsetof(uas_sense_iu,sense))return EPROTO;
	command->sense_len=MIN(sense_length,sizeof(command->sense));
	if(command->sense_len)memcpy(command->sense,sense.sense,command->sense_len);
	*completed=true;
	switch(sense.status){
		case UAS_SCSI_STATUS_GOOD:return 0;
		case UAS_SCSI_STATUS_CHECK:return uas_sense_error(command);
		case UAS_SCSI_STATUS_BUSY:return EBUSY;
		case UAS_SCSI_STATUS_RESERVATION_CONFLICT:return EACCES;
		default:return EIO;
	}
	}
	return EPROTO;
}

static int uas_transport(usb_uas*uas,scsi_command*command){
	uas_command_iu iu={.id=UAS_IU_COMMAND};
	usb_endpoint*data_endpoint=NULL;
	unsigned tag=0;
	size_t actual=0;
	int data_error=0,r,original_error;
	if(
		unlikely(
			!uas||!uas->interface||!command||!command->device||!command->cdb_len||command->cdb_len>SCSI_MAX_CDB_SIZE||
			command->device->lun>=SCSI_MAX_LUNS||command->direction>SCSI_DATA_FROM_DEVICE
		)
	)return EINVAL;
	if(unlikely(command->crypt_key||command->crypt_keyslot))return ENOTSUP;
	if(unlikely(command->direction==SCSI_DATA_NONE&&command->data_len))return EINVAL;
	spinlock_lock(&uas->state_lock);
	if(unlikely(!uas->streams||uas->failed||uas->resetting)){
		spinlock_unlock(&uas->state_lock);
		return ENODEV;
	}
	tag=uas_pick_tag(uas,uas->next_tag,0);
	if(unlikely(!tag)){
		spinlock_unlock(&uas->state_lock);
		return EBUSY;
	}
	assert(tag>=1U&&tag<=uas->streams&&tag<=64U);
	uas->next_tag=uas_next_tag(tag,uas->streams);
	uas->active_tags|=UAS_ACTIVE_TAG_BIT(tag);
	spinlock_unlock(&uas->state_lock);
	uas_put_be16(&iu.tag,(uint16_t)tag);
	iu.lun[1]=(uint8_t)command->device->lun;
	memcpy(iu.cdb,command->cdb,command->cdb_len);
	if((r=uas_stream_transfer(uas,uas->command,0,&iu,sizeof(iu),&actual))!=0)goto abort;
	if(actual!=sizeof(iu)){r=EPROTO;goto abort;}
	if(command->data_len){
		data_endpoint=command->direction==SCSI_DATA_FROM_DEVICE?uas->data_in:uas->data_out;
		data_error=uas_stream_transfer(uas,data_endpoint,tag,command->data,command->data_len,&actual);
		if(actual>command->data_len){data_error=EOVERFLOW;goto abort;}
		command->resid=command->data_len-actual;
		if(!data_error&&command->direction==SCSI_DATA_FROM_DEVICE&&
		   command->resid==command->data_len)data_error=EIO;
		if(!data_error&&command->direction==SCSI_DATA_TO_DEVICE&&command->resid)data_error=EPROTO;
	}else command->resid=0;
	if(data_error)goto abort;
	{
		bool completed=false;
		r=uas_receive_status(uas,command,tag,&completed);
		spinlock_lock(&uas->state_lock);
		uas->active_tags&=~UAS_ACTIVE_TAG_BIT(tag);
		spinlock_unlock(&uas->state_lock);
		if(!r||completed)return r;
	}
	goto abort;
abort:
	original_error=r?:data_error;
	spinlock_lock(&uas->state_lock);
	uas->active_tags&=~UAS_ACTIVE_TAG_BIT(tag);
	uas->quarantined_tags|=UAS_ACTIVE_TAG_BIT(tag);
	#ifdef CONFIG_FULL_SELFTEST
	if(uas->late_status_test){
		uas->late_status_quarantine_seen=!!
			(uas->quarantined_tags&UAS_ACTIVE_TAG_BIT(tag));
		uas->late_status_drain_active=true;
	}
	#endif
	spinlock_unlock(&uas->state_lock);
	r=uas_task_management(uas,tag,UAS_TASK_ABORT,command->device->lun);
	if(r){
		(void)uas_recover_reset(uas);
		return original_error;
	}
	{
		int drain=uas_drain_status(uas,tag);
#ifdef CONFIG_FULL_SELFTEST
		int recovery=0;
#endif
#ifdef CONFIG_FULL_SELFTEST
		uas->late_status_recovered=!drain;
#endif
		if(drain){
#ifdef CONFIG_FULL_SELFTEST
			recovery=uas_recover_reset(uas);
#else
			(void)uas_recover_reset(uas);
#endif
		}
		else{
			spinlock_lock(&uas->state_lock);
		#ifdef CONFIG_FULL_SELFTEST
			if(uas->late_status_drain_active&&
			   !(uas->quarantined_tags&UAS_ACTIVE_TAG_BIT(tag)))
				uas->late_status_release_violation=true;
			uas->late_status_drain_active=false;
			#endif
			uas->quarantined_tags&=~UAS_ACTIVE_TAG_BIT(tag);
			spinlock_unlock(&uas->state_lock);
		}
#ifdef CONFIG_FULL_SELFTEST
		if(uas->malformed_status_seen)
			uas->malformed_recovered=!recovery&&(!drain||!uas->failed);
#endif
	}
	return original_error;
}

static int uas_queuecommand(scsi_command*command){
	usb_uas*uas;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	uas=command->device->host->hostdata;
	if(unlikely(!uas||uas->host!=command->device->host||!uas->interface))return ENODEV;
	spinlock_lock(&uas->state_lock);
	bool resetting=uas->resetting;
	spinlock_unlock(&uas->state_lock);
	if(unlikely(resetting))return EBUSY;
	return uas_transport(uas,command);
}

static const scsi_host_template uas_template={
	.name="usb-uas",
	.queuecommand=uas_queuecommand,
};

#ifdef CONFIG_FULL_SELFTEST
int usb_uas_test_target(gendisk*disk,usb_device**device,uint8_t*data_in){
	scsi_device*d;
	usb_uas*uas;
	if(unlikely(!device||!data_in))RET(EINVAL);
	if(!disk||!(d=disk->private)||!d->host||d->host->template!=&uas_template)RET(ENODEV);
	uas=d->host->hostdata;
	if(!uas||!uas->interface||!uas->interface->udev||!uas->data_in)RET(ENODEV);
	*device=uas->interface->udev;
	*data_in=uas->data_in->desc.bEndpointAddress;
	return 0;
}

void usb_uas_test_status_delay(gendisk*disk,bool enable){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(uas){
		spinlock_lock(&uas->state_lock);
		uas->status_delay_test=enable;
		spinlock_unlock(&uas->state_lock);
	}
}

bool usb_uas_test_malformed_status(gendisk*disk,bool enable){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(!uas)return false;
	spinlock_lock(&uas->state_lock);
	uas->malformed_status_test=enable;
	 uas->malformed_status_seen=enable;
	 uas->malformed_recovered=false;
	spinlock_unlock(&uas->state_lock);
	return true;
}

bool usb_uas_test_status_timeout_seen(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	bool seen;
	if(!uas)return false;
	spinlock_lock(&uas->state_lock);
	seen=uas->status_timeout_urb_seen;
	spinlock_unlock(&uas->state_lock);
	return seen;
}

bool usb_uas_test_malformed_recovered(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&uas->malformed_recovered;
}

void usb_uas_test_late_status(gendisk*disk,bool enable){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(uas){
		uas->late_status_test=enable;
		uas->late_status_recovered=false;
		uas->late_status_quarantine_seen=false;
		uas->late_status_drain_active=false;
		uas->late_status_release_violation=false;
		completion_reinit(&uas->late_status_entered);
		completion_reinit(&uas->late_status_release);
	}
}

bool usb_uas_test_late_status_wait_entered(gendisk*disk,unsigned timeout_ms){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&wait_for_completion_timeout(&uas->late_status_entered,timeout_ms)==0;
}

bool usb_uas_test_quarantine_held(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	bool held;
	if(!uas)return false;
	spinlock_lock(&uas->state_lock);
	held=uas->late_status_drain_active&&uas->quarantined_tags;
	spinlock_unlock(&uas->state_lock);
	return held;
}

void usb_uas_test_late_status_release(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(uas)complete(&uas->late_status_release);
}

bool usb_uas_test_late_status_recovered(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&uas->late_status_recovered&&
		uas->late_status_quarantine_seen&&
		!uas->late_status_drain_active&&
		!uas->late_status_release_violation&&
		!uas->late_status_test&&uas->streams&&!uas->quarantined_tags;
}

bool usb_uas_test_tmf_lun(gendisk*disk,unsigned lun){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&uas->last_task_lun==lun&&uas->last_tmf_lun==lun;
}

bool usb_uas_test_tmf_started(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&uas->tmf_seen;
}

bool usb_uas_test_tmf_hold(gendisk*disk,bool enable){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(!uas)return false;
	spinlock_lock(&uas->state_lock);
	 uas->tmf_hold_test=enable;
	if(enable){
		completion_reinit(&uas->tmf_entered);
		completion_reinit(&uas->tmf_release);
	}
	spinlock_unlock(&uas->state_lock);
	return true;
}

bool usb_uas_test_tmf_wait_entered(gendisk*disk,unsigned timeout_ms){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&wait_for_completion_timeout(&uas->tmf_entered,timeout_ms)==0;
}

void usb_uas_test_tmf_release(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(!uas)return;
	spinlock_lock(&uas->state_lock);
	uas->tmf_hold_test=false;
	spinlock_unlock(&uas->state_lock);
	complete(&uas->tmf_release);
}

bool usb_uas_test_reset_lock_safe(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&uas->reset_completion_seen&&uas->reset_callback_host_lock_held;
}

bool usb_uas_test_ready_iu(gendisk*disk,bool enable){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(!uas)return false;
	spinlock_lock(&uas->state_lock);
	uas->ready_iu_test=enable?UAS_IU_WRITE_READY:UAS_IU_READ_READY;
	uas->ready_iu_completed=false;
	spinlock_unlock(&uas->state_lock);
	return true;
}

bool usb_uas_test_ready_iu_nonterminal(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	bool completed;
	if(!uas)return false;
	spinlock_lock(&uas->state_lock);
	completed=uas->ready_iu_completed;
	spinlock_unlock(&uas->state_lock);
	return !completed;
}

int usb_uas_test_reset_completion_cleanup(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	int r;
	if(!uas||!uas->interface)return ENODEV;
	spinlock_lock(&uas->state_lock);
	uas->resetting=false;
	__atomic_store_n(&uas->reset_owner,task_current(),__ATOMIC_RELEASE);
	spinlock_unlock(&uas->state_lock);
	r=uas_reset_complete(uas->interface,EBUSY);
	if(r==EBUSY)r=0;
	if(!r&&__atomic_load_n(&uas->reset_owner,__ATOMIC_ACQUIRE)!=NULL)
		return EDEADLK;
	return r?:usb_uas_test_reset_lock_safe(disk)?0:EDEADLK;
}

bool usb_uas_test_tmf_isolated(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	return uas&&uas->last_task_tag&&uas->last_tmf_tag&&
		uas->last_task_tag!=uas->last_tmf_tag;
}

bool usb_uas_test_tag_wrap_setup(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	usb_uas*uas=d&&d->host?d->host->hostdata:NULL;
	if(!uas||uas->streams<2U||uas->streams>64U)return false;
	uas->quarantined_tags|=UAS_ACTIVE_TAG_BIT(uas->streams);
	uas->next_tag=uas->streams;
	return true;
}
#endif

static int uas_probe(usb_interface*interface,const usb_device_id*id){
	usb_endpoint*stream_endpoints[3];
	usb_device*udev=interface?interface->udev:NULL;
	usb_hcd*hcd=udev&&udev->bus?udev->bus->hcd:NULL;
	usb_uas*uas;
	scsi_host*host;
	int scan_result,r;
	(void)id;
	if(unlikely(!udev||udev->speed<USB_SPEED_SUPER))return ENOTSUP;
	if(unlikely(!hcd||!hcd->dev))return ENODEV;
	if(unlikely(!hcd->ops||!hcd->ops->alloc_streams))return ENOTSUP;
	if(unlikely(!(host=scsi_host_alloc(&uas_template,sizeof(usb_uas)))))return errno?:ENOMEM;
	uas=host->hostdata;
	uas->interface=interface,uas->host=host,uas->next_tag=1;
	spinlock_init(&uas->state_lock);
	completion_init(&uas->reset_done,"uas-reset-done");
#ifdef CONFIG_FULL_SELFTEST
	completion_init(&uas->tmf_entered,"uas-tmf-entered");
	completion_init(&uas->tmf_release,"uas-tmf-release");
	completion_init(&uas->late_status_entered,"uas-late-status-entered");
	completion_init(&uas->late_status_release,"uas-late-status-release");
#endif
	if((r=uas_find_endpoints(uas))!=0)goto fail;
	stream_endpoints[0]=uas->status,stream_endpoints[1]=uas->data_in,stream_endpoints[2]=uas->data_out;
	if((r=usb_alloc_streams(interface,stream_endpoints,ARRAY_SIZE(stream_endpoints),UAS_REQUESTED_STREAMS))<0){
		r=-r;
		goto fail;
	}
	uas->streams=(unsigned)r;
	host->max_id=1,host->max_lun=SCSI_MAX_LUNS,host->max_sectors=UAS_MAX_SECTORS;
	if((r=scsi_add_host(host,hcd->dev))!=0)goto free_streams;
	uas_identity(interface,host);
	usb_set_intfdata(interface,uas);
	scan_result=scsi_scan_host(host);
	if(scan_result)log_warn("%s: USB UAS scan completed with error: %s",interface->udev->name,strerror(scan_result));
	if(!host->device_count){
		r=scan_result?:ENODEV;
		goto remove;
	}
	log_info("%s: USB Attached SCSI with %u stream(s)",interface->udev->name,uas->streams);
	return 0;
	remove:
	usb_set_intfdata(interface,NULL);
	// a disk still open is not freed from under its user, though with no LUNs there is none
	if(scsi_remove_host(host)==EBUSY){
		uas->interface=NULL;
		(void)usb_free_streams(interface,stream_endpoints,ARRAY_SIZE(stream_endpoints));
		if(!scsi_remove_host_later(host,NULL,NULL))return r;
		goto fail;
	}
	free_streams:
	(void)usb_free_streams(interface,stream_endpoints,ARRAY_SIZE(stream_endpoints));
	fail:
	scsi_host_free(host);
	return r;
}

static void uas_pre_disconnect(usb_interface*interface){
	usb_uas*uas=usb_get_intfdata(interface);
	if(uas)scsi_flush_host(uas->host);
}

static void uas_disconnect(usb_interface*interface){
	usb_uas*uas=usb_get_intfdata(interface);
	usb_endpoint*stream_endpoints[3];
	scsi_host*host;
	int remove_result,stream_result;
	if(!uas)return;
	host=uas->host;
	stream_endpoints[0]=uas->status,stream_endpoints[1]=uas->data_in,stream_endpoints[2]=uas->data_out;
	usb_set_intfdata(interface,NULL);
	remove_result=scsi_remove_host(host);
	uas->interface=NULL;
	/* Physical disconnect already blocks configuration operations. The HCD
	 * releases its stream contexts with the device after this callback. */
	if(!interface->udev->unregistering)
		if((stream_result=usb_free_streams(interface,stream_endpoints,ARRAY_SIZE(stream_endpoints)))!=0)
			log_warn("release USB UAS streams failed: %s",strerror(stream_result));
	if(!host->registered){
		scsi_host_free(host);
		return;
	}
	if(remove_result==EBUSY&&!(remove_result=scsi_remove_host_later(host,NULL,NULL)))return;
	log_warn("USB UAS host retained after disconnect: %s",strerror(remove_result));
}

static const usb_device_id uas_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_MASS_STORAGE,UAS_SUBCLASS_SCSI,UAS_PROTOCOL)},
	{},
};

usb_driver uas_driver={
	.name="usb-uas",
	.id_table=uas_ids,
	.probe=uas_probe,
	.disconnect=uas_disconnect,
	.pre_disconnect=uas_pre_disconnect,
	.reset_prepare=uas_reset_prepare,
	.reset_complete=uas_reset_complete,
};

static void uas_init(void){
	int r=usb_register_driver(&uas_driver);
	if(r&&r!=EEXIST)log_warn("register USB UAS driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(uas_init);
