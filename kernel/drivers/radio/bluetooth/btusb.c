/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "btusb"
#include<defines.h>
#include<kernel/core/initdata.h>
#include<kernel/bluetooth/btusb.h>
#include<kernel/bluetooth/qca.h>
#include<kernel/time/timer.h>
#include<stdio.h>

struct btusb_data;
struct btusb_rx{
	struct btusb_data*data;
	usb_endpoint*endpoint;
	usb_urb urb;
	struct h4_recv stream;
	task*worker;
	uint8_t*buffer,type;
};
struct btusb_data{
	usb_interface*interface;
	usb_device*udev;
	struct hci_dev*hdev;
	usb_endpoint*bulk_out;
	struct btusb_rx event,acl;
	bool stopping,qca;
};

int btusb_recv_stream(struct hci_dev*hdev,struct h4_recv*s,uint8_t type,const uint8_t*data,size_t len){
	static const struct h4_recv_pkt packets[]={
		{HCI_EVENT_PKT,2,1,1,257,NULL},{HCI_ACLDATA_PKT,4,2,2,HCI_MAX_ACL_SIZE+4,NULL},
	};
	if(type!=HCI_EVENT_PKT&&type!=HCI_ACLDATA_PKT)return EINVAL;
	for(size_t i=0;i<len;i++){
		int r;
		if(!s->pkt&&(r=h4_recv_buf(hdev,s,&type,1,packets,ARRAY_SIZE(packets))))return r;
		if((r=h4_recv_buf(hdev,s,data+i,1,packets,ARRAY_SIZE(packets))))return r;
	}
	return 0;
}

struct hci_dev*btusb_hdev(usb_interface*interface){
	struct btusb_data*d=usb_get_intfdata(interface);
	return d?d->hdev:NULL;
}

static int receive_task(void*arg){
	struct btusb_rx*rx=arg;
	struct btusb_data*d=rx->data;
	while(!__atomic_load_n(&d->stopping,__ATOMIC_ACQUIRE)){
		if(rx->type==HCI_EVENT_PKT)usb_fill_int_urb(&rx->urb,d->udev,rx->endpoint->desc.bEndpointAddress,
			rx->buffer,4096,rx->endpoint->desc.bInterval,NULL,NULL);
		else usb_fill_bulk_urb(&rx->urb,d->udev,rx->endpoint->desc.bEndpointAddress,rx->buffer,4096,NULL,NULL);
		rx->urb.timeout_ms=100;
		int r=usb_submit_urb(&rx->urb);
		if(__atomic_load_n(&d->stopping,__ATOMIC_ACQUIRE))break;
		if(!r&&rx->urb.actual_length)r=btusb_recv_stream(d->hdev,&rx->stream,rx->type,rx->buffer,rx->urb.actual_length);
		if(r==ETIMEDOUT||r==EAGAIN)continue;
		if(r==ENODEV||r==ECANCELED||r==ESHUTDOWN||r==EPERM)break;
		if(r){
			uintn_t flags=spinlock_lock_irqsave(&d->hdev->lock);d->hdev->faulted=true;spinlock_unlock_irqrestore(&d->hdev->lock,flags);
			hci_cmd_cancel(d->hdev,r);break;
		}
	}
	return 0;
}

static int close_transport(struct hci_dev*hdev){
	struct btusb_data*d=hci_get_drvdata(hdev);
	__atomic_store_n(&d->stopping,true,__ATOMIC_RELEASE);
	struct btusb_rx*receivers[]={&d->event,&d->acl};
	for(unsigned i=0;i<ARRAY_SIZE(receivers);i++)usb_poison_urb(&receivers[i]->urb);
	for(unsigned i=0;i<ARRAY_SIZE(receivers);i++){
		struct btusb_rx*rx=receivers[i];
		if(rx->worker){int r;do{r=task_join(rx->worker,NULL);}while(r==EINTR);if(r)return r;rx->worker=NULL;}
		h4_recv_reset(&rx->stream);free(rx->buffer);rx->buffer=NULL;
	}
	return 0;
}

