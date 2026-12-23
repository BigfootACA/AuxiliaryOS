/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-storage"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include"storage.h"

static int storage_queue(storage_port*port,unsigned index,size_t length,bool zero){
	usb_request*req=port->requests[index];
	if(!__atomic_load_n(&port->configured,__ATOMIC_ACQUIRE))return ESHUTDOWN;
	req->buf=port->buffers[index];
	req->length=length;
	req->zero=zero;
	req->short_not_ok=false;
	__atomic_add_fetch(&port->refs,1,__ATOMIC_RELAXED);
	int r=usb_ep_queue(port->function->endpoints[index],req);
	if(r)storage_port_put(port);
	return r;
}

/* A request may come back after the unbind; the last holder frees the port. */
void storage_port_put(storage_port*port){
	if(__atomic_sub_fetch(&port->refs,1,__ATOMIC_ACQ_REL))return;
	storage_uas_free(port);
	for(unsigned i=0;i<2;i++){
		if(port->requests[i])usb_ep_free_request(port->requests[i]->ep,port->requests[i]);
		free(port->buffers[i]);
	}
	free(port);
}

static void storage_complete(usb_ep*ep,usb_request*req){
	storage_port*port=req->context;
	if(__atomic_load_n(&port->configured,__ATOMIC_ACQUIRE)){
		unsigned index=ep==port->function->endpoints[0]?0:1;
		__atomic_fetch_or(&port->events,1U<<index,__ATOMIC_RELEASE);
		queue_work(port->wq,&port->work);
	}
	storage_port_put(port);
}

static void storage_recovery(storage_port*port){
	port->bot.recovery=true;
	(void)usb_ep_set_wedge(port->function->endpoints[0]);
	(void)usb_ep_set_wedge(port->function->endpoints[1]);
	storage_scsi_end(&port->command);
}

static int storage_cbw(storage_port*port){
	port->phase=STORAGE_CBW;
	return storage_queue(port,1,port->function->endpoints[1]->maxpacket,false);
}

static int storage_csw(storage_port*port){
	port->phase=STORAGE_CSW;
	if(port->command.status&&port->bot.status!=2)port->bot.status=1;
	storage_bot_status(&port->bot,port->buffers[0]);
	storage_scsi_end(&port->command);
	return storage_queue(port,0,13,false);
}

static int storage_next(storage_port*port){
	storage_command*cmd=&port->command;
	size_t length;
	if(port->bot.direction==STORAGE_OUT&&port->remaining){
		port->phase=STORAGE_DATA_OUT;
		return storage_queue(port,1,MIN(port->remaining,port->buffer_size),false);
	}
	if(port->bot.direction==STORAGE_IN){
		length=MIN(port->bot.transfer,port->buffer_size);
		if(cmd->status)length=0;
		if(length){
			size_t read=length;
			if(cmd->io)read=(length+cmd->lun->block_size-1U)&~(size_t)(cmd->lun->block_size-1U);
			if(storage_scsi_read(cmd,port->buffers[0],read))length=0;
		}
		port->phase=STORAGE_DATA_IN;
		/* Only the final chunk may terminate a short IN data phase. */
		return storage_queue(port,0,length,(!length||length==port->bot.transfer)&&
			length<port->remaining&&length%port->function->endpoints[0]->maxpacket==0);
	}
	return storage_csw(port);
}

