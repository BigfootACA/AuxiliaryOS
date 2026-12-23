/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-uas"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include"storage.h"

#define UAS_DATA_DEPTH 2U
#define UAS_STATUS_DONE (1U<<UAS_DATA_DEPTH)
#define UAS_READ_DONE (UAS_STATUS_DONE<<1)

/* Data buffers of all tags together, the most one port ever holds. */
#define UAS_DATA_LIMIT (STORAGE_TAGS*UAS_DATA_DEPTH*(STORAGE_UAS_READ_BUFFER+STORAGE_BUFFER))

typedef struct uas_data_plan{
	unsigned depth;
	uint32_t chunk,read_chunk;
}uas_data_plan;

/*
 * Tried in order until one can be allocated. The last one needs a single
 * ordinary buffer per tag, shared by both directions.
 */
static const uas_data_plan uas_data_plans[]={
	{UAS_DATA_DEPTH,STORAGE_BUFFER,STORAGE_UAS_READ_BUFFER},
	{UAS_DATA_DEPTH,256U<<10,512U<<10},
	{UAS_DATA_DEPTH,STORAGE_BUFFER_MIN,2U*STORAGE_BUFFER_MIN},
	{1,STORAGE_BUFFER_MIN,STORAGE_BUFFER_MIN},
};
static_assert(UAS_DATA_LIMIT==48U<<20,"UAS data buffer limit");

typedef struct storage_uas_slot{
	struct storage_uas*uas;
	storage_command command;
	storage_command read_command;
	work_struct read_work;
	storage_lun*pin;
	usb_request*data[2][UAS_DATA_DEPTH],*status;
	uint8_t*shared;
	uint8_t cdb[16];
	uint64_t sequence,submitted;
	size_t read_size;
	unsigned read_index;
	unsigned tag,lun,events,ready,head,count;
	bool active,started,status_pending,parallel,reading;
}storage_uas_slot;

typedef struct storage_uas{
	storage_port*port;
	work_struct work;
	usb_request*command,*response;
	usb_endpoint_descriptor descriptors[4];
	usb_ss_endpoint_comp_descriptor companions[4];
	storage_uas_slot slots[STORAGE_TAGS];
	storage_lun*pending_pin;
	const uas_data_plan*plan;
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
	slot->submitted=0;slot->ready=0;slot->head=0;slot->count=0;
	slot->reading=false;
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

static void uas_slot_event(usb_ep*ep,usb_request*req){
	storage_uas_slot*slot=req->context;
	storage_uas*uas=slot->uas;
	unsigned event=0;
	if(!__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE)||
	   !__atomic_load_n(&slot->active,__ATOMIC_ACQUIRE))return;
	if(uas_cancelled(uas,req))return;
	if(req==slot->status)event=UAS_STATUS_DONE;
	else{
		unsigned dir=!(ep->address&USB_DIR_IN);
		for(unsigned i=0;i<UAS_DATA_DEPTH;i++)if(slot->data[dir][i]==req){
			event=1U<<i;
			break;
		}
	}
	if(!event)return;
	__atomic_fetch_or(&slot->events,event,__ATOMIC_RELEASE);
	queue_work(uas->port->wq,&uas->work);
}

static void uas_slot_complete(usb_ep*ep,usb_request*req){
	storage_port*port=((storage_uas_slot*)req->context)->uas->port;
	uas_slot_event(ep,req);
	storage_port_put(port);
}

static void uas_control_complete(usb_ep*ep,usb_request*req){
	storage_uas*uas=req->context;
	storage_port*port=uas->port;
	(void)ep;
	if(__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE)&&!uas_cancelled(uas,req)){
		__atomic_fetch_or(&uas->events,req==uas->command?1U:2U,__ATOMIC_RELEASE);
		queue_work(port->wq,&uas->work);
	}
	storage_port_put(port);
}

static int uas_queue(storage_uas*uas,unsigned ep,usb_request*req,size_t length,unsigned stream){
	if(!__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE))return ESHUTDOWN;
	req->length=length;req->stream_id=stream;
	req->zero=false;req->short_not_ok=false;
	__atomic_add_fetch(&uas->port->refs,1,__ATOMIC_RELAXED);
	int r=usb_ep_queue(uas->port->function->endpoints[ep],req);
	if(r)storage_port_put(uas->port);
	return r;
}

