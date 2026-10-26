/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-uas"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include"storage.h"

typedef struct storage_uas_slot{
	struct storage_uas*uas;
	storage_command command;
	storage_lun*pin;
	usb_request*requests[3];
	uint8_t*buffer;
	uint8_t status[34],cdb[16];
	uint64_t sequence;
	unsigned tag,lun,events;
	bool active,started,status_pending;
}storage_uas_slot;

typedef struct storage_uas{
	storage_port*port;
	work_struct work;
	usb_request*command,*response;
	usb_endpoint_descriptor descriptors[4];
	usb_ss_endpoint_comp_descriptor companions[4];
	storage_uas_slot slots[STORAGE_TAGS];
	storage_lun*pending_pin;
	uint8_t command_buffer[64],response_buffer[8];
	uint64_t sequence;
	unsigned events;
	bool online,command_pending;
}storage_uas;

static int uas_lun(const uint8_t*p,unsigned*lun){
	if(p[0]||p[1]>=STORAGE_LUNS)return EINVAL;
	for(unsigned i=2;i<8;i++)if(p[i])return EINVAL;
	*lun=p[1];
	return 0;
}

int storage_uas_decode(const void*data,size_t length,unsigned streams,
	unsigned*lun,unsigned*tag,const uint8_t**cdb){
	const uint8_t*p=data;
	if(!p||length!=32||p[0]!=1||p[1]||p[5]||p[6]||p[7]||
	   (p[4]&~7U)||(p[4]&7U)>2U||uas_lun(p+8,lun))return EPROTO;
	*tag=storage_be(p+2,2);
	if(!*tag||*tag>MIN(streams,STORAGE_TAGS))return EPROTO;
	*cdb=p+16;
	return 0;
}

size_t storage_uas_status(const storage_command*cmd,unsigned tag,void*buffer){
	uint8_t*p=buffer;
	memzero(p,34);
	p[0]=3;
	storage_put_be(p+2,tag,2);
	p[6]=cmd->status;
	if(!cmd->status)return 16;
	storage_put_be(p+14,18,2);
	memcpy(p+16,cmd->sense,18);
	return 34;
}

unsigned storage_uas_streams(usb_function*function){
	unsigned streams=USB_MAX_STREAMS;
	for(unsigned i=0;i<3;i++){
		unsigned exponent=function->endpoints[i]->max_streams;
		streams=MIN(streams,exponent>=8U?USB_MAX_STREAMS:1U<<exponent);
	}
	return streams;
}

bool storage_uas_supported(storage_port*port,usb_speed speed){
	return port->uas&&speed>=USB_SPEED_SUPER&&storage_uas_streams(port->function)>=STORAGE_TAGS;
}

static storage_lun*uas_pin_lun(unsigned id){
	mutex_lock_uninterruptible(&storage_lock);
	storage_lun*lun=id<STORAGE_LUNS&&storage_luns[id].used?&storage_luns[id]:NULL;
	if(lun&&!lun->loading&&!lun->removing)lun->users++;
	else lun=NULL;
	mutex_unlock(&storage_lock);
	return lun;
}

static void uas_pin_release(storage_lun**pin){
	mutex_lock_uninterruptible(&storage_lock);
	if(*pin){(*pin)->users--;*pin=NULL;}
	mutex_unlock(&storage_lock);
}

static void uas_slot_release(storage_uas_slot*slot){
	__atomic_store_n(&slot->active,false,__ATOMIC_RELEASE);
	storage_scsi_end(&slot->command);
	uas_pin_release(&slot->pin);
	slot->started=false;slot->status_pending=false;
	__atomic_store_n(&slot->events,0,__ATOMIC_RELEASE);
}

static void uas_failure(storage_uas*uas){
	__atomic_store_n(&uas->online,false,__ATOMIC_RELEASE);
	for(unsigned i=0;i<4;i++)(void)usb_ep_set_halt(uas->port->function->endpoints[i],true);
}

static bool uas_cancelled(storage_uas*uas,usb_request*req){
	if(req->status!=ESHUTDOWN&&req->status!=ECONNRESET&&req->status!=ECANCELED)return false;
	__atomic_store_n(&uas->online,false,__ATOMIC_RELEASE);
	return true;
}