static int open_transport(struct hci_dev*hdev){
	struct btusb_data*d=hci_get_drvdata(hdev);
	__atomic_store_n(&d->stopping,false,__ATOMIC_RELEASE);
	struct btusb_rx*receivers[]={&d->event,&d->acl};
	for(unsigned i=0;i<ARRAY_SIZE(receivers);i++){
		struct btusb_rx*rx=receivers[i];
		usb_unpoison_urb(&rx->urb);
		if(!(rx->buffer=malloc(4096)))return ENOMEM;
		rx->worker=task_create_kernel_ex("btusb-rx",receive_task,rx,TASK_PRIORITY_DEFAULT,false);
		if(!rx->worker)return errno?:ENOMEM;
		int r=task_start(rx->worker);
		if(r){task_free(rx->worker);rx->worker=NULL;return r;}
	}
	return 0;
}

static int send_frame(struct hci_dev*hdev,struct sk_buff*skb){
	struct btusb_data*d=hci_get_drvdata(hdev);
	size_t actual=0;
	int r;
	if(hci_skb_pkt_type(skb)==HCI_COMMAND_PKT)
		r=usb_control_msg(d->udev,USB_TYPE_CLASS|USB_RECIP_DEVICE,0,0,0,skb->data,skb->len,&actual);
	else if(hci_skb_pkt_type(skb)==HCI_ACLDATA_PKT)
		r=usb_bulk_msg(d->udev,d->bulk_out->desc.bEndpointAddress,skb->data,skb->len,&actual);
	else return ENOTSUP;
	if(!r&&actual!=skb->len)r=EIO;
	if(!r)kfree_skb(skb);
	return r;
}

struct qca_info{uint32_t rom;unsigned header,offset;};
static const struct qca_info qca_versions[]={
	{0x100,20,8},{0x101,20,8},{0x200,28,16},{0x201,28,16},{0x300,28,16},{0x302,28,16},
	{0x130100,40,16},{0x130200,40,16},{0x130201,40,16},{0x190200,40,16},
};

int btusb_qca_check_patch(const uint8_t*data,size_t len,uint32_t rom,uint32_t version,unsigned header,unsigned offset){
	if(!data||len<header||offset>len||len-offset<6||offset+6>header)return EINVAL;
	uint32_t firmware_rom=bt_get_le16(data+offset+2);
	if(rom&0xffff0000U)firmware_rom|=(uint32_t)bt_get_le16(data+offset)<<16;
	return firmware_rom!=rom||bt_get_le16(data+offset+4)<version?EINVAL:0;
}

static int qca_vendor(struct btusb_data*d,uint8_t request,void*data,unsigned len){
	size_t actual=0;int r=usb_control_msg(d->udev,USB_DIR_IN|USB_TYPE_VENDOR,request,0,0,data,len,&actual);
	return r?:actual==len?0:EPROTO;
}

int btusb_qca_send_firmware(struct hci_dev*hdev,const firmware*fw,unsigned header){
	if(!hdev||!fw||!header||header>4096||fw->size<header||fw->size>4U*1024U*1024U)return EINVAL;
	struct btusb_data*d=hci_get_drvdata(hdev);
	uint8_t*buffer=malloc(4096);
	if(!buffer)return ENOMEM;
	size_t actual;
	memcpy(buffer,fw->data,header);
	int r=usb_control_msg(d->udev,USB_TYPE_VENDOR,1,0,0,buffer,header,&actual);
	if(!r&&actual!=header)r=EIO;
	if(r)goto done;
	msleep(20);
	for(size_t off=header;off<fw->size;){
		unsigned size=MIN(fw->size-off,4096U);
		memcpy(buffer,fw->data+off,size);
		r=usb_bulk_msg(d->udev,d->bulk_out->desc.bEndpointAddress,buffer,size,&actual);
		if(r||actual!=size){if(!r)r=EIO;break;}
		off+=size;
	}
done:
	free(buffer);return r;
}

static int qca_download(struct btusb_data*d,const char*name,unsigned header,const struct qca_info*info,uint32_t version){
	const firmware*fw=NULL;
	int r=qca_request_firmware(&fw,name,&d->hdev->dev);
	if(r)return r;
	if(info)r=btusb_qca_check_patch(fw->data,fw->size,info->rom,version,header,info->offset);
	if(!r)r=btusb_qca_send_firmware(d->hdev,fw,header);
	release_firmware(fw);return r;
}

