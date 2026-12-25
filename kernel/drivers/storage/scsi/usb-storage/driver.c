/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * USB Mass Storage Bulk-Only Transport, based on Linux usb-storage.
 */

#define TAG "usb-storage"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/usb/usb.h>
#include<kernel/storage/scsi.h>

#define USB_STORAGE_SUBCLASS_SCSI 0x06U
#define USB_STORAGE_PROTOCOL_BULK 0x50U
#define USB_STORAGE_REQ_RESET     0xffU
#define USB_STORAGE_REQ_MAX_LUN   0xfeU
#define USB_STORAGE_CBW_SIGNATURE 0x43425355U
#define USB_STORAGE_CSW_SIGNATURE 0x53425355U
#define USB_STORAGE_CBW_IN        BIT(7)
#define USB_STORAGE_CSW_PASSED    0U
#define USB_STORAGE_CSW_FAILED    1U
#define USB_STORAGE_CSW_PHASE     2U
#define USB_STORAGE_MAX_SECTORS   128U
#define USB_STORAGE_SENSE_KEY_ILLEGAL_REQUEST 0x05U
#define USB_STORAGE_ASC_MEDIUM_NOT_PRESENT    0x3aU
#define USB_STORAGE_ASC_LUN_NOT_SUPPORTED     0x25U

typedef struct cdecl_attr_packed usb_storage_cbw{
	uint32_t signature;
	uint32_t tag;
	uint32_t transfer_length;
	uint8_t flags;
	uint8_t lun;
	uint8_t cdb_length;
	uint8_t cdb[SCSI_MAX_CDB_SIZE];
}usb_storage_cbw;

typedef struct cdecl_attr_packed usb_storage_csw{
	uint32_t signature;
	uint32_t tag;
	uint32_t residue;
	uint8_t status;
}usb_storage_csw;

static_assert(sizeof(usb_storage_cbw)==31,"USB Mass Storage CBW size mismatch");
static_assert(sizeof(usb_storage_csw)==13,"USB Mass Storage CSW size mismatch");

/*
 * Nothing of the interface is kept: it goes with the disconnect, while a disk
 * still open keeps the host. The device is referenced until the host is freed.
 */
typedef struct usb_storage{
	usb_device*udev;
	uint8_t number,bulk_in,bulk_out;
	scsi_host*host;
	uint32_t tag;
	uint8_t max_lun;
	bool gone;		/* disconnected: nothing more is transferred */
	usb_urb urb;		/* the one transfer in flight (host lock), poisoned when gone */
}usb_storage;

static bool usb_storage_gone(const usb_storage*storage){
	return __atomic_load_n(&storage->gone,__ATOMIC_ACQUIRE);
}

/* The transfer in flight ends now, and whatever would follow it fails. */
static void usb_storage_stop(usb_storage*storage){
	__atomic_store_n(&storage->gone,true,__ATOMIC_RELEASE);
	usb_poison_urb(&storage->urb);
}

static void usb_storage_put_device(void*arg){
	usb_put_device(arg);
}

static int usb_storage_submit(usb_storage*storage,size_t*actual){
	int r=usb_submit_urb(&storage->urb);
	if(actual)*actual=storage->urb.actual_length;
	return usb_storage_gone(storage)?ENODEV:r;
}

static int usb_storage_bulk(usb_storage*storage,uint8_t endpoint,void*data,size_t len,size_t*actual){
	usb_fill_bulk_urb(&storage->urb,storage->udev,endpoint,data,len,NULL,NULL);
	return usb_storage_submit(storage,actual);
}

static int usb_storage_clear_halt(usb_storage*storage,uint8_t endpoint){
	return usb_storage_gone(storage)?ENODEV:usb_clear_halt(storage->udev,endpoint);
}

static int usb_storage_reset(usb_storage*storage){
	usb_ctrlrequest setup={.bRequestType=USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,.bRequest=USB_STORAGE_REQ_RESET};
	int first,r;
	if(unlikely(!storage||!storage->udev)||usb_storage_gone(storage))return ENODEV;
	setup.wIndex=usb_cpu_to_le16(storage->number);
	usb_fill_control_urb(&storage->urb,storage->udev,&setup,NULL,0,NULL,NULL);
	first=usb_storage_submit(storage,NULL);
	r=usb_storage_clear_halt(storage,storage->bulk_in);
	if(r&&!first)first=r;
	r=usb_storage_clear_halt(storage,storage->bulk_out);
	if(r&&!first)first=r;
	return first;
}

static int usb_storage_host_reset(scsi_host*host){
	usb_storage*storage=host?host->hostdata:NULL;
	return usb_storage_reset(storage);
}

