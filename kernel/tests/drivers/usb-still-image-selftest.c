// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-still-image-test"
#include<defines.h>
#include<aux/usb-still-image.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/usb-composite.h>

static unsigned passed,failed;

static void check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}

typedef struct image_model{
	usb_gadget gadget;
	usb_ep ep[4];
	device dev;
	char previous[CMDLINE_VALUE_MAX];
	uint8_t rx[32],tx[128],control[128];
	size_t nrx,ntx,ncontrol;
	completion queued;
	usb_request*pending;
	bool zlp,defer;
}image_model;

static int model_enable(usb_ep*ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp){
	(void)ep;(void)desc;(void)comp;
	return 0;
}

static int model_disable(usb_ep*ep){
	image_model*m=ep->gadget->controller_data;
	usb_request*pending=m->pending;
	if(pending&&pending->ep==ep){
		m->pending=NULL;
		usb_gadget_giveback_request(ep,pending,ESHUTDOWN,0);
	}
	return 0;
}

static int model_queue(usb_ep*ep,usb_request*req){
	image_model*m=ep->gadget->controller_data;
	size_t n=req->length;
	switch(ep->address){
	case 0:
		if(n>sizeof(m->control))return EMSGSIZE;
		memcpy(m->control,req->buf,n);
		m->ncontrol=n;
		break;
	case 1:
		if(!m->nrx)return EAGAIN;
		n=MIN(n,m->nrx);
		memcpy(req->buf,m->rx,n);
		m->nrx=0;
		break;
	case USB_DIR_IN|1:
		if(m->defer){
			m->pending=req;
			complete(&m->queued);
			return 0;
		}
		if(n>sizeof(m->tx))return EMSGSIZE;
		memcpy(m->tx,req->buf,n);
		m->ntx=n;
		m->zlp=req->zero;
		break;
	default:return EINVAL;
	}
	usb_gadget_giveback_request(ep,req,0,n);
	return 0;
}

static int model_dequeue(usb_ep*ep,usb_request*req){
	image_model*m=ep->gadget->controller_data;
	if(m->pending!=req)return ENOENT;
	m->pending=NULL;
	usb_gadget_giveback_request(ep,req,ECONNRESET,0);
	return 0;
}

static const usb_ep_ops model_ep_ops={
	.enable=model_enable,.disable=model_disable,.queue=model_queue,.dequeue=model_dequeue,
};
static int model_pullup(usb_gadget*g,bool active){(void)g;(void)active;return 0;}
static int model_start(usb_gadget*g,usb_gadget_driver*d){(void)g;(void)d;return 0;}
static int model_stop(usb_gadget*g){(void)g;return 0;}
static const usb_gadget_ops model_ops={.pullup=model_pullup,.udc_start=model_start,.udc_stop=model_stop};

static void model_init(image_model*m){
	static const char*const names[]={"ep0","ep1out","ep1in","ep2in"};
	memcpy(m->dev.id,"still-image-model",sizeof("still-image-model"));
	completion_init(&m->queued,"still-image-queued");
	m->gadget=(usb_gadget){
		.name="still-image-model",.ops=&model_ops,.controller_data=m,
		.ep0=&m->ep[0],.endpoints=&m->ep[1],.max_speed=USB_SPEED_SUPER,
	};
	for(unsigned i=0;i<ARRAY_SIZE(m->ep);i++){
		m->ep[i]=(usb_ep){
			.name=names[i],.ops=&model_ep_ops,.gadget=&m->gadget,.maxpacket_limit=1024,
			.address=i>1?USB_DIR_IN|(i-1):i,
			.next=i&&i+1<ARRAY_SIZE(m->ep)?&m->ep[i+1]:NULL,
			.caps={.type_control=i==0,.type_bulk=i==1||i==2,.type_int=i==3,
				.dir_in=i!=1,.dir_out=i<=1},
		};
	}
}