static void uas_slot_complete(usb_ep*ep,usb_request*req){
	storage_uas_slot*slot=req->context;
	storage_uas*uas=slot->uas;
	(void)ep;
	if(!__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE)||
	   !__atomic_load_n(&slot->active,__ATOMIC_ACQUIRE))return;
	if(uas_cancelled(uas,req))return;
	__atomic_fetch_or(&slot->events,req==slot->requests[2]?2U:1U,__ATOMIC_RELEASE);
	queue_work(uas->port->wq,&uas->work);
}

static void uas_control_complete(usb_ep*ep,usb_request*req){
	storage_uas*uas=req->context;
	(void)ep;
	if(!__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE))return;
	if(uas_cancelled(uas,req))return;
	__atomic_fetch_or(&uas->events,req==uas->command?1U:2U,__ATOMIC_RELEASE);
	queue_work(uas->port->wq,&uas->work);
}

static int uas_queue(storage_uas*uas,unsigned ep,usb_request*req,void*buffer,size_t length,unsigned stream){
	if(!__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE))return ESHUTDOWN;
	req->buf=buffer;req->length=length;req->stream_id=stream;
	req->zero=false;req->short_not_ok=false;
	return usb_ep_queue(uas->port->function->endpoints[ep],req);
}

static int uas_queue_command(storage_uas*uas){
	return uas_queue(uas,3,uas->command,uas->command_buffer,sizeof(uas->command_buffer),0);
}

static int uas_next(storage_uas_slot*slot){
	storage_command*cmd=&slot->command;
	size_t size;
	unsigned ep;
	if(cmd->status||cmd->done==cmd->length){
		size=storage_uas_status(cmd,slot->tag,slot->status);
		slot->status_pending=true;
		return uas_queue(slot->uas,2,slot->requests[2],slot->status,size,slot->tag);
	}
	size=MIN(cmd->length-cmd->done,STORAGE_BUFFER);
	ep=cmd->direction==STORAGE_IN?0:1;
	if(!ep&&storage_scsi_read(cmd,slot->buffer,size))return uas_next(slot);
	return uas_queue(slot->uas,ep,slot->requests[ep],slot->buffer,size,slot->tag);
}

static int uas_cancel(storage_uas_slot*slot){
	usb_function*function=slot->uas->port->function;
	int r;
	__atomic_store_n(&slot->active,false,__ATOMIC_RELEASE);
	for(unsigned i=0;i<3;i++)if(slot->requests[i]->queued){
		r=usb_ep_dequeue(function->endpoints[i],slot->requests[i]);
		if(r||slot->requests[i]->queued)return r?:EBUSY;
	}
	uas_slot_release(slot);
	return 0;
}

static int uas_response(storage_uas*uas,unsigned tag,unsigned code){
	memzero(uas->response_buffer,sizeof(uas->response_buffer));
	uas->response_buffer[0]=4;
	storage_put_be(uas->response_buffer+2,tag,2);
	uas->response_buffer[7]=code;
	return uas_queue(uas,2,uas->response,uas->response_buffer,8,tag);
}

static int uas_task(storage_uas*uas,const uint8_t*p,size_t length,unsigned tag){
	unsigned lun=0,task=storage_be(p+6,2),code=0;
	if(length!=16||p[1]||p[5]||uas_lun(p+8,&lun))return uas_response(uas,tag,2);
	mutex_lock_uninterruptible(&storage_lock);
	bool exists=storage_luns[lun].used;
	mutex_unlock(&storage_lock);
	if(!exists&&p[4]!=0x10)return uas_response(uas,tag,9);
	if(p[4]!=1&&p[4]!=2&&p[4]!=4&&p[4]!=8&&p[4]!=0x10&&p[4]!=0x40)
		return uas_response(uas,tag,4);
	for(unsigned i=0;i<STORAGE_TAGS;i++){
		storage_uas_slot*slot=&uas->slots[i];
		if(!slot->active||p[4]==0x40)continue;
		if(p[4]!=0x10&&slot->lun!=lun)continue;
		if(p[4]==1&&slot->tag!=task)continue;
		if(uas_cancel(slot))return EIO;
	}
	if(p[4]==8||p[4]==0x10){
		mutex_lock_uninterruptible(&storage_lock);
		for(unsigned i=0;i<STORAGE_LUNS;i++)if(storage_luns[i].used&&(p[4]==0x10||i==lun)){
			storage_luns[i].attention=true;
			storage_luns[i].sense=0x062900;
			storage_luns[i].prevent=false;
		}
		mutex_unlock(&storage_lock);
	}
	return uas_response(uas,tag,code);
}

