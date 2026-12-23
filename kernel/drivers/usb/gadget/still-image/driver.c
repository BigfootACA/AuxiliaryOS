// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-still-image"
#include<defines.h>
#include<aux/usb-still-image.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/memory.h>
#include<kernel/task/task.h>
#include<kernel/task/wait-event.h>
#include<kernel/usb/usb-composite.h>

enum{BULK_OUT,BULK_IN,EVENT_IN,ENDPOINTS};
enum{PTP_RESET=0x66,PTP_GET_DEVICE_STATUS=0x67,PTP_OK=0x2001,PTP_BUSY=0x2019};

typedef struct still_image_io{
	usb_request*request;
	void*buffer;
	int status;
	size_t actual;
	bool pending,done;
}still_image_io;

typedef struct still_image{
	usb_endpoint_descriptor desc[ENDPOINTS];
	usb_ss_endpoint_comp_descriptor comp[ENDPOINTS];
	still_image_io io[2];
	usb_function*function;
	bool active,mtp;
}still_image;

static mutex state_lock=mutex_initiator("usb-image-state");
static mutex read_lock=mutex_initiator("usb-image-read");
static mutex write_lock=mutex_initiator("usb-image-write");
static wait_queue changed=wait_queue_initiator("usb-image-change");
static const usb_function_driver mtp;
static still_image*instance;
static int64_t generation=1;
static unsigned activity;

static void notify_io(void){
	__atomic_add_fetch(&activity,1,__ATOMIC_RELEASE);
	wait_queue_wake_all(&changed);
}

static void connection_gone(uint64_t bus,void*private){
	(void)bus;(void)private;
	wait_queue_wake_all(&changed);
}

static void io_complete(usb_ep*ep,usb_request*request){
	still_image_io*io=request->context;
	(void)ep;
	io->status=request->status;
	io->actual=request->actual;
	__atomic_store_n(&io->done,true,__ATOMIC_RELEASE);
	notify_io();
}

static bool io_done(still_image_io*io){
	return __atomic_load_n(&io->done,__ATOMIC_ACQUIRE);
}

static int queue_io(still_image*state,unsigned index,size_t size,bool last){
	still_image_io*io=&state->io[index];
	usb_request*request=io->request;
	int r;
	__atomic_store_n(&io->done,false,__ATOMIC_RELAXED);
	request->length=size;
	request->zero=last;
	r=usb_ep_queue(state->function->endpoints[index],request);
	io->pending=!r;
	return r;
}

static const usb_function_endpoint requirements[]={
	{USB_DIR_OUT,USB_ENDPOINT_XFER_BULK},
	{USB_DIR_IN,USB_ENDPOINT_XFER_BULK},
	{USB_DIR_IN,USB_ENDPOINT_XFER_INT},
};

static void endpoint_descriptors(usb_function*function,usb_speed speed,
	usb_endpoint_descriptor*desc,usb_ss_endpoint_comp_descriptor*comp){
	unsigned packet=speed>=USB_SPEED_SUPER?1024:speed==USB_SPEED_HIGH?512:64;
	for(unsigned i=0;i<ENDPOINTS;i++){
		bool event=i==EVENT_IN;
		desc[i]=(usb_endpoint_descriptor){
			.bLength=sizeof(desc[i]),.bDescriptorType=USB_DT_ENDPOINT,
			.bEndpointAddress=function->endpoints[i]->address,
			.bmAttributes=requirements[i].type,
			.wMaxPacketSize=usb_cpu_to_le16(event?28:packet),
			.bInterval=event?(speed>=USB_SPEED_HIGH?9:10):0,
		};
		comp[i]=(usb_ss_endpoint_comp_descriptor){
			.bLength=sizeof(comp[i]),.bDescriptorType=USB_DT_SS_ENDPOINT_COMP,
			.wBytesPerInterval=usb_cpu_to_le16(event?28:0),
		};
	}
}

static int describe(usb_function*function,usb_speed speed,bool other,
	void*buffer,size_t capacity,size_t*length){
	usb_endpoint_descriptor desc[ENDPOINTS];
	usb_ss_endpoint_comp_descriptor comp[ENDPOINTS];
	usb_interface_descriptor interface={
		.bLength=sizeof(interface),.bDescriptorType=USB_DT_INTERFACE,
		.bInterfaceNumber=usb_function_interface(function,0),
		.bNumEndpoints=ENDPOINTS,.bInterfaceClass=USB_CLASS_STILL_IMAGE,
		.bInterfaceSubClass=1,.bInterfaceProtocol=1,
	};
	uint8_t*out=buffer;
	bool super;
	size_t size;
	if(other)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	super=speed>=USB_SPEED_SUPER;
	size=sizeof(interface)+ENDPOINTS*(sizeof(desc[0])+(super?sizeof(comp[0]):0));
	if(capacity<size)return ENOSPC;
	endpoint_descriptors(function,speed,desc,comp);
	memcpy(out,&interface,sizeof(interface));out+=sizeof(interface);
	for(unsigned i=0;i<ENDPOINTS;i++){
		memcpy(out,&desc[i],sizeof(desc[i]));out+=sizeof(desc[i]);
		if(super){memcpy(out,&comp[i],sizeof(comp[i]));out+=sizeof(comp[i]);}
	}
	*length=size;
	return 0;
}