static int uas_queue_command(storage_uas*uas){
	return uas_queue(uas,3,uas->command,64,0);
}

static void uas_read_work(work_struct*work){
	storage_uas_slot*slot=container_of_work(work,storage_uas_slot,read_work);
	storage_uas*uas=slot->uas;
	(void)storage_scsi_read(&slot->read_command,slot->data[0][slot->read_index]->buf,slot->read_size);
	if(__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE)&&
	   __atomic_load_n(&slot->active,__ATOMIC_ACQUIRE)){
		__atomic_fetch_or(&slot->events,UAS_READ_DONE,__ATOMIC_RELEASE);
		queue_work(uas->port->wq,&uas->work);
	}
}

static int uas_next(storage_uas_slot*slot){
	storage_command*cmd=&slot->command;
	unsigned ep=cmd->direction==STORAGE_IN?0:1;
	const uas_data_plan*plan=slot->uas->plan;
	while(!cmd->status&&slot->submitted<cmd->length&&slot->count<plan->depth){
		unsigned index=(slot->head+slot->count)%plan->depth;
		usb_request*req=slot->data[ep][index];
		size_t size=MIN(cmd->length-slot->submitted,plan->chunk);
		if(!ep){
			if(slot->reading)return 0;
			slot->reading=true;
			slot->read_command=*cmd;
			slot->read_index=index;
			slot->read_size=MIN(cmd->length-slot->submitted,plan->read_chunk);
			return queue_work(slot->uas->port->uas_read_wq,&slot->read_work)?0:EIO;
		}
		int r=uas_queue(slot->uas,ep,req,size,slot->tag);
		if(r)return r;
		slot->submitted+=size;
		slot->count++;
	}
	if(!slot->count&&!slot->reading&&!slot->status_pending&&(cmd->status||cmd->done==cmd->length)){
		size_t size=storage_uas_status(cmd,slot->tag,slot->status->buf);
		slot->status_pending=true;
		return uas_queue(slot->uas,2,slot->status,size,slot->tag);
	}
	return 0;
}

static int uas_dequeue(usb_request*req){
	if(!req||!req->queued)return 0;
	int r=usb_ep_dequeue(req->ep,req);
	return r?:req->queued?EBUSY:0;
}

static int uas_cancel(storage_uas_slot*slot){
	int r;
	__atomic_store_n(&slot->active,false,__ATOMIC_RELEASE);
	cancel_work_sync(&slot->read_work);
	for(unsigned ep=0;ep<2;ep++)for(unsigned i=0;i<UAS_DATA_DEPTH;i++)
		if((r=uas_dequeue(slot->data[ep][i])))return r;
	if((r=uas_dequeue(slot->status)))return r;
	uas_slot_release(slot);
	return 0;
}

static int uas_response(storage_uas*uas,unsigned tag,unsigned code){
	uint8_t*buffer=uas->response->buf;
	memzero(buffer,8);
	buffer[0]=4;
	storage_put_be(buffer+2,tag,2);
	buffer[7]=code;
	return uas_queue(uas,2,uas->response,8,tag);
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
		storage_control_update();
	}
	return uas_response(uas,tag,code);
}

static int uas_command(storage_uas*uas){
	const uint8_t*p=uas->command->buf,*cdb;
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
	/* Only simple block I/O may pass through the scheduler together. */
	slot->parallel=!(p[4]&7U)&&(cdb[0]==0x28||cdb[0]==0x2a||cdb[0]==0x88||cdb[0]==0x8a);
	slot->pin=uas->command_pending?uas->pending_pin:uas_pin_lun(lun);
	uas->pending_pin=NULL;uas->command_pending=false;
	__atomic_store_n(&slot->active,true,__ATOMIC_RELEASE);
	return uas_queue_command(uas);
}