static int uas_command(storage_uas*uas){
	const uint8_t*p=uas->command_buffer,*cdb;
	size_t length=uas->command->actual;
	unsigned tag,lun,limit;
	int r;
	if(uas->command->status)return uas->command->status;
	if(length<4)return EPROTO;
	tag=storage_be(p+2,2);
	limit=storage_uas_streams(uas->port->function);
	if(!tag||tag>STORAGE_TAGS||tag>limit)return EPROTO;
	if(p[0]==5)return uas_task(uas,p,length,tag);
	if((r=storage_uas_decode(p,length,limit,&lun,&tag,&cdb)))return uas_response(uas,tag,2);
	storage_uas_slot*slot=&uas->slots[tag-1U];
	if(slot->active){
		/* The host may reuse a tag before its status callback is handled. */
		if(slot->status_pending){
			if(!uas->command_pending)uas->pending_pin=uas_pin_lun(lun);
			uas->command_pending=true;
			return 0;
		}
		if(uas_cancel(slot))return EIO;
		return uas_response(uas,tag,10);
	}
	slot->lun=lun;
	slot->sequence=++uas->sequence;
	memcpy(slot->cdb,cdb,16);
	slot->pin=uas->command_pending?uas->pending_pin:uas_pin_lun(lun);
	uas->pending_pin=NULL;uas->command_pending=false;
	__atomic_store_n(&slot->active,true,__ATOMIC_RELEASE);
	return uas_queue_command(uas);
}

static int uas_schedule(storage_uas*uas){
	storage_uas_slot*next=NULL;
	for(unsigned i=0;i<STORAGE_TAGS;i++){
		storage_uas_slot*slot=&uas->slots[i];
		if(!slot->active)continue;
		if(slot->started)return 0;
		if(!next||slot->sequence<next->sequence)next=slot;
	}
	if(!next)return 0;
	/* FIFO execution also provides the barrier required by ordered tasks. */
	next->started=true;
	storage_scsi_begin_reserved(&next->command,next->lun,next->cdb,16,&next->pin);
	uas_pin_release(&next->pin);
	return uas_next(next);
}

static void uas_work(work_struct*work){
	storage_uas*uas=container_of_work(work,storage_uas,work);
	unsigned events=__atomic_exchange_n(&uas->events,0,__ATOMIC_ACQ_REL);
	int r=0;
	if(!__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE))return;
	for(unsigned i=0;i<STORAGE_TAGS&&!r;i++){
		storage_uas_slot*slot=&uas->slots[i];
		unsigned done=__atomic_exchange_n(&slot->events,0,__ATOMIC_ACQ_REL);
		if(!slot->active)continue;
		if(done&2U){
			if(slot->requests[2]->status)r=slot->requests[2]->status;
			else uas_slot_release(slot);
		}else if(done&1U){
			unsigned ep=slot->command.direction==STORAGE_IN?0:1;
			usb_request*req=slot->requests[ep];
			if(req->status)r=req->status;
			else if(req->actual!=req->length)r=EPROTO;
			else{
				if(ep)(void)storage_scsi_write(&slot->command,slot->buffer,req->actual);
				r=uas_next(slot);
			}
		}
	}
	if(!r&&(events&2U))r=uas->response->status?:uas_queue_command(uas);
	if(!r&&((events&1U)||uas->command_pending))r=uas_command(uas);
	if(!r)r=uas_schedule(uas);
	if(r&&r!=ESHUTDOWN&&__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE)){
		log_warn("UAS transport failed: %s",strerror(r));uas_failure(uas);
	}
	storage_control_update();
}