static int control(image_model*m,uint8_t type,uint8_t request,uint16_t value,uint16_t index,uint16_t len){
	usb_ctrlrequest ctrl={
		.bRequestType=type,.bRequest=request,.wValue=usb_cpu_to_le16(value),
		.wIndex=usb_cpu_to_le16(index),.wLength=usb_cpu_to_le16(len),
	};
	uint8_t reply[16];
	size_t n=0;
	bool internal=false;
	m->ncontrol=0;
	return usb_gadget_dispatch_setup(&m->gadget,&ctrl,reply,sizeof(reply),&n,&internal);
}

static int bus_call(ipcbus_kconn*conn,bool send,int64_t epoch,const void*data,size_t bytes,
	void*reply,size_t capacity,size_t*len){
	ipcbus_writer w;
	const void*request;
	size_t size,reply_len;
	int r,status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,epoch);
	if(send){
		ipcbus_write_key(&w,"last");ipcbus_write_bool(&w,true);
		ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,data,bytes);
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&request,&size);
	if(!r)r=ipcbus_kconn_call(conn,USB_STILL_IMAGE_PATH,send?"Send":"Receive",
		request,size,reply,capacity,len?:&reply_len,&status,1000);
	ipcbus_writer_fini(&w);
	return r?:-status;
}

static bool receive_image(ipcbus_kconn*conn,int64_t epoch,int64_t*next,bool mtp,bool active,
	const void*data,size_t expected){
	uint64_t reply[32];
	size_t len=0,n=0;
	bool found_mtp,found_active;
	if(bus_call(conn,false,epoch,NULL,0,reply,sizeof(reply),&len))return false;
	ipcbus_view view=ipcbus_view_root(reply,len,NULL);
	const void*bulk=ipcbus_view_blob(ipcbus_view_get(view,"data"),&n);
	return ipcbus_view_int(ipcbus_view_get(view,"generation"),next)&&*next>0&&
		ipcbus_view_bool(ipcbus_view_get(view,"mtp"),&found_mtp)&&found_mtp==mtp&&
		ipcbus_view_bool(ipcbus_view_get(view,"active"),&found_active)&&found_active==active&&
		bulk&&n==expected&&(!n||!memcmp(bulk,data,n));
}

typedef struct pending_send{
	ipcbus_kconn*conn;
	int64_t epoch;
}pending_send;

static int send_pending(void*data){
	pending_send*tx=data;
	uint8_t packet[12]={0};
	return bus_call(tx->conn,true,tx->epoch,packet,sizeof(packet),NULL,0,NULL);
}

static bool reset_during_send(image_model*m,ipcbus_kconn*conn,int64_t epoch){
	pending_send tx={.conn=conn,.epoch=epoch};
	task*worker=task_create_kernel_ex("still-image-send",send_pending,&tx,TASK_PRIORITY_DEFAULT,false);
	int result;
	if(!worker||task_start(worker))return false;
	bool queued=!selftest_wait_completion(&m->queued);
	int r=control(m,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,0x66,0,0,0);
	if(r)(void)control(m,USB_DIR_OUT,USB_REQ_SET_CONFIGURATION,0,0,0);
	if(task_join(worker,&result))return false;
	return queued&&!r&&result==ESHUTDOWN;
}