static int uas_schedule(storage_uas*uas){
	bool busy=false;
	for(;;){
		storage_uas_slot*next=NULL;
		for(unsigned i=0;i<STORAGE_TAGS;i++){
			storage_uas_slot*slot=&uas->slots[i];
			if(!slot->active)continue;
			if(slot->started){
				if(!slot->parallel)return 0;
				busy=true;
			}else if(!next||slot->sequence<next->sequence)next=slot;
		}
		if(!next||(busy&&!next->parallel))return 0;
		next->started=true;
		storage_scsi_begin_reserved(&next->command,next->lun,next->cdb,16,&next->pin);
		uas_pin_release(&next->pin);
		if(next->cdb[0]==0x1b||next->cdb[0]==0x1e)storage_control_update();
		int r=uas_next(next);
		if(r||!next->parallel)return r;
	}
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
		if(done&UAS_STATUS_DONE){
			if(slot->status->status)r=slot->status->status;
			else uas_slot_release(slot);
		}else if(done){
			unsigned ep=slot->command.direction==STORAGE_IN?0:1;
			slot->ready|=done&~UAS_READ_DONE;
			while(slot->count&&(slot->ready&(1U<<slot->head))){
				usb_request*req=slot->data[ep][slot->head];
				if(req->status){r=req->status;break;}
				if(req->actual!=req->length){r=EPROTO;break;}
				if(ep&&!slot->command.status)
					(void)storage_scsi_write(&slot->command,req->buf,req->actual);
				slot->ready&=~(1U<<slot->head);
				slot->head=(slot->head+1U)%uas->plan->depth;
				slot->count--;
			}
			if(!r&&(done&UAS_READ_DONE)){
				slot->reading=false;
				slot->command=slot->read_command;
				if(!slot->command.status){
					usb_request*req=slot->data[0][slot->read_index];
					r=uas_queue(uas,0,req,slot->read_size,slot->tag);
					if(!r){slot->submitted+=slot->read_size;slot->count++;}
				}
			}
			if(!r)r=uas_next(slot);
		}
	}
	if(!r&&(events&2U))r=uas->response->status?:uas_queue_command(uas);
	if(!r&&((events&1U)||uas->command_pending))r=uas_command(uas);
	if(!r)r=uas_schedule(uas);
	if(r&&r!=ESHUTDOWN&&__atomic_load_n(&uas->online,__ATOMIC_ACQUIRE)){
		log_warn("UAS transport failed: %s",strerror(r));uas_failure(uas);
	}
}

static int uas_alloc_request(usb_ep*ep,usb_request**request,size_t size,
	usb_request_complete_fn complete,void*context){
	usb_request*req=*request=usb_ep_alloc_request(ep);
	if(!req)return errno?:ENOMEM;
	req->complete=complete;
	req->context=context;
	if(!size)return 0;
	if(ep->ops->alloc_buffer)return ep->ops->alloc_buffer(ep,req,size);
	req->buf=malloc(size);
	return req->buf?0:ENOMEM;
}

/* A request the controller still owns stays where it is. */
static void uas_free_request(usb_request**request,bool own_buffer){
	usb_request*req=*request;
	if(!req||req->queued)return;
	if(own_buffer&&!req->ep->ops->alloc_buffer)free(req->buf);
	usb_ep_free_request(req->ep,req);
	*request=NULL;
}

static void uas_free_data(storage_uas*uas){
	for(unsigned i=0;i<STORAGE_TAGS;i++){
		storage_uas_slot*slot=&uas->slots[i];
		for(unsigned ep=0;ep<2;ep++)for(unsigned j=0;j<UAS_DATA_DEPTH;j++)
			uas_free_request(&slot->data[ep][j],!slot->shared);
		if(!slot->data[0][0]&&!slot->data[1][0]){free(slot->shared);slot->shared=NULL;}
	}
}

static int uas_alloc_plan(storage_uas*uas,const uas_data_plan*plan){
	bool shared=plan==&uas_data_plans[ARRAY_SIZE(uas_data_plans)-1U];
	int r;
	for(unsigned i=0;i<STORAGE_TAGS;i++){
		storage_uas_slot*slot=&uas->slots[i];
		if(shared&&!(slot->shared=malloc(plan->read_chunk)))return ENOMEM;
		for(unsigned ep=0;ep<2;ep++)for(unsigned j=0;j<plan->depth;j++){
			size_t size=shared?0:ep?plan->chunk:plan->read_chunk;
			r=uas_alloc_request(uas->port->function->endpoints[ep],&slot->data[ep][j],size,
				uas_slot_complete,slot);
			if(r)return r;
			if(shared)slot->data[ep][j]->buf=slot->shared;
			else if(!ep)slot->data[ep][j]->max_segment=plan->chunk;
		}
	}
	return 0;
}

