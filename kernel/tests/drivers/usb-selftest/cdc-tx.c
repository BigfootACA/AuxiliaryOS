/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/sync.h>
#include<kernel/usb/usb-composite.h>
#include"usb-selftest-private.h"

typedef struct cdc_tx_endpoint{
	usb_ep ep;
	usb_request*pending;
	usb_request*allocated;
	unsigned allocations,frees,attempts;
	int queue_error,enable_error;
}cdc_tx_endpoint;

typedef struct cdc_tx_fixture{
	cdc_tx_endpoint endpoints[3];
	usb_gadget gadget;
	usb_function function;
	net_device*dev;
	bool bound;
}cdc_tx_fixture;

static int cdc_tx_enable(usb_ep*ep,const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp){
	cdc_tx_endpoint*endpoint=ep->driver_data;
	(void)desc;(void)comp;
	return endpoint->enable_error;
}

static int cdc_tx_disable(usb_ep*ep){
	cdc_tx_endpoint*endpoint=ep->driver_data;
	usb_request*request=__atomic_exchange_n(&endpoint->pending,NULL,__ATOMIC_ACQ_REL);
	if(request)usb_gadget_giveback_request(ep,request,ESHUTDOWN,0);
	return 0;
}

static usb_request*cdc_tx_alloc(usb_ep*ep){
	cdc_tx_endpoint*endpoint=ep->driver_data;
	if(endpoint->allocated)return NULL;
	endpoint->allocated=zalloc(sizeof(usb_request));
	if(endpoint->allocated)endpoint->allocations++;
	return endpoint->allocated;
}

static void cdc_tx_free(usb_ep*ep,usb_request*request){
	cdc_tx_endpoint*endpoint=ep->driver_data;
	endpoint->allocated=NULL;
	endpoint->frees++;
	free(request);
}

static int cdc_tx_queue(usb_ep*ep,usb_request*request){
	cdc_tx_endpoint*endpoint=ep->driver_data;
	usb_request*expected=NULL;
	int r=__atomic_exchange_n(&endpoint->queue_error,0,__ATOMIC_ACQ_REL);
	__atomic_add_fetch(&endpoint->attempts,1,__ATOMIC_RELAXED);
	if(r)return r;
	return __atomic_compare_exchange_n(&endpoint->pending,&expected,request,false,
		__ATOMIC_RELEASE,__ATOMIC_RELAXED)?0:EBUSY;
}

static const usb_ep_ops cdc_tx_ops={
	.enable=cdc_tx_enable,.disable=cdc_tx_disable,.queue=cdc_tx_queue,
	.alloc_request=cdc_tx_alloc,.free_request=cdc_tx_free,
};

static usb_request*cdc_tx_wait(cdc_tx_endpoint*endpoint){
	usb_request*request;
	selftest_wait_loop("CDC TX publishes its pending USB request"){
		if((request=__atomic_load_n(&endpoint->pending,__ATOMIC_ACQUIRE)))return request;
		task_msleep(1);
	}
}

static void cdc_tx_complete(cdc_tx_endpoint*endpoint,int status){
	usb_request*request=__atomic_exchange_n(&endpoint->pending,NULL,__ATOMIC_ACQ_REL);
	if(request)usb_gadget_giveback_request(&endpoint->ep,request,status,status?0:request->length);
}

static bool cdc_tx_idle(net_device*dev){
	selftest_wait_loop("CDC TX queue has no running worker, pending packet or active submitter"){
		uintn_t tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
		uintn_t flags=spinlock_lock_irqsave(&dev->lock);
		bool idle=!dev->tx_queue_running&&!dev->tx_pending_packets&&!dev->tx_active;
		spinlock_unlock_irqrestore(&dev->lock,flags);
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		if(idle)return true;
		task_msleep(1);
	}
}

