// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-accessory"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/workqueue.h>
#include<kernel/usb/usb-composite.h>

#define ACCESSORY_GET_PROTOCOL 51U
#define ACCESSORY_SEND_STRING 52U
#define ACCESSORY_START 53U
#define ACCESSORY_STRING_COUNT 6U
#define ACCESSORY_STRING_SIZE 256U
#define ACCESSORY_MAX_PACKET 1024U
#define ACCESSORY_BUFFER_SIZE 16384U
#define ACCESSORY_PATH "/kernel/usb/gadget/accessory"

enum accessory_phase{
	ACCESSORY_IDLE,ACCESSORY_PROBE,ACCESSORY_START_ACK,
	ACCESSORY_QUEUED,ACCESSORY_SWITCHING,ACCESSORY_ACTIVE,
};

enum accessory_direction{ACCESSORY_OUT,ACCESSORY_IN};

typedef struct accessory_io{
	usb_request*request;
	void*buffer;
	size_t actual;
	int status;
	bool pending,ready;
}accessory_io;

typedef struct accessory_port{
	usb_function*function;
	spinlock lock;
	work_struct switch_work;
	enum accessory_phase phase;
	bool online;
	int64_t generation;
	unsigned string_index;
	unsigned control_epoch,string_epoch;
	uint8_t*control;
	char strings[ACCESSORY_STRING_COUNT][ACCESSORY_STRING_SIZE];
	accessory_io io[2];
	usb_endpoint_descriptor descriptors[2];
	usb_ss_endpoint_comp_descriptor companion;
}accessory_port;

static mutex accessory_lock=mutex_initiator("usb-accessory");
static accessory_port*accessory_bound;
static int64_t accessory_generation;

static void accessory_clear(accessory_port*port,enum accessory_phase phase){
	port->phase=phase;
	port->control_epoch++;
	memzero(port->strings,sizeof(port->strings));
}

static bool accessory_identity(usb_function*function,uint16_t*vendor,uint16_t*product){
	accessory_port*port=function->private;
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	bool active=port->phase==ACCESSORY_ACTIVE;
	spinlock_unlock_irqrestore(&port->lock,flags);
	if(active){*vendor=0x18d1;*product=0x2d00;}
	return active;
}

static usb_endpoint_descriptor accessory_endpoint(usb_ep*ep,usb_speed speed){
	return (usb_endpoint_descriptor){
		.bLength=sizeof(usb_endpoint_descriptor),.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=ep->address,.bmAttributes=USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize=usb_cpu_to_le16(speed>=USB_SPEED_SUPER?ACCESSORY_MAX_PACKET:speed==USB_SPEED_HIGH?512:64),
	};
}

static int accessory_describe(usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length){
	accessory_port*port=function->private;
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	bool active=port->phase==ACCESSORY_ACTIVE;
	spinlock_unlock_irqrestore(&port->lock,flags);
	const usb_interface_descriptor interface={
		.bLength=sizeof(interface),.bDescriptorType=USB_DT_INTERFACE,
		.bInterfaceNumber=usb_function_interface(function,0),.bNumEndpoints=active?2:0,
		.bInterfaceClass=USB_CLASS_VENDOR_SPEC,.bInterfaceSubClass=0xff,
	};
	*length=sizeof(interface)+(active?2*sizeof(usb_endpoint_descriptor):0);
	if(capacity<*length)return ENOSPC;
	memcpy(buffer,&interface,sizeof(interface));
	if(other_speed)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	if(active)for(unsigned i=0;i<2;i++){
		usb_endpoint_descriptor desc=accessory_endpoint(function->endpoints[i],speed);
		memcpy((uint8_t*)buffer+sizeof(interface)+i*sizeof(desc),&desc,sizeof(desc));
	}
	return 0;
}