static int usb_storage_send_cbw(usb_storage*storage,const usb_storage_cbw*cbw){
	size_t actual=0;
	int r=usb_storage_bulk(storage,storage->bulk_out,(void*)cbw,sizeof(*cbw),&actual);
	if(r==EPIPE)(void)usb_storage_clear_halt(storage,storage->bulk_out);
	if(r)return r;
	return actual==sizeof(*cbw)?0:EPROTO;
}

static int usb_storage_data(usb_storage*storage,scsi_command*command,size_t*actual){
	uint8_t endpoint;
	int r;
	*actual=0;
	if(!command->data_len)return 0;
	endpoint=command->direction==SCSI_DATA_FROM_DEVICE?storage->bulk_in:storage->bulk_out;
	r=usb_storage_bulk(storage,endpoint,command->data,command->data_len,actual);
	if(r==EPIPE){
		int cleanup=usb_storage_clear_halt(storage,endpoint);
		if(cleanup)return cleanup;
		return EPIPE;
	}
	return r;
}

static int usb_storage_receive_csw(usb_storage*storage,usb_storage_csw*csw){
	size_t actual=0;
	int r;
	for(unsigned attempt=0;attempt<2U;attempt++){
		memzero(csw,sizeof(*csw));
		r=usb_storage_bulk(storage,storage->bulk_in,csw,sizeof(*csw),&actual);
		if(r!=EPIPE)break;
		if((r=usb_storage_clear_halt(storage,storage->bulk_in))!=0)return r;
	}
	if(r)return r;
	return actual==sizeof(*csw)?0:EPROTO;
}

static int usb_storage_transport_error(usb_storage*storage,int error){
	int reset;
	if(usb_storage_gone(storage))return ENODEV;
	reset=usb_storage_reset(storage);
	if(reset)log_warn("USB Mass Storage reset recovery after %s failed: %s",strerror(error),strerror(reset));
	return error;
}

static int usb_storage_transport(usb_storage*storage,scsi_command*command,bool*command_failed){
	usb_storage_cbw cbw;
	usb_storage_csw csw;
	uint32_t residue,tag;
	size_t actual=0;
	int data_error=0,r;
	if(command_failed)*command_failed=false;
	if(
		unlikely(
			!storage||!command||!command->device||
			!command->cdb_len||command->cdb_len>SCSI_MAX_CDB_SIZE||command->data_len>UINT32_MAX
		)
	)return EINVAL;
	if(usb_storage_gone(storage))return ENODEV;
	if(unlikely(command->device->lun>storage->max_lun||command->device->lun>15U))return ENODEV;
	if(unlikely(command->crypt_key||command->crypt_keyslot))return ENOTSUP;
	if(unlikely(command->direction>SCSI_DATA_FROM_DEVICE))return EINVAL;
	if(unlikely(command->direction==SCSI_DATA_NONE&&command->data_len))return EINVAL;
	tag=++storage->tag;
	if(!tag)tag=++storage->tag;
	cbw=(usb_storage_cbw){
		.signature=usb_cpu_to_le32(USB_STORAGE_CBW_SIGNATURE),
		.tag=usb_cpu_to_le32(tag),
		.transfer_length=usb_cpu_to_le32((uint32_t)command->data_len),
		.flags=command->direction==SCSI_DATA_FROM_DEVICE?USB_STORAGE_CBW_IN:0,
		.lun=(uint8_t)command->device->lun,
		.cdb_length=(uint8_t)command->cdb_len,
	};
	memcpy(cbw.cdb,command->cdb,command->cdb_len);
	if((r=usb_storage_send_cbw(storage,&cbw))!=0)return usb_storage_transport_error(storage,r);
	data_error=usb_storage_data(storage,command,&actual);
	if(data_error&&data_error!=EPIPE)return usb_storage_transport_error(storage,data_error);
	if((r=usb_storage_receive_csw(storage,&csw))!=0)return usb_storage_transport_error(storage,r);
	if(usb_get_le32(&csw.signature)!=USB_STORAGE_CSW_SIGNATURE||usb_get_le32(&csw.tag)!=tag)
		return usb_storage_transport_error(storage,EPROTO);
	residue=usb_get_le32(&csw.residue);
	if(residue>command->data_len||actual>command->data_len)
		return usb_storage_transport_error(storage,EPROTO);
	/* As Linux does: a device may pad a short reply out to the length asked
	 * for and report the shortfall only in the residue, so the larger of the
	 * two counts. */
	command->resid=MAX((size_t)residue,command->data_len-actual);
	switch(csw.status){
		case USB_STORAGE_CSW_PASSED:
			if(data_error)return usb_storage_transport_error(storage,data_error);
			return 0;
		case USB_STORAGE_CSW_FAILED:
			if(command_failed)*command_failed=true;
			return 0;
		case USB_STORAGE_CSW_PHASE:
		default:return usb_storage_transport_error(storage,EPROTO);
	}
}