static int setup_qca(struct hci_dev*hdev){
	struct btusb_data*d=hci_get_drvdata(hdev);
	if(!d->qca)return 0;
	uint8_t version[20],status;
	int r=qca_vendor(d,9,version,sizeof(version));
	if(r)return r;
	uint32_t rom=bt_get_le32(version),patch=bt_get_le32(version+4);
	const struct qca_info*info=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(qca_versions);i++)if(qca_versions[i].rom==rom)info=&qca_versions[i];
	if(!info)return rom&0xffff0000U?0:ENOTSUP;
	if((r=qca_vendor(d,5,&status,1)))return r;
	char name[128];
	if(!(status&0x80)){
		snprintf(name,sizeof(name),"qca/rampatch_usb_%08x.bin",rom);
		if((r=qca_download(d,name,info->header,info,patch)))return r;
	}
	if((r=qca_vendor(d,9,version,sizeof(version))))return r;
	if(!(status&0x40)){
		unsigned id=(bt_get_le16(version+14)>>8)==0x80?((unsigned)version[12]<<8)|version[13]:0;
		const char*variant=bt_get_le32(version+8)==0x400c1200||bt_get_le32(version+8)==0x400c1211?"_gf":"";
		if(id)snprintf(name,sizeof(name),"qca/nvm_usb_%08x%s_%04x.bin",rom,variant,id);
		else snprintf(name,sizeof(name),"qca/nvm_usb_%08x%s.bin",rom,variant);
		if((r=qca_download(d,name,4,NULL,0)))return r;
		if(rom>=0x130201)msleep(100);
	}
	return 0;
}

static int probe(usb_interface*interface,const usb_device_id*id){
	(void)id;
	if(interface->number||!interface->cur_altsetting)return ENODEV;
	struct btusb_data*d=zalloc(sizeof(*d));
	int r=ENOMEM;
	if(!d)return r;
	d->interface=interface;d->udev=usb_get_device(interface->udev);
	d->event=(struct btusb_rx){.data=d,.type=HCI_EVENT_PKT};d->acl=(struct btusb_rx){.data=d,.type=HCI_ACLDATA_PKT};
	usb_init_urb(&d->event.urb);usb_init_urb(&d->acl.urb);
	usb_host_interface*alt=interface->cur_altsetting;
	for(unsigned i=0;i<alt->num_endpoints;i++){
		usb_endpoint*ep=&alt->endpoints[i];
		if(usb_endpoint_type(ep)==USB_ENDPOINT_XFER_INT&&usb_endpoint_dir_in(ep))d->event.endpoint=ep;
		if(usb_endpoint_type(ep)==USB_ENDPOINT_XFER_BULK){if(usb_endpoint_dir_in(ep))d->acl.endpoint=ep;else d->bulk_out=ep;}
	}
	if(!d->event.endpoint||!d->acl.endpoint||!d->bulk_out){r=ENODEV;goto fail;}
	d->qca=usb_get_le16(&d->udev->descriptor.idVendor)==0x0cf3;
	if(!(d->hdev=hci_alloc_dev()))goto fail;
	d->hdev->dev.parent=d->udev->bus->hcd->dev;
	d->hdev->open=open_transport;d->hdev->close=close_transport;d->hdev->send=send_frame;d->hdev->setup=setup_qca;
	d->hdev->reset_on_close=true;
	hci_set_drvdata(d->hdev,d);
	if((r=hci_register_dev(d->hdev)))goto fail;
	usb_set_intfdata(interface,d);return 0;
fail:
	hci_free_dev(d->hdev);if(d->udev)usb_put_device(d->udev);free(d);return r;
}

static void disconnect(usb_interface*interface){
	struct btusb_data*d=usb_get_intfdata(interface);
	if(!d)return;
	int r;do{r=hci_unregister_dev(d->hdev);}while(r==EINTR);
	if(r){log_error("HCI teardown failed: %d",r);return;}
	usb_set_intfdata(interface,NULL);hci_free_dev(d->hdev);usb_put_device(d->udev);free(d);
}

static const usb_device_id ids[]={
	{USB_INTERFACE_INFO(0xe0,1,1)},
	{USB_VENDOR_AND_INTERFACE_INFO(0x0cf3,0xff,1,1)},
	{},
};
static usb_driver btusb_driver={.name="btusb",.id_table=ids,.probe=probe,.disconnect=disconnect};
static void btusb_init(void){int r=usb_register_driver(&btusb_driver);if(r&&r!=EEXIST)log_error("driver registration failed: %d",r);}
KERNEL_CONSTRUCTOR(btusb_init);