static bool accessory_activate(usb_function*function,bool active){
	accessory_port*port=function->private;
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	bool ready=port->phase==ACCESSORY_SWITCHING;
	if(active){if(ready)port->phase=ACCESSORY_ACTIVE;}
	else accessory_clear(port,ACCESSORY_IDLE);
	spinlock_unlock_irqrestore(&port->lock,flags);
	return ready;
}

static void accessory_switch(work_struct*work){
	accessory_port*port=container_of(work,accessory_port,switch_work);
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	bool start=port->phase==ACCESSORY_QUEUED;
	if(start)port->phase=ACCESSORY_SWITCHING;
	spinlock_unlock_irqrestore(&port->lock,flags);
	if(start){
		int r=usb_composite_reenumerate(port->function,accessory_activate);
		if(r){
			flags=spinlock_lock_irqsave(&port->lock);
			if(port->phase==ACCESSORY_SWITCHING)accessory_clear(port,ACCESSORY_IDLE);
			spinlock_unlock_irqrestore(&port->lock,flags);
			log_warn("accessory re-enumeration failed: %s",strerror(r));
		}
	}
}

static void accessory_started(usb_ep*ep,usb_request*request){
	accessory_port*port=request->context;
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	(void)ep;
	if(port->phase==ACCESSORY_START_ACK){
		port->phase=request->status?ACCESSORY_PROBE:ACCESSORY_QUEUED;
		if(!request->status)schedule_work(&port->switch_work);
	}
	spinlock_unlock_irqrestore(&port->lock,flags);
}

static void accessory_string(usb_ep*ep,usb_request*request){
	accessory_port*port=request->context;
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	size_t actual=request->actual;
	(void)ep;
	if(port->phase==ACCESSORY_PROBE&&port->control_epoch==port->string_epoch){
		char*string=port->strings[port->string_index];
		string[0]=0;
		if(!request->status&&actual==request->length&&actual&&
		   memchr(port->control,0,actual)==port->control+actual-1)
			memcpy(string,port->control,actual);
	}
	spinlock_unlock_irqrestore(&port->lock,flags);
}

static int accessory_setup(usb_function*function,const usb_ctrlrequest*request){
	accessory_port*port=function->private;
	uint16_t value=usb_get_le16(&request->wValue),index=usb_get_le16(&request->wIndex);
	uint16_t length=usb_get_le16(&request->wLength);
	usb_request_complete_fn complete=NULL;
	bool input=request->bRequestType==(USB_DIR_IN|USB_TYPE_VENDOR);
	uintn_t flags;
	int r=EINVAL;
	if(request->bRequest<ACCESSORY_GET_PROTOCOL||request->bRequest>ACCESSORY_START)return ENOTSUP;
	if(value)return EINVAL;
	flags=spinlock_lock_irqsave(&port->lock);
	if(port->phase!=ACCESSORY_IDLE&&port->phase!=ACCESSORY_PROBE)goto out;
	switch(request->bRequest){
		case ACCESSORY_GET_PROTOCOL:
			if(!input||index||length!=2)break;
			accessory_clear(port,ACCESSORY_PROBE);
			port->control[0]=1;port->control[1]=0;
			r=0;
			break;
		case ACCESSORY_SEND_STRING:
			if(input||index>=ACCESSORY_STRING_COUNT||!length||length>ACCESSORY_STRING_SIZE||
			   port->phase!=ACCESSORY_PROBE)break;
			port->strings[index][0]=0;
			port->string_index=index;
			port->string_epoch=port->control_epoch;
			complete=accessory_string;
			r=0;
			break;
		case ACCESSORY_START:
			if(input||index||length||port->phase!=ACCESSORY_PROBE||
			   !port->strings[0][0]||!port->strings[1][0])break;
			port->phase=ACCESSORY_START_ACK;
			complete=accessory_started;
			r=0;
			break;
		default:r=ENOTSUP;
	}
out:
	spinlock_unlock_irqrestore(&port->lock,flags);
	if(r)return r;
	r=usb_composite_ep0_queue(function,port->control,length,complete,port);
	if(r){
		flags=spinlock_lock_irqsave(&port->lock);
		if(port->phase==ACCESSORY_START_ACK)port->phase=ACCESSORY_PROBE;
		if(request->bRequest==ACCESSORY_GET_PROTOCOL&&port->phase==ACCESSORY_PROBE)
			accessory_clear(port,ACCESSORY_IDLE);
		spinlock_unlock_irqrestore(&port->lock,flags);
	}
	return r;
}