static bool cdc_tx_destroy(cdc_tx_fixture*fixture){
	bool clean=true;
	if(fixture->dev){
		int r=netdev_set_up(fixture->dev,false);
		check(!r,"drain CDC software transmit activity");
		if(r)clean=false;
	}
	if(fixture->bound){
		int r=fixture->function.driver->set_configuration(&fixture->function,0);
		check(!r,"disable CDC configuration before fixture cleanup");
		if(r)clean=false;
	}
	for(unsigned i=0;i<3;i++){
		cdc_tx_endpoint*endpoint=&fixture->endpoints[i];
		int r=usb_ep_disable(&endpoint->ep);
		check(!r,"disable every CDC fixture endpoint");
		if(r)clean=false;
		(void)cdc_tx_disable(&endpoint->ep);
		usb_request*request=endpoint->allocated;
		bool empty=!__atomic_load_n(&endpoint->pending,__ATOMIC_ACQUIRE)&&
			(!request||(!request->queued&&!request->completion_tracked));
		check(empty,"retire CDC pending requests and callbacks before unbind");
		if(!empty)clean=false;
	}
	if(!clean)return false;
	if(fixture->bound)fixture->function.driver->unbind(&fixture->function);
	check(!fixture->function.private,"retire CDC function state before freeing the fixture");
	if(fixture->function.private)return false;
	for(unsigned i=0;i<3;i++){
		cdc_tx_endpoint*endpoint=&fixture->endpoints[i];
		bool freed=!endpoint->allocated&&endpoint->allocations==endpoint->frees;
		check(freed,"free every CDC fixture request exactly once");
		if(!freed)clean=false;
	}
	if(!clean)return false;
	if(fixture->dev)netdev_put(fixture->dev);
	free(fixture);
	return true;
}

static int cdc_tx_start(cdc_tx_fixture*fixture){
	usb_function*function=&fixture->function;
	int r=function->driver->set_configuration(function,1);
	if(!r)r=function->driver->set_interface(function,3,1);
	if(!r)r=netdev_set_up(fixture->dev,true);
	return r;
}

static cdc_tx_fixture*cdc_tx_new(const char*name,const char*netname,bool start){
	cdc_tx_fixture*fixture=zalloc(sizeof(*fixture));
	check(fixture,"allocate CDC transmit fixture");
	if(!fixture)return NULL;
	fixture->gadget.speed=USB_SPEED_HIGH;
	fixture->function=(usb_function){.gadget=&fixture->gadget,.endpoint_count=3,.first_interface=2};
	FOREACH_INITDATA(INITDATA_USB_FUNCTION,item){
		const usb_function_driver*driver=item.data->value;
		if(driver&&!strcmp(driver->name,name))fixture->function.driver=driver;
	}
	check(fixture->function.driver,"find CDC function for transmit backpressure");
	if(!fixture->function.driver){free(fixture);return NULL;}
	for(unsigned i=0;i<3;i++){
		cdc_tx_endpoint*endpoint=&fixture->endpoints[i];
		endpoint->ep=(usb_ep){.ops=&cdc_tx_ops,.address=i==1?1:USB_DIR_IN|(i?2:1),
			.maxpacket_limit=1024,.driver_data=endpoint,
			.caps={.type_bulk=true,.type_int=true,.dir_in=i!=1,.dir_out=i==1}};
		fixture->function.endpoints[i]=&endpoint->ep;
	}
	int r=fixture->function.driver->bind(&fixture->function);
	check(!r,"bind CDC transmit fixture");
	if(r)goto fail;
	fixture->bound=true;
	fixture->dev=netdev_get_by_name(netname);
	check(fixture->dev,"find CDC transmit network device");
	if(!fixture->dev)goto fail;
	/* Raw TX fixtures must not emit automatic IPv6 traffic. */
	uintn_t flags=spinlock_lock_irqsave(&fixture->dev->lock);
	fixture->dev->type=ARPHRD_NONE;
	spinlock_unlock_irqrestore(&fixture->dev->lock,flags);
	if(start){
		r=cdc_tx_start(fixture);
		check(!r,"enable CDC transmit fixture");
		if(r)goto fail;
	}
	return fixture;
fail:
	(void)cdc_tx_destroy(fixture);
	return NULL;
}

typedef struct cdc_tx_probe{
	cdc_tx_fixture*fixture;
	usb_request*request;
	uint8_t frame[512];
	size_t length;
	int result,status;
	bool armed,error_logged,stopped;
}cdc_tx_probe;