static void storage_work(work_struct*work){
	storage_port*port=container_of_work(work,storage_port,work);
	unsigned events=__atomic_exchange_n(&port->events,0,__ATOMIC_ACQ_REL);
	usb_request*req;
	size_t consumed;
	int r=0;
	if(!__atomic_load_n(&port->configured,__ATOMIC_ACQUIRE)||!events)return;
	req=port->requests[events&2U?1:0];
	if(req->status){storage_recovery(port);return;}
	switch(port->phase){
		case STORAGE_CBW:
			r=storage_bot_begin(&port->bot,&port->command,port->buffers[1],req->actual);
			if(r){storage_recovery(port);return;}
			port->remaining=port->bot.residue;
			r=storage_next(port);
			break;
		case STORAGE_DATA_IN:
			port->bot.residue-=req->actual;
			port->remaining-=req->actual;
			port->bot.transfer-=MIN(port->bot.transfer,req->actual);
			if(req->actual!=req->length){storage_recovery(port);return;}
			if(port->bot.transfer&&!port->command.status)r=storage_next(port);
			else r=storage_csw(port);
			break;
		case STORAGE_DATA_OUT:
			consumed=MIN(port->bot.transfer,req->actual);
			if(req->actual!=req->length){
				port->bot.status=2;
				port->bot.recovery=true;
				r=storage_csw(port);
				break;
			}
			if(consumed&&!port->command.status){
				if(!storage_scsi_write(&port->command,port->buffers[1],consumed))
					port->bot.residue-=consumed;
			}
			port->remaining-=req->actual;
			port->bot.transfer-=consumed;
			r=storage_next(port);
			break;
		case STORAGE_CSW:
			if(port->bot.recovery)storage_recovery(port);
			else r=storage_cbw(port);
			break;
	}
	if(r&&r!=ESHUTDOWN){
		log_warn("BOT queue failed: %s",strerror(r));
		storage_recovery(port);
	}
	storage_control_update();
}

/* Fails when the controller keeps an endpoint; a later call tries again. */
static int storage_stop(storage_port*port){
	int r=storage_uas_stop(port);
	__atomic_store_n(&port->configured,false,__ATOMIC_RELEASE);
	cancel_work_sync(&port->work);
	for(unsigned i=0;i<2;i++)if(port->function->endpoints[i]->enabled){
		int e=usb_ep_disable(port->function->endpoints[i]);
		if(!r)r=e;
	}
	cancel_work_sync(&port->work);
	__atomic_store_n(&port->events,0,__ATOMIC_RELEASE);
	storage_scsi_end(&port->command);
	mutex_lock_uninterruptible(&storage_lock);
	for(unsigned i=0;i<STORAGE_LUNS;i++)storage_luns[i].prevent=false;
	mutex_unlock(&storage_lock);
	if(r)log_warn("endpoint stop failed: %s",strerror(r));
	return r;
}

static int storage_configure_mode(usb_function*function,uint8_t configuration,bool recovery){
	storage_port*port=function->private;
	usb_speed speed=function->gadget->speed;
	int r;
	if((r=storage_stop(port)))return r;
	port->reset_pending=recovery?3U:0U;
	if(!configuration)return 0;
	memzero(&port->bot,sizeof(port->bot));
	for(unsigned i=0;i<2;i++){
		usb_endpoint_descriptor*d=&port->descriptors[i];
		usb_ss_endpoint_comp_descriptor*c=&port->companions[i];
		*d=(usb_endpoint_descriptor){
			.bLength=sizeof(*d),.bDescriptorType=USB_DT_ENDPOINT,
			.bEndpointAddress=function->endpoints[i]->address,
			.bmAttributes=USB_ENDPOINT_XFER_BULK,
			.wMaxPacketSize=usb_cpu_to_le16(speed>=USB_SPEED_SUPER?1024:speed==USB_SPEED_HIGH?512:64),
		};
		/* UAS reuses these endpoints, and a TxFIFO is sized when first enabled. */
		*c=(usb_ss_endpoint_comp_descriptor){
			.bLength=sizeof(*c),.bDescriptorType=USB_DT_SS_ENDPOINT_COMP,
			.bMaxBurst=function->endpoints[i]->maxburst_limit,
		};
		if((r=usb_ep_enable(function->endpoints[i],d,speed>=USB_SPEED_SUPER?c:NULL)))goto fail;
	}
	__atomic_store_n(&port->configured,true,__ATOMIC_RELEASE);
	if(recovery){
		for(unsigned i=0;i<2;i++)if((r=usb_ep_set_halt(function->endpoints[i],true)))goto fail;
		return 0;
	}
	if(!(r=storage_cbw(port)))return 0;
fail:
	(void)storage_stop(port);
	return r;
}

static int storage_configure(usb_function*function,uint8_t configuration){
	return storage_configure_mode(function,configuration,false);
}