static void accessory_bulk_complete(usb_ep*ep,usb_request*request){
	accessory_port*port=request->context;
	bool input=(ep->address&USB_DIR_IN)!=0;
	accessory_io*io=&port->io[input?ACCESSORY_IN:ACCESSORY_OUT];
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	io->pending=false;
	if(port->online){
		io->actual=request->actual;
		io->status=request->status;
		if(input&&!io->status&&io->actual!=request->length)io->status=EREMOTEIO;
		io->ready=true;
	}
	spinlock_unlock_irqrestore(&port->lock,flags);
}

static int accessory_stop(accessory_port*port){
	usb_function*function=port->function;
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	int error=0;
	port->online=false;
	for(unsigned i=0;i<2;i++){
		port->io[i].ready=false;
		port->io[i].status=0;
	}
	spinlock_unlock_irqrestore(&port->lock,flags);
	for(unsigned i=0;i<2;i++)if(function->endpoints[i]->enabled){
		int r=usb_ep_disable(function->endpoints[i]);
		if(r&&!error)error=r;
	}
	return error;
}

static int accessory_configure(usb_function*function,uint8_t configuration){
	accessory_port*port=function->private;
	usb_speed speed=function->gadget->speed;
	uintn_t flags;
	int r;
	mutex_lock_uninterruptible(&accessory_lock);
	r=accessory_stop(port);
	flags=spinlock_lock_irqsave(&port->lock);
	bool active=port->phase==ACCESSORY_ACTIVE;
	bool busy=port->io[0].pending||port->io[1].pending;
	spinlock_unlock_irqrestore(&port->lock,flags);
	if(r||!configuration||!active)goto out;
	if(busy){r=EBUSY;goto out;}
	for(unsigned i=0;i<2;i++){
		port->descriptors[i]=accessory_endpoint(function->endpoints[i],speed);
		r=usb_ep_enable(function->endpoints[i],&port->descriptors[i],
			speed>=USB_SPEED_SUPER?&port->companion:NULL);
		if(r){(void)accessory_stop(port);goto out;}
	}
	flags=spinlock_lock_irqsave(&port->lock);
	port->generation=++accessory_generation;
	port->online=true;
	spinlock_unlock_irqrestore(&port->lock,flags);
out:
	mutex_unlock(&accessory_lock);
	return r;
}

static void accessory_link_down(usb_function*function,bool disconnect){
	accessory_port*port=function->private;
	uintn_t flags;
	mutex_lock_uninterruptible(&accessory_lock);
	flags=spinlock_lock_irqsave(&port->lock);
	/* Keep the handshake across our own pullup cycle. */
	bool soft=disconnect&&port->phase==ACCESSORY_SWITCHING&&
		!__atomic_load_n(&function->gadget->connected,__ATOMIC_RELAXED);
	if(!soft&&(disconnect||port->phase!=ACCESSORY_ACTIVE))
		accessory_clear(port,ACCESSORY_IDLE);
	spinlock_unlock_irqrestore(&port->lock,flags);
	(void)accessory_stop(port);
	mutex_unlock(&accessory_lock);
}

static void accessory_disconnect(usb_function*function){accessory_link_down(function,true);}
static void accessory_reset(usb_function*function){accessory_link_down(function,false);}

static void accessory_release(accessory_port*port){
	for(unsigned i=0;i<2;i++){
		if(port->io[i].request)usb_ep_free_request(port->function->endpoints[i],port->io[i].request);
		free(port->io[i].buffer);
	}
	free(port->control);
	free(port);
}