static int uas_alloc_data(storage_uas*uas){
	int r=ENOMEM;
	uas_free_data(uas);
	for(unsigned i=0;i<STORAGE_TAGS;i++)for(unsigned ep=0;ep<2;ep++)
		for(unsigned j=0;j<UAS_DATA_DEPTH;j++)if(uas->slots[i].data[ep][j])return EBUSY;
	for(unsigned i=0;i<ARRAY_SIZE(uas_data_plans);i++){
		uas->plan=&uas_data_plans[i];
		if(!(r=uas_alloc_plan(uas,uas->plan))){
			if(i)log_warn("UAS data buffers reduced to %u x %u KiB per tag",
				uas->plan->depth,uas->plan->chunk>>10);
			return 0;
		}
		uas_free_data(uas);
	}
	return r;
}

int storage_uas_stop(storage_port*port){
	storage_uas*uas=port->uas;
	int r=0;
	if(!uas)return 0;
	__atomic_store_n(&uas->online,false,__ATOMIC_RELEASE);
	cancel_work_sync(&uas->work);
	for(unsigned i=0;i<STORAGE_TAGS;i++)cancel_work_sync(&uas->slots[i].read_work);
	/* The status and command pipes may be left over from an earlier binding. */
	for(unsigned i=port->uas_active?0:2;i<4;i++){
		usb_ep*ep=port->function->endpoints[i];
		int e=ep->enabled?usb_ep_disable(ep):0;
		if(!r)r=e;
	}
	cancel_work_sync(&uas->work);
	for(unsigned i=0;i<STORAGE_TAGS;i++)uas_slot_release(&uas->slots[i]);
	uas_pin_release(&uas->pending_pin);
	uas->command_pending=false;
	__atomic_store_n(&uas->events,0,__ATOMIC_RELEASE);
	/* Stay active so that the next stop disables the endpoints again. */
	if(r)return r;
	port->uas_active=false;
	/* Nothing is held while no host has the UAS interface selected. */
	uas_free_data(uas);
	return 0;
}

int storage_uas_configure(storage_port*port){
	storage_uas*uas=port->uas;
	int r;
	if(!storage_uas_supported(port,port->function->gadget->speed))return ENOTSUP;
	port->uas_active=true;
	if((r=uas_alloc_data(uas)))goto fail;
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
			.bMaxBurst=i<2?port->function->endpoints[i]->maxburst_limit:0,
			.bmAttributes=i==3?0:STORAGE_STREAM_EXP,
		};
		if((r=usb_ep_enable(port->function->endpoints[i],d,c)))goto fail;
	}
	__atomic_store_n(&uas->online,true,__ATOMIC_RELEASE);
	if(!(r=uas_queue_command(uas)))return 0;
fail:
	(void)storage_uas_stop(port);
	return r;
}

/* Only once the controller holds none of the requests. */
void storage_uas_free(storage_port*port){
	storage_uas*uas=port->uas;
	if(!uas)return;
	uas_free_data(uas);
	for(unsigned i=0;i<STORAGE_TAGS;i++)uas_free_request(&uas->slots[i].status,true);
	uas_free_request(&uas->command,true);
	uas_free_request(&uas->response,true);
	free(uas);port->uas=NULL;
}

int storage_uas_bind(storage_port*port){
	storage_uas*uas=zalloc(sizeof(*uas));
	usb_ep**eps=port->function->endpoints;
	int r;
	if(!uas)return ENOMEM;
	/* The port owns the state from here on, also when this fails. */
	port->uas=uas;uas->port=port;
	INIT_WORK(&uas->work,uas_work);
	for(unsigned i=0;i<STORAGE_TAGS;i++)INIT_WORK(&uas->slots[i].read_work,uas_read_work);
	if(!(port->uas_read_wq=alloc_workqueue("usb-uas-read",0,STORAGE_TAGS)))return ENOMEM;
	if((r=uas_alloc_request(eps[3],&uas->command,64,uas_control_complete,uas)))return r;
	if((r=uas_alloc_request(eps[2],&uas->response,8,uas_control_complete,uas)))return r;
	for(unsigned i=0;i<STORAGE_TAGS;i++){
		storage_uas_slot*slot=&uas->slots[i];
		slot->uas=uas;slot->tag=i+1U;
		/* Data buffers wait for the host to select the interface. */
		if((r=uas_alloc_request(eps[2],&slot->status,34,uas_slot_complete,slot)))return r;
	}
	return 0;
}