static int usb_storage_request_sense(usb_storage*storage,scsi_command*command){
	scsi_command sense={
		.device=command->device,
		.cdb={SCSI_OP_REQUEST_SENSE,0,0,0,SCSI_SENSE_SIZE,0},
		.cdb_len=6,
		.data=command->sense,
		.data_len=sizeof(command->sense),
		.resid=sizeof(command->sense),
		.direction=SCSI_DATA_FROM_DEVICE,
	};
	bool failed=false;
	int r;
	memzero(command->sense,sizeof(command->sense));
	if((r=usb_storage_transport(storage,&sense,&failed))!=0)return r;
	if(failed)return EIO;
	command->sense_len=sizeof(command->sense)-sense.resid;
	return command->sense_len?0:EIO;
}

static int usb_storage_sense_error(const scsi_command*command){
	unsigned response=command->sense[0]&0x7fU,key,asc;
	if(!command->sense_len)return EIO;
	if(response==0x70U||response==0x71U){
		if(command->sense_len<13U)return EIO;
		key=command->sense[2]&0x0fU,asc=command->sense[12];
	}else if(response==0x72U||response==0x73U){
		if(command->sense_len<3U)return EIO;
		key=command->sense[1]&0x0fU,asc=command->sense[2];
	}else return EIO;
	if(key==USB_STORAGE_SENSE_KEY_ILLEGAL_REQUEST&&asc==USB_STORAGE_ASC_LUN_NOT_SUPPORTED)return ENODEV;
	if(asc==USB_STORAGE_ASC_MEDIUM_NOT_PRESENT)return ENOMEDIUM;
	return EIO;
}

static int usb_storage_queuecommand(scsi_command*command){
	usb_storage*storage;
	bool failed=false;
	int r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	storage=command->device->host->hostdata;
	if(unlikely(!storage||storage->host!=command->device->host))return ENODEV;
	if((r=usb_storage_transport(storage,command,&failed))!=0)return r;
	if(!failed)return 0;
	if(command->cdb[0]==SCSI_OP_REQUEST_SENSE)return EIO;
	if((r=usb_storage_request_sense(storage,command))!=0)return r;
	return usb_storage_sense_error(command);
}

static const scsi_host_template usb_storage_template={
	.name="usb-storage",
	.queuecommand=usb_storage_queuecommand,
	.host_reset=usb_storage_host_reset,
};

static int usb_storage_get_endpoints(usb_storage*storage,usb_interface*interface){
	usb_host_interface*alt=interface->cur_altsetting;
	if(!alt)return ENODEV;
	for(unsigned i=0;i<alt->num_endpoints;i++){
		usb_endpoint*endpoint=&alt->endpoints[i];
		if(usb_endpoint_type(endpoint)!=USB_ENDPOINT_XFER_BULK)continue;
		if(usb_endpoint_dir_in(endpoint)){
			if(storage->bulk_in)return EINVAL;
			storage->bulk_in=endpoint->desc.bEndpointAddress;
		}else{
			if(storage->bulk_out)return EINVAL;
			storage->bulk_out=endpoint->desc.bEndpointAddress;
		}
	}
	return storage->bulk_in&&storage->bulk_out?0:ENODEV;
}

static int usb_storage_get_max_lun(usb_storage*storage){
	uint8_t max_lun=0;
	size_t actual=0;
	int r=usb_control_msg(
		storage->udev,USB_DIR_IN|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		USB_STORAGE_REQ_MAX_LUN,0,storage->number,&max_lun,sizeof(max_lun),&actual
	);
	if(r==EPIPE||r==ENOTSUP)storage->max_lun=0;
	else if(r)return r;
	else if(actual!=sizeof(max_lun)||max_lun>15U)return EPROTO;
	else storage->max_lun=max_lun;
	return 0;
}

static void usb_storage_ports(usb_device*device,char*out,size_t size,size_t*used){
	char number[16];
	size_t length;
	if(!device||!out||!size||!used)return;
	if(device->parent)usb_storage_ports(device->parent,out,size,used);
	length=(size_t)snprintf(number,sizeof(number),"%u",device->port);
	if(*used&&*used+1U<size)out[(*used)++]='.';
	if(*used+length>=size)return;
	memcpy(out+*used,number,length);
	*used+=length,out[*used]=0;
}