static int accessory_bind(usb_function*function){
	accessory_port*port=zalloc(sizeof(*port));
	if(!port)return ENOMEM;
	port->function=function;
	port->companion=(usb_ss_endpoint_comp_descriptor){
		.bLength=sizeof(port->companion),.bDescriptorType=USB_DT_SS_ENDPOINT_COMP,
	};
	spinlock_init(&port->lock);
	INIT_WORK(&port->switch_work,accessory_switch);
	if(!(port->control=malloc(ACCESSORY_STRING_SIZE)))goto fail;
	for(unsigned i=0;i<2;i++){
		accessory_io*io=&port->io[i];
		if(!(io->buffer=malloc(i==ACCESSORY_IN?ACCESSORY_BUFFER_SIZE:ACCESSORY_MAX_PACKET))||
		   !(io->request=usb_ep_alloc_request(function->endpoints[i])))goto fail;
		io->request->buf=io->buffer;
		io->request->complete=accessory_bulk_complete;
		io->request->context=port;
	}
	function->private=port;
	mutex_lock_uninterruptible(&accessory_lock);
	accessory_bound=port;
	mutex_unlock(&accessory_lock);
	return 0;
fail:
	accessory_release(port);
	return ENOMEM;
}

static void accessory_unbind(usb_function*function){
	accessory_port*port=function->private;
	(void)cancel_work_sync(&port->switch_work);
	mutex_lock_uninterruptible(&accessory_lock);
	accessory_bound=NULL;
	mutex_unlock(&accessory_lock);
	accessory_release(port);
}

static const usb_function_endpoint accessory_endpoints[]={
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_function_driver accessory_driver={
	.name="accessory",.order=70,.interface_count=1,.optional=true,.standalone=true,
	.endpoints=accessory_endpoints,.endpoint_count=ARRAY_SIZE(accessory_endpoints),
	.bind=accessory_bind,.unbind=accessory_unbind,.describe=accessory_describe,
	.device_setup=accessory_setup,.device_identity=accessory_identity,
	.set_configuration=accessory_configure,.disconnect=accessory_disconnect,.reset=accessory_reset,
};

REGISTER_USB_FUNCTION(usb_accessory_function,&accessory_driver);

static int accessory_reply(ipcbus_kcall*call,ipcbus_writer*w){
	const void*data;
	size_t length;
	int r=ipcbus_writer_finish(w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	return r;
}

static int accessory_info(ipcbus_kcall*call,void*private){
	static const char*const names[]={"manufacturer","model","description","version","uri","serial"};
	char strings[ACCESSORY_STRING_COUNT][ACCESSORY_STRING_SIZE]={0};
	ipcbus_writer w;
	int64_t generation=0;
	bool armed,online=false,transmitting=false;
	int tx_error=0,r;
	(void)private;
	mutex_lock_uninterruptible(&accessory_lock);
	accessory_port*port=accessory_bound;
	armed=port!=NULL;
	if(port){
		uintn_t flags=spinlock_lock_irqsave(&port->lock);
		online=port->online&&port->phase==ACCESSORY_ACTIVE;
		if(online){
			generation=port->generation;
			transmitting=port->io[ACCESSORY_IN].pending;
			tx_error=port->io[ACCESSORY_IN].status;
			memcpy(strings,port->strings,sizeof(strings));
		}
		spinlock_unlock_irqrestore(&port->lock,flags);
	}
	mutex_unlock(&accessory_lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"armed");ipcbus_write_bool(&w,armed);
	ipcbus_write_key(&w,"online");ipcbus_write_bool(&w,online);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"transmitting");ipcbus_write_bool(&w,transmitting);
	ipcbus_write_key(&w,"tx_error");ipcbus_write_int(&w,tx_error);
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		ipcbus_write_key(&w,names[i]);ipcbus_write_string(&w,strings[i]);
	}
	ipcbus_write_map_end(&w);
	r=accessory_reply(call,&w);
	ipcbus_writer_fini(&w);
	return -r;
}