void storage_uas_stop(storage_port*port){
	storage_uas*uas=port->uas;
	if(!uas)return;
	__atomic_store_n(&uas->online,false,__ATOMIC_RELEASE);
	cancel_work_sync(&uas->work);
	if(port->uas_active)for(unsigned i=0;i<4;i++)
		(void)usb_ep_disable(port->function->endpoints[i]);
	cancel_work_sync(&uas->work);
	for(unsigned i=0;i<STORAGE_TAGS;i++)uas_slot_release(&uas->slots[i]);
	uas_pin_release(&uas->pending_pin);
	uas->command_pending=false;
	__atomic_store_n(&uas->events,0,__ATOMIC_RELEASE);
	port->uas_active=false;
}

int storage_uas_configure(storage_port*port){
	storage_uas*uas=port->uas;
	int r;
	if(!storage_uas_supported(port,port->function->gadget->speed))return ENOTSUP;
	port->uas_active=true;
	for(unsigned i=0;i<4;i++){
		usb_endpoint_descriptor*d=&uas->descriptors[i];
		usb_ss_endpoint_comp_descriptor*c=&uas->companions[i];
		*d=(usb_endpoint_descriptor){
			.bLength=sizeof(*d),.bDescriptorType=USB_DT_ENDPOINT,
			.bEndpointAddress=port->function->endpoints[i]->address,
			.bmAttributes=USB_ENDPOINT_XFER_BULK,.wMaxPacketSize=usb_cpu_to_le16(1024),
		};
		*c=(usb_ss_endpoint_comp_descriptor){
			.bLength=sizeof(*c),.bDescriptorType=USB_DT_SS_ENDPOINT_COMP,
			.bmAttributes=i==3?0:STORAGE_STREAM_EXP,
		};
		if((r=usb_ep_enable(port->function->endpoints[i],d,c)))goto fail;
	}
	__atomic_store_n(&uas->online,true,__ATOMIC_RELEASE);
	if(!(r=uas_queue_command(uas)))return 0;
fail:
	storage_uas_stop(port);
	return r;
}

void storage_uas_unbind(storage_port*port){
	storage_uas*uas=port->uas;
	usb_function*function=port->function;
	if(!uas)return;
	storage_uas_stop(port);
	for(unsigned i=0;i<STORAGE_TAGS;i++){
		for(unsigned ep=0;ep<3;ep++)if(uas->slots[i].requests[ep])
			usb_ep_free_request(function->endpoints[ep],uas->slots[i].requests[ep]);
		free(uas->slots[i].buffer);
	}
	if(uas->command)usb_ep_free_request(function->endpoints[3],uas->command);
	if(uas->response)usb_ep_free_request(function->endpoints[2],uas->response);
	free(uas);port->uas=NULL;
}

int storage_uas_bind(storage_port*port){
	storage_uas*uas=zalloc(sizeof(*uas));
	if(!uas)return ENOMEM;
	port->uas=uas;uas->port=port;
	INIT_WORK(&uas->work,uas_work);
	if(!(uas->command=usb_ep_alloc_request(port->function->endpoints[3])))goto fail;
	if(!(uas->response=usb_ep_alloc_request(port->function->endpoints[2])))goto fail;
	uas->command->context=uas;uas->command->complete=uas_control_complete;
	uas->response->context=uas;uas->response->complete=uas_control_complete;
	for(unsigned i=0;i<STORAGE_TAGS;i++){
		storage_uas_slot*slot=&uas->slots[i];
		slot->uas=uas;slot->tag=i+1U;
		if(!(slot->buffer=malloc(STORAGE_BUFFER)))goto fail;
		for(unsigned ep=0;ep<3;ep++){
			if(!(slot->requests[ep]=usb_ep_alloc_request(port->function->endpoints[ep])))goto fail;
			slot->requests[ep]->context=slot;slot->requests[ep]->complete=uas_slot_complete;
		}
	}
	return 0;
fail:
	storage_uas_unbind(port);
	return ENOMEM;
}
