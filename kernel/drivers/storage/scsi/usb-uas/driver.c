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
#include<kernel/task/task.h>
#include<kernel/usb/usb.h>
#include<kernel/storage/scsi.h>
#include"uas-protocol.h"
#include"uas-test.h"

#define UAS_SUBCLASS_SCSI       0x06U
#define UAS_PROTOCOL            0x62U
#define UAS_REQUESTED_STREAMS   32U
#define UAS_MAX_SECTORS         128U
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
	unsigned last_task_tag,last_tmf_tag;
#endif
	bool failed;
	bool resetting;
	bool recovering;
	task*reset_owner;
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

static int uas_task_management(usb_uas*uas,unsigned task_tag,unsigned function){
	uas_task_management_iu iu={.id=UAS_IU_TASK_MANAGEMENT};
	uas_response_iu response;
	size_t actual=0;
	unsigned tag;
	int r=EIO;

	if(unlikely(!uas||!uas->interface||!task_tag||task_tag>uas->streams))RET(EINVAL);
	tag=uas_pick_tag(uas,uas->tmf_tag,task_tag);
	if(!tag)return EBUSY;
#ifdef CONFIG_FULL_SELFTEST
	uas->last_task_tag=task_tag;
	uas->last_tmf_tag=tag;
#endif
	uas->tmf_tag=uas_next_tag(tag,uas->streams);
	uas->active_tags|=UAS_ACTIVE_TAG_BIT(tag);
	uas_put_be16(&iu.tag,(uint16_t)tag);
	iu.function=function;
	uas_put_be16(&iu.task_tag,(uint16_t)task_tag);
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
	uas->active_tags&=~UAS_ACTIVE_TAG_BIT(tag);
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
		uas->streams=0;
		uas->failed=true;
		return r;
	}
	uas->streams=(unsigned)r;
	uas->active_tags=0;
	uas->quarantined_tags=0;
	uas->next_tag=1;
	uas->tmf_tag=1;
	uas->failed=false;
	return 0;
}

static int uas_reset_prepare(usb_interface*interface){
	usb_uas*uas=interface?usb_get_intfdata(interface):NULL;
	bool owned;
	int r;
	if(unlikely(!uas||uas->interface!=interface))return ENODEV;
	owned=__atomic_load_n(&uas->reset_owner,__ATOMIC_ACQUIRE)==task_current();
	if(owned&&uas->recovering){
		uas->resetting=true;
		return 0;
	}
	if(unlikely(!uas->host))return ENODEV;
	/* A live SCSI command owns this lock while its URB is in flight.  An
	 * external USBDEVFS_RESET must fail promptly instead of waiting for the
	 * command whose stream it is trying to reset. */
	if((r=mutex_trylock(&uas->host->lock))!=0)return r;
	if(uas->resetting||uas->active_tags||uas->quarantined_tags)r=EBUSY;
	else{
		uas->resetting=true;
		__atomic_store_n(&uas->reset_owner,task_current(),__ATOMIC_RELEASE);
	}
	mutex_unlock(&uas->host->lock);
	return r;
}

static int uas_reset_complete(usb_interface*interface,int status){
	usb_uas*uas=interface?usb_get_intfdata(interface):NULL;
	bool owned,internal;
	int r=0;
	if(unlikely(!uas||uas->interface!=interface))return ENODEV;
	owned=__atomic_load_n(&uas->reset_owner,__ATOMIC_ACQUIRE)==task_current();
	internal=owned&&uas->recovering;
	if(!internal){
		if(unlikely(!uas->host))return ENODEV;
		if((r=mutex_lock(&uas->host->lock))!=0)return r;
	}
	if(!uas->resetting)goto done;
	if(status){
		uas->streams=0;
		uas->failed=true;
		r=status;
	}else r=uas_rebuild_streams(uas);
	if(r<0)r=-r;
	uas->resetting=false;
	__atomic_store_n(&uas->reset_owner,NULL,__ATOMIC_RELEASE);
done:
	if(!internal)mutex_unlock(&uas->host->lock);
	return r;
}