/* Serialize submissions with link teardown; giveback may happen inside queue. */
static int accessory_submit(accessory_port*port,unsigned direction,size_t length){
	accessory_io*io=&port->io[direction];
	usb_request*request=io->request;
	request->length=length;
	request->zero=direction==ACCESSORY_IN;
	int r=usb_ep_queue(port->function->endpoints[direction],request);
	if(r){
		uintn_t flags=spinlock_lock_irqsave(&port->lock);
		io->pending=false;
		io->status=r;
		spinlock_unlock_irqrestore(&port->lock,flags);
	}
	return r;
}

static int accessory_transfer(ipcbus_kcall*call,bool transmit){
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t generation;
	const void*data=NULL;
	size_t length=0;
	int r=ENOTCONN;
	if(!ipcbus_view_int(ipcbus_view_get(request,"generation"),&generation)||generation<1)return -EINVAL;
	if(transmit){
		data=ipcbus_view_blob(ipcbus_view_get(request,"data"),&length);
		if(!data||!length)return -EINVAL;
		if(length>ACCESSORY_BUFFER_SIZE)return -EMSGSIZE;
	}
	mutex_lock_uninterruptible(&accessory_lock);
	accessory_port*port=accessory_bound;
	if(!port)goto out;
	unsigned direction=transmit?ACCESSORY_IN:ACCESSORY_OUT;
	accessory_io*io=&port->io[direction];
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	if(!port->online||port->phase!=ACCESSORY_ACTIVE)r=ENOTCONN;
	else if(generation!=port->generation)r=ESTALE;
	else if(io->pending)r=EAGAIN;
	else if(!transmit&&io->ready){
		length=io->actual;
		r=io->status;
		if(r)io->ready=false;
		spinlock_unlock_irqrestore(&port->lock,flags);
		if(!r){
			ipcbus_writer w;
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_blob(&w,io->buffer,length);
			r=accessory_reply(call,&w);
			ipcbus_writer_fini(&w);
			if(!r){
				flags=spinlock_lock_irqsave(&port->lock);
				io->ready=false;
				spinlock_unlock_irqrestore(&port->lock,flags);
			}
		}
		goto out;
	}else{
		io->pending=true;
		io->ready=false;
		io->status=0;
		r=0;
	}
	spinlock_unlock_irqrestore(&port->lock,flags);
	if(!r){
		if(transmit)memcpy(io->buffer,data,length);
		/* One OUT packet completes even if the host ends on a packet boundary. */
		r=accessory_submit(port,direction,transmit?length:port->function->endpoints[direction]->maxpacket);
		if(!r&&!transmit)r=EAGAIN;
	}
out:
	mutex_unlock(&accessory_lock);
	return -r;
}

static int accessory_send(ipcbus_kcall*call,void*private){
	(void)private;
	return accessory_transfer(call,true);
}

static int accessory_receive(ipcbus_kcall*call,void*private){
	(void)private;
	return accessory_transfer(call,false);
}

static void accessory_control_init(void){
	ipcbus_kmethod*info=NULL,*send=NULL,*receive=NULL;
	int r=ipcbus_kmethod_create_group(ACCESSORY_PATH,"Info",0,0,0600,accessory_info,NULL,&info);
	if(!r)r=ipcbus_kmethod_create_group(ACCESSORY_PATH,"Send",0,0,0600,accessory_send,NULL,&send);
	if(!r)r=ipcbus_kmethod_create_group(ACCESSORY_PATH,"Receive",0,0,0600,accessory_receive,NULL,&receive);
	if(!r)return;
	ipcbus_kmethod_destroy(receive);
	ipcbus_kmethod_destroy(send);
	ipcbus_kmethod_destroy(info);
	log_error("accessory control failed: %s",strerror(r));
}

REGISTER_TASK_INIT(accessory_control_init);