static bool cdc_tx_observe(log_level level,const char*str,size_t length,void*data){
	cdc_tx_probe*probe=data;
	bool expected=true;
	(void)length;
	if(level!=LOG_WARNING||!strstr(str," IN transfer failed:")||
		!__atomic_compare_exchange_n(&probe->armed,&expected,false,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return true;
	probe->error_logged=strstr(str,strerror(EIO))!=NULL;
	probe->status=probe->request->status;
	uintn_t flags=spinlock_lock_irqsave(&probe->fixture->dev->lock);
	probe->stopped=probe->fixture->dev->tx_stopped;
	spinlock_unlock_irqrestore(&probe->fixture->dev->lock,flags);
	probe->result=probe->fixture->dev->ops->start_xmit(probe->fixture->dev,probe->frame,probe->length);
	return true;
}

static bool cdc_tx_status(cdc_tx_fixture*fixture,size_t length,size_t offset){
	cdc_tx_endpoint*in=&fixture->endpoints[2];
	cdc_tx_probe probe={.fixture=fixture,.length=length};
	log_backend*backend=log_register_flush_cb("cdc-tx-status",LOG_WARNING,cdc_tx_observe,&probe);
	check(backend,"register deterministic CDC completion observer");
	if(!backend)return false;
	memset(probe.frame,0x61,sizeof(probe.frame));
	int r=netdev_queue_xmit(fixture->dev,probe.frame,length);
	probe.request=cdc_tx_wait(in);
	if(r||!probe.request)goto fail;
	(void)netdev_tx_stop(fixture->dev);
	memset(probe.frame,0x62,sizeof(probe.frame));
	r=netdev_queue_xmit(fixture->dev,probe.frame,length);
	if(r)goto fail;
	uintn_t flags=spinlock_lock_irqsave(&fixture->dev->lock);
	uint64_t generation=fixture->dev->tx_wake_generation;
	spinlock_unlock_irqrestore(&fixture->dev->lock,flags);
	__atomic_store_n(&probe.armed,true,__ATOMIC_RELEASE);
	cdc_tx_complete(in,EIO);
	check(!probe.armed&&probe.error_logged&&probe.status==EIO&&probe.stopped&&probe.result==EAGAIN,
		"process injected completion status before releasing ownership or waking TX");
	check(!log_unregister_flush_cb(backend),"remove CDC completion observer");
	flags=spinlock_lock_irqsave(&fixture->dev->lock);
	bool woke=!fixture->dev->tx_stopped&&fixture->dev->tx_wake_generation==generation+1;
	spinlock_unlock_irqrestore(&fixture->dev->lock,flags);
	usb_request*request=cdc_tx_wait(in);
	bool resumed=woke&&request==probe.request&&request->status==EINPROGRESS&&
		((uint8_t*)request->buf)[offset]==0x62;
	check(resumed,"completion wake resumes the stopped queue with a reusable request");
	if(!resumed)return false;
	cdc_tx_complete(in,ECONNRESET);
	return cdc_tx_idle(fixture->dev);
fail:
	check(false,"prepare CDC status and stopped-queue regression");
	(void)log_unregister_flush_cb(backend);
	return false;
}

static bool cdc_tx_errors(cdc_tx_fixture*fixture,size_t length,size_t offset){
	static const int errors[]={ENOMEM,EBUSY,EAGAIN,ENOSPC};
	cdc_tx_endpoint*in=&fixture->endpoints[2];
	uint8_t frame[512];
	net_device_info before,after;
	memset(frame,0x71,sizeof(frame));
	(void)netdev_get_info(fixture->dev,&before);
	for(unsigned i=0;i<ARRAY_SIZE(errors);i++){
		__atomic_store_n(&in->queue_error,errors[i],__ATOMIC_RELEASE);
		int r=netdev_xmit(fixture->dev,frame,length);
		check((r==EAGAIN||r==ENOSPC)&&!in->pending&&!in->allocated->queued&&
			in->allocated->status==errors[i],"transient USB queue failure returns ownership and retryable backpressure");
		unsigned attempts=__atomic_load_n(&in->attempts,__ATOMIC_RELAXED);
		__atomic_store_n(&in->queue_error,errors[i],__ATOMIC_RELEASE);
		r=netdev_queue_xmit(fixture->dev,frame,length);
		usb_request*request=cdc_tx_wait(in);
		check(!r&&request&&request->status==EINPROGRESS&&
			__atomic_load_n(&in->attempts,__ATOMIC_RELAXED)>=attempts+2&&
			((uint8_t*)request->buf)[offset]==0x71,"retry an endpoint queue failure without losing the frame");
		if(!request)return false;
		cdc_tx_complete(in,0);
		if(!cdc_tx_idle(fixture->dev))return false;
	}
	(void)netdev_get_info(fixture->dev,&after);
	check(after.stats.tx_packets==before.stats.tx_packets+ARRAY_SIZE(errors)&&
		after.stats.tx_errors==before.stats.tx_errors&&after.stats.tx_dropped==before.stats.tx_dropped,
		"transient endpoint errors do not consume frames or count as permanent drops");
	__atomic_store_n(&in->queue_error,ESHUTDOWN,__ATOMIC_RELEASE);
	int r=netdev_queue_xmit(fixture->dev,frame,length);
	(void)netdev_get_info(fixture->dev,&after);
	check(!r&&!in->pending&&!in->allocated->queued&&after.stats.tx_errors==before.stats.tx_errors+1&&
		after.stats.tx_dropped==before.stats.tx_dropped+1,"account a fatal disconnect as a queue drop without retrying it");
	r=netdev_queue_xmit(fixture->dev,frame,length);
	usb_request*request=cdc_tx_wait(in);
	check(!r&&request,"fatal USB queue failure also releases transmit ownership");
	if(!request)return false;
	cdc_tx_complete(in,0);
	return cdc_tx_idle(fixture->dev);
}

static void cdc_tx_case(const char*name,const char*netname,size_t offset){
	cdc_tx_fixture*fixture=cdc_tx_new(name,netname,true);
	uint8_t frame[512],saved[512];
	size_t length=offset?484:512;
	if(!fixture)return;
	cdc_tx_endpoint*in=&fixture->endpoints[2];
	net_device_info before,after;
	(void)netdev_get_info(fixture->dev,&before);
	memset(frame,0x31,sizeof(frame));
	int r=netdev_queue_xmit(fixture->dev,frame,length);
	usb_request*request=cdc_tx_wait(in);
	check(!r&&request&&request->zero&&request->length==sizeof(saved),
		"submit CDC frame with USB short packet termination");
	if(!request||request->length!=sizeof(saved))goto done;
	memcpy(saved,request->buf,sizeof(saved));
	for(unsigned i=1;i<3;i++){
		memset(frame,0x31+i,sizeof(frame));
		check(!netdev_queue_xmit(fixture->dev,frame,length),"retain CDC frames while USB IN is busy");
	}
	check(!memcmp(saved,request->buf,sizeof(saved)),"busy CDC submissions preserve the DMA buffer owned by USB");
	for(unsigned i=0;i<3;i++){
		request=cdc_tx_wait(in);
		check(request&&request->length>=offset+length&&((uint8_t*)request->buf)[offset]==0x31+i,
			"USB completions resume queued CDC frames in order");
		if(!request)goto done;
		cdc_tx_complete(in,0);
	}
	check(cdc_tx_idle(fixture->dev),"finish CDC burst queue activity");
	(void)netdev_get_info(fixture->dev,&after);
	check(after.stats.tx_packets==before.stats.tx_packets+3&&after.stats.tx_errors==before.stats.tx_errors&&
		after.stats.tx_dropped==before.stats.tx_dropped,"CDC backpressure submits the complete burst without drops or errors");
	if(!cdc_tx_status(fixture,length,offset))goto done;
	(void)cdc_tx_errors(fixture,length,offset);
done:
	if(!cdc_tx_destroy(fixture))return;
	fixture=cdc_tx_new(name,netname,true);
	if(!fixture)return;
	memset(frame,0x81,sizeof(frame));
	check(!netdev_queue_xmit(fixture->dev,frame,length)&&cdc_tx_wait(&fixture->endpoints[2]),
		"leave a USB IN request owned at an early fixture exit");
	(void)netdev_tx_stop(fixture->dev);
	check(!netdev_queue_xmit(fixture->dev,frame,length),"leave a software frame queued at an early fixture exit");
	bool clean=cdc_tx_destroy(fixture);
	check(clean,"early fixture exit drains USB requests and the software queue");
	if(!clean)return;
	fixture=cdc_tx_new(name,netname,false);
	if(!fixture)return;
	fixture->endpoints[2].enable_error=EIO;
	check(cdc_tx_start(fixture)==EIO,"inject partial CDC endpoint configuration failure");
	check(cdc_tx_destroy(fixture),"partial configuration failure frees every allocated request");
}

void test_usb_cdc_tx(void){
	cdc_tx_case("cdc-ecm","ecm0",0);
	cdc_tx_case("cdc-ncm","ncm0",12);
}