static int uas_recover_reset(usb_uas*uas){
	int r;

	if(unlikely(!uas||!uas->interface))return ENODEV;
	uas->recovering=true;
	__atomic_store_n(&uas->reset_owner,task_current(),__ATOMIC_RELEASE);
	r=usb_reset_device(uas->interface->udev);
	uas->recovering=false;
	if(__atomic_load_n(&uas->reset_owner,__ATOMIC_ACQUIRE)==task_current())
		__atomic_store_n(&uas->reset_owner,NULL,__ATOMIC_RELEASE);
	if(r){
		log_warn("UAS device reset failed: %s",strerror(r));
		goto failed;
	}
	if(unlikely(uas->failed||!uas->streams))goto failed;
	return 0;
failed:
	uas->streams=0;
	uas->failed=true;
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

static int uas_stream_transfer(usb_uas*uas,usb_endpoint*endpoint,unsigned stream_id,void*data,size_t length,size_t*actual){
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	usb_init_urb(&urb);
	usb_fill_bulk_urb(&urb,uas->interface->udev,endpoint->desc.bEndpointAddress,data,length,NULL,NULL);
	urb.stream_id=stream_id;
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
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
	memzero(&sense,sizeof(sense));
	*completed=false;
	#ifdef CONFIG_FULL_SELFTEST
	if(uas->status_delay_test){
		uint8_t discarded[sizeof(sense)];
		size_t discarded_actual=0;
		/* Consume the target status IU before injecting the command error. */
		uas->status_delay_test=false;
		(void)uas_stream_transfer(uas,uas->status,tag,discarded,
			sizeof(discarded),&discarded_actual);
		return ETIMEDOUT;
	}
	#endif
	if((r=uas_stream_transfer(uas,uas->status,tag,&sense,sizeof(sense),&actual))!=0){
		log_warn("uas status transfer error=%d actual=%zu",r,actual);
		return r;
	}
	if(actual<sizeof(uas_iu)||uas_get_be16(&sense.tag)!=tag)return EPROTO;
	*completed=true;
	if(sense.id==UAS_IU_RESPONSE){
		const uas_response_iu*response=(const void*)&sense;
		if(actual<sizeof(*response))return EPROTO;
		return response->response_code==UAS_RESPONSE_INCORRECT_LUN?ENODEV:EPROTO;
	}
	if(sense.id!=UAS_IU_STATUS||actual<offsetof(uas_sense_iu,sense))return EPROTO;
	sense_length=uas_get_be16(&sense.sense_length);
	if(sense_length>actual-offsetof(uas_sense_iu,sense))return EPROTO;
	command->sense_len=MIN(sense_length,sizeof(command->sense));
	if(command->sense_len)memcpy(command->sense,sense.sense,command->sense_len);
	switch(sense.status){
		case UAS_SCSI_STATUS_GOOD:return 0;
		case UAS_SCSI_STATUS_CHECK:return uas_sense_error(command);
		case UAS_SCSI_STATUS_BUSY:return EBUSY;
		case UAS_SCSI_STATUS_RESERVATION_CONFLICT:return EACCES;
		default:return EIO;
	}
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
	if(unlikely(!uas->streams||uas->failed))return ENODEV;
	tag=uas_pick_tag(uas,uas->next_tag,0);
	if(unlikely(!tag))return EBUSY;
	assert(tag>=1U&&tag<=uas->streams&&tag<=64U);
	uas->next_tag=uas_next_tag(tag,uas->streams);
	uas->active_tags|=UAS_ACTIVE_TAG_BIT(tag);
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
		if(!data_error&&command->direction==SCSI_DATA_TO_DEVICE&&command->resid)data_error=EPROTO;
	}else command->resid=0;
	if(data_error)goto abort;
	{
		bool completed=false;
		r=uas_receive_status(uas,command,tag,&completed);
		uas->active_tags&=~UAS_ACTIVE_TAG_BIT(tag);
		if(!r||completed)return r;
	}
	goto abort;
abort:
	original_error=r?:data_error;
	uas->active_tags&=~UAS_ACTIVE_TAG_BIT(tag);
	uas->quarantined_tags|=UAS_ACTIVE_TAG_BIT(tag);
	r=uas_task_management(uas,tag,UAS_TASK_ABORT);
	if(!r)uas->quarantined_tags&=~UAS_ACTIVE_TAG_BIT(tag);
	else (void)uas_recover_reset(uas);
	return original_error;
}

static int uas_queuecommand(scsi_command*command){
	usb_uas*uas;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	uas=command->device->host->hostdata;
	if(unlikely(!uas||uas->host!=command->device->host||!uas->interface))return ENODEV;
	if(unlikely(uas->resetting))return EBUSY;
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
	if(uas)uas->status_delay_test=enable;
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
	.reset_prepare=uas_reset_prepare,
	.reset_complete=uas_reset_complete,
};

static void uas_init(void){
	int r=usb_register_driver(&uas_driver);
	if(r&&r!=EEXIST)log_warn("register USB UAS driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(uas_init);