static void usb_storage_identity(usb_interface*interface,scsi_host*host){
	usb_device*device=interface?interface->udev:NULL;
	usb_hcd*hcd=device&&device->bus?device->bus->hcd:NULL;
	char ports[USB_NAME_SIZE]={0};
	size_t used=0;
	if(!device||!hcd||!host)return;
	usb_storage_ports(device,ports,sizeof(ports),&used);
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
	(void)usb_string(device,device->descriptor.iManufacturer,
		host->usb_vendor,sizeof(host->usb_vendor));
	(void)usb_string(device,device->descriptor.iProduct,
		host->usb_product,sizeof(host->usb_product));
	(void)usb_string(device,device->descriptor.iSerialNumber,
		host->usb_serial,sizeof(host->usb_serial));
}

static int usb_storage_probe(usb_interface*interface,const usb_device_id*id){
	usb_storage*storage;
	scsi_host*host;
	unsigned max_lun;
	int scan_result,r;
	(void)id;
	if(unlikely(!interface||!interface->udev||!interface->udev->bus||!interface->udev->bus->hcd))return EINVAL;
	if(unlikely(!(host=scsi_host_alloc(&usb_storage_template,sizeof(usb_storage)))))return errno?:ENOMEM;
	storage=host->hostdata;
	storage->host=host,storage->number=interface->number;
	usb_init_urb(&storage->urb);
	if(unlikely(!(storage->udev=usb_get_device(interface->udev)))){
		r=errno?:ENODEV;
		scsi_host_free(host);
		return r;
	}
	if((r=usb_storage_get_endpoints(storage,interface))!=0)goto fail;
	if((r=usb_storage_get_max_lun(storage))!=0)goto fail;
	max_lun=MIN((unsigned)storage->max_lun+1U,SCSI_MAX_LUNS);
	host->max_id=1,host->max_lun=max_lun,host->max_sectors=USB_STORAGE_MAX_SECTORS;
	if((r=scsi_add_host(host,interface->udev->bus->hcd->dev))!=0)goto fail;
	usb_storage_identity(interface,host);
	usb_set_intfdata(interface,storage);
	scan_result=scsi_scan_host(host);
	if(scan_result)
		log_warn("%s: USB Mass Storage scan completed with error: %s",interface->udev->name,strerror(scan_result));
	if(!host->device_count){
		r=scan_result?:ENODEV;
		goto remove;
	}
	log_info("%s: USB Mass Storage with %u LUN(s)",interface->udev->name,max_lun);
	return 0;
remove:
	usb_set_intfdata(interface,NULL);
	usb_storage_stop(storage);
	// a disk still open is not freed from under its user, though with no LUNs there is none
	if(scsi_remove_host(host)==EBUSY&&!scsi_remove_host_later(host,usb_storage_put_device,storage->udev))return r;
fail:
	{
		usb_device*udev=storage->udev;
		scsi_host_free(host);
		usb_put_device(udev);
	}
	return r;
}

static void usb_storage_pre_disconnect(usb_interface*interface){
	usb_storage*storage=usb_get_intfdata(interface);
	if(storage)scsi_flush_host(storage->host);
}

static void usb_storage_disconnect(usb_interface*interface){
	usb_storage*storage=usb_get_intfdata(interface);
	scsi_host*host;
	usb_device*udev;
	int r;
	if(!storage)return;
	host=storage->host,udev=storage->udev;
	usb_set_intfdata(interface,NULL);
	/* Before the removal waits for the command in flight. */
	usb_storage_stop(storage);
	r=scsi_remove_host(host);
	if(!r){
		scsi_host_free(host);
		usb_put_device(udev);
		return;
	}
	if(r==EBUSY&&!(r=scsi_remove_host_later(host,usb_storage_put_device,udev)))return;
	log_warn("USB Mass Storage host retained after disconnect: %s",strerror(r));
}

#ifdef CONFIG_SELFTEST
/* Selftests: the SCSI host of a bound interface. */
scsi_host*usb_storage_test_host(usb_interface*interface){
	usb_storage*storage=usb_get_intfdata(interface);
	return storage?storage->host:NULL;
}
#endif

static const usb_device_id usb_storage_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_MASS_STORAGE,USB_STORAGE_SUBCLASS_SCSI,USB_STORAGE_PROTOCOL_BULK)},
	{},
};

static usb_driver usb_storage_driver={
	.name="usb-storage",
	.id_table=usb_storage_ids,
	.probe=usb_storage_probe,
	.disconnect=usb_storage_disconnect,
	.pre_disconnect=usb_storage_pre_disconnect,
};

static void usb_storage_init(void){
	int r=usb_register_driver(&usb_storage_driver);
	if(r&&r!=EEXIST)log_warn("register USB Mass Storage driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(usb_storage_init);