static void storage_endpoint_cleared(usb_function*function,usb_ep*ep){
	storage_port*port=function->private;
	int r;
	if(!__atomic_load_n(&port->configured,__ATOMIC_ACQUIRE)||port->uas_active||!port->reset_pending)return;
	for(unsigned i=0;i<2;i++)if(ep==function->endpoints[i])port->reset_pending&=~(1U<<i);
	if(!port->reset_pending&&(r=storage_cbw(port))){
		log_warn("BOT reset queue failed: %s",strerror(r));
		storage_recovery(port);
	}
}

static int storage_setup(usb_function*function,const usb_ctrlrequest*req){
	storage_port*port=function->private;
	uint16_t length=usb_get_le16(&req->wLength);
	if(port->uas_active)return ENOTSUP;
	if(usb_get_le16(&req->wIndex)!=function->first_interface||usb_get_le16(&req->wValue))return EINVAL;
	if(req->bRequestType==0xa1&&req->bRequest==0xfe&&length==1){
		port->max_lun=storage_max_lun();
		return usb_composite_ep0_queue(function,&port->max_lun,1,NULL,NULL);
	}
	if(req->bRequestType==0x21&&req->bRequest==0xff&&!length){
		return storage_configure_mode(function,1,true);
	}
	return ENOTSUP;
}

static int storage_alt(usb_function*function,uint8_t interface,uint8_t alternate){
	storage_port*port=function->private;
	if(interface!=function->first_interface||alternate>1U)return EINVAL;
	if(alternate){
		if(!storage_uas_supported(port,function->gadget->speed))return ENOTSUP;
		int r=storage_stop(port);
		return r?:storage_uas_configure(port);
	}
	return storage_configure(function,1);
}

static void storage_disconnect(usb_function*function){
	(void)storage_stop(function->private);
}

static int storage_describe(usb_function*function,usb_speed speed,bool other,
	void*buffer,size_t capacity,size_t*length){
	uint8_t*p=buffer;
	usb_interface_descriptor interface={
		.bLength=sizeof(interface),.bDescriptorType=USB_DT_INTERFACE,
		.bInterfaceNumber=function->first_interface,.bNumEndpoints=2,
		.bInterfaceClass=8,.bInterfaceSubClass=6,.bInterfaceProtocol=0x50,
	};
	bool super;
	bool uas;
	size_t size;
	if(other)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	super=speed>=USB_SPEED_SUPER;
	uas=function->endpoint_count==4&&super&&storage_uas_streams(function)>=STORAGE_TAGS;
	size=sizeof(interface)+2*(sizeof(usb_endpoint_descriptor)+(super?sizeof(usb_ss_endpoint_comp_descriptor):0));
	if(uas)size+=sizeof(interface)+4*(sizeof(usb_endpoint_descriptor)+sizeof(usb_ss_endpoint_comp_descriptor)+4);
	if(!buffer||!length||capacity<size)return ENOSPC;
	memcpy(p,&interface,sizeof(interface));p+=sizeof(interface);
	for(unsigned i=0;i<2;i++){
		usb_endpoint_descriptor ep={
			.bLength=sizeof(ep),.bDescriptorType=USB_DT_ENDPOINT,
			.bEndpointAddress=function->endpoints[i]->address,.bmAttributes=USB_ENDPOINT_XFER_BULK,
			.wMaxPacketSize=usb_cpu_to_le16(super?1024:speed==USB_SPEED_HIGH?512:64),
		};
		memcpy(p,&ep,sizeof(ep));p+=sizeof(ep);
		if(super){
			usb_ss_endpoint_comp_descriptor comp={
				.bLength=sizeof(comp),.bDescriptorType=USB_DT_SS_ENDPOINT_COMP,
				.bMaxBurst=function->endpoints[i]->maxburst_limit,
			};
			memcpy(p,&comp,sizeof(comp));p+=sizeof(comp);
		}
	}
	if(uas){
		static const uint8_t pipes[]={3,4,2,1};
		interface.bAlternateSetting=1;
		interface.bNumEndpoints=4;
		interface.bInterfaceProtocol=0x62;
		memcpy(p,&interface,sizeof(interface));p+=sizeof(interface);
		for(unsigned i=0;i<4;i++){
			usb_endpoint_descriptor ep={
				.bLength=sizeof(ep),.bDescriptorType=USB_DT_ENDPOINT,
				.bEndpointAddress=function->endpoints[i]->address,
				.bmAttributes=USB_ENDPOINT_XFER_BULK,.wMaxPacketSize=usb_cpu_to_le16(1024),
			};
			usb_ss_endpoint_comp_descriptor comp={
				.bLength=sizeof(comp),.bDescriptorType=USB_DT_SS_ENDPOINT_COMP,
				.bMaxBurst=i<2?function->endpoints[i]->maxburst_limit:0,
				.bmAttributes=i==3?0:STORAGE_STREAM_EXP,
			};
			uint8_t pipe[]={4,0x24,pipes[i],0};
			memcpy(p,&ep,sizeof(ep));p+=sizeof(ep);
			memcpy(p,&comp,sizeof(comp));p+=sizeof(comp);
			memcpy(p,pipe,sizeof(pipe));p+=sizeof(pipe);
		}
	}
	*length=size;
	return 0;
}