static void test_transport(void){
	static const uint8_t payload[]={12,0,0,0,1,0,1,16,0,0,0,0};
	ipcbus_kconn*conn=NULL;
	image_model*m=zalloc(sizeof(*m));
	int64_t epoch=0,next;
	bool restore=false;
	check(m!=NULL,"allocate a model USB controller");
	if(!m)return;
	model_init(m);
	int r=usb_composite_get_functions(m->previous,sizeof(m->previous));
	if(!r){restore=true;r=usb_composite_set_functions("mtp");}
	if(!r)r=usb_add_gadget_udc(&m->dev,&m->gadget);
	if(r)log_error("model registration: %s",strerror(r));
	check(!r&&m->gadget.driver,"bind the MTP composition to the model UDC");
	if(r||!m->gadget.driver)goto out;
	m->gadget.speed=USB_SPEED_SUPER;
	usb_gadget_set_state(&m->gadget,USB_STATE_ADDRESS);
	check(!control(m,USB_DIR_IN,USB_REQ_GET_DESCRIPTOR,USB_DT_CONFIG<<8,0,128)&&
		m->ncontrol==57&&m->control[14]==USB_CLASS_STILL_IMAGE&&m->control[15]==1&&
		m->control[16]==1&&m->control[13]==3&&m->control[26]==USB_DT_SS_ENDPOINT_COMP,
		"enumerate the Still Image interface with three SuperSpeed endpoints");
	check(!control(m,USB_DIR_IN|USB_TYPE_VENDOR,1,0,4,128)&&m->ncontrol>=26&&
		!memcmp(m->control+18,"MTP",3),"advertise the MTP compatible ID");
	r=control(m,USB_DIR_OUT,USB_REQ_SET_CONFIGURATION,1,0,0);
	check(!r&&m->ep[1].enabled&&m->ep[2].enabled&&m->ep[3].enabled,"enable the bulk and event endpoints");
	if(r)goto out;
	r=ipcbus_kconn_create(65536,&conn);
	check(!r&&receive_image(conn,0,&epoch,true,true,NULL,0),"report the configured MTP generation");
	if(r||!epoch)goto out;
	memcpy(m->rx,payload,sizeof(payload));
	m->nrx=sizeof(payload);
	check(receive_image(conn,epoch,&next,true,true,payload,sizeof(payload))&&next==epoch,
		"deliver the host command over IPCBUS");
	check(!bus_call(conn,true,epoch,payload,sizeof(payload),NULL,0,NULL)&&m->ntx==sizeof(payload)&&
		m->zlp&&!memcmp(m->tx,payload,sizeof(payload)),"return bulk data through the selected IN endpoint");
	check(!control(m,USB_DIR_IN|USB_TYPE_CLASS|USB_RECIP_INTERFACE,0x67,0,0,4)&&
		m->ncontrol==4&&usb_get_le16(m->control)==4&&usb_get_le16(m->control+2)==0x2001,"read the PTP device status");
	check(control(m,USB_DIR_IN|USB_TYPE_CLASS|USB_RECIP_INTERFACE,0x67,0,0,3)==EINVAL,
		"reject a short PTP status request");
	m->defer=true;
	check(reset_during_send(m,conn,epoch),"PTP reset retires a pending bulk write");
	m->defer=false;
	check(receive_image(conn,epoch,&next,true,true,NULL,0)&&next!=epoch,"PTP reset invalidates the old generation");
	check(bus_call(conn,true,epoch,payload,sizeof(payload),NULL,0,NULL)==ESHUTDOWN,"reject writes from before reset");
	check(!usb_composite_set_functions("ptp"),"switch the model to PTP");
	m->gadget.speed=USB_SPEED_HIGH;
	usb_gadget_set_state(&m->gadget,USB_STATE_ADDRESS);
	check(!control(m,USB_DIR_OUT,USB_REQ_SET_CONFIGURATION,1,0,0)&&m->ep[1].maxpacket==512&&
		receive_image(conn,0,&epoch,false,true,NULL,0),"configure PTP with high-speed bulk packets");
	check(!control(m,USB_DIR_OUT,USB_REQ_SET_CONFIGURATION,0,0,0)&&!m->ep[1].enabled&&
		receive_image(conn,epoch,&next,false,false,NULL,0)&&next!=epoch,"disable endpoints and invalidate the session");
out:
	if(conn)ipcbus_kconn_destroy(conn);
	if(m->gadget.registered&&usb_del_gadget_udc(&m->gadget)){
		check(false,"remove the model controller");
		return;
	}
	if(restore)check(!usb_composite_set_functions(m->previous),"restore the original gadget selection");
	free(m);
}

static int still_image_selftest(void){
	passed=failed=0;
	check(!usb_composite_validate_functions("mtp"),"select the MTP function");
	check(!usb_composite_validate_functions("ptp"),"select the PTP function");
	check(usb_composite_validate_functions("mtp,ptp")==EBUSY,"reject simultaneous MTP and PTP");
	if(!failed)test_transport();
	log_info("USB still image selftest: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb_still_image,"usb-still-image","USB still image",still_image_selftest,SELFTEST_EXPLICIT);