static int disable(still_image*state){
	int first=0;
	state->active=false;
	generation=generation==INT64_MAX?1:generation+1;
	for(unsigned i=ENDPOINTS;i>0;i--){
		int r=usb_ep_disable(state->function->endpoints[i-1]);
		if(r&&!first)first=r;
	}
	for(unsigned i=0;i<ARRAY_SIZE(state->io);i++){
		still_image_io*io=&state->io[i];
		if(io->pending&&!io_done(io))first=first?:EBUSY;
		else io->pending=false;
	}
	notify_io();
	return first;
}

static int configure(usb_function*function,uint8_t config){
	still_image*state=function->private;
	int r;
	if(config>1)return EINVAL;
	mutex_lock_uninterruptible(&state_lock);
	r=disable(state);
	if(!r&&config){
		usb_speed speed=function->gadget->speed;
		endpoint_descriptors(function,speed,state->desc,state->comp);
		for(unsigned i=0;i<ENDPOINTS;i++){
			r=usb_ep_enable(function->endpoints[i],&state->desc[i],
				speed>=USB_SPEED_SUPER?&state->comp[i]:NULL);
			if(r)break;
		}
		if(r)(void)disable(state);
		else state->active=true;
	}
	mutex_unlock(&state_lock);
	return r;
}

static int setup(usb_function*function,const usb_ctrlrequest*request){
	static uint16_t status[2];
	still_image*state=function->private;
	bool busy;
	if(usb_get_le16(&request->wValue)||
	   usb_get_le16(&request->wIndex)!=usb_function_interface(function,0))return EINVAL;
	switch(request->bRequest){
	case PTP_RESET:
		if(request->bRequestType!=(USB_TYPE_CLASS|USB_RECIP_INTERFACE)||
		   usb_get_le16(&request->wLength))return EINVAL;
		return configure(function,1);
	case PTP_GET_DEVICE_STATUS:
		if(request->bRequestType!=(USB_DIR_IN|USB_TYPE_CLASS|USB_RECIP_INTERFACE)||
		   usb_get_le16(&request->wLength)<sizeof(status))return EINVAL;
		mutex_lock_uninterruptible(&state_lock);
		busy=state->io[BULK_IN].pending&&!io_done(&state->io[BULK_IN]);
		mutex_unlock(&state_lock);
		status[0]=usb_cpu_to_le16(sizeof(status));
		status[1]=usb_cpu_to_le16(busy?PTP_BUSY:PTP_OK);
		return usb_composite_ep0_queue(function,status,sizeof(status),NULL,NULL);
	default:return ENOTSUP;
	}
}

static void free_state(still_image*state){
	for(unsigned i=0;i<ARRAY_SIZE(state->io);i++){
		if(state->io[i].request)
			usb_ep_free_request(state->function->endpoints[i],state->io[i].request);
		free(state->io[i].buffer);
	}
	free(state);
}

static int bind(usb_function*function){
	still_image*state=zalloc(sizeof(*state));
	int r=ENOMEM;
	if(!state)return ENOMEM;
	state->function=function;
	state->mtp=function->driver==&mtp;
	for(unsigned i=0;i<ARRAY_SIZE(state->io);i++){
		still_image_io*io=&state->io[i];
		io->buffer=memalign(PAGE_SIZE,USB_STILL_IMAGE_CHUNK);
		if(!io->buffer)goto fail;
		io->request=usb_ep_alloc_request(function->endpoints[i]);
		if(!io->request)goto fail;
		io->request->buf=io->buffer;
		io->request->context=io;
		io->request->complete=io_complete;
	}
	mutex_lock_uninterruptible(&state_lock);
	if(instance)r=EBUSY;
	else{instance=state;function->private=state;r=0;}
	mutex_unlock(&state_lock);
	if(!r)return 0;
fail:
	free_state(state);
	return r;
}

static void unbind(usb_function*function){
	still_image*state=function->private;
	mutex_lock_uninterruptible(&state_lock);
	instance=NULL;
	function->private=NULL;
	if(disable(state)){
		/* The controller may still own DMA requests. */
		log_error("failed to drain still image endpoints");
		state=NULL;
	}
	mutex_unlock(&state_lock);
	if(state)free_state(state);
}

static int reply_read(ipcbus_kcall*call,still_image*state,const void*data,size_t size){
	ipcbus_writer w;
	const void*reply;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"active");ipcbus_write_bool(&w,state&&state->active);
	ipcbus_write_key(&w,"mtp");ipcbus_write_bool(&w,state&&state->mtp);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,data,size);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&reply,&len);
	if(!r)r=ipcbus_kcall_reply(call,reply,len);
	ipcbus_writer_fini(&w);
	return r;
}