static void storage_unbind(usb_function*function){
	storage_port*port=function->private;
	if(!port)return;
	(void)storage_stop(port);
	destroy_workqueue(port->wq);
	if(port->uas_read_wq)destroy_workqueue(port->uas_read_wq);
	function->private=NULL;
	if(__atomic_load_n(&port->refs,__ATOMIC_ACQUIRE)>1U)
		log_warn("controller still holds requests, release deferred");
	storage_port_put(port);
}

static int storage_bind(usb_function*function){
	storage_port*port=zalloc(sizeof(*port));
	if(!port)return ENOMEM;
	port->function=function;
	port->refs=1;
	function->private=port;
	INIT_WORK(&port->work,storage_work);
	if(!(port->wq=alloc_ordered_workqueue("usb-storage",0)))goto fail;
	for(port->buffer_size=STORAGE_BUFFER;;port->buffer_size=STORAGE_BUFFER_MIN){
		for(unsigned i=0;i<2;i++)port->buffers[i]=malloc(port->buffer_size);
		if(port->buffers[0]&&port->buffers[1])break;
		if(port->buffer_size==STORAGE_BUFFER_MIN)goto fail;
		for(unsigned i=0;i<2;i++){free(port->buffers[i]);port->buffers[i]=NULL;}
	}
	for(unsigned i=0;i<2;i++){
		if(!(port->requests[i]=usb_ep_alloc_request(function->endpoints[i])))goto fail;
		port->requests[i]->context=port;
		port->requests[i]->complete=storage_complete;
	}
	if(function->endpoint_count==4&&storage_uas_bind(port))goto fail;
	return 0;
fail:
	storage_unbind(function);
	return ENOMEM;
}

static const usb_function_endpoint storage_endpoints[]={
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_function_driver ums_driver={
	.name="ums",.order=60,.interface_count=1,.optional=true,
	.exclusive_group="storage",
	.endpoints=storage_endpoints,.endpoint_count=ARRAY_SIZE(storage_endpoints),
	.bind=storage_bind,.unbind=storage_unbind,.describe=storage_describe,
	.setup=storage_setup,.set_configuration=storage_configure,.set_interface=storage_alt,
	.endpoint_cleared=storage_endpoint_cleared,
	.disconnect=storage_disconnect,.reset=storage_disconnect,
};

REGISTER_USB_FUNCTION(usb_ums_function,&ums_driver);

static const usb_function_endpoint uas_endpoints[]={
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_function_driver uas_driver={
	.name="uas",.order=61,.interface_count=1,.optional=true,
	.exclusive_group="storage",
	.endpoints=uas_endpoints,.endpoint_count=ARRAY_SIZE(uas_endpoints),
	.bind=storage_bind,.unbind=storage_unbind,.describe=storage_describe,
	.setup=storage_setup,.set_configuration=storage_configure,.set_interface=storage_alt,
	.endpoint_cleared=storage_endpoint_cleared,
	.disconnect=storage_disconnect,.reset=storage_disconnect,
};

REGISTER_USB_FUNCTION(usb_uas_function,&uas_driver);