static int read_locked(ipcbus_kcall*call,int64_t epoch){
	still_image*state=instance;
	still_image_io*io;
	int r;
	if(epoch!=generation)return reply_read(call,state,NULL,0);
	if(!state||!state->active)return -EAGAIN;
	io=&state->io[BULK_OUT];
	if(!io->pending){
		r=queue_io(state,BULK_OUT,USB_STILL_IMAGE_CHUNK,false);
		if(r)return r;
	}
	if(!io_done(io))return -EAGAIN;
	if(io->status){io->pending=false;return io->status;}
	r=reply_read(call,state,io->buffer,io->actual);
	if(!r)io->pending=false;
	return r;
}

static int write_locked(int64_t epoch,const void*bytes,size_t size,bool last,bool*submitted){
	still_image*state=instance;
	still_image_io*io;
	int r;
	if(epoch!=generation||!state||!state->active)return ESHUTDOWN;
	io=&state->io[BULK_IN];
	if(io->pending){
		if(!io_done(io))return -EAGAIN;
		io->pending=false;
		if(*submitted)return io->status?:((io->actual==size)?0:EIO);
	}
	if(size)memcpy(io->buffer,bytes,size);
	r=queue_io(state,BULK_IN,size,last&&size);
	if(r)return r;
	*submitted=true;
	return -EAGAIN;
}

static int transfer(ipcbus_kcall*call,void*private){
	ipcbus_view req=ipcbus_kcall_request(call);
	bool send=private!=NULL,last=false,submitted=false;
	mutex*operation=send?&write_lock:&read_lock;
	ipcbus_kwatch*watch=NULL;
	const void*bytes=NULL;
	size_t size=0;
	int64_t epoch;
	uid_t uid;
	int r;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return -EACCES;
	if(ipcbus_kcall_nfiles(call)||ipcbus_view_type(req)!=IPCBUS_TYPE_MAP||
	   ipcbus_view_count(req)!=(send?3U:1U)||
	   !ipcbus_view_int(ipcbus_view_get(req,"generation"),&epoch)||epoch<0)return -EINVAL;
	if(send){
		bytes=ipcbus_view_blob(ipcbus_view_get(req,"data"),&size);
		if(!epoch||!bytes||size>USB_STILL_IMAGE_CHUNK||
		   !ipcbus_view_bool(ipcbus_view_get(req,"last"),&last)||(!last&&!size))return -EINVAL;
	}
	r=mutex_lock(operation);
	if(r)return -r;
	do{
		unsigned before=__atomic_load_n(&activity,__ATOMIC_ACQUIRE);
		mutex_lock_uninterruptible(&state_lock);
		r=send?write_locked(epoch,bytes,size,last,&submitted):read_locked(call,epoch);
		mutex_unlock(&state_lock);
		if(r!=-EAGAIN)break;
		if(!watch&&ipcbus_kcall_bus(call)){
			r=ipcbus_kcall_watch_bus(call,connection_gone,NULL,&watch);
			if(r)break;
		}
		r=wait_event(&changed,__atomic_load_n(&activity,__ATOMIC_ACQUIRE)!=before||
			ipcbus_kcall_cancelled(call));
		if(ipcbus_kcall_cancelled(call))r=ECANCELED;
	}while(!r);
	mutex_unlock(operation);
	ipcbus_kwatch_cancel(watch);
	return -r;
}

static void still_image_control_init(void){
	ipcbus_kmethod*read=NULL,*write=NULL;
	static bool send;
	int r=ipcbus_kmethod_create_group(USB_STILL_IMAGE_PATH,"Receive",IPCBUS_REG_SECRET,0,0700,transfer,NULL,&read);
	if(!r)r=ipcbus_kmethod_create_group(USB_STILL_IMAGE_PATH,"Send",IPCBUS_REG_SECRET,0,0700,transfer,&send,&write);
	if(r){
		ipcbus_kmethod_destroy(read);
		log_error("register still image IPC: %s",strerror(r));
	}
}
REGISTER_TASK_INIT(still_image_control_init);

static const usb_os_descriptor mtp_os={.compatible_id="MTP"};
static const usb_function_driver mtp={
	.name="mtp",.order=90,.interface_count=1,.endpoints=requirements,.endpoint_count=ENDPOINTS,
	.os=&mtp_os,.optional=true,.exclusive_group="still-image",.bind=bind,.unbind=unbind,
	.describe=describe,.setup=setup,.set_configuration=configure,
};
static const usb_function_driver ptp={
	.name="ptp",.order=91,.interface_count=1,.endpoints=requirements,.endpoint_count=ENDPOINTS,
	.optional=true,.exclusive_group="still-image",.bind=bind,.unbind=unbind,
	.describe=describe,.setup=setup,.set_configuration=configure,
};
REGISTER_USB_FUNCTION(mtp,(&mtp));
REGISTER_USB_FUNCTION(ptp,(&ptp));
