/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-composition-test"
#include<defines.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/socket.h>
#include<kernel/task/poll.h>
#include<netinet/in.h>
#include<kernel/usb/usb-composite.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/task/wait-event.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include"../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include"../../drivers/usb/gadget/adb/adb.h"
#include"../../drivers/usb/gadget/composite/composite.h"
#include"../../drivers/usb/gadget/fastboot/fastboot.h"
#include"../../drivers/usb/gadget/storage/storage.h"

/* As many as the controller has: the default composition needs more than half. */
#define MODEL_EPS 32U
#define BUS_PATH "/kernel/usb/storage"

typedef struct uas_host_endpoint{
	usb_endpoint_descriptor desc;
	usb_ss_endpoint_comp_descriptor comp;
	const uint8_t*extra;
	size_t extralen;
}uas_host_endpoint;

typedef struct uas_host_alt{
	usb_interface_descriptor desc;
	uas_host_endpoint eps[4];
	unsigned count;
}uas_host_alt;

typedef struct composition_model{
	dwc3_gadget controller;
	device dev;
	usb_gadget_ops ops;
	usb_ep_ops ep0_ops;
	usb_ep_ops bulk_ops;
	usb_ep*fail_queue;
	usb_request*fail_request;
	unsigned queue_failures;
	unsigned int reject_queues;
	uint32_t registers[(DWC3_DEPCMD(MODEL_EPS)+4)/4];
	uint32_t events[DWC3_EVENT_BUFFER_SIZE/4],cache[DWC3_EVENT_BUFFER_SIZE/4];
	dwc3_trb ep0[2],rings[MODEL_EPS][DWC3_TRB_COUNT];
	usb_ctrlrequest control;
	uint8_t setup[DWC3_SETUP_BUFFER_SIZE],bounce[DWC3_BOUNCE_SIZE];
	completion event_done,request_entered,request_returned,watched_queue_done;
	completion connected;
	completion transfer_ready[MODEL_EPS];
	completion callback_entered,callback_release,disconnect_started;
	usb_request_complete_fn adb_complete;
	usb_request_complete_fn reset_complete;
	workqueue*reset_wq;
	gendisk disk;
	request_queue disk_queue;
	uint8_t uas_wire[1024];
	uas_host_alt uas_alt,uas_bad;
	unsigned resets,connects,disconnects;
	unsigned stalls,halt_acks;
	unsigned bulk_updates,bulk_stops;
	size_t buffer_limit;
	bool fail_connect,fail_halt,fail_allocate,wait_request,request_deadlock,watch_disconnect;
	bool require_end,halt_event,halt_waiting;
	wait_queue wire_ready;
	bool wire_active;
}composition_model;

static unsigned passed,failed;

static void check(bool good,const char*text){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",text);}
}

static void model_write(dwc3_gadget*g,unsigned offset,uint32_t value){
	composition_model*m=container_of(g,composition_model,controller);
	uint32_t*reg=&m->registers[offset/4];
	if(offset==DWC3_DCTL){
		if(value&DWC3_DCTL_CSFTRST){
			m->resets++;
			memzero(&m->registers[DWC3_DCFG/4],sizeof(m->registers)-DWC3_DCFG);
			m->registers[DWC3_GEVNTADRLO(0)/4]=0;
			m->registers[DWC3_GEVNTADRHI(0)/4]=0;
			m->registers[DWC3_GEVNTCOUNT(0)/4]=0;
			m->registers[DWC3_DSTS/4]=DWC3_DSTS_DEVCTRLHLT|DWC3_DSTS_SUPERSPEED;
			return;
		}
		if(value&DWC3_DCTL_RUN_STOP){
			if(m->fail_connect){m->fail_connect=false;*reg=value;return;}
			m->registers[DWC3_DSTS/4]&=~DWC3_DSTS_DEVCTRLHLT;
		}else{
			if(m->fail_halt){m->fail_halt=false;*reg=value;return;}
			if(m->require_end)for(unsigned i=2;i<g->num_eps;i++)if(g->eps[i].transfer_started){*reg=value;return;}
			if(m->halt_event){
				unsigned pos=g->event_pos;
				m->events[pos/4]=1U|(DWC3_DEVICE_EVENT_SOF<<8);
				m->registers[DWC3_GEVNTSIZ(0)/4]|=DWC3_GEVNTSIZ_INTMASK;
				m->registers[DWC3_GEVNTCOUNT(0)/4]=4;
				m->halt_waiting=true;
				complete(&g->event_ready);
				*reg=value;return;
			}
			m->registers[DWC3_DSTS/4]|=DWC3_DSTS_DEVCTRLHLT;
		}
	}else if(offset==DWC3_GEVNTCOUNT(0)){
		*reg-=MIN(*reg,value&DWC3_GEVNTCOUNT_MASK);
		if(m->halt_waiting&&!*reg&&!(m->registers[DWC3_DCTL/4]&DWC3_DCTL_RUN_STOP)){
			m->registers[DWC3_DSTS/4]|=DWC3_DSTS_DEVCTRLHLT;
			m->halt_waiting=false;m->halt_acks++;
		}
		return;
	}else if(offset>=DWC3_DEPCMD(0)&&offset<=DWC3_DEPCMD(MODEL_EPS-1)&&
		(offset-DWC3_DEPCMD(0))%16==0){
		unsigned command=value&0xfU;
		if(command==DWC3_DEPCMD_UPDATETRANSFER)m->bulk_updates++;
		if(command==DWC3_DEPCMD_ENDTRANSFER)m->bulk_stops++;
		if(command==DWC3_DEPCMD_SETSTALL)m->stalls++;
		value&=~(DWC3_DEPCMD_CMDACT|(0xfU<<12));
		if(command==DWC3_DEPCMD_STARTTRANSFER)value=(value&0xffffU)|(1U<<16);
		if(command==DWC3_DEPCMD_STARTTRANSFER){
			complete(&m->transfer_ready[(offset-DWC3_DEPCMD(0))/16]);
			if(m->wire_active)wait_queue_wake_all(&m->wire_ready);
		}
		if(m->wire_active&&command==DWC3_DEPCMD_UPDATETRANSFER)
			wait_queue_wake_all(&m->wire_ready);
	}else if(offset==DWC3_DGCMD)value&=~DWC3_DGCMD_CMDACT;
	*reg=value;
	if(offset==DWC3_GEVNTSIZ(0)&&!(value&DWC3_GEVNTSIZ_INTMASK))complete(&m->event_done);
}

static int model_pullup(usb_gadget*gadget,bool connected){
	dwc3_gadget*g=gadget->controller_data;
	composition_model*m=container_of(g,composition_model,controller);
	if(!connected&&m->watch_disconnect)complete(&m->disconnect_started);
	if(!connected&&m->wait_request){
		m->wait_request=false;
		complete(&m->request_entered);
		if(selftest_wait_completion(&m->request_returned)){
			m->request_deadlock=true;
			return ETIMEDOUT;
		}
	}
	int r=dwc3_gadget_ops.pullup(gadget,connected);
	if(!r){
		if(connected){m->connects++;complete(&m->connected);}
		else m->disconnects++;
	}
	return r;
}

static usb_request*model_allocate(usb_ep*ep){
	dwc3_gadget*g=ep->gadget->controller_data;
	composition_model*m=container_of(g,composition_model,controller);
	if(m->fail_allocate){m->fail_allocate=false;return PSETERR(ENOMEM);}
	return dwc3_ep_alloc_request_op(ep);
}

static int model_queue(usb_ep*ep,usb_request*request){
	dwc3_gadget*g=ep->gadget->controller_data;
	composition_model*m=container_of(g,composition_model,controller);
	if (m->fail_queue == ep && m->reject_queues &&
	    (!m->fail_request || m->fail_request == request)) {
		m->reject_queues--;
		m->queue_failures++;
		if (request == m->fail_request)
			complete(&m->watched_queue_done);
		return EAGAIN;
	}
	if (request == m->fail_request)
		complete(&m->watched_queue_done);
	return dwc3_ep_ops.queue(ep,request);
}

static int model_alloc_buffer(usb_ep*ep,usb_request*request,size_t size){
	dwc3_gadget*g=ep->gadget->controller_data;
	composition_model*m=container_of(g,composition_model,controller);
	if(m->buffer_limit&&size>m->buffer_limit)return ENOMEM;
	return dwc3_ep_ops.alloc_buffer(ep,request,size);
}

static void model_init(composition_model*m){
	dwc3_gadget*g=&m->controller;
	usb_ep*previous=NULL;
	strlcpy(m->dev.id,"usb-composition-model",sizeof(m->dev.id));
	completion_init(&m->event_done,"usb-model-event");
	completion_init(&m->watched_queue_done,"usb-model-queue");
	completion_init(&m->connected,"usb-model-connected");
	completion_init(&m->request_entered,"usb-model-request-entered");
	completion_init(&m->request_returned,"usb-model-request");
	completion_init(&m->callback_entered,"usb-model-callback");
	completion_init(&m->callback_release,"usb-model-release");
	completion_init(&m->disconnect_started,"usb-model-disconnect");
	m->wire_ready=(wait_queue)wait_queue_initiator("usb-model-wire");
	g->dev=&m->dev;g->base=(uint8_t*)m->registers;g->length=sizeof(m->registers);
	g->dma_dev=&m->dev;
	g->write_reg=model_write;g->active=true;g->needs_restart=true;g->num_eps=MODEL_EPS;
	g->snpsid=0x3331190a;g->revision=0x190a;g->hardware_max_speed=USB_SPEED_SUPER;
	g->address_width=64;g->ep0_trbs=m->ep0;g->ep0_trbs_dma=0x100000;
	g->control=&m->control;g->control_dma=0x500000;
	g->setup_buffer=m->setup;g->setup_dma=0x200000;g->bounce=m->bounce;g->bounce_dma=0x300000;
	g->event_buffer=(uint8_t*)m->events;g->event_cache=(uint8_t*)m->cache;g->event_dma=0x400000;
	completion_init(&g->event_ready,"usb-model-worker");
	m->ops=dwc3_gadget_ops;m->ops.pullup=model_pullup;
	m->ep0_ops=dwc3_ep0_ops;m->ep0_ops.alloc_request=model_allocate;
	m->bulk_ops=dwc3_ep_ops;m->bulk_ops.queue=model_queue;
	m->bulk_ops.alloc_buffer=model_alloc_buffer;
	g->gadget=(usb_gadget){.name="usb-composition-model",.ops=&m->ops,
		.max_speed=USB_SPEED_SUPER,.controller_data=g};
	m->registers[DWC3_DSTS/4]=DWC3_DSTS_DEVCTRLHLT|DWC3_DSTS_SUPERSPEED;
	for(unsigned i=0;i<MODEL_EPS;i++){
		dwc3_ep*ep=&g->eps[i];
		completion_init(&m->transfer_ready[i],"usb-model-transfer");
		ep->gadget=g;ep->physical=i;ep->direction_in=i&1U;
		snprintf(ep->name,sizeof(ep->name),"ep%u%s",i/2,ep->direction_in?"in":"out");
		ep->ep=(usb_ep){.name=ep->name,.gadget=&g->gadget,
			.ops=i<2?&m->ep0_ops:&m->bulk_ops,
			.address=(uint8_t)((i/2)|(i&1U?USB_DIR_IN:0)),.maxpacket_limit=1024,.max_streams=16,
			.maxburst_limit=i&1U?5:15,
			.caps={.type_control=i<2,.type_bulk=i>=2,.type_int=i>=2,
				.dir_in=i<2||ep->direction_in,.dir_out=i<2||!ep->direction_in}};
		ep->trbs=m->rings[i];ep->trbs_dma=0x500000+i*4096U;
		if(i<2){ep->desired_packet=512;continue;}
		if(previous)previous->next=&ep->ep;else g->gadget.endpoints=&ep->ep;
		previous=&ep->ep;
	}
	g->gadget.ep0=&g->eps[0].ep;
}

static bool model_event_start(composition_model*m,uint32_t raw){
	dwc3_gadget*g=&m->controller;
	completion_reinit(&m->event_done);
	m->events[g->event_pos/4]=raw;
	m->registers[DWC3_GEVNTCOUNT(0)/4]=4;
	return dwc3_irq_handler(0,g);
}

static bool model_event(composition_model*m,uint32_t raw){
	dwc3_gadget*g=&m->controller;
	unsigned next=(g->event_pos+4U)%DWC3_EVENT_BUFFER_SIZE;
	if(!model_event_start(m,raw))return false;
	selftest_wait_loop_state("DWC3 event worker drains the injected event",
		"event_pending=%u position=%u expected=%u count=%u",
		(unsigned)__atomic_load_n(&g->event_pending,__ATOMIC_ACQUIRE),g->event_pos,next,g->event_count){
		if(selftest_wait_completion(&m->event_done))return false;
		if(!__atomic_load_n(&g->event_pending,__ATOMIC_ACQUIRE)&&
		   g->event_pos==next&&!g->event_count)return true;
	}
}

static bool model_control_data(composition_model*m,usb_ctrlrequest request,uint8_t*data,size_t capacity,size_t*length,
	const void*out,size_t out_length){
	dwc3_gadget*g=&m->controller;
	bool in=(request.bRequestType&USB_DIR_IN)!=0;
	if(g->ep0_state!=DWC3_EP0_SETUP)return false;
	memcpy(g->control,&request,sizeof(request));
	g->ep0_trbs[0].ctrl&=~DWC3_TRB_CTRL_HWO;
	g->ep0_trbs[0].size=0;
	if(!model_event(m,DWC3_DEPEVT_XFERCOMPLETE<<6))return false;
	if(usb_get_le16(&request.wLength)){
		if(!g->ep0_request)return false;
		usb_request*req=&g->ep0_request->request;
		if(length)*length=req->length;
		if(data)memcpy(data,req->buf,MIN(req->length,capacity));
		if(!in){
			if(!out||out_length>req->length)return false;
			memcpy(req->buf,out,out_length);
			dma_sync_single_for_device(g->dma_dev,req->dma,req->length,DMA_TO_DEVICE);
		}
		g->ep0_trbs[0].size=in?0: (uint32_t)(req->length-out_length);
		if(!model_event(m,(in?2U:0U)|(DWC3_DEPEVT_XFERCOMPLETE<<6)))return false;
	}
	unsigned physical=in?0:1;
	if(!model_event(m,(physical<<1)|(DWC3_DEPEVT_XFERNOTREADY<<6)|(DWC3_DEPEVT_CTRL_STATUS<<12)))return false;
	g->ep0_trbs[0].size=0;
	return model_event(m,(physical<<1)|(DWC3_DEPEVT_XFERCOMPLETE<<6));
}

static bool model_control(composition_model*m,usb_ctrlrequest request,uint8_t*data,size_t capacity,size_t*length){
	return model_control_data(m,request,data,capacity,length,NULL,0);
}

static bool gadget_state_matches(const char*speed,const char*adb,const char*ums){
	static uint64_t buf[256];
	size_t len;
	if(ipcbus_kproperty_get("/kernel/usb/gadget","State",buf,sizeof(buf),&len,NULL))return false;
	ipcbus_view state=ipcbus_view_root(buf,len,NULL),functions=ipcbus_view_get(state,"functions");
	const char*s=ipcbus_view_string(ipcbus_view_get(state,"speed"),NULL);
	const char*a=ipcbus_view_string(ipcbus_view_get(functions,"adb"),NULL);
	const char*u=ipcbus_view_string(ipcbus_view_get(functions,"ums"),NULL);
	return s&&a&&u&&!strcmp(s,speed)&&!strcmp(a,adb)&&!strcmp(u,ums);
}

static bool counter_path_readable(const char*path){
	uint64_t value[256];
	size_t len;
	return path&&!ipcbus_kproperty_get(path,"Counters",value,sizeof(value),&len,NULL)&&
		ipcbus_view_count(ipcbus_view_root(value,len,NULL))>0;
}

static bool counter_readable(dwc3_gadget*g){
	return g&&g->counters_path[0]&&counter_path_readable(g->counters_path);
}

static dwc3_gadget counter_first,counter_second;
static device counter_first_dev,counter_second_dev;
static adb_state counter_adb;

typedef struct counter_read_race{
	completion entered,release_read,done,destroyed;
	const char*path;
	ipcbus_kproperty*property;
	void(*destroy)(void*owner);
	void*owner;
	int result;
	task*reader,*destroyer;
}counter_read_race;

static void counter_read_wait(int error,void*data){
	counter_read_race*race=data;
	if(!error){
		complete(&race->entered);
		wait_for_completion(&race->release_read);
	}
}

static int counter_reader(void*data){
	counter_read_race*race=data;
	uint64_t value[256];
	size_t len;
	race->result=ipcbus_kproperty_get(race->path,"Counters",value,
		sizeof(value),&len,NULL);
	complete(&race->done);
	return 0;
}

static int counter_destroyer(void*data){
	counter_read_race*race=data;
	race->destroy(race->owner);
	complete(&race->destroyed);
	return 0;
}

static void counter_destroy_adb(void*owner){
	adb_counters_destroy(owner);
}

static void counter_destroy_dwc3(void*owner){
	dwc3_counters_destroy(owner);
}

static bool counter_read_race_run(const char*path,ipcbus_kproperty*property,
	void(*destroy)(void*),void*owner){
	counter_read_race race={
		.entered=completion_initiator("counter-read-entered"),
		.release_read=completion_initiator("counter-read-release"),
		.done=completion_initiator("counter-read-done"),
		.destroyed=completion_initiator("counter-destroyed"),
		.path=path,.property=property,.destroy=destroy,.owner=owner,
	};
	int reader_code=0,destroyer_code=0;
	int entered_result=-1,destroy_wait=-1,done_wait=-1,destroyed_wait=-1;
	int reader_join=0,destroyer_join=0;
	bool good=false;
	property->test_read_wait=counter_read_wait;
	property->test_read_data=&race;
	race.reader=task_create_kernel_ex("counter-reader",counter_reader,&race,
		TASK_PRIORITY_DEFAULT,false);
	if(!race.reader||task_start(race.reader))goto out;
	entered_result=selftest_wait_completion(&race.entered);
	if(entered_result)goto out;
	race.destroyer=task_create_kernel_ex("counter-destroyer",counter_destroyer,&race,
		TASK_PRIORITY_DEFAULT,false);
	if(!race.destroyer||task_start(race.destroyer))goto out;
	/* The getter is finished, but its reader still holds the private context. */
	task_msleep(20);
	destroy_wait=wait_for_completion_timeout(&race.destroyed,100);
	if(destroy_wait!=ETIMEDOUT)goto out;
	complete(&race.release_read);
	done_wait=selftest_wait_completion(&race.done);
	destroyed_wait=selftest_wait_completion(&race.destroyed);
	if(done_wait||destroyed_wait)goto out;
	good=!race.result;
out:
	complete(&race.release_read);
	if(race.reader&&(reader_join=task_join(race.reader,&reader_code)))reader_code=-1;
	if(race.destroyer&&(destroyer_join=task_join(race.destroyer,&destroyer_code)))destroyer_code=-1;
	if(!good)log_error("USB counter lifetime: entered=%d blocked-destroy=%d done=%d destroyed=%d joins=%d/%d workers=%d/%d callback=%d",
		entered_result,destroy_wait,done_wait,destroyed_wait,
		reader_join,destroyer_join,reader_code,destroyer_code,race.result);
	return good&&!reader_code&&!destroyer_code;
}

static bool counter_occupy(const char*path,ipcbus_kproperty**property){
	return !ipcbus_kproperty_create(path,"Counters",0,NULL,0,NULL,NULL,property);
}

static int timestamp_queue(usb_ep*ep,usb_request*request){
	(void)ep;
	(void)request;
	return 0;
}

static void test_request_timestamp(void){
	usb_ep_ops ops={.queue=timestamp_queue};
	usb_ep endpoint={.ops=&ops};
	usb_request*request;
	uint64_t first;
	request=usb_ep_alloc_request(&endpoint);
	check(request!=NULL,"allocate a request for the timestamp test");
	if(!request)return;
	check(!usb_ep_queue(&endpoint,request)&&request->queued_at!=0,
		"queueing stamps the request's first batch");
	first=request->queued_at;
	task_msleep(20);
	usb_gadget_giveback_request(&endpoint,request,0,0);
	check(!request->queued,"giveback ends the first batch");
	task_msleep(20);
	check(!usb_ep_queue(&endpoint,request)&&request->queued_at>first,
		"a second queue stamps a new batch instead of keeping the old time");
	check(adb_request_latency_ms(first,first+7)==7&&
		adb_request_latency_ms(request->queued_at,request->queued_at+3)==3&&
		adb_request_latency_ms(request->queued_at,first+7)==0,
		"ADB latency follows the request's current queue batch");
	usb_gadget_giveback_request(&endpoint,request,0,0);
	usb_ep_free_request(&endpoint,request);
}

static void test_counter_lifecycle(void){
	dwc3_gadget*first=&counter_first,*second=&counter_second;
	char first_path[IPCBUS_PATH_MAX];
	ipcbus_kproperty*blocker=NULL;
	size_t len;
	int r;
	memset(first,0,sizeof(*first));
	memset(second,0,sizeof(*second));
	memset(&counter_adb,0,sizeof(counter_adb));
	memset(&counter_first_dev,0,sizeof(counter_first_dev));
	memset(&counter_second_dev,0,sizeof(counter_second_dev));
	strlcpy(counter_first_dev.id,"usb-counter-first",sizeof(counter_first_dev.id));
	strlcpy(counter_second_dev.id,"usb-counter-second",sizeof(counter_second_dev.id));
	first->dev=&counter_first_dev;
	second->dev=&counter_second_dev;
	dwc3_counters_publish(first);
	dwc3_counters_publish(second);
	check(first->counters_property&&second->counters_property,
		"publish counters for two DWC3 instances");
	check(strcmp(first->counters_path,second->counters_path)&&
		counter_readable(first)&&counter_readable(second),
		"each DWC3 instance has its own readable counter property");
	strlcpy(first_path,first->counters_path,sizeof(first_path));
	dwc3_counters_destroy(first);
	check(!first->counters_property&&
		ipcbus_kproperty_get(first_path,"Counters",NULL,0,&len,NULL)==ENOENT,
		"a destroyed DWC3 counter property is gone");
	dwc3_counters_publish(first);
	check(first->counters_property&&counter_readable(first),
		"a DWC3 instance can publish its counters again");
	dwc3_counters_destroy(first);
	dwc3_counters_destroy(second);

	check(!adb_counters_publish(&counter_adb)&&
		counter_adb.counters_property&&
		counter_path_readable("/kernel/usb/gadget/adb"),
		"ADB publishes a non-empty counter map");
	check(counter_read_race_run("/kernel/usb/gadget/adb",
		counter_adb.counters_property,counter_destroy_adb,&counter_adb),
		"destroying ADB counters waits for an active counter reader");
	check(!counter_adb.counters_property,
		"destroying ADB counters clears the owner's property");
	check(ipcbus_kproperty_get("/kernel/usb/gadget/adb","Counters",NULL,0,&len,NULL)==ENOENT,
		"the ADB counter name is gone after destroy");
	check(counter_occupy("/kernel/usb/gadget/adb",&blocker),
		"occupy the ADB counter name to force a create failure");
	r=adb_counters_publish(&counter_adb);
	check(r==EEXIST&&!counter_adb.counters_property,
		"a failed ADB counter create leaves no owner pointer");
	ipcbus_kproperty_destroy(blocker);blocker=NULL;
	check(!adb_counters_publish(&counter_adb)&&counter_adb.counters_property,
		"ADB counters publish after a failed create is cleared");
	adb_counters_destroy(&counter_adb);

	dwc3_counters_publish(first);
	strlcpy(first_path,first->counters_path,sizeof(first_path));
	check(counter_read_race_run(first_path,first->counters_property,
		counter_destroy_dwc3,first),
		"destroying DWC3 counters waits for an active counter reader");
	check(!first->counters_property&&!first->counters_path[0],
		"destroying DWC3 counters clears both owner fields");
	strlcpy(first->counters_path,"stale",sizeof(first->counters_path));
	dwc3_counters_destroy(first);
	check(!first->counters_path[0],
		"destroying a missing DWC3 counter still clears its old path");
	check(counter_occupy(first_path,&blocker),
		"occupy the DWC3 counter name to force a create failure");
	r=dwc3_counters_publish(first);
	check(r==EEXIST&&!first->counters_property&&!first->counters_path[0],
		"a failed DWC3 counter create clears the pointer and path");
	ipcbus_kproperty_destroy(blocker);
	check(!dwc3_counters_publish(first)&&counter_readable(first),
		"DWC3 counters publish after a failed create is cleared");
	dwc3_counters_destroy(first);
}

typedef struct counter_live{
	dwc3_gadget gadget;
	usb_ep ep0;
}counter_live;

static usb_gadget_ops counter_gadget_ops;
static device counter_live_dev;

static counter_live*counter_live_create(void){
	counter_live*live=zalloc(sizeof(*live));
	dwc3_gadget*g;
	if(!live)return NULL;
	g=&live->gadget;
	spinlock_init(&g->lock);
	spinlock_init(&g->event_lock);
	g->dev=&counter_live_dev;
	g->gadget=(usb_gadget){
		.name="usb-counter-live",.ops=&counter_gadget_ops,
		.max_speed=USB_SPEED_SUPER,.controller_data=g
	};
	live->ep0=(usb_ep){
		.name="ep0",.ops=&dwc3_ep0_ops,.gadget=&g->gadget,
		.caps={.type_control=true,.dir_in=true,.dir_out=true}
	};
	g->gadget.ep0=&live->ep0;
	return live;
}

static bool counter_live_install(counter_live*live){
	int r;
	if(!live)return false;
	if((r=usb_add_gadget_udc(&counter_live_dev,&live->gadget.gadget))!=0){
		log_warn("cannot register counter fixture: %s",strerror(r));
		free(live);
		return false;
	}
	dwc3_counters_publish(&live->gadget);
	return live->gadget.counters_property!=NULL;
}

static void test_counter_teardown(void){
	counter_live*live,*again;
	char path[IPCBUS_PATH_MAX];
	size_t len;
	int r;
	memset(&counter_live_dev,0,sizeof(counter_live_dev));
	strlcpy(counter_live_dev.id,"usb-counter-live",sizeof(counter_live_dev.id));
	counter_gadget_ops=dwc3_gadget_ops;
	if(!(live=counter_live_create()))return;
	if(!counter_live_install(live)){
		check(false,"register a live DWC3 counter fixture");
		return;
	}
	strlcpy(path,live->gadget.counters_path,sizeof(path));
	check(counter_readable(&live->gadget),
		"a live DWC3 controller publishes readable counters");
	r=dwc3_gadget_destroy(&live->gadget);
	check(!r&&ipcbus_kproperty_get(path,"Counters",NULL,0,&len,NULL)==ENOENT,
		"destroying the DWC3 controller withdraws its counter property");
	if(!(again=counter_live_create()))return;
	check(counter_live_install(again)&&counter_readable(&again->gadget),
		"a DWC3 controller recreated on the same device publishes counters again");
	if(again){
		strlcpy(path,again->gadget.counters_path,sizeof(path));
		check(!dwc3_gadget_destroy(&again->gadget),
			"the recreated DWC3 controller tears down cleanly");
	}
}

static bool enumerate(composition_model*m,unsigned interfaces){
	dwc3_gadget*g=&m->controller;
	uint8_t buffer[1024];
	size_t length=0;
	if(!model_event(m,1U|(DWC3_DEVICE_EVENT_RESET<<8))||
	   !model_event(m,1U|(DWC3_DEVICE_EVENT_CONNECT_DONE<<8)))return false;
	usb_ctrlrequest request={.bRequestType=USB_DIR_IN,.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=usb_cpu_to_le16(USB_DT_CONFIG<<8),.wLength=usb_cpu_to_le16(sizeof(buffer))};
	if(!model_control(m,request,buffer,sizeof(buffer),&length)||length<9||buffer[4]!=interfaces)return false;
	bool iad=false,adb=false;
	for(size_t pos=0;pos<length;pos+=buffer[pos]){
		if(length-pos<2||buffer[pos]<2||buffer[pos]>length-pos)return false;
		if(buffer[pos+1]==0x0b)iad=true;
		if(buffer[pos+1]==USB_DT_INTERFACE&&buffer[pos]>=9&&
		   buffer[pos+5]==0xff&&buffer[pos+6]==0x42&&buffer[pos+7]==0x01)adb=true;
	}
	bool iad_class=iad&&!adb;
	request.wValue=usb_cpu_to_le16(USB_DT_DEVICE<<8);
	if(!model_control(m,request,buffer,sizeof(buffer),&length)||length!=sizeof(usb_device_descriptor))return false;
	check(buffer[4]==(iad_class?USB_CLASS_MISC:USB_CLASS_PER_INTERFACE)&&
		buffer[5]==(iad_class?2:0)&&buffer[6]==(iad_class?1:0),
		"advertise per-interface device class with ADB and IAD class otherwise");
	request=(usb_ctrlrequest){.bRequest=USB_REQ_SET_ADDRESS,.wValue=usb_cpu_to_le16(7)};
	if(!model_control(m,request,NULL,0,NULL))return false;
	request=(usb_ctrlrequest){.bRequest=USB_REQ_SET_CONFIGURATION,.wValue=usb_cpu_to_le16(1)};
	return model_control(m,request,NULL,0,NULL)&&g->gadget.state==USB_STATE_CONFIGURED;
}

static bool wait_switch_state(ipcbus_kconn*conn,bool testing,bool busy){
	uint32_t release=0;
	selftest_wait_loop_state("USB function switch reaches the requested state",
		"expected_testing=%u expected_busy=%u matches=0",(unsigned)testing,(unsigned)busy){
		struct ipcbus_recv_ent entry;
		size_t count=0;
		usb_composite_switch value;
		usb_composite_switch_status(&value);
		if(busy?(value.pending&&value.error==EBUSY):(!value.pending&&value.testing==testing))return true;
		int r=selftest_wait_recv(conn,release?&release:NULL,release?1:0,&entry,1,&count);
		release=0;
		if(r&&r!=ETIMEDOUT)return false;
		if(count)release=entry.handle;
	}
}

static bool wait_switch(ipcbus_kconn*conn,bool testing){
	return wait_switch_state(conn,testing,false);
}

static int property_switch(const char*selection){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int status,r;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_string(&w,selection);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kproperty_write(BUS_PATH,"Composition",data,length,0,&status);
	ipcbus_writer_fini(&w);
	return r?:status<0?-status:0;
}

static int guarded_switch(ipcbus_kconn*conn,const char*selection,unsigned seconds,uint64_t*generation){
	ipcbus_writer w;
	const void*data;
	size_t length,reply_length;
	uint64_t reply[8];
	int status,r;
	int64_t value;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"composition");ipcbus_write_string(&w,selection);
	ipcbus_write_key(&w,"seconds");ipcbus_write_int(&w,seconds);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=selftest_wait_call(conn,BUS_PATH,"TestComposition",data,length,
		reply,sizeof(reply),&reply_length,&status,0);
	if(!r&&status<0)r=-status;
	if(!r&&!ipcbus_view_int(ipcbus_view_root(reply,reply_length,NULL),&value))r=EPROTO;
	if(!r)*generation=value;
	ipcbus_writer_fini(&w);
	return r;
}

static bool confirm_stays(uint64_t generation){
	if(usb_composite_selftest_expire(generation,true))return false;
	usb_composite_switch status;
	usb_composite_switch_status(&status);
	return status.generation==generation&&!status.testing&&!status.pending;
}

static uint8_t source_byte(uint64_t offset){
	return (uint8_t)(offset^(offset>>8)^(offset>>16)^(offset>>24)^0xa5U);
}

static int source_submit(gendisk*disk,bio*b){
	uint64_t offset=b->sector*512U;
	int r=b->op==BIO_READ?0:EROFS;
	(void)disk;
	for(size_t i=0;!r&&i<b->vec_count;i++){
		uint8_t*p=bio_vec_data(&b->vecs[i]);
		for(size_t j=0;j<b->vecs[i].len;j++)p[j]=source_byte(offset++);
	}
	bio_endio(b,r);
	return 0;
}

static int source_flush(gendisk*disk){
	(void)disk;
	return 0;
}

static const block_device_operations source_ops={.submit=source_submit,.flush=source_flush};

static usb_function*model_function(composition_model*m,const char*name){
	usb_composite_state*state=m->controller.gadget.driver_data;
	for(unsigned i=0;state&&i<state->function_count;i++)
		if(!strcmp(state->functions[i].driver->name,name))return &state->functions[i];
	return NULL;
}

static bool enable_ncm_data(composition_model*m){
	usb_function*f=model_function(m,"cdc-ncm");
	if(!f)return false;
	uint8_t interface=usb_function_interface(f,1);
	usb_ctrlrequest request={.bRequestType=USB_RECIP_INTERFACE,
		.bRequest=USB_REQ_SET_INTERFACE,.wValue=usb_cpu_to_le16(1),.wIndex=usb_cpu_to_le16(interface)};
	return model_control(m,request,NULL,0,NULL)&&
		m->controller.gadget.interface_alt[interface]==1&&
		f->endpoints[1]->enabled&&f->endpoints[2]->enabled;
}

static bool read_mtp_status(composition_model*m){
	enum{GET_DEVICE_STATUS=0x67,RESPONSE_OK=0x2001};
	usb_function*f=model_function(m,"mtp");
	uint8_t status[4];
	size_t length=0;
	if(!f)return false;
	usb_ctrlrequest request={.bRequestType=USB_DIR_IN|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		.bRequest=GET_DEVICE_STATUS,.wIndex=usb_cpu_to_le16(usb_function_interface(f,0)),
		.wLength=usb_cpu_to_le16(sizeof(status))};
	return model_control(m,request,status,sizeof(status),&length)&&length==sizeof(status)&&
		usb_get_le16(status)==sizeof(status)&&usb_get_le16(status+2)==RESPONSE_OK;
}

static void test_mtp_compositions(composition_model*m,ipcbus_kconn*conn){
	const char*targets[]={"ums,adb,cdc-ncm,mtp","uas,adb,cdc-ncm,mtp"};
	uint64_t generation;
	int r;
	bool ready=enumerate(m,1);
	check(ready,"enumerate the ADB composition before testing MTP switches");
	if(!ready)return;
	unsigned disconnects=m->disconnects;
	check(guarded_switch(conn,"mtp,ptp,adb",3600,&generation)==EBUSY&&
		m->disconnects==disconnects&&usb_composite_is_configured(),
		"reject incompatible image functions without disconnecting ADB");
	for(unsigned i=0;i<ARRAY_SIZE(targets);i++){
		r=guarded_switch(conn,targets[i],3600,&generation);
		bool applied=!r&&wait_switch(conn,true)&&enumerate(m,5);
		check(applied,i?"enumerate MTP with UAS, ADB and NCM":"enumerate MTP with UMS, ADB and NCM");
		if(!r){
			check(applied&&enable_ncm_data(m)&&read_mtp_status(m),
				"route class requests to the MTP interface while NCM data is active");
			bool confirmed=applied&&!usb_composite_confirm(generation)&&wait_switch(conn,false);
			check(confirmed,"keep the confirmed MTP composition");
			if(confirmed)continue;
			(void)usb_composite_selftest_expire(generation,false);
			(void)wait_switch(conn,false);
		}
	}
	check(!usb_composite_set_functions("adb")&&enumerate(m,1)&&!model_function(m,"mtp"),
		"switch away from MTP and re-enumerate ADB alone");
}

static dwc3_request*wait_transfer(composition_model*m,dwc3_ep*ep){
	dwc3_gadget*g=&m->controller;
	selftest_wait_loop_state("DWC3 endpoint publishes its active transfer",
		"endpoint=%u active_request=none",(unsigned)ep->physical){
		uintn_t flags=spinlock_lock_irqsave(&g->lock);
		dwc3_request*request=ep->active;
		if(!request)completion_reinit(&m->transfer_ready[ep->physical]);
		spinlock_unlock_irqrestore(&g->lock,flags);
		if(request)return request;
		if(selftest_wait_completion(&m->transfer_ready[ep->physical]))return NULL;
	}
}

static dwc3_request*wait_transfer_limited(composition_model*m,dwc3_ep*ep){
	dwc3_gadget*g=&m->controller;
	for(unsigned i=0;i<200;i++){
		uintn_t flags=spinlock_lock_irqsave(&g->lock);
		dwc3_request*request=ep->active;
		spinlock_unlock_irqrestore(&g->lock,flags);
		if(request)return request;
		task_msleep(10);
	}
	return NULL;
}

static bool finish_transfer(composition_model*m,dwc3_ep*ep,const void*data,size_t actual){
	uintn_t flags=spinlock_lock_irqsave(&m->controller.lock);
	dwc3_request*request=ep->active;
	bool complete;
	if(!request||actual>request->request.length){
		spinlock_unlock_irqrestore(&m->controller.lock,flags);
		return false;
	}
	if(data){
		memcpy(request->request.buf,data,actual);
		dma_sync_single_for_device(m->controller.dma_dev,request->request.dma,request->request.length,DMA_TO_DEVICE);
	}
	size_t remaining=actual;
	unsigned status=actual<request->request.length?DWC3_DEPEVT_STATUS_SHORT:0;
	for(unsigned i=0;i<request->total_trbs;i++){
		size_t length=ep->trbs[i].size&DWC3_TRB_SIZE_MASK;
		size_t done=MIN(length,remaining);
		ep->trbs[i].size=(uint32_t)(length-done);
		ep->trbs[i].ctrl&=~DWC3_TRB_CTRL_HWO;
		remaining-=done;
	}
	complete=!remaining;
	spinlock_unlock_irqrestore(&m->controller.lock,flags);
	return complete&&model_event(m,(ep->physical<<1)|(DWC3_DEPEVT_XFERCOMPLETE<<6)|(status<<12));
}

static void test_bulk_queue(composition_model*m){
	enum{DEPTH=8,SIZE=256*1024,TRANSFERS=DWC3_TRB_USABLE+5};
	dwc3_ep*ep=&m->controller.eps[MODEL_EPS-2];
	usb_endpoint_descriptor desc={
		.bLength=sizeof(desc),.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=ep->ep.address,.bmAttributes=USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize=usb_cpu_to_le16(1024),
	};
	usb_request*requests[DEPTH]={0};
	uint8_t*pattern=malloc(SIZE);
	unsigned count=0,updates=m->bulk_updates,stops=m->bulk_stops;
	uint64_t start=timer_read_milliseconds(),elapsed;
	if(!pattern||usb_ep_enable(&ep->ep,&desc,NULL))goto done;
	for(unsigned i=0;i<SIZE;i++)pattern[i]=source_byte(i);
	for(unsigned i=0;i<DEPTH;i++){
		usb_request*r=requests[i]=usb_ep_alloc_request(&ep->ep);
		if(!r||!(r->buf=memalign(PAGE_SIZE,SIZE)))goto done;
		r->length=SIZE;
		if(usb_ep_queue(&ep->ep,r))goto done;
	}
	start=timer_read_milliseconds();
	for(;count<TRANSFERS;count++){
		usb_request*r=requests[count%DEPTH];
		dwc3_request*active=wait_transfer(m,ep);
		if(!active||&active->request!=r)break;
		unsigned slot=(m->bulk_updates-updates)%DWC3_TRB_USABLE;
		dwc3_trb*trb=&ep->trbs[slot];
		if(!(trb->ctrl&DWC3_TRB_CTRL_HWO)||(trb->size&DWC3_TRB_SIZE_MASK)!=SIZE||
		   trb->bpl!=dwc3_dma_low(r->dma)||trb->bph!=dwc3_dma_high(r->dma))break;
		pattern[0]=count;
		memcpy(r->buf,pattern,SIZE);
		dma_sync_single_for_device(m->controller.dma_dev,r->dma,SIZE,DMA_TO_DEVICE);
		trb->size=0;
		trb->ctrl&=~DWC3_TRB_CTRL_HWO;
		if(!model_event(m,(ep->physical<<1)|(DWC3_DEPEVT_XFERINPROGRESS<<6)|
			(DWC3_DEPEVT_STATUS_IOC<<12)))break;
		if(r->status||r->actual!=SIZE||memcmp(r->buf,pattern,SIZE))break;
		if(count+DEPTH<TRANSFERS&&usb_ep_queue(&ep->ep,r))break;
	}
done:
	elapsed=timer_read_milliseconds()-start;
	log_debug("DWC3 bulk OUT loopback: %u bytes, %llu ms, %llu MB/s, %u updates, %u stops",
		count*SIZE,(unsigned long long)elapsed,
		(unsigned long long)count*SIZE/MAX(elapsed,1U)/1000,
		m->bulk_updates-updates,m->bulk_stops-stops);
	check(count==TRANSFERS&&m->bulk_updates-updates==TRANSFERS-1&&m->bulk_stops==stops,
		"verify queued bulk data across a ring wrap without stopping between requests");
	check(!usb_ep_disable(&ep->ep)&&!ep->transfer_started,"retire the idle bulk resource on disable");
	for(unsigned i=0;i<DEPTH;i++)if(requests[i]){
		free(requests[i]->buf);
		usb_ep_free_request(&ep->ep,requests[i]);
	}
	free(pattern);
}

static void test_adb_cnxn(composition_model *m, unsigned int rejections,
			  bool delayed)
{
	static const char legacy_banner[]="host::features=shell_v2,cmd";
	static const char delayed_banner[]="host::features=shell_v2,cmd,delayed_ack";
	const char *banner=delayed?delayed_banner:legacy_banner;
	usb_function*f=model_function(m,"adb");
	adb_state*state=f?f->private:NULL;
	dwc3_request*request;
	uint32_t checksum=0,reply_length;
	adb_message message;
	size_t length=strlen(banner);
	if(!f||!state){check(false,"prepare the ADB CNXN fixture");return;}
	state->no_auth=true;
	request=wait_transfer(m,dwc3_ep_from_usb(f->endpoints[0]));
	check(request && request->request.length == ADB_RX_CHUNK_SIZE,
		"ADB keeps one large OUT request in flight");
	if(!request)return;
	for(size_t i=0;i<length;i++)checksum+=(uint8_t)banner[i];
	message=(adb_message){
		.command=usb_cpu_to_le32(ADB_COMMAND_CNXN),
		.arg0=usb_cpu_to_le32(ADB_PROTOCOL_VERSION),
		.arg1=usb_cpu_to_le32(ADB_MAX_PAYLOAD),
		.data_length=usb_cpu_to_le32((uint32_t)length),
		.data_checksum=usb_cpu_to_le32(checksum),
		.magic=usb_cpu_to_le32(ADB_COMMAND_CNXN^UINT32_MAX),
	};
	m->fail_queue=f->endpoints[0];
	m->reject_queues = rejections;
	unsigned queue_failures=m->queue_failures;
	check(finish_transfer(m,dwc3_ep_from_usb(f->endpoints[0]),&message,sizeof(message)),
		"the CNXN header completes as its own OUT transfer");
	request=wait_transfer(m,dwc3_ep_from_usb(f->endpoints[0]));
	check(request&&request->request.buf==state->rx_buffer+sizeof(adb_message)&&
		request->request.length == MIN(ADB_RX_CHUNK_SIZE,
			ADB_RX_BUFFER_SIZE - sizeof(adb_message)),
		"the ADB receive path immediately requeues the CNXN payload");
	check(request && m->queue_failures == queue_failures + rejections &&
		!m->reject_queues && !state->rx_error && f->endpoints[0]->enabled,
		"recover every consecutive OUT rejection without another host transfer");
	if(!request)return;
	check(finish_transfer(m,dwc3_ep_from_usb(f->endpoints[0]),banner,length),
		"the CNXN payload completes as a second OUT transfer");
	request=wait_transfer(m,dwc3_ep_from_usb(f->endpoints[1]));
	check(request&&request->request.length==sizeof(adb_message)&&
		usb_get_le32(request->request.buf)==ADB_COMMAND_CNXN,
		"the host receives a CNXN reply after header and payload");
	if(!request)return;
	reply_length=usb_get_le32((uint8_t*)request->request.buf+12);
	check(finish_transfer(m,dwc3_ep_from_usb(f->endpoints[1]),NULL,sizeof(adb_message)),
		"the CNXN reply header completes");
	request=wait_transfer(m,dwc3_ep_from_usb(f->endpoints[1]));
	check(request&&reply_length&&request->request.length==reply_length&&
		memmem(request->request.buf,request->request.length,"device::",8)&&
		(!delayed||memmem(request->request.buf,request->request.length,
			"delayed_ack",sizeof("delayed_ack")-1)),
		delayed?"the CNXN reply advertises delayed acknowledgements":
		"the CNXN reply payload follows its header");
	if(request)(void)finish_transfer(m,dwc3_ep_from_usb(f->endpoints[1]),NULL,
		request->request.length);
}

static void test_adb_bulk_rate(composition_model*m){
	usb_function*f=model_function(m,"adb");
	adb_state*state=f?f->private:NULL;
	uint8_t*data=malloc(ADB_MAX_PAYLOAD),*copy=malloc(ADB_MAX_PAYLOAD);
	unsigned frames=0,requests=0,overlaps=0;
	uint64_t start=timer_read_milliseconds(),elapsed;
	if(!state||!data||!copy)goto done;
	dwc3_ep*out=dwc3_ep_from_usb(f->endpoints[0]);
	dwc3_ep*in=dwc3_ep_from_usb(f->endpoints[1]);
	adb_session*s=&state->sessions[0];
	adb_message msg={
		.command=usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0=usb_cpu_to_le32(7),.arg1=usb_cpu_to_le32(3),
		.data_length=usb_cpu_to_le32(ADB_MAX_PAYLOAD),
		.magic=usb_cpu_to_le32(~ADB_COMMAND_WRTE),
	};
	s->state=state;s->remote_id=7;s->local_id=3;s->active=true;s->stopped=false;
	for(size_t i=0;i<ADB_MAX_PAYLOAD;i++)data[i]=(uint8_t)(i^(i>>13));
	start=timer_read_milliseconds();
	for(;frames<16;frames++){
		size_t used=0;
		data[0]=(uint8_t)frames;
		if(!wait_transfer(m,out)||!finish_transfer(m,out,&msg,sizeof(msg)))break;
		for(size_t n=0;n<ADB_MAX_PAYLOAD;){
			dwc3_request*r=wait_transfer(m,out);
			if(!r||!r->request.length)goto done;
			if(!n&&state->out_tail->queued)overlaps++;
			size_t count=MIN(r->request.length,ADB_MAX_PAYLOAD-n);
			if(!finish_transfer(m,out,data+n,count))goto done;
			n+=count;requests++;
		}
		if(adb_stream_read(s,copy,ADB_MAX_PAYLOAD,&used,true)||
			used!=ADB_MAX_PAYLOAD||memcmp(copy,data,used))break;
		dwc3_request*r=wait_transfer(m,in);
		if(!r||r->request.length!=sizeof(msg)||
		   usb_get_le32(r->request.buf)!=ADB_COMMAND_OKAY||
		   !finish_transfer(m,in,NULL,sizeof(msg)))break;
	}
done:
	elapsed=timer_read_milliseconds()-start;
	log_debug("ADB bulk OUT loopback: %u MiB, %u payload requests, %llu ms",
		frames,requests,(unsigned long long)elapsed);
	check(frames==16&&requests==2*frames&&overlaps,
		"receive full WRTE payloads in order with overlapping bulk OUT requests");
	free(copy);free(data);
}

struct adb_bulk_writer{
	adb_session*session;
	uint8_t*data;
};

static int adb_bulk_send(void*arg){
	struct adb_bulk_writer*w=arg;
	for(unsigned frame=0;frame<16;frame++){
		w->data[0]=(uint8_t)frame;
		int r=adb_stream_write(w->session,w->data,ADB_MAX_PAYLOAD);
		if(r)return r;
	}
	return 0;
}

static void test_adb_bulk_in_rate(composition_model*m,bool delayed){
	usb_function*f=model_function(m,"adb");
	adb_state*state=f?f->private:NULL;
	struct adb_bulk_writer w={.data=malloc(ADB_MAX_PAYLOAD)};
	uint8_t*expected=malloc(ADB_MAX_PAYLOAD);
	unsigned frames=0;
	uint64_t start=timer_read_milliseconds();
	int result=EIO;
	if(!state||!w.data||!expected)goto done;
	w.session=&state->sessions[0];
	w.session->delayed_ack=delayed;
	w.session->tx_credit=w.session->tx_window=delayed?4*ADB_MAX_PAYLOAD:0;
	dwc3_ep*out=dwc3_ep_from_usb(f->endpoints[0]);
	dwc3_ep*in=dwc3_ep_from_usb(f->endpoints[1]);
	for(size_t i=0;i<ADB_MAX_PAYLOAD;i++)expected[i]=(uint8_t)(i^(i>>7));
	memcpy(w.data,expected,ADB_MAX_PAYLOAD);
	adb_message ack={
		.command=usb_cpu_to_le32(ADB_COMMAND_OKAY),
		.arg0=usb_cpu_to_le32(w.session->remote_id),
		.arg1=usb_cpu_to_le32(w.session->local_id),
		.data_length=usb_cpu_to_le32(delayed?sizeof(uint32_t):0),
		.magic=usb_cpu_to_le32(~ADB_COMMAND_OKAY),
	};
	task*writer=task_create_kernel_ex("adb-bulk-write",adb_bulk_send,&w,TASK_PRIORITY_DEFAULT,false);
	if(!writer)goto done;
	if(task_start(writer)){task_free(writer);goto done;}
	start=timer_read_milliseconds();
	for(;frames<16;frames++){
		dwc3_request*r=wait_transfer(m,in);
		if(!r||r->request.length!=sizeof(ack)||usb_get_le32(r->request.buf)!=ADB_COMMAND_WRTE||
		   usb_get_le32((uint8_t*)r->request.buf+12)!=ADB_MAX_PAYLOAD||
		   !finish_transfer(m,in,NULL,sizeof(ack)))break;
		r=wait_transfer(m,in);
		expected[0]=(uint8_t)frames;
		if(!r||r->request.length!=ADB_MAX_PAYLOAD||memcmp(r->request.buf,expected,ADB_MAX_PAYLOAD)||
		   !finish_transfer(m,in,NULL,ADB_MAX_PAYLOAD))break;
		if(delayed&&(frames+1)%4)continue;
		if(delayed&&(in->active||w.session->tx_credit!=0))break;
		if(delayed&&frames==15)continue;
		if(!wait_transfer(m,out)||!finish_transfer(m,out,&ack,sizeof(ack)))break;
		if(delayed){
			uint32_t credit=usb_cpu_to_le32(4*ADB_MAX_PAYLOAD);
			if(!wait_transfer(m,out)||!finish_transfer(m,out,&credit,sizeof(credit)))break;
		}
	}
	if(frames!=16)adb_protocol_reset(state);
	if(task_join(writer,&result))result=EIO;
done:
	log_debug("ADB bulk IN loopback (delayed=%d): %u MiB, %llu ms",delayed,frames,
			(unsigned long long)(timer_read_milliseconds()-start));
	check(frames==16&&!result,delayed?
		"send four full WRTEs per delayed credit window and resume":
		"send verified WRTE payloads and consume their acknowledgements");
	free(expected);free(w.data);
}

static void test_adb_delayed_ack_edges(composition_model *m)
{
	usb_function *f=model_function(m,"adb");
	adb_state *state=f?f->private:NULL;
	uint32_t credit=usb_cpu_to_le32(4096U);
	adb_message ack={
		.command=usb_cpu_to_le32(ADB_COMMAND_OKAY),
		.arg0=usb_cpu_to_le32(7),.arg1=usb_cpu_to_le32(3),
		.data_length=usb_cpu_to_le32(sizeof(credit)),
		.magic=usb_cpu_to_le32(~ADB_COMMAND_OKAY),
	};
	if(!state){check(false,"prepare delayed ACK edge fixture");return;}
	adb_session*s=&state->sessions[0];
	s->state=state;s->active=true;s->stopped=false;s->local_id=3;s->remote_id=7;
	s->delayed_ack=false;s->waiting_ack=true;s->next_write=NULL;
	check(!adb_protocol_receive(state,&ack,NULL,0)&&
		  !adb_protocol_receive(state,&ack,NULL,0)&&!s->waiting_ack&&!s->next_write,
		"duplicate legacy OKAY leaves an idle stream idle");
	s->delayed_ack=true;s->tx_credit=0;s->tx_window=4096;
	check(!adb_protocol_receive(state,&ack,&credit,sizeof(credit))&&
		  !adb_protocol_receive(state,&ack,&credit,sizeof(credit))&&s->tx_credit==4096,
		"duplicate delayed OKAY cannot exceed the window");
	credit=usb_cpu_to_le32((uint32_t)-2048);
	check(!adb_protocol_receive(state,&ack,&credit,sizeof(credit))&&
		  !adb_protocol_receive(state,&ack,NULL,0)&&s->tx_credit==2048,
		"apply signed delayed credit and ignore an empty OKAY");
	credit=usb_cpu_to_le32(8192U);
	check(!adb_protocol_receive(state,&ack,&credit,sizeof(credit))&&s->tx_credit==2048,
		"ignore positive credit beyond the negotiated window");
}

static void test_adb_delayed_receive(composition_model *m)
{
	usb_function*f=model_function(m,"adb");
	adb_state*state=f?f->private:NULL;
	uint8_t*data=malloc(ADB_MAX_PAYLOAD),*copy=malloc(ADB_MAX_PAYLOAD);
	adb_message write={
		.command=usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0=usb_cpu_to_le32(7),.arg1=usb_cpu_to_le32(3),
		.data_length=usb_cpu_to_le32(ADB_MAX_PAYLOAD),
		.magic=usb_cpu_to_le32(~ADB_COMMAND_WRTE),
	};
	unsigned verified=0;
	if(!state||!data||!copy)goto done;
	dwc3_ep*in=dwc3_ep_from_usb(f->endpoints[1]);
	adb_session*s=&state->sessions[0];
	adb_session_stop(s);
	s->state=state;s->active=true;s->stopped=false;s->local_id=3;s->remote_id=7;
	s->delayed_ack=true;s->rx_window=ADB_DELAYED_ACK_INITIAL;
	for(size_t i=0;i<ADB_MAX_PAYLOAD;i++)data[i]=(uint8_t)(i^(i>>13));
	for(unsigned round=0;round<2;round++){
		unsigned frames=ADB_DELAYED_ACK_INITIAL/ADB_MAX_PAYLOAD;
		for(unsigned i=0;i<frames;i++){
			data[0]=(uint8_t)(i+round*frames);
			if(adb_protocol_receive(state,&write,data,ADB_MAX_PAYLOAD))goto done;
		}
		for(unsigned i=0;i<frames;i++){
			size_t used;
			data[0]=(uint8_t)(i+round*frames);
			if(adb_stream_read(s,copy,ADB_MAX_PAYLOAD,&used,false)||
			   used!=ADB_MAX_PAYLOAD||memcmp(data,copy,used))goto done;
			dwc3_request*r=wait_transfer(m,in);
			if(!r||usb_get_le32(r->request.buf)!=ADB_COMMAND_OKAY||
			   !finish_transfer(m,in,NULL,sizeof(write)))goto done;
			r=wait_transfer(m,in);
			if(!r||r->request.length!=sizeof(uint32_t)||
			   usb_get_le32(r->request.buf)!=used||
			   !finish_transfer(m,in,NULL,sizeof(uint32_t)))goto done;
			verified++;
		}
	}
done:
	check(verified==2*ADB_DELAYED_ACK_INITIAL/ADB_MAX_PAYLOAD,
		"receive a bounded delayed window and return consumed bytes");
	if(state){
		adb_session*s=&state->sessions[0];
		adb_session_stop(s);
		s->delayed_ack=false;
	}
	free(copy);free(data);
}

/* Leaves a stream closed for an overflow as an OPEN would find it: the tests share the slots. */
static void adb_delayed_slot_reset(adb_session *session)
{
	adb_session_stop(session);
	session->close_requested = false;
	session->input_closed = false;
}

static void test_adb_delayed_window_tail(composition_model *m)
{
	usb_function *f=model_function(m,"adb");
	adb_state *state=f?f->private:NULL;
	uint8_t*data=malloc(ADB_MAX_PAYLOAD);
	adb_message write={
		.command=usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0=usb_cpu_to_le32(7),.arg1=usb_cpu_to_le32(3),
		.magic=usb_cpu_to_le32(~ADB_COMMAND_WRTE),
	};
	const size_t half=ADB_MAX_PAYLOAD/2;
	adb_session*other;
	if(!state||!data)goto done;
	adb_session*s=&state->sessions[0];
	other=&state->sessions[1];
	adb_session_stop(s);
	adb_session_stop(other);
	state->connected=true;state->delayed_ack=true;
	s->state=state;s->active=true;s->stopped=false;s->finished=false;
	s->close_requested=false;s->input_closed=false;s->delayed_ack=true;
	s->rx_window=ADB_DELAYED_ACK_INITIAL;
	s->local_id=3;s->remote_id=7;
	other->state=state;other->active=true;other->stopped=false;other->finished=false;
	other->close_requested=false;other->input_closed=false;
	other->delayed_ack=true;other->rx_window=ADB_DELAYED_ACK_INITIAL;
	other->local_id=4;other->remote_id=8;
	for(size_t i=0;i<ADB_MAX_PAYLOAD;i++)data[i]=(uint8_t)(i^(i>>11));
	write.data_length=usb_cpu_to_le32((uint32_t)half);
	check(!adb_protocol_receive(state,&write,data,half),
		"accept a delayed frame prefix before the initial window ends");
	write.data_length=usb_cpu_to_le32(ADB_MAX_PAYLOAD);
	for(unsigned i=0;i<3;i++)
		if(adb_protocol_receive(state,&write,data,ADB_MAX_PAYLOAD))goto done;
	check(!adb_protocol_receive(state,&write,data,ADB_MAX_PAYLOAD),
		"accept the final delayed frame that crosses the receive window");
	check(s->rx_used==ADB_DELAYED_ACK_INITIAL+half,
		"retain the complete delayed tail inside the bounded receive ring");
	{
		size_t committed = state->delayed_rx_committed;
		int result;

		/* Every byte beyond the windows is reserved: none is left to go over. */
		state->delayed_rx_committed = ADB_DELAYED_RX_GLOBAL_SIZE;
		result = adb_protocol_receive(state, &write, data, ADB_MAX_PAYLOAD);
		state->delayed_rx_committed = committed;
		check(!result, "consume an overflowing delayed frame without a transport error");
		check(s->stopped, "close only the overflowing delayed stream");
		check(other->active, "keep another delayed stream active after overflow");
	}
	check(state->connected,"keep the ADB transport alive after stream overflow");
	{
		dwc3_request*r=wait_transfer(m,dwc3_ep_from_usb(f->endpoints[1]));
		check(r&&usb_get_le32(r->request.buf)==ADB_COMMAND_CLSE&&
			finish_transfer(m,dwc3_ep_from_usb(f->endpoints[1]),NULL,
				r->request.length),
			"report the delayed overflow with a stream CLSE");
	}
done:
	if(state){
		adb_delayed_slot_reset(&state->sessions[0]);
		adb_delayed_slot_reset(&state->sessions[1]);
	}
	free(data);
}

#ifdef CONFIG_SELFTEST
static void adb_delayed_rx_stop_hook(adb_state *state, adb_session *session)
{
	state->delayed_rx_pause = NULL;
	adb_session_stop(session);
}
#endif

static bool adb_delayed_finish_read(composition_model *m, dwc3_ep *in,
					 size_t used)
{
	dwc3_request *request = wait_transfer(m, in);

	if (!request || request->request.length != sizeof(adb_message) ||
	    usb_get_le32(request->request.buf) != ADB_COMMAND_OKAY ||
	    !finish_transfer(m, in, NULL, sizeof(adb_message)))
		return false;
	request = wait_transfer(m, in);
	return request && request->request.length == sizeof(uint32_t) &&
		usb_get_le32(request->request.buf) == used &&
		finish_transfer(m, in, NULL, sizeof(uint32_t));
}

static void test_adb_delayed_many_streams(composition_model *m)
{
	usb_function *f = model_function(m, "adb");
	adb_state *state = f ? f->private : NULL;
	dwc3_ep *in = f ? dwc3_ep_from_usb(f->endpoints[1]) : NULL;
	uint8_t *data = malloc(ADB_MAX_PAYLOAD), *copy = malloc(ADB_MAX_PAYLOAD);
	const size_t tail = ADB_DELAYED_RX_MIN_WINDOW;
	unsigned completed = 0;

	if (!state || !in || !data || !copy)
		goto done;
	state->connected = true;
	state->delayed_ack = true;
	for (unsigned i = 0; i < ADB_MAX_SESSIONS; i++)
		adb_session_stop(&state->sessions[i]);
	state->delayed_rx_committed = 0;
	for (unsigned i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *s = &state->sessions[i];
		size_t available, reserve, window;

		available = ADB_DELAYED_RX_GLOBAL_SIZE - state->delayed_rx_committed;
		reserve = (ADB_MAX_SESSIONS - i - 1U) * ADB_DELAYED_RX_MIN_WINDOW;
		window = MIN((size_t)ADB_DELAYED_ACK_INITIAL, available - reserve);
		s->state = state;
		s->active = true;
		s->stopped = false;
		s->finished = false;
		s->delayed_ack = true;
		s->rx_window = (uint32_t)window;
		state->delayed_rx_committed += window;
		s->local_id = i + 1;
		s->remote_id = 0x100 + i;
		for (size_t n = 0; n < ADB_MAX_PAYLOAD; n++)
			data[n] = (uint8_t)(n ^ (n >> 9) ^ i);
		adb_message write = {
			.command = usb_cpu_to_le32(ADB_COMMAND_WRTE),
			.arg0 = usb_cpu_to_le32(s->remote_id),
			.arg1 = usb_cpu_to_le32(s->local_id),
			.data_length = usb_cpu_to_le32(ADB_MAX_PAYLOAD),
			.magic = usb_cpu_to_le32(~ADB_COMMAND_WRTE),
		};
		if (adb_protocol_receive(state, &write, data, ADB_MAX_PAYLOAD))
			break;
		size_t used;
		if (adb_stream_read(s, copy, ADB_MAX_PAYLOAD, &used, false) ||
			used != ADB_MAX_PAYLOAD || memcmp(copy, data, used) ||
			!adb_delayed_finish_read(m, in, used))
			break;
		write.data_length = usb_cpu_to_le32((uint32_t)tail);
		if (adb_protocol_receive(state, &write, data, tail) ||
			adb_stream_read(s, copy, ADB_MAX_PAYLOAD, &used, false) ||
			used != tail || memcmp(copy, data, used) ||
			!adb_delayed_finish_read(m, in, used))
			break;
		completed++;
	}
	check(completed == ADB_MAX_SESSIONS,
		"all 32 delayed streams transfer more than one MiB with quota-sized queues");
done:
	if (state)
		for (unsigned i = 0; i < ADB_MAX_SESSIONS; i++)
			adb_session_stop(&state->sessions[i]);
	free(copy);
	free(data);
}

static void test_adb_delayed_small_packet_cap(composition_model *m)
{
	usb_function *f = model_function(m, "adb");
	adb_state *state = f ? f->private : NULL;
	uint8_t byte = 0xa5;
	unsigned sent = 0;
	bool closed = false;

	if (!state)
		return;
	state->connected = true;
	state->delayed_ack = true;
	for (unsigned i = 0; i < ADB_MAX_SESSIONS; i++)
		adb_session_stop(&state->sessions[i]);
	state->delayed_rx_committed = 0;
	for (unsigned i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *s = &state->sessions[i];
		s->state = state;
		s->active = true;
		s->stopped = false;
		s->finished = false;
		s->delayed_ack = true;
		s->rx_window = ADB_DELAYED_ACK_INITIAL;
		s->local_id = i + 1;
		s->remote_id = 0x200 + i;
	}
	for (unsigned i = 0; i < ADB_DELAYED_RX_GLOBAL_SIZE / ADB_DELAYED_RX_PACKET_COST;
		 i++) {
		adb_session *s = &state->sessions[i % ADB_MAX_SESSIONS];
		adb_message write = {
			.command = usb_cpu_to_le32(ADB_COMMAND_WRTE),
			.arg0 = usb_cpu_to_le32(s->remote_id),
			.arg1 = usb_cpu_to_le32(s->local_id),
			.data_length = usb_cpu_to_le32(1),
			.magic = usb_cpu_to_le32(~ADB_COMMAND_WRTE),
		};
		if (adb_protocol_receive(state, &write, &byte, 1))
			break;
		sent++;
		if (s->stopped) {
			closed = true;
			break;
		}
	}
	check(sent > 10000 && closed &&
		state->delayed_rx_allocated <= ADB_DELAYED_RX_GLOBAL_SIZE,
		"charge many small delayed packets against the global memory cap");
	check(state->delayed_rx_allocated <= ADB_DELAYED_RX_GLOBAL_SIZE,
		"small delayed packets never exceed the global allocation limit");
	for (unsigned i = 0; i < ADB_MAX_SESSIONS; i++)
		adb_delayed_slot_reset(&state->sessions[i]);
}

static void test_adb_delayed_receive_race(composition_model *m)
{
	usb_function *f = model_function(m, "adb");
	adb_state *state = f ? f->private : NULL;
	uint8_t byte = 0x5a;
	adb_message write = {
		.command = usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0 = usb_cpu_to_le32(7), .arg1 = usb_cpu_to_le32(3),
		.data_length = usb_cpu_to_le32(1),
		.magic = usb_cpu_to_le32(~ADB_COMMAND_WRTE),
	};

	if (!state)
		return;
	state->connected = true;
	state->delayed_ack = true;
	adb_session *s = &state->sessions[0];
	adb_session_stop(s);
	s->state = state;
	s->active = true;
	s->stopped = false;
	s->delayed_ack = true;
	s->rx_window = ADB_DELAYED_ACK_INITIAL;
	s->local_id = 3;
	s->remote_id = 7;
#ifdef CONFIG_SELFTEST
	state->delayed_rx_pause = adb_delayed_rx_stop_hook;
	check(!adb_protocol_receive(state, &write, &byte, 1) && !s->active &&
		!s->rx_head && !state->delayed_rx_allocated,
		"discard a delayed packet when disconnect stops its session while unlocked");
#else
	check(true, "delayed receive race hook is available only in selftest builds");
#endif
	adb_session_stop(s);
	/* The tests that follow use streams of a peer without the feature. */
	state->delayed_ack = false;
}

static void test_adb_split_errors(composition_model *m)
{
	usb_function*f=model_function(m,"adb");
	adb_state*state=f?f->private:NULL;
	size_t half=ADB_MAX_PAYLOAD/2,used=0;
	uint8_t*data=malloc(ADB_MAX_PAYLOAD),*copy=malloc(ADB_MAX_PAYLOAD);
	adb_message write={
		.command=usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0=usb_cpu_to_le32(7),.arg1=usb_cpu_to_le32(3),
		.data_length=usb_cpu_to_le32(ADB_MAX_PAYLOAD),
		.magic=usb_cpu_to_le32(~ADB_COMMAND_WRTE),
	};
	if(!state||!data||!copy)goto done;
	dwc3_ep*out=dwc3_ep_from_usb(f->endpoints[0]);
	dwc3_ep*in=dwc3_ep_from_usb(f->endpoints[1]);
	adb_session*s=&state->sessions[0];
	s->state=state;s->active=true;s->stopped=false;s->delayed_ack=false;
	s->local_id=3;s->remote_id=7;
	for(size_t i=0;i<ADB_MAX_PAYLOAD;i++)data[i]=(uint8_t)(i^(i>>14)^(i>>19));
	m->fail_queue=f->endpoints[0];m->fail_request=state->out_tail;m->reject_queues=1;
	bool prefix=finish_transfer(m,out,&write,sizeof(write))&&
		!selftest_wait_completion(&m->watched_queue_done)&&wait_transfer(m,out);
	check(prefix&&m->queue_failures&& !state->out_tail->queued&&
		state->out_request->length==half,
		"reject the second split OUT request while keeping its prefix");
	m->fail_queue=NULL;m->fail_request=NULL;m->reject_queues=0;
	check(prefix&&finish_transfer(m,out,data,half)&&wait_transfer(m,out)&&
		state->out_request->buf==state->rx_buffer+sizeof(write)+half&&
		state->out_request->length==half&&finish_transfer(m,out,data+half,half)&&
		!adb_stream_read(s,copy,ADB_MAX_PAYLOAD,&used,true)&&
		used==ADB_MAX_PAYLOAD&&!memcmp(data,copy,used),
		"retry only the rejected suffix and deliver complete stream data");
	if(used){
		dwc3_request*r=wait_transfer(m,in);
		if(r)(void)finish_transfer(m,in,NULL,r->request.length);
	}
	m->fail_request=state->out_tail;
	bool queued=wait_transfer(m,out)&&finish_transfer(m,out,&write,sizeof(write))&&
		!selftest_wait_completion(&m->watched_queue_done);
	m->fail_request=NULL;
	check(queued&&state->out_request->queued&&state->out_tail->queued&&
		state->out_inflight==2,"arm both split OUT requests before disconnect");
	check(!f->driver->set_configuration(f,0)&&!out->active&&!out->pending_head&&
		!state->out_inflight&&!state->out_request->queued&&!state->out_tail->queued&&
		!f->driver->set_configuration(f,1),
		"disconnect drains both split OUT requests before reconfiguration");
done:
	free(copy);free(data);
}

static void test_adb_queue_exhaustion(composition_model *m)
{
	usb_function *f = model_function(m, "adb");
	adb_state *state = f ? f->private : NULL;
	unsigned int before = m->queue_failures;
	int r, result = 0;

	if (!state || !wait_transfer(m, dwc3_ep_from_usb(f->endpoints[0]))) {
		check(false, "prepare ADB terminal queue rejection");
		return;
	}
	m->fail_queue = f->endpoints[0];
	m->reject_queues = 32;
	check(finish_transfer(m, dwc3_ep_from_usb(f->endpoints[0]), NULL, 0),
	      "complete OUT before persistent queue rejection");
	r = selftest_wait_event(&state->changed,
		__atomic_load_n(&state->rx_error, __ATOMIC_ACQUIRE));
	check(!r && state->rx_error == EAGAIN && !state->out_pending &&
	      !state->out_request->queued &&
	      m->queue_failures - before == ADB_RX_RECOVERY_LIMIT + 1,
	      "exhausted recovery wakes waiters once with the terminal queue error");
	if (!r) {
		r = task_join(state->daemon, &result);
		if (!r)
			state->daemon = NULL;
		check(!r && result == EAGAIN,
		      "receiver exits with the queue error instead of awaiting a lost completion");
		check(adb_queue_message(state, ADB_COMMAND_CNXN, 0, 0, NULL, 0) == ESHUTDOWN,
		      "transmit waiters fail after terminal receive recovery");
	}
	m->reject_queues = 0;
	m->fail_queue = NULL;
}

static void test_adb_initial_rejection(composition_model *m)
{
	usb_function *f = model_function(m, "adb");
	adb_state *state = f ? f->private : NULL;
	unsigned int before = m->queue_failures;
	int r;

	if (!state) {
		check(false, "prepare ADB initial queue rejection");
		return;
	}
	m->fail_queue = f->endpoints[0];
	m->reject_queues = 2;
	r = f->driver->set_configuration(f, 1);
	check(!r && !state->rx_error && m->queue_failures == before + 2 &&
	      wait_transfer(m, dwc3_ep_from_usb(f->endpoints[0])),
	      "initial OUT submission also recovers two consecutive rejections");
	before = m->queue_failures;
	m->reject_queues = 32;
	r = f->driver->set_configuration(f, 1);
	check(r == EAGAIN && !state->configured && !state->daemon &&
	      !state->out_pending && !f->endpoints[0]->enabled &&
	      m->queue_failures - before == ADB_RX_RECOVERY_LIMIT + 1,
	      "initial recovery exhaustion returns its error and joins the notified receiver");
	m->reject_queues = 0;
	m->fail_queue = NULL;
	check(!f->driver->set_configuration(f, 1),
	      "configuration resets terminal receive failure for a new connection");
}

static void test_adb_error_before_wake(composition_model *m)
{
	usb_function *f = model_function(m, "adb");
	adb_state *state = f ? f->private : NULL;
	int r, result = 0;
	uintn_t flags;

	if (!state || !state->daemon ||
	    !wait_transfer(m, dwc3_ep_from_usb(f->endpoints[0]))) {
		check(false, "prepare ADB receiver with a published initial error");
		return;
	}
	/* Publish the terminal state before its notification can run the daemon. */
	flags = spinlock_lock_irqsave(&state->tx_lock);
	state->transport_error = true;
	__atomic_store_n(&state->rx_error, EAGAIN, __ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	complete(&state->rx_ready);
	r = task_join(state->daemon, &result);
	if (!r)
		state->daemon = NULL;
	check(!r && result == EAGAIN && state->transport_error && !state->resync,
	      "receiver preserves a preexisting error without resetting the connection");
	check(!f->driver->set_configuration(f, 1),
	      "reconfigure after an error published before the receiver wake");
}

static bool bot_submit(composition_model*m,usb_function*f,const uint8_t*cdb,unsigned cdb_length,uint32_t host){
	uint8_t cbw[31]={0};
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[1]);
	if(!wait_transfer(m,ep))return false;
	storage_put_le32(cbw,0x43425355);storage_put_le32(cbw+4,0x31415926);
	storage_put_le32(cbw+8,host);cbw[12]=host?0x80:0;cbw[14]=cdb_length;
	memcpy(cbw+15,cdb,cdb_length);
	return finish_transfer(m,ep,cbw,sizeof(cbw));
}

static bool bot_status(composition_model*m,usb_function*f,uint32_t residue){
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[0]);
	dwc3_request*request=wait_transfer(m,ep);
	if(!request)return false;
	uint8_t*p=request->request.buf;
	return request->request.length==13&&usb_get_le32(p)==0x53425355&&
		usb_get_le32(p+4)==0x31415926&&usb_get_le32(p+8)==residue&&!p[12]&&
		finish_transfer(m,ep,NULL,13);
}

static bool config_has_adb_interface(composition_model*m,unsigned*interfaces){
	uint8_t buffer[256];
	size_t length=0;
	unsigned bulk_in=0,bulk_out=0,found=0;
	bool adb=false;
	usb_ctrlrequest request={
		.bRequestType=USB_DIR_IN,.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=usb_cpu_to_le16(USB_DT_CONFIG<<8),
		.wLength=usb_cpu_to_le16(sizeof(buffer)),
	};
	if(!model_control(m,request,buffer,sizeof(buffer),&length)||length<9)return false;
	*interfaces=buffer[4];
	for(size_t pos=0;pos<length;){
		if(length-pos<2||buffer[pos]<2||buffer[pos]>length-pos)return false;
		if(buffer[pos+1]==USB_DT_INTERFACE){
			if(length-pos<9)return false;
			adb=buffer[pos+5]==USB_CLASS_VENDOR_SPEC&&
				buffer[pos+6]==0x42&&buffer[pos+7]==0x01;
			if(adb){
				found++;
				if(buffer[pos+2]||buffer[pos+4]!=2)return false;
			}
		}else if(buffer[pos+1]==USB_DT_ENDPOINT&&adb){
			if(length-pos<7)return false;
			if((buffer[pos+3]&USB_ENDPOINT_XFERTYPE_MASK)==USB_ENDPOINT_XFER_BULK){
				if(buffer[pos+2]&USB_DIR_IN)bulk_in++;
				else bulk_out++;
			}
		}
		pos+=buffer[pos];
	}
	return found==1&&bulk_in==1&&bulk_out==1;
}

static bool test_linux_ums_probe_failure(composition_model*m,usb_function*f){
	uint8_t cdb[10]={0x5a,0x08,0x0a,0x05,0,0,0,0x10,0,0};
	uint8_t sense[6]={0x03,0,0,0,18,0};
	storage_port*port=f?f->private:NULL;
	dwc3_ep*ep=f?dwc3_ep_from_usb(f->endpoints[0]):NULL;
	dwc3_request*request;
	bool good;
	if(!port||!ep||!bot_submit(m,f,cdb,sizeof(cdb),4096)){
		check(false,"prepare the Linux MODE SENSE(10) probe command");
		return false;
	}
	request=wait_transfer(m,ep);
	good=request&&request->request.length==0&&request->request.zero&&
		finish_transfer(m,ep,NULL,0);
	check(good,"a failed UMS probe command ends its IN data phase with a ZLP");
	if(!good)return false;
	request=wait_transfer(m,ep);
	good=request&&request->request.length==13&&
		usb_get_le32(request->request.buf)==0x53425355&&
		usb_get_le32(request->request.buf+4)==0x31415926&&
		usb_get_le32(request->request.buf+8)==4096&&
		((uint8_t*)request->request.buf)[12]==1;
	if(request)good=finish_transfer(m,ep,NULL,13)&&good;
	check(good,"a failed UMS probe command reports BOT FAILED, not PHASE ERROR");
	good=!port->bot.recovery&&!f->endpoints[0]->wedged&&!f->endpoints[1]->wedged&&good;
	check(good,"a failed UMS probe command does not wedge the UMS endpoints");
	if(!good)return false;
	if(!bot_submit(m,f,sense,sizeof(sense),18))return false;
	request=wait_transfer(m,ep);
	good=request&&request->request.length==18&&finish_transfer(m,ep,NULL,18);
	if(good){
		request=wait_transfer(m,ep);
		good=request&&request->request.length==13&&
			usb_get_le32(request->request.buf)==0x53425355&&
			usb_get_le32(request->request.buf+4)==0x31415926&&
			!usb_get_le32(request->request.buf+8)&&((uint8_t*)request->request.buf)[12]==0&&
			finish_transfer(m,ep,NULL,13);
	}
	check(good,"UMS accepts REQUEST SENSE after a failed probe command");
	return good;
}

static bool uas_submit(composition_model*m,usb_function*f,const uint8_t*cdb,unsigned tag){
	uint8_t iu[32]={1};
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[3]);
	dwc3_request*req=wait_transfer(m,ep);
	if(!req||!req->owns_buffer||!req->request.dma_mapped||req->using_bounce)return false;
	storage_put_be(iu+2,tag,2);memcpy(iu+16,cdb,16);
	return finish_transfer(m,ep,iu,sizeof(iu));
}

static bool uas_status(composition_model*m,usb_function*f,unsigned tag){
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[2]);
	dwc3_request*request=wait_transfer(m,ep);
	if(!request)return false;
	uint8_t*p=request->request.buf;
	bool good=request->owns_buffer&&request->request.dma_mapped&&!request->using_bounce&&
		request->request.length==16&&request->request.stream_id==tag&&
		p[0]==3&&storage_be(p+2,2)==tag&&!p[6];
	bool completed=finish_transfer(m,ep,NULL,request->request.length);
	flush_workqueue(((storage_port*)f->private)->wq);
	return completed&&good;
}

static void flush_uas_reset(usb_ep*ep,usb_request*request){
	dwc3_gadget*g=ep->gadget->controller_data;
	composition_model*m=container_of(g,composition_model,controller);
	request->complete=m->reset_complete;
	request->complete(ep,request);
	flush_workqueue(m->reset_wq);
}

static bool uas_pending_read(composition_model*m,usb_function*f){
	uint8_t cdb[16]={0x28};
	storage_put_be(cdb+7,2048,2);
	if(!uas_submit(m,f,cdb,1)||!wait_transfer(m,dwc3_ep_from_usb(f->endpoints[0])))return false;
	memzero(cdb,sizeof(cdb));
	bool good=uas_submit(m,f,cdb,2);
	flush_workqueue(((storage_port*)f->private)->wq);
	return good&&storage_luns[0].users==2;
}

static void test_uas_reset_stop(composition_model*m,usb_function*f,storage_command*command){
	uint8_t cdb[16]={0x1e};
	check(uas_submit(m,f,cdb,1)&&uas_status(m,f,1),"native UAS ALLOW completes");
	cdb[0]=0x1b;cdb[4]=2;
	check(uas_submit(m,f,cdb,1)&&uas_status(m,f,1)&&storage_luns[0].ejected,"native UAS eject returns success and closes media");
	cdb[4]=3;
	check(uas_submit(m,f,cdb,1)&&uas_status(m,f,1),"native UAS reload returns success");
	uint8_t sense[6]={3,0,0,0,18,0};
	storage_scsi_begin(command,0,sense,6);storage_scsi_end(command);
	if(!uas_pending_read(m,f)){check(false,"prepare pending UAS reset commands");return;}
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[0]);
	dwc3_request*request=ep->active;
	m->reset_complete=request->request.complete;
	m->reset_wq=((storage_port*)f->private)->wq;
	request->request.complete=flush_uas_reset;
	unsigned stalls=m->stalls;
	check(model_event(m,1U|(DWC3_DEVICE_EVENT_RESET<<8))&&!storage_luns[0].users,
		"host USB reset cancels active and queued UAS commands");
	check(m->stalls==stalls,"reset cancellation does not stall UAS pipes as a protocol error");
	usb_ctrlrequest setup={.bRequest=USB_REQ_SET_ADDRESS,.wValue=usb_cpu_to_le16(7)};
	bool good=model_control(m,setup,NULL,0,NULL);
	setup=(usb_ctrlrequest){.bRequest=USB_REQ_SET_CONFIGURATION,.wValue=usb_cpu_to_le16(1)};
	good=good&&model_control(m,setup,NULL,0,NULL);
	setup=(usb_ctrlrequest){.bRequestType=USB_RECIP_INTERFACE,.bRequest=USB_REQ_SET_INTERFACE,
		.wIndex=usb_cpu_to_le16(f->first_interface),.wValue=usb_cpu_to_le16(1)};
	good=good&&model_control(m,setup,NULL,0,NULL);
	memzero(cdb,sizeof(cdb));
	check(good&&uas_submit(m,f,cdb,1)&&uas_status(m,f,1),"UAS reconfigures after host reset and reuses tag one");
	if(!good||!uas_pending_read(m,f)){check(false,"prepare active UAS streams for disconnect");return;}
	request=dwc3_ep_from_usb(f->endpoints[0])->active;
	dma_addr_t dma=request->request.dma;
	unsigned resource=ep->resource_index;
	uintn_t flags=spinlock_lock_irqsave(&m->controller.lock);
	ep->resource_index=UINT_MAX;
	spinlock_unlock_irqrestore(&m->controller.lock,flags);
	m->require_end=true;
	int r=usb_composite_set_functions("adb");
	check(r==EIO&&request->request.queued&&request->request.dma_mapped&&
		request->request.dma==dma&&storage_luns[0].users==2,
		"a missing transfer ID retains the old UAS DMA and LUN references");
	if(r){
		flags=spinlock_lock_irqsave(&m->controller.lock);
		ep->resource_index=resource;
		spinlock_unlock_irqrestore(&m->controller.lock,flags);
	}
	if(r!=EIO){m->require_end=false;(void)usb_composite_set_functions("adb");return;}
	m->require_end=true;
	r=usb_composite_set_functions("adb");
	check(!r&&!storage_luns[0].users,
		"disconnect ends active UAS data resources before DEVCTRLHLT");
	m->require_end=false;m->halt_event=false;m->halt_waiting=false;
	if(r)(void)usb_composite_set_functions("adb");
}

static void test_uas_status_stop(composition_model*m){
	usb_function*f;
	bool good=!usb_composite_set_functions("uas,adb")&&enumerate(m,2)&&(f=model_function(m,"uas"));
	check(good,"prepare UAS with a status and deferred same-tag command");
	if(!good)return;
	usb_ctrlrequest alt={.bRequestType=USB_RECIP_INTERFACE,.bRequest=USB_REQ_SET_INTERFACE,
		.wIndex=usb_cpu_to_le16(f->first_interface),.wValue=usb_cpu_to_le16(1)};
	uint8_t cdb[16]={0};
	if(!model_control(m,alt,NULL,0,NULL)||!uas_submit(m,f,cdb,1))goto fail;
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[2]);
	dwc3_request*status=wait_transfer(m,ep);
	if(!status)goto fail;
	for(unsigned i=0;i<status->total_trbs;i++){
		ep->trbs[i].size=0;
		ep->trbs[i].ctrl&=~DWC3_TRB_CTRL_HWO;
	}
	if(!uas_submit(m,f,cdb,1))goto fail;
	flush_workqueue(((storage_port*)f->private)->wq);
	usb_function*adb=model_function(m,"adb");
	if(!adb||adb->driver->set_configuration(adb,0)||!model_event(m,1U|(DWC3_DEVICE_EVENT_SOF<<8)))goto fail;
	good=storage_luns[0].users==2;
	for(unsigned i=2;i<m->controller.num_eps;i++)if(m->controller.eps[i].transfer_started&&
		!m->controller.eps[i].stream_capable)good=false;
	check(good,"only a UAS stream remains active while a reused tag waits");
	unsigned acks=m->halt_acks;
	m->require_end=true;m->halt_event=true;
	int r=usb_composite_set_functions("adb");
	check(!r&&!storage_luns[0].users&&m->halt_acks>acks,
		"stream-only disconnect drains masked pending events without a finite-transfer restart");
	m->require_end=false;m->halt_event=false;m->halt_waiting=false;
	if(r)(void)usb_composite_set_functions("adb");
	return;
fail:
	check(false,"prepare the stream-only UAS stop fixture");
}

static void test_uas_buffer_fallback(composition_model*m){
	static const struct{size_t limit,length;bool owned;}cases[]={
		{512U<<10,512U<<10,true},
		{PAGE_SIZE,64U<<10,false},
	};
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		usb_function*f=NULL;
		m->buffer_limit=cases[i].limit;
		bool good=!usb_composite_set_functions("uas,adb")&&enumerate(m,2)&&(f=model_function(m,"uas"));
		if(good){
			usb_ctrlrequest alt={.bRequestType=USB_RECIP_INTERFACE,.bRequest=USB_REQ_SET_INTERFACE,
				.wIndex=usb_cpu_to_le16(f->first_interface),.wValue=usb_cpu_to_le16(1)};
			uint8_t cdb[16]={0x28};
			storage_put_be(cdb+7,2048,2);
			good=model_control(m,alt,NULL,0,NULL)&&uas_submit(m,f,cdb,1);
		}
		dwc3_ep*ep=good?dwc3_ep_from_usb(f->endpoints[0]):NULL;
		dwc3_request*request=good?wait_transfer(m,ep):NULL;
		check(request&&request->request.length==cases[i].length&&request->owns_buffer==cases[i].owned,
			"UAS falls back to smaller data buffers when allocation fails");
		m->require_end=true;
		int r=usb_composite_set_functions("adb");
		check(!r&&!storage_luns[0].users&&(!ep||(!ep->active&&!ep->pending_head)),
			"UAS disconnect reclaims an incomplete data pipeline");
		m->require_end=false;m->halt_event=false;m->halt_waiting=false;
	}
	m->buffer_limit=0;
}

static bool large_read(composition_model*m,usb_function*f,size_t bytes,bool sixteen,bool uas,bool short_in){
	uint8_t cdb[16]={0};
	uint64_t offset=7*512U;
	size_t done=0;
	unsigned chunks=0,tag=sixteen?8:1;
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[0]);
	cdb[0]=sixteen?0x88:0x28;
	storage_put_be(cdb+2,7,sixteen?8:4);
	storage_put_be(cdb+(sixteen?10:7),bytes/512U,sixteen?4:2);
	if(uas?!uas_submit(m,f,cdb,tag):!bot_submit(m,f,cdb,sixteen?16:10,bytes+(short_in?512:0)))return false;
	if(uas&&bytes>STORAGE_UAS_READ_BUFFER){
		storage_port*port=f->private;
		for(unsigned i=0;i<2;i++){
			flush_workqueue(port->wq);
			flush_workqueue(port->uas_read_wq);
		}
		flush_workqueue(port->wq);
		uintn_t flags=spinlock_lock_irqsave(&m->controller.lock);
		bool queued=ep->active&&ep->pending_head&&ep->pending_head->request.stream_id==tag;
		spinlock_unlock_irqrestore(&m->controller.lock,flags);
		if(!queued)return false;
	}
	while(done<bytes){
		dwc3_request*request=wait_transfer(m,ep);
		if(!request)return false;
		size_t length=request->request.length;
		bool last=length==bytes-done;
		if(!length||length>bytes-done||request->request.stream_id!=(uas?tag:0))return false;
		if(uas&&(length!=MIN(bytes-done,STORAGE_UAS_READ_BUFFER)||!request->owns_buffer||
		   !request->request.dma_mapped||request->using_bounce))
			return false;
		if(request->request.zero!=(!uas&&short_in&&last)){
			log_error("premature/missing ZLP after %zu of %zu data bytes",done+length,bytes);
			return false;
		}
		size_t described=0;
		for(unsigned i=0;i<request->data_trbs;i++){
			dwc3_trb*trb=&ep->trbs[i];
			uint64_t dma=(uint64_t)trb->bpl|((uint64_t)trb->bph<<32);
			if(dma!=request->request.dma+described||!(trb->ctrl&DWC3_TRB_CTRL_HWO))return false;
			if(uas){
				bool chain=described+(trb->size&DWC3_TRB_SIZE_MASK)<length;
				if(((trb->ctrl>>14)&0xffffU)!=tag||
				   (trb->size&DWC3_TRB_SIZE_MASK)!=MIN(length-described,STORAGE_BUFFER)||
				   !!(trb->ctrl&DWC3_TRB_CTRL_CHN)!=chain||
				   !!(trb->ctrl&DWC3_TRB_CTRL_IOC)==chain)return false;
			}
			described+=trb->size&DWC3_TRB_SIZE_MASK;
		}
		if(described!=length||request->total_trbs!=request->data_trbs+(!uas&&short_in&&last?1U:0U))return false;
		uint8_t*p=request->request.buf;
		for(size_t i=0;i<length;i++)if(p[i]!=source_byte(offset+done+i))return false;
		if(uas){
			dwc3_ep*status=dwc3_ep_from_usb(f->endpoints[2]);
			if(status->active||status->pending_head)return false;
		}
		if(!finish_transfer(m,ep,NULL,length))return false;
		done+=length;chunks++;
	}
	bool good=uas?uas_status(m,f,tag):bot_status(m,f,short_in?512:0);
	log_debug("%s READ(%u): %zu bytes in %u requests, %s",uas?"UAS":"BOT",sixteen?16:10,bytes,chunks,good?"verified":"bad status");
	return good;
}

static int uas_host_parse(const uint8_t*data,size_t length,unsigned interface,uas_host_alt*alt){
	bool selected=false,found=false;
	memzero(alt,sizeof(*alt));
	if(length<9||data[0]!=9||data[1]!=USB_DT_CONFIG||usb_get_le16(data+2)!=length)return EPROTO;
	for(size_t pos=9;pos<length;){
		unsigned size=data[pos],type=pos+1<length?data[pos+1]:0;
		if(size<2||size>length-pos)return EPROTO;
		if(type==USB_DT_INTERFACE){
			if(size<9)return EPROTO;
			selected=data[pos+2]==interface&&data[pos+5]==8&&data[pos+6]==6&&data[pos+7]==0x62;
			if(selected){memcpy(&alt->desc,data+pos,9);found=true;}
		}
		if(type!=USB_DT_ENDPOINT||!selected){pos+=size;continue;}
		if(size<7||alt->count>=ARRAY_SIZE(alt->eps))return EPROTO;
		uas_host_endpoint*ep=&alt->eps[alt->count++];
		memcpy(&ep->desc,data+pos,7);
		size_t end=pos+size;
		ep->extra=data+end;
		while(end<length){
			if(length-end<2||data[end]<2||data[end]>length-end)return EPROTO;
			if(data[end+1]==USB_DT_ENDPOINT||data[end+1]==USB_DT_INTERFACE)break;
			end+=data[end];
		}
		ep->extralen=data+end-ep->extra;
		/* Linux config.c reads only the immediately following companion. */
		if(ep->extralen>=6&&ep->extra[1]==USB_DT_SS_ENDPOINT_COMP)memcpy(&ep->comp,ep->extra,6);
		pos=end;
	}
	return found&&alt->count==alt->desc.bNumEndpoints?0:ENODEV;
}

static int uas_host_find_endpoints(uas_host_alt*alt,uas_host_endpoint*eps[4]){
	memzero(eps,4*sizeof(*eps));
	for(unsigned i=0;i<alt->count;i++){
		uas_host_endpoint*ep=&alt->eps[i];
		for(size_t pos=0;pos+3<=ep->extralen;pos+=ep->extra[pos]){
			if(ep->extra[pos+1]!=USB_DT_PIPE_USAGE)continue;
			unsigned id=ep->extra[pos+2];
			if(id>0&&id<5)eps[id-1]=ep;
			break;
		}
	}
	return eps[0]&&eps[1]&&eps[2]&&eps[3]?0:ENODEV;
}

static int uas_host_configure(uas_host_alt*alt,usb_speed speed,uas_host_endpoint*eps[4],unsigned*depth){
	uint32_t changed=0;
	int r=uas_host_find_endpoints(alt,eps);
	if(r)return r;
	if(speed<USB_SPEED_SUPER){*depth=32;return 0;}
	*depth=256;
	/* uas.c passes only status and data pipes to usb_alloc_streams. */
	for(unsigned i=1;i<4;i++){
		unsigned streams=usb_ss_max_streams(&eps[i]->comp);
		unsigned address=eps[i]->desc.bEndpointAddress;
		unsigned bit=(address&0x0fU)*2U+!!(address&USB_DIR_IN);
		if((eps[i]->desc.bmAttributes&3U)!=USB_ENDPOINT_XFER_BULK||!streams||
		   (changed&(1U<<bit)))return EINVAL;
		changed|=1U<<bit;
		*depth=MIN(*depth,streams);
	}
	return 0;
}

static bool uas_tcm_layout(uas_host_alt*alt){
	uint8_t interface[]={9,USB_DT_INTERFACE,alt->desc.bInterfaceNumber,1,4,8,6,0x62,0};
	static const uint8_t pipes[]={3,4,2,1};
	if(memcmp(&alt->desc,interface,sizeof(interface))||alt->count!=4)return false;
	for(unsigned i=0;i<4;i++){
		uas_host_endpoint*ep=&alt->eps[i];
		/* f_tcm SS layout, with eight stream IDs. */
		uint8_t reference[]={7,USB_DT_ENDPOINT,ep->desc.bEndpointAddress,2,0,4,0,
			6,USB_DT_SS_ENDPOINT_COMP,i<2?(ep->desc.bEndpointAddress&USB_DIR_IN?5:15):0,i==3?0:3,0,0,4,USB_DT_PIPE_USAGE,pipes[i],0};
		if(memcmp(&ep->desc,reference,7)||ep->extralen!=10||memcmp(ep->extra,reference+7,10))return false;
	}
	return true;
}

static void test_ss_companions(void){
	uint8_t buffer[64];
	usb_endpoint_descriptor endpoint={
		.bLength=sizeof(endpoint),.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=USB_DIR_IN|1,.bmAttributes=USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize=usb_cpu_to_le16(1024),
	};
	usb_ss_endpoint_comp_descriptor companion={
		.bLength=sizeof(companion),.bDescriptorType=USB_DT_SS_ENDPOINT_COMP,
		.bmAttributes=STORAGE_STREAM_EXP,
	};
	memcpy(buffer,&endpoint,sizeof(endpoint));
	size_t length=sizeof(endpoint);
	check(!usb_composite_add_superspeed_companions(buffer,sizeof(buffer),&length)&&
		length==sizeof(endpoint)+sizeof(companion)&&
		buffer[sizeof(endpoint)]==sizeof(companion)&&
		buffer[sizeof(endpoint)+1]==USB_DT_SS_ENDPOINT_COMP,
		"insert a missing SuperSpeed companion");
	memcpy(buffer,&endpoint,sizeof(endpoint));
	memcpy(buffer+sizeof(endpoint),&companion,sizeof(companion));
	length=sizeof(endpoint)+sizeof(companion);
	((usb_ss_endpoint_comp_descriptor*)(buffer+sizeof(endpoint)))->bmAttributes=0x80;
	check(usb_composite_add_superspeed_companions(buffer,sizeof(buffer),&length)==EPROTO,
		"reject reserved SuperSpeed companion attributes");
	memcpy(buffer,&endpoint,sizeof(endpoint));
	memcpy(buffer+sizeof(endpoint),&companion,sizeof(companion));
	((usb_ss_endpoint_comp_descriptor*)(buffer+sizeof(endpoint)))->wBytesPerInterval=1;
	check(usb_composite_add_superspeed_companions(buffer,sizeof(buffer),&length)==EPROTO,
		"reject non-bulk companion payload on a bulk endpoint");
	memcpy(buffer,&endpoint,sizeof(endpoint));
	memcpy(buffer+sizeof(endpoint),&companion,sizeof(companion));
	uint8_t pipe[]={4,USB_DT_PIPE_USAGE,1,0};
	memcpy(buffer+sizeof(endpoint)+sizeof(companion),pipe,sizeof(pipe));
	memcpy(buffer+sizeof(endpoint)+sizeof(companion)+sizeof(pipe),&companion,sizeof(companion));
	length=sizeof(endpoint)+sizeof(companion)+sizeof(pipe)+sizeof(companion);
	check(usb_composite_add_superspeed_companions(buffer,sizeof(buffer),&length)==EPROTO,
		"reject a duplicate unattached SuperSpeed companion");
	memcpy(buffer,&endpoint,sizeof(endpoint));
	buffer[sizeof(endpoint)]=5;
	buffer[sizeof(endpoint)+1]=USB_DT_SS_ENDPOINT_COMP;
	length=sizeof(endpoint)+5;
	check(usb_composite_add_superspeed_companions(buffer,sizeof(buffer),&length)==EPROTO,
		"reject a short SuperSpeed companion");
}

static bool test_linux_uas_probe(composition_model*m,usb_function*f){
	uint8_t*wire=m->uas_wire;
	size_t length=0;
	uas_host_alt*alt=&m->uas_alt,*bad=&m->uas_bad;
	uas_host_endpoint*eps[4];
	unsigned depth=0;
	usb_ctrlrequest request={.bRequestType=USB_DIR_IN,.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=usb_cpu_to_le16(USB_DT_CONFIG<<8),.wLength=usb_cpu_to_le16(sizeof(m->uas_wire))};
	bool good=model_control(m,request,wire,sizeof(m->uas_wire),&length)&&length<=sizeof(m->uas_wire);
	check(good,"read the actual composed UAS configuration through DWC3 EP0");
	if(!good)return false;
	log_debug("UAS wire configuration: %zu bytes",length);
	for(size_t pos=0;pos<length;pos+=16){
		char line[49]={0};
		for(size_t i=0;i<MIN(16U,length-pos);i++)snprintf(line+i*3,sizeof(line)-i*3,"%02x ",wire[pos+i]);
		log_debug("UAS wire %04zx: %s",pos,line);
	}
	int r=uas_host_parse(wire,length,f->first_interface,alt);
	check(!r,"Linux configuration parsing finds the UAS alternate setting");
	if(r)return false;
	bool layout=uas_tcm_layout(alt);
	check(layout,"wire UAS descriptors match the normalized f_tcm SuperSpeed layout");
	request=(usb_ctrlrequest){.bRequestType=USB_RECIP_INTERFACE,.bRequest=USB_REQ_SET_INTERFACE,
		.wIndex=usb_cpu_to_le16(alt->desc.bInterfaceNumber),.wValue=usb_cpu_to_le16(alt->desc.bAlternateSetting)};
	good=model_control(m,request,NULL,0,NULL);
	check(good,"Linux UAS probe selects the advertised alternate setting");
	if(!good)return false;
	r=uas_host_configure(alt,m->controller.gadget.speed,eps,&depth);
	log_debug("Linux UAS probe result: %d, queue depth %u",-r,r?0:depth);
	for(unsigned i=0;i<4;i++)if(eps[i])log_debug("UAS host pipe %u: ep %#x, bulk %u, MaxStreams %u",
		i+1,eps[i]->desc.bEndpointAddress,(eps[i]->desc.bmAttributes&3U)==2,usb_ss_max_streams(&eps[i]->comp));
	check(!r,"Linux UAS endpoint discovery and stream allocation accept the composed descriptors");
	if(r||!layout)return false;
	static const unsigned map[]={3,2,0,1};
	good=depth==STORAGE_TAGS;
	for(unsigned i=0;i<4;i++)good=good&&eps[i]->desc.bEndpointAddress==f->endpoints[map[i]]->address&&
		eps[i]->comp.bmAttributes==f->endpoints[map[i]]->comp_desc->bmAttributes;
	check(good,"Linux host pipe and stream selection matches the native UAS endpoints");
	unsigned status=eps[1]-alt->eps;
	*bad=*alt;bad->eps[status].comp.bmAttributes=0;
	check(uas_host_configure(bad,USB_SPEED_SUPER,eps,&depth)==EINVAL,"Linux rejects a status companion without streams");
	*bad=*alt;bad->eps[status].desc.bmAttributes=USB_ENDPOINT_XFER_INT;
	check(uas_host_configure(bad,USB_SPEED_SUPER,eps,&depth)==EINVAL,"Linux rejects stream allocation on a non-bulk pipe");
	*bad=*alt;bad->eps[status].desc.bEndpointAddress=alt->eps[0].desc.bEndpointAddress;
	check(uas_host_configure(bad,USB_SPEED_SUPER,eps,&depth)==EINVAL,"Linux rejects duplicate stream endpoints");
	uint8_t*pipe=(uint8_t*)alt->eps[status].extra+6;
	unsigned id=pipe[2];pipe[2]=0;
	check(uas_host_find_endpoints(alt,eps)==ENODEV,"Linux rejects a missing Pipe Usage ID");
	pipe[2]=id;
	return good;
}

static void hold_adb_completion(usb_ep*ep,usb_request*request){
	dwc3_gadget*g=ep->gadget->controller_data;
	composition_model*m=container_of(g,composition_model,controller);
	request->complete=m->adb_complete;
	complete(&m->callback_entered);
	(void)wait_for_completion(&m->callback_release);
	request->complete(ep,request);
}

static bool switch_busy_uas(composition_model*m,ipcbus_kconn*conn){
	dwc3_gadget*g=&m->controller;
	uint64_t generation;
	usb_composite_switch status;
	int r=guarded_switch(conn,"adb",3600,&generation);
	bool good=!r&&wait_switch(conn,true)&&enumerate(m,1)&&!usb_composite_confirm(generation)&&wait_switch(conn,false);
	check(good,"return from UMS to a guarded ADB composition and confirm it");
	if(!good)return false;
	check(storage_lun_add(0,"/dev/usb-storage-model",true,true)==EEXIST,
		"a duplicate LUN add preserves the existing target before switching");
	usb_function*f=model_function(m,"adb");
	if(!f)return false;
	dwc3_ep*ep=dwc3_ep_from_usb(f->endpoints[0]);
	dwc3_request*request=wait_transfer(m,ep);
	check(request!=NULL,"ADB has a real receive request queued before UAS switching");
	if(!request)return false;
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	m->adb_complete=request->request.complete;
	request->request.complete=hold_adb_completion;
	for(unsigned i=0;i<request->total_trbs;i++)ep->trbs[i].ctrl&=~DWC3_TRB_CTRL_HWO;
	spinlock_unlock_irqrestore(&g->lock,flags);
	bool entered=model_event_start(m,(ep->physical<<1)|(DWC3_DEPEVT_XFERCOMPLETE<<6)|
		(DWC3_DEPEVT_STATUS_SHORT<<12))&&!selftest_wait_completion(&m->callback_entered);
	check(entered,"hold an ADB completion on the native DWC3 event worker");
	m->watch_disconnect=true;
	r=entered?guarded_switch(conn,"uas,adb,cdc-ncm",3600,&generation):EIO;
	good=!r&&!selftest_wait_completion(&m->disconnect_started);
	usb_composite_switch_status(&status);
	check(good&&status.pending,"quiesce USB and wait for the live ADB callback before replacing functions");
	complete(&m->callback_release);
	if(!r)good=wait_switch(conn,true)&&good;
	m->watch_disconnect=false;
	usb_composite_switch_status(&status);
	good=good&&!status.error&&status.generation==generation;
	check(good,"a guarded UAS switch succeeds despite an in-flight ADB completion");
	if(good){
		good=enumerate(m,4)&&!usb_composite_confirm(generation)&&wait_switch(conn,false);
		check(good,"re-enumerate and confirm UAS, ADB and NCM after draining the old ADB instance");
		if(good)check(enable_ncm_data(m),"activate the NCM data interface alongside UAS and ADB");
	}
	if(!good&&!r){
		(void)usb_composite_selftest_expire(generation,false);
		(void)wait_switch(conn,false);
	}
	return good;
}

static bool model_adb_send(composition_model*m,dwc3_ep*out,uint32_t command,
	uint32_t local,uint32_t remote,const void*data,size_t length){
	adb_message message={
		.command=usb_cpu_to_le32(command),.arg0=usb_cpu_to_le32(local),
		.arg1=usb_cpu_to_le32(remote),.data_length=usb_cpu_to_le32(length),
		.magic=usb_cpu_to_le32(~command),
	};
	if(!wait_transfer_limited(m,out)||!finish_transfer(m,out,&message,sizeof(message)))return false;
	const uint8_t*at=data;
	while(length){
		dwc3_request*request=wait_transfer_limited(m,out);
		size_t chunk;
		if(!request||!request->request.length)return false;
		chunk=MIN(length,(size_t)request->request.length);
		if(!finish_transfer(m,out,at,chunk))return false;
		at+=chunk;length-=chunk;
	}
	return true;
}

static bool model_adb_receive_header(composition_model*m,dwc3_ep*in,
	adb_message*message){
	dwc3_request*request=wait_transfer_limited(m,in);
	if(!request||request->request.length!=sizeof(*message))return false;
	memcpy(message,request->request.buf,sizeof(*message));
	return finish_transfer(m,in,NULL,sizeof(*message));
}

static bool model_adb_discard_payload(composition_model*m,dwc3_ep*in,
	size_t length){
	while(length){
		dwc3_request*request=wait_transfer_limited(m,in);
		size_t chunk;
		if(!request||!request->request.length)return false;
		chunk=MIN(length,(size_t)request->request.length);
		if(!finish_transfer(m,in,NULL,chunk))return false;
		length-=chunk;
	}
	return true;
}

static bool model_adb_open(composition_model*m,dwc3_ep*out,dwc3_ep*in,
	uint32_t host_id,const char*destination,uint32_t*device_id){
	adb_message reply;
	usb_function *f=model_function(m,"adb");
	adb_state *state=f?f->private:NULL;
	bool delayed=state&&state->delayed_ack;
	uint32_t send_bytes=delayed?ADB_DELAYED_ACK_HOST_INITIAL:0;
	if(!model_adb_send(m,out,ADB_COMMAND_OPEN,host_id,send_bytes,destination,
			strlen(destination)+1U)||!model_adb_receive_header(m,in,&reply))
		return false;
	if(usb_get_le32(&reply.command)!=ADB_COMMAND_OKAY||
	   usb_get_le32(&reply.arg1)!=host_id||
	   usb_get_le32(&reply.data_length)!=(delayed?sizeof(uint32_t):0))
		return false;
	if(delayed){
		dwc3_request *credit=wait_transfer_limited(m,in);
		uint32_t value=usb_cpu_to_le32(ADB_DELAYED_ACK_INITIAL);
		if(!credit||credit->request.length!=sizeof(value)||
		   usb_get_le32(credit->request.buf)!=ADB_DELAYED_ACK_INITIAL||
		   !finish_transfer(m,in,NULL,sizeof(value))||
		   !model_adb_send(m,out,ADB_COMMAND_OKAY,host_id,
				usb_get_le32(&reply.arg0),&value,sizeof(value)))
			return false;
	}
	*device_id=usb_get_le32(&reply.arg0);
	return *device_id!=0;
}

static bool model_adb_wait_close(composition_model*m,dwc3_ep*out,dwc3_ep*in,
	uint32_t host_id,uint32_t device_id,bool require_ack){
	bool acknowledged=false;
	usb_function *f=model_function(m,"adb");
	adb_state *state=f?f->private:NULL;
	for(;;){
		adb_message reply;
		uint32_t command,local,remote;
		if(!model_adb_receive_header(m,in,&reply))return false;
		command=usb_get_le32(&reply.command);
		local=usb_get_le32(&reply.arg0);
		remote=usb_get_le32(&reply.arg1);
		if(local!=device_id||remote!=host_id)return false;
		if(!model_adb_discard_payload(m,in,usb_get_le32(&reply.data_length)))
			return false;
		if(command==ADB_COMMAND_OKAY){
			acknowledged=true;
			continue;
		}
		if(command==ADB_COMMAND_CLSE)
			return !require_ack || acknowledged;
		if(command!=ADB_COMMAND_WRTE)
			return false;
		uint32_t credit=usb_cpu_to_le32(usb_get_le32(&reply.data_length));
		if(!model_adb_send(m,out,ADB_COMMAND_OKAY,host_id,device_id,
			state&&state->delayed_ack?&credit:NULL,
			state&&state->delayed_ack?sizeof(credit):0))
			return false;
	}
}

static bool model_adb_wait_state(adb_state*state,uint32_t host_id,bool finished){
	uint64_t deadline=timer_read_milliseconds()+500;
	for(;;){
		bool closed=false;
		uintn_t flags=spinlock_lock_irqsave(&state->tx_lock);
		for(unsigned int i=0;i<ADB_MAX_SESSIONS;i++){
			adb_session*s=&state->sessions[i];
			if(s->active&&s->remote_id==host_id){
				closed=finished?s->finished:s->input_closed;
				break;
			}
		}
		spinlock_unlock_irqrestore(&state->tx_lock,flags);
		if(closed)return true;
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
}

static uint64_t model_adb_late_writes(adb_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->tx_lock);
	uint64_t count=state->late_writes_dropped;

	spinlock_unlock_irqrestore(&state->tx_lock,flags);
	return count;
}

static bool model_adb_wait_late_writes(adb_state*state,uint64_t expected){
	uint64_t start=timer_read_milliseconds();

	do{
		if(model_adb_late_writes(state)>=expected)return true;
		task_msleep(1);
	}while(timer_read_milliseconds()-start<500);
	return false;
}

static void model_adb_remove_file(const char*path){
	file*file=NULL;
	if(!file_open(NULL,&file,path,FILE_READ)){
		(void)file_remove(file);
		file_unref(file);
	}
}

static bool model_adb_file_matches(const char*path,const uint8_t*expected,
	size_t length){
	file*file=NULL;
	uint8_t*actual=NULL;
	size_t size=0,got=0;
	bool good=false;
	if(!file_open(NULL,&file,path,FILE_READ)){
		actual=malloc(length);
		good=actual&&length&&!file_get_size(file,&size)&&size==length&&
			!file_read(file,actual,length,&got)&&got==length&&
			!memcmp(actual,expected,length);
	}
	if(file){
		(void)file_remove(file);
		file_unref(file);
	}
	free(actual);
	return good;
}

static int adb_close_drain_selftest(void){
	static const char path[]="/tmp/adb-close-drain-selftest";
	static const char slow_command[]="exec:sleep 1; cat > /tmp/adb-close-drain-selftest";
	static const char closed_command[]="exec:exec 1>&- 2>&-; cat > /tmp/adb-close-drain-selftest";
	static const char output_command[]="exec:printf x; sleep 1; cat > /tmp/adb-close-drain-selftest";
	static const char early_command[]="exec:sleep 1; exit 0";
	static const char early_output_command[]=
		"exec:sleep 1; printf x; printf done > /tmp/adb-close-drain-selftest";
	static const char stdin_closed_command[]="shell,v2,raw:sleep 1; exit 0";
	static const uint8_t close_stdin[]={4,0,0,0,0};
	static const char descendant_command[]="exec:sleep 2 & exit 0";
	composition_model*m=zalloc(sizeof(*m));
	usb_function*f;
	adb_state*state;
	dwc3_ep*out,*in;
	uint8_t*payload=NULL;
	uint32_t device_id;
	const char*scenario="setup";
	const size_t length=128U*1024U+123U;
	bool good=false;
	int r;
	if(!m)return ENOMEM;
	model_init(m);
	model_adb_remove_file(path);
	if((r=usb_composite_set_functions("adb")))goto done;
	if((r=usb_add_gadget_udc(&m->dev,&m->controller.gadget)))goto done;
	if(!enumerate(m,1)){r=EIO;goto detach;}
	test_adb_cnxn(m,0,false);
	f=model_function(m,"adb");
	if(!f){r=ENODEV;goto detach;}
	state=f->private;
	out=dwc3_ep_from_usb(f->endpoints[0]);
	in=dwc3_ep_from_usb(f->endpoints[1]);
	payload=malloc(length);
	if(!payload){r=ENOMEM;goto detach;}
	for(size_t i=0;i<length;i++)payload[i]=(uint8_t)(i^(i>>7)^(i>>13));
	scenario="blocked shell input";
	if(!model_adb_open(m,out,in,41,slow_command,&device_id)||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,41,device_id,payload,length)||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,41,device_id,NULL,0)||
	   !model_adb_wait_close(m,out,in,41,device_id,true)||
	   !model_adb_file_matches(path,payload,length)){
		r=EIO;
		goto detach;
	}
	scenario="input arriving after CLSE";
	if(!model_adb_open(m,out,in,43,early_command,&device_id)||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,43,device_id,NULL,0)||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,43,device_id,payload,4)||
	   !model_adb_wait_close(m,out,in,43,device_id,false)){
		r=EIO;
		goto detach;
	}
	scenario="early CLSE before shell output";
	if(!model_adb_open(m,out,in,51,early_output_command,&device_id)||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,51,device_id,NULL,0)||
	   !model_adb_wait_close(m,out,in,51,device_id,false)||
	   !model_adb_file_matches(path,(const uint8_t*)"done",4)||
	   !model_adb_wait_state(state,51,true)||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,51,device_id,NULL,0)||
	   !model_adb_open(m,out,in,52,early_command,&device_id)||
	   !model_adb_wait_close(m,out,in,52,device_id,false)){
		r=EIO;
		goto detach;
	}
	scenario="input after completed close";
	uint64_t late_before=model_adb_late_writes(state);
	if(!model_adb_open(m,out,in,47,early_command,&device_id)){
		r=EIO;
		goto detach;
	}
	if(!model_adb_wait_close(m,out,in,47,device_id,false) ||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,47,device_id,payload,4) ||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,47,device_id,payload+4,4) ||
	   !model_adb_wait_late_writes(state,late_before+2) ||
	   !model_adb_open(m,out,in,48,closed_command,&device_id) ||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,48,device_id,NULL,0) ||
	   !model_adb_wait_close(m,out,in,48,device_id,false)){
		r=EIO;
		goto detach;
	}
	scenario="input after stdin closed";
	late_before=model_adb_late_writes(state);
	if(!model_adb_open(m,out,in,49,stdin_closed_command,&device_id) ||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,49,device_id,close_stdin,sizeof(close_stdin)) ||
	   !model_adb_wait_state(state,49,false) ||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,49,device_id,payload+4,4) ||
	   !model_adb_wait_late_writes(state,late_before+1) ||
	   !model_adb_wait_close(m,out,in,49,device_id,false) ||
	   !model_adb_open(m,out,in,50,closed_command,&device_id) ||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,50,device_id,NULL,0) ||
	   !model_adb_wait_close(m,out,in,50,device_id,false)){
		r=EIO;
		goto detach;
	}
	scenario="drain after stdout and stderr closed";
	if(!model_adb_open(m,out,in,44,closed_command,&device_id)||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,44,device_id,payload,length)||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,44,device_id,NULL,0)||
	   !model_adb_wait_close(m,out,in,44,device_id,true)||
	   !model_adb_file_matches(path,payload,length)){
		r=EIO;
		goto detach;
	}
	scenario="drain while output awaits ACK";
	if(!model_adb_open(m,out,in,45,output_command,&device_id)){
		r=EIO;
		goto detach;
	}
	{
		adb_message output_reply;

		if(!model_adb_receive_header(m,in,&output_reply) ||
		   usb_get_le32(&output_reply.command)!=ADB_COMMAND_WRTE ||
		   usb_get_le32(&output_reply.arg0)!=device_id ||
		   usb_get_le32(&output_reply.arg1)!=45 ||
		   !model_adb_discard_payload(m,in,
					 usb_get_le32(&output_reply.data_length)) ||
		   !model_adb_send(m,out,ADB_COMMAND_WRTE,45,device_id,payload,length)||
		   !model_adb_send(m,out,ADB_COMMAND_CLSE,45,device_id,NULL,0)||
		   !model_adb_wait_close(m,out,in,45,device_id,true)||
		   !model_adb_file_matches(path,payload,length)){
			r=EIO;
			goto detach;
		}
	}
	scenario="child exit during drain";
	if(!model_adb_open(m,out,in,42,early_command,&device_id)||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,42,device_id,payload,8192)){
		r=EIO;
		goto detach;
	}
	if(!model_adb_send(m,out,ADB_COMMAND_CLSE,42,device_id,NULL,0)||
	   !model_adb_wait_close(m,out,in,42,device_id,true)){
		r=EIO;
		goto detach;
	}
	scenario="descendant left shell pipes open";
	if(!model_adb_open(m,out,in,46,descendant_command,&device_id)||
	   !model_adb_send(m,out,ADB_COMMAND_WRTE,46,device_id,payload,4)||
	   !model_adb_send(m,out,ADB_COMMAND_CLSE,46,device_id,NULL,0)||
	   !model_adb_wait_close(m,out,in,46,device_id,false)){
		r=EIO;
		goto detach;
	}
	good=true;
	r=0;
detach:
	if(m->controller.gadget.registered)(void)usb_del_gadget_udc(&m->controller.gadget);
	(void)dwc3_stop_event_worker(&m->controller);
	(void)usb_composite_set_functions("adb");
done:
	model_adb_remove_file(path);
	free(payload);
	free(m);
	if(r)
		log_error("ADB close drain scenario failed: %s",scenario);
	log_info("ADB close drain self test: %s",good?"passed":"failed");
	return r;
}

REGISTER_DRIVER_SELFTEST(adb_close_drain,"adb-close-drain",
	"ADB drains queued input before CLSE",adb_close_drain_selftest,
	SELFTEST_EXPLICIT);

static bool expect_lun_changed(ipcbus_kconn*conn){
	struct ipcbus_recv_ent entry;
	size_t count=0;
	uint32_t release;
	for(unsigned i=0;i<16;i++){
		bool good=false;
		int r=selftest_wait_recv(conn,NULL,0,&entry,1,&count);
		if(r||!count)return false;
		if(entry.off!=IPCBUS_OFF_NONE){
			ipcbus_view value=ipcbus_kconn_value(conn,&entry);
			const char*kind=ipcbus_view_string(
				ipcbus_view_get(value,"kind"),NULL);
			good=kind&&!strcmp(kind,"luns");
			release=entry.handle;
			(void)ipcbus_kconn_recv(conn,&release,1,NULL,0,0,&count);
		}
		if(good)return true;
	}
	return false;
}

static int lun_method(ipcbus_kconn*conn,const char*name,unsigned id,
	file*backing,bool path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	file*const*files=backing?&backing:NULL;
	int status=0,r;
	size_t reply_length=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"lun");ipcbus_write_int(&w,id);
	if(path){
		ipcbus_write_key(&w,"path");
		ipcbus_write_string(&w,"/dev/usb-storage-model");
	}
	if(backing){
		ipcbus_write_key(&w,"file");ipcbus_write_fd(&w,0);
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kconn_call_files(conn,BUS_PATH,name,data,length,files,
		backing?1:0,NULL,0,&reply_length,&status,0);
	ipcbus_writer_fini(&w);
	return r?:status<0?-status:status;
}

static void test_lun_fd_control(ipcbus_kconn*conn){
	file*backing=NULL;
	ipcbus_ksub*changed=NULL;
	int r=file_open(NULL,&backing,"/dev/usb-storage-model",FILE_READ);
	check(!r&&backing,"open the block device fixture");
	if(r||!backing)return;
	check(lun_method(conn,"AddLun",1,backing,false)==EINVAL,
		"AddLun rejects a block device descriptor");
	check(lun_method(conn,"AddLun",1,NULL,true)==EOPNOTSUPP,
		"AddLun rejects a path");
	file_unref(backing);
	r=file_open(NULL,&backing,"/tmp/usb-fd.img",FILE_CREATE|FILE_RW);
	if(!r)r=file_truncate(backing,4096);
	check(!r,"create the regular image fixture");
	if(r)return;
	check(!ipcbus_kconn_subscribe(conn,BUS_PATH,"Changed",0,&changed),
		"subscribe to storage Changed events");
	check(!lun_method(conn,"AddLun",1,backing,false),
		"AddLun accepts a caller file descriptor");
	check(changed&&expect_lun_changed(conn),
		"an FD-backed LUN transition publishes Changed");
	check(storage_luns[1].used&&storage_luns[1].fd_backing&&
		storage_luns[1].bytes==4096,
		"the FD-backed LUN uses the caller's file rights and geometry");
	check(lun_method(conn,"AddLun",2,backing,true)==EINVAL,
		"AddLun rejects path and file together");
	check(!lun_method(conn,"RemoveLun",1,NULL,false),
		"RemoveLun releases the FD-backed LUN");
	check(!storage_luns[1].used,"removing the FD-backed LUN clears its state");
	if(changed)ipcbus_ksub_destroy(changed);
	(void)file_remove(backing);
	file_unref(backing);
}

static void test_storage_io(composition_model*m,ipcbus_kconn*conn){
	usb_function*f;
	unsigned interfaces=0;
	storage_command command;
	uint8_t sense[6]={3,0,0,0,18,0};
	bool added=false;
	int r;
	if(usb_composite_set_functions("adb"))return;
	blk_queue_init(&m->disk_queue);
	strlcpy(m->disk.name,"usb-storage-model",sizeof(m->disk.name));
	m->disk.dev=makedev(242,32);m->disk.capacity=64U*1024U*1024U/512U;
	m->disk.logical_block_size=512;m->disk.read_only=true;m->disk.no_partition_scan=true;
	m->disk.ops=&source_ops;m->disk.queue=&m->disk_queue;
	r=add_disk(&m->disk);
	check(!r,"register a generated block source for large single-command reads");
	if(r)return;
	test_lun_fd_control(conn);
	r=storage_lun_add(0,"/dev/usb-storage-model",true,true);
	check(!r,"export the generated source as a removable LUN");
	if(r)goto out;
	added=true;
	storage_scsi_begin(&command,0,sense,6);storage_scsi_end(&command);
	if(usb_composite_set_functions("ums,adb")||!enumerate(m,2)||!(f=model_function(m,"ums")))goto fail;
	check(config_has_adb_interface(m,&interfaces)&&interfaces==2,
		"mixed composition exposes the ADB interface and UMS descriptor to the host");
	if(!test_linux_ums_probe_failure(m,f))goto fail;
	test_adb_cnxn(m,0,false);
	for(unsigned sixteen=0;sixteen<2;sixteen++)for(unsigned size=1;size<=16;size*=16){
		bool good=large_read(m,f,size*1024U*1024U,sixteen,false,false);
		check(good,sixteen?"BOT single READ(16) completes with correct data and CSW":"BOT single READ(10) completes with correct data and CSW");
		if(!good)goto eject;
	}
	check(large_read(m,f,1024U*1024U,false,false,true),"only the final short BOT data request emits a ZLP and residue");
	if(!switch_busy_uas(m,conn)||!(f=model_function(m,"uas")))goto fail;
	if(!test_linux_uas_probe(m,f))goto eject;
	for(unsigned sixteen=0;sixteen<2;sixteen++)for(unsigned size=1;size<=16;size*=16){
		bool good=large_read(m,f,size*1024U*1024U,sixteen,true,false);
		check(good,sixteen?"UAS single READ(16) completes before its tagged status":"UAS single READ(10) completes before its tagged status");
		if(!good)goto eject;
	}
	test_uas_reset_stop(m,f,&command);
	test_uas_status_stop(m);
	test_uas_buffer_fallback(m);
eject:
	if(usb_composite_set_functions("ums,adb")||!enumerate(m,2)||!(f=model_function(m,"ums")))goto fail;
	uint8_t cdb[6]={0x1b,0,0,0,2,0};
	check(bot_submit(m,f,cdb,6,0)&&bot_status(m,f,0)&&storage_luns[0].ejected,"host eject closes the backing medium");
	cdb[0]=0x1e;cdb[4]=1;
	check(bot_submit(m,f,cdb,6,0)&&bot_status(m,f,0),"receive a late PREVENT after eject");
	check(!usb_composite_set_functions("adb")&&enumerate(m,1),"detach storage after host eject");
	check(!storage_luns[0].prevent,"transport teardown clears the host medium lock");
	check(!storage_lun_remove(0),"remove an ejected LUN after returning to ADB");
	goto out;
fail:
	check(false,"prepare the native storage transport for the host model");
out:
	(void)usb_composite_set_functions("adb");
	if(added&&storage_luns[0].used){
		mutex_lock_uninterruptible(&storage_lock);storage_luns[0].prevent=false;mutex_unlock(&storage_lock);
		(void)storage_lun_remove(0);
	}
	check(!del_disk(&m->disk),"release block claims and unpublish the generated source");
}

static usb_ctrlrequest accessory_request(uint8_t request,bool in,uint16_t index,uint16_t length){
	return (usb_ctrlrequest){
		.bRequestType=USB_TYPE_VENDOR|(in?USB_DIR_IN:USB_DIR_OUT),.bRequest=request,
		.wIndex=usb_cpu_to_le16(index),.wLength=usb_cpu_to_le16(length),
	};
}

static int accessory_dispatch(composition_model*m,usb_ctrlrequest request){
	uint8_t response[2];
	size_t length;
	bool internal;
	return usb_gadget_dispatch_setup(&m->controller.gadget,&request,
		response,sizeof(response),&length,&internal);
}

static bool accessory_id(composition_model*m,uint16_t vid,uint16_t pid){
	uint8_t data[sizeof(usb_device_descriptor)];
	size_t length;
	usb_ctrlrequest request={
		.bRequestType=USB_DIR_IN,.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=usb_cpu_to_le16(USB_DT_DEVICE<<8),.wLength=usb_cpu_to_le16(sizeof(data)),
	};
	return model_control(m,request,data,sizeof(data),&length)&&length==sizeof(data)&&
		usb_get_le16(data+8)==vid&&usb_get_le16(data+10)==pid;
}

static int accessory_call(ipcbus_kconn*conn,const char*method,int64_t generation,const void*tx,size_t tx_len,
	void*reply,size_t capacity,size_t*len){
	ipcbus_writer w;
	const void*data;
	size_t length,unused;
	int r,status=0;
	ipcbus_writer_init(&w,NULL,0);
	if(generation){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
		if(tx){ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,tx,tx_len);}
		ipcbus_write_map_end(&w);
	}else ipcbus_write_null(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kconn_call(conn,"/kernel/usb/gadget/accessory",method,data,length,
		reply,capacity,len?:&unused,&status,selftest_wait_budget());
	ipcbus_writer_fini(&w);
	return r?:status<0?-status:status;
}

static int64_t accessory_online(ipcbus_kconn*conn,const char*model){
	uint64_t reply[256];
	size_t length,size;
	int64_t generation;
	bool online=false;
	if(accessory_call(conn,"Info",0,NULL,0,reply,sizeof(reply),&length))return -1;
	ipcbus_view info=ipcbus_view_root(reply,length,NULL);
	if(!ipcbus_view_bool(ipcbus_view_get(info,"online"),&online)||
	   !ipcbus_view_int(ipcbus_view_get(info,"generation"),&generation))return -1;
	if(!model)return !online&&!generation?0:-1;
	const char*name=ipcbus_view_string(ipcbus_view_get(info,"model"),&size);
	return online&&generation>0&&name&&size==strlen(model)&&!memcmp(name,model,size)?generation:-1;
}

static bool accessory_begin_start(composition_model*m,usb_ctrlrequest start){
	dwc3_gadget*g=&m->controller;
	memcpy(g->control,&start,sizeof(start));
	g->ep0_trbs[0].ctrl&=~DWC3_TRB_CTRL_HWO;
	g->ep0_trbs[0].size=0;
	return model_event(m,DWC3_DEPEVT_XFERCOMPLETE<<6)&&g->ep0_state==DWC3_EP0_STATUS;
}

static bool accessory_status(composition_model*m,unsigned status){
	dwc3_gadget*g=&m->controller;
	if(!model_event(m,2U|(DWC3_DEPEVT_XFERNOTREADY<<6)|(DWC3_DEPEVT_CTRL_STATUS<<12)))return false;
	g->ep0_trbs[0].size=0;
	return model_event(m,2U|(DWC3_DEPEVT_XFERCOMPLETE<<6)|(status<<12));
}

static int accessory_selftest(void){
	static const char maker[]="Fixture",name[]="USB client";
	static const uint8_t tx[]={0x17,0,0xff,0x63},rx[]={0xa5,0,0x01};
	composition_model*m=zalloc(sizeof(*m));
	ipcbus_kconn*conn=NULL;
	usb_function*f;
	char previous[2048];
	uint8_t version[2];
	uint64_t reply[32];
	size_t length,size;
	int r;
	passed=failed=0;
	if(!m)return ENOMEM;
	model_init(m);
	if((r=usb_composite_get_functions(previous,sizeof(previous))))goto done;
	if((r=usb_composite_set_functions("adb")))goto done;
	r=usb_add_gadget_udc(&m->dev,&m->controller.gadget);
	check(!r&&enumerate(m,1),"enumerate the unmodified ADB composition");
	if(r)goto restore;
	usb_ctrlrequest protocol=accessory_request(51,true,0,2);
	usb_ctrlrequest start=accessory_request(53,false,0,0);
	check(accessory_dispatch(m,protocol)==ENOTSUP,"ADB-only rejects accessory negotiation");
	r=usb_composite_set_functions("accessory");
	check(!r,"select the opt-in USB accessory function");
	if(r)goto restore;
	check(usb_composite_validate_functions("adb,accessory")==EINVAL,"reject an unsupported combined accessory identity");
	check(enumerate(m,1)&&accessory_id(m,0x1d6b,0x1040),"enumerate the standby identity");
	f=model_function(m,"accessory");
	if(!f)goto restore;
	dwc3_ep*out=dwc3_ep_from_usb(f->endpoints[0]),*in=dwc3_ep_from_usb(f->endpoints[1]);
	check(!(out->ep.enabled||in->ep.enabled),"keep bulk endpoints disabled before START");
	check(accessory_dispatch(m,start)==EINVAL&&accessory_dispatch(m,accessory_request(51,false,0,2))==EINVAL,
		"reject out-of-order START and wrong GET_PROTOCOL direction");
	check(model_control(m,protocol,version,sizeof(version),&length)&&length==2&&usb_get_le16(version)==1,
		"report the AOA 1 wire version");
	check(accessory_dispatch(m,accessory_request(52,false,6,1))==EINVAL&&
	      accessory_dispatch(m,accessory_request(52,false,0,257))==EINVAL&&
	      accessory_dispatch(m,accessory_request(54,false,0,0))==ENOTSUP,
		"reject invalid string indices and lengths and unsupported HID");
	check(model_control_data(m,accessory_request(52,false,0,sizeof(maker)),NULL,0,NULL,maker,sizeof(maker)),
		"receive manufacturer data on EP0 OUT");
	check(model_control_data(m,accessory_request(52,false,1,sizeof(name)-1),NULL,0,NULL,name,sizeof(name)-1)&&
		accessory_dispatch(m,start)==EINVAL,"require a terminated model string before START");
	check(model_control_data(m,accessory_request(52,false,1,sizeof(name)),NULL,0,NULL,name,sizeof(name)),
		"receive the terminated model name");
	completion_reinit(&m->connected);
	unsigned disconnects=m->disconnects;
	check(accessory_begin_start(m,start)&&m->disconnects==disconnects,
		"queue START without disconnecting before the status stage");
	check(accessory_status(m,DWC3_DEPEVT_STATUS_BUSERR)&&accessory_id(m,0x1d6b,0x1040)&&
		m->disconnects==disconnects,"discard START when its status stage fails");
	bool started=accessory_begin_start(m,start)&&accessory_status(m,0)&&
		!selftest_wait_completion(&m->connected);
	check(started&&m->disconnects==disconnects+1,"reenumerate only after START is acknowledged");
	if(!started)goto restore;
	check(enumerate(m,1)&&accessory_id(m,0x18d1,0x2d00)&&out->ep.enabled&&in->ep.enabled,
		"enumerate AOA-only VID/PID with the two active bulk endpoints");
	r=ipcbus_kconn_create(65536,&conn);
	check(!r,"connect to the local accessory transport");
	if(r)goto restore;
	int64_t generation=accessory_online(conn,name);
	check(generation>0,"publish only the current accessory metadata and generation");
	if(generation<1)goto restore;
	check(accessory_call(conn,"Send",generation+1,tx,sizeof(tx),NULL,0,NULL)==ESTALE&&
		accessory_call(conn,"Send",generation,tx,0,NULL,0,NULL)==EINVAL,
		"reject a stale sender and empty transfer");
	r=accessory_call(conn,"Send",generation,tx,sizeof(tx),NULL,0,NULL);
	dwc3_request*pending=in->active;
	check(!r&&pending&&pending->request.length==sizeof(tx)&&!memcmp(pending->request.buf,tx,sizeof(tx))&&
		accessory_call(conn,"Send",generation,tx,sizeof(tx),NULL,0,NULL)==EAGAIN&&
		finish_transfer(m,in,NULL,sizeof(tx)),"send bytes over bulk IN with one request of backpressure");
	check(accessory_call(conn,"Receive",generation,NULL,0,reply,sizeof(reply),&length)==EAGAIN&&
		finish_transfer(m,out,rx,sizeof(rx))&&
		!accessory_call(conn,"Receive",generation,NULL,0,reply,sizeof(reply),&length),
		"receive host bytes over bulk OUT");
	const void*data=ipcbus_view_blob(ipcbus_view_root(reply,length,NULL),&size);
	check(data&&size==sizeof(rx)&&!memcmp(data,rx,size),"preserve short binary bulk data");
	check(accessory_call(conn,"Receive",generation,NULL,0,reply,sizeof(reply),&length)==EAGAIN&&
		enumerate(m,1)&&accessory_online(conn,name)>generation&&
		accessory_call(conn,"Receive",generation,NULL,0,reply,sizeof(reply),&length)==ESTALE,
		"abort pending transfers and retire the generation on USB reset");
	check(model_event(m,1U|(DWC3_DEVICE_EVENT_DISCONNECT<<8))&&accessory_online(conn,NULL)==0&&
		accessory_call(conn,"Send",generation,tx,sizeof(tx),NULL,0,NULL)==ENOTCONN&&
		enumerate(m,1)&&accessory_id(m,0x1d6b,0x1040)&&accessory_dispatch(m,start)==EINVAL,
		"discard metadata and return to standby after disconnect");
restore:
	if(conn)ipcbus_kconn_destroy(conn);
	if(m->controller.gadget.registered){
		int remove=usb_del_gadget_udc(&m->controller.gadget);
		check(!remove,"release the accessory UDC and its requests");
		if(remove)return remove;
	}
	(void)dwc3_stop_event_worker(&m->controller);
	check(!usb_composite_set_functions(previous),"restore the boot composition");
done:
	free(m);
	log_info("=== USB accessory self test done: %u passed, %u failed ===",passed,failed);
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(usb_accessory,"usb-accessory","USB accessory self test",accessory_selftest,SELFTEST_EXPLICIT);

static int composition_selftest(void){
	composition_model*m=zalloc(sizeof(*m));
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*watch=NULL;
	static char previous[2048];
	char selection[256];
	uint64_t generation;
	int r;
	passed=failed=0;
	if(!m)return ENOMEM;
	test_counter_lifecycle();
	test_ss_companions();
	model_init(m);
	usb_composite_get_functions(previous,sizeof(previous));
	if((r=usb_composite_set_functions("adb")))goto done;
	r=usb_add_gadget_udc(&m->dev,&m->controller.gadget);
	check(!r&&m->controller.running,"bind and connect the real composite with DWC3 operations");
	if(r)goto done;
	test_request_timestamp();
	test_counter_teardown();
	check(enumerate(m,1),"enumerate ADB through native DWC3 SETUP and status events");
	test_bulk_queue(m);
	test_adb_cnxn(m, 1, false);
	test_adb_cnxn(m, 2, false);
	test_adb_cnxn(m, ADB_RX_RECOVERY_LIMIT, false);
	test_adb_bulk_rate(m);
	test_adb_bulk_in_rate(m,false);
	test_adb_bulk_in_rate(m,true);
	test_adb_delayed_ack_edges(m);
	test_adb_delayed_receive(m);
	test_adb_delayed_window_tail(m);
	test_adb_delayed_many_streams(m);
	test_adb_delayed_small_packet_cap(m);
	test_adb_delayed_receive_race(m);
	test_adb_split_errors(m);
	test_adb_queue_exhaustion(m);
	test_adb_initial_rejection(m);
	test_adb_error_before_wake(m);
	usb_ctrlrequest feature={.bRequest=USB_REQ_SET_FEATURE,.wValue=usb_cpu_to_le16(USB_DEVICE_U1_ENABLE)};
	check(model_control(m,feature,NULL,0,NULL),"enable SuperSpeed U1 before switching");
	feature.wValue=usb_cpu_to_le16(USB_DEVICE_U2_ENABLE);
	check(model_control(m,feature,NULL,0,NULL),"enable SuperSpeed U2 before switching");
	r=ipcbus_kconn_create(65536,&conn);
	if(!r)r=ipcbus_kconn_watch(conn,BUS_PATH,"Switch",0,&watch);
	check(!r,"watch asynchronous switch completion over ipcbus");
	if(r)goto done;
	m->wait_request=true;
	r=property_switch("ums,adb,cdc-ncm");
	complete(&m->request_returned);
	check(!r&&wait_switch(conn,false)&&!m->request_deadlock,
		"return the ipcbus request before waiting for its USB service teardown");
	check(m->disconnects&&m->resets>=2&&m->controller.running&&
		!(dwc3_readl(&m->controller,DWC3_DCTL)&(DWC3_DCTL_INITU1ENA|DWC3_DCTL_INITU2ENA)),
		"soft disconnect resets device resources and U1/U2 before reconnect");
	check(enumerate(m,4),"re-enumerate storage, ADB and NCM with new descriptors and endpoints");
	check(enable_ncm_data(m),"activate the NCM data interface alongside UMS and ADB");
	unsigned disconnects=m->disconnects;
	check(guarded_switch(conn,"ums,uas,adb,cdc-ncm",3600,&generation)==EBUSY,
		"reject simultaneous BOT and UAS functions");
	check(guarded_switch(conn,"adb,adb",3600,&generation)==EEXIST,
		"reject duplicate functions");
	check(guarded_switch(conn,"cdc-ncm,",3600,&generation)==EINVAL,
		"reject empty function names");
	check(guarded_switch(conn,"adb,missing-function",3600,&generation)==ENOENT,
		"reject an unregistered function");
	check(m->disconnects==disconnects&&usb_composite_is_configured(),
		"invalid requests leave the host configuration active");
	m->controller.eps[9].ep.next=NULL;
	r=guarded_switch(conn,"uas,adb,cdc-ncm",3600,&generation);
	bool settled=!r&&wait_switch(conn,false);
	m->controller.eps[9].ep.next=&m->controller.eps[10].ep;
	usb_composite_switch rejected;
	usb_composite_switch_status(&rejected);
	check(settled&&rejected.error==ENOSPC&&m->disconnects==disconnects&&
		usb_composite_is_configured()&&!usb_composite_get_functions(selection,sizeof(selection))&&
		!strcmp(selection,"ums,adb,cdc-ncm"),
		"endpoint preflight rejection keeps the current host configuration active");
	m->controller.eps[3].ep.next=NULL;
	r=usb_composite_set_functions("uas,adb");
	check(r==ENOSPC&&!usb_composite_get_functions(selection,sizeof(selection))&&
		!strcmp(selection,"ums,adb,cdc-ncm"),"preserve the previous composition on endpoint allocation failure");
	m->controller.eps[3].ep.next=&m->controller.eps[4].ep;
	/* Restore the previous composition after removing the injected shortage. */
	check(!usb_composite_set_functions("adb")&&enumerate(m,1),"recover ADB after an allocation shortage");
	m->fail_allocate=true;
	r=usb_composite_set_functions("ums,adb");
	check(r==ENOMEM&&m->controller.running&&
		!usb_composite_get_functions(selection,sizeof(selection))&&!strcmp(selection,"adb"),
		"automatically restore ADB when the new function bind fails");
	check(enumerate(m,1),"bind rollback restores working EP0 and descriptors");
	check(!usb_composite_set_functions("adb,cdc-ncm")&&enumerate(m,3),
		"prepare a non-default composition before a guarded failure");
	disconnects=m->disconnects;
	m->fail_allocate=true;
	r=guarded_switch(conn,"uas,adb",3600,&generation);
	check(!r&&wait_switch(conn,false)&&
		!usb_composite_get_functions(selection,sizeof(selection))&&!strcmp(selection,"adb,cdc-ncm"),
		"a failed guarded switch restores the actual previous composition");
	check(m->disconnects==disconnects+1,
		"rollback binds the previous composition only once");
	check(enumerate(m,3),"the restored non-default composition accepts enumeration");
	check(gadget_state_matches("super-speed","configured","disabled"),
		"gadget State reports the negotiated speed and each function");
	r=guarded_switch(conn,"ums,adb",3600,&generation);
	check(!r&&wait_switch(conn,true)&&!usb_composite_selftest_expire(generation,false)&&
		wait_switch(conn,false)&&!usb_composite_get_functions(selection,sizeof(selection))&&
		!strcmp(selection,"adb,cdc-ncm"),"expiry restores the previous non-default composition");
	m->fail_allocate=true;
	m->fail_connect=true;
	r=guarded_switch(conn,"uas,adb",3600,&generation);
	settled=!r&&wait_switch(conn,false);
	usb_composite_switch_status(&rejected);
	check(settled&&rejected.error==ENOMEM&&m->controller.running&&
		!usb_composite_get_functions(selection,sizeof(selection))&&!strcmp(selection,"adb,cdc-ncm")&&
		enumerate(m,3),"retry a failed rollback and retain the original switch error");
	r=usb_composite_set_functions("default");
	check(!r&&enumerate(m,10)&&model_function(m,"adb")&&model_function(m,"cdc-ncm")&&
		!model_function(m,"fastboot"),"the default composition binds without fastboot outside the install mode");
	check(!usb_composite_set_functions("adb")&&enumerate(m,1),"restore ADB after the guarded failure");
	void*old_state=m->controller.gadget.driver_data;
	m->fail_halt=true;
	r=usb_composite_set_functions("ums,adb");
	check(r==ETIMEDOUT&&m->controller.gadget.driver_data==old_state&&
		m->controller.gadget.state==USB_STATE_CONFIGURED&&
		(dwc3_readl(&m->controller,DWC3_DCTL)&DWC3_DCTL_RUN_STOP),
		"resume the original gadget without freeing DMA when controller halt fails");
	m->fail_connect=true;
	r=usb_composite_set_functions("ums,adb");
	check(r==ETIMEDOUT&&m->controller.running&&
		!usb_composite_get_functions(selection,sizeof(selection))&&!strcmp(selection,"adb"),
		"report a failed DWC3 reconnect and automatically bind the previous gadget");
	check(enumerate(m,1),"the restored gadget accepts a fresh host enumeration");
	r=guarded_switch(conn,"ums,adb",3600,&generation);
	check(!r&&wait_switch(conn,true),"arm a timed test before disconnecting USB");
	check(usb_composite_confirm(generation)==ENOTCONN,"refuse confirmation before the host configures the new gadget");
	spinlock_lock(&m->controller.gadget.state_lock);
	m->controller.gadget.callback_users=1;
	spinlock_unlock(&m->controller.gadget.state_lock);
	check(!usb_composite_selftest_expire(generation,false),"expire the armed recovery while the callback is held");
	check(wait_switch_state(conn,true,true),"keep timed recovery armed while a USB callback prevents unbinding");
	spinlock_lock(&m->controller.gadget.state_lock);
	m->controller.gadget.callback_users=0;
	spinlock_unlock(&m->controller.gadget.state_lock);
	wait_queue_wake_all(&m->controller.gadget.callback_wait);
	check(wait_switch(conn,false)&&!usb_composite_get_functions(selection,sizeof(selection))&&!strcmp(selection,"adb"),
		"unconfirmed tests restore ADB automatically after their deadline");
	check(enumerate(m,1),"ADB re-enumerates after the test expires");
	completion_init(&m->request_entered,"usb-model-request-entered");
	m->wait_request=true;
	r=guarded_switch(conn,"ums,adb",3600,&generation);
	check(!r&&!selftest_wait_completion(&m->request_entered),"hold the pending switch in its driver");
	usb_composite_switch before,after;
	usb_composite_switch_status(&before);
	check(!usb_composite_selftest_expire(generation,false),"expire the already armed pending-switch recovery");
	usb_composite_switch_status(&after);
	check(!r&&before.generation==generation&&after.generation==generation&&after.pending,
		"an expired deadline cannot start fallback while a switch is still pending");
	complete(&m->request_returned);
	check(wait_switch(conn,false)&&!usb_composite_get_functions(selection,sizeof(selection))&&
		!strcmp(selection,"adb"),"serialize timed fallback behind the pending switch worker");
	check(enumerate(m,1),"ADB remains enumerated after the expired blocked switch");
	check(usb_composite_request_functions("none",0,NULL)==EINVAL,
		"refuse an unguarded request that would remove every gadget");
	r=guarded_switch(conn,"none",3600,&generation);
	check(!r&&wait_switch(conn,true)&&!m->controller.running,
		"allow a temporary disconnect with an armed recovery deadline");
	check(!usb_composite_selftest_expire(generation,false),"expire the armed disconnect recovery");
	check(wait_switch(conn,false)&&enumerate(m,1),"recover ADB even when the test removed every function");
	r=guarded_switch(conn,"ums,adb",3600,&generation);
	check(!r&&wait_switch(conn,true)&&enumerate(m,2),"enumerate a new guarded storage composition");
	check(usb_composite_confirm(generation+1)==ESTALE&&!usb_composite_confirm(generation),
		"confirm only the current successfully enumerated generation");
	check(wait_switch(conn,false),"publish confirmation without a pending fallback");
	check(confirm_stays(generation),"a confirmed composition survives its former deadline");
	test_storage_io(m,conn);
	test_mtp_compositions(m,conn);
done:
	complete_all(&m->request_returned);
	if(watch)ipcbus_ksub_destroy(watch);
	if(conn)ipcbus_kconn_destroy(conn);
	if(m->controller.gadget.registered){
		r=usb_del_gadget_udc(&m->controller.gadget);
		check(!r,"remove the modeled DWC3 UDC without retained requests");
		if(r)return r;
	}
	(void)dwc3_stop_event_worker(&m->controller);
	check(!usb_composite_set_functions(previous),"restore the boot composition");
	free(m);
	log_info("=== USB composition self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb_composition,"usb-composition","USB composition self test",composition_selftest,SELFTEST_DEFAULT);

static int run_shell_streams(composition_model*m,unsigned count,unsigned bytes){
	char command[96];
	snprintf(command,sizeof(command),"exec:dd if=/dev/zero bs=65536 count=%u 2>/dev/null",bytes/65536U);
	usb_function*f=model_function(m,"adb");
	if(!f)return ENODEV;
	dwc3_ep*in=dwc3_ep_from_usb(f->endpoints[1]),*out=dwc3_ep_from_usb(f->endpoints[0]);
	struct stream{unsigned device,bytes,frames,max;uint64_t ms;} streams[8]={0};
	unsigned closed=0;
	unsigned gaps=0,under_ms=0;
	uint64_t ack_tick=0,gap_total=0,gap_max=0,frequency=timer_read_freq();
	uint64_t start=timer_read_milliseconds();
	for(unsigned i=0;i<count;i++)
		if(!model_adb_send(m,out,ADB_COMMAND_OPEN,i+1,ADB_DELAYED_ACK_HOST_INITIAL,
			command,strlen(command)+1))return EIO;
	while(closed<count){
		dwc3_request*r=wait_transfer(m,in);
		uint64_t arrival=timer_read_tick();
		adb_message h;
		if(!r||r->request.length!=sizeof(h))return EPROTO;
		memcpy(&h,r->request.buf,sizeof(h));
		unsigned cmd=usb_get_le32(&h.command),local=usb_get_le32(&h.arg1);
		unsigned remote=usb_get_le32(&h.arg0),len=usb_get_le32(&h.data_length);
		if(!local||local>count||!finish_transfer(m,in,NULL,sizeof(h)))return EPROTO;
		struct stream*s=&streams[local-1];
		if(cmd==ADB_COMMAND_OKAY&&!s->device&&remote){
			r=wait_transfer(m,in);
			if(len!=sizeof(uint32_t)||!r||r->request.length!=len||
			   usb_get_le32(r->request.buf)!=ADB_DELAYED_ACK_INITIAL||
			   !finish_transfer(m,in,NULL,len))return EIO;
			s->device=remote;
			uint32_t credit=usb_cpu_to_le32(ADB_DELAYED_ACK_INITIAL);
			if(!model_adb_send(m,out,ADB_COMMAND_OKAY,local,remote,
				&credit,sizeof(credit)))return EIO;
			continue;
		}
		if(remote!=s->device||s->ms)return EPROTO;
		if(cmd==ADB_COMMAND_CLSE&&!len){
			if(s->bytes!=bytes)return EIO;
			s->ms=MAX(timer_read_milliseconds()-start,1U);
			closed++;
			continue;
		}
		if(cmd!=ADB_COMMAND_WRTE||!len||len>bytes-s->bytes)return EPROTO;
		if(count==1&&ack_tick&&frequency){
			uint64_t us=(arrival-ack_tick)*1000000U/frequency;
			gaps++;under_ms+=us<1000;gap_total+=us;gap_max=MAX(gap_max,us);
		}
		r=wait_transfer(m,in);
		if(!r||r->request.length!=len)return EIO;
		const uint8_t*data=r->request.buf;
		for(unsigned i=0;i<len;i++)if(data[i])return EBADMSG;
		if(!finish_transfer(m,in,NULL,len))return EIO;
		ack_tick=timer_read_tick();
		uint32_t credit=usb_cpu_to_le32(len);
		if(!model_adb_send(m,out,ADB_COMMAND_OKAY,local,remote,
			&credit,sizeof(credit)))return EIO;
		s->bytes+=len;s->frames++;s->max=MAX(s->max,len);
	}
	for(unsigned i=0;i<count;i++)
		log_info("ADB exec stream %u: %u bytes in %llu ms, %u WRTE, max %u",i,
			streams[i].bytes,(unsigned long long)streams[i].ms,streams[i].frames,streams[i].max);
	if(gaps)log_info("ADB host OKAY to WRTE: %u/%u under 1 ms, mean %llu us, max %llu us",
		under_ms,gaps,(unsigned long long)(gap_total/gaps),(unsigned long long)gap_max);
	return 0;
}

static int shell_stream_selftest(void){
	composition_model*m=zalloc(sizeof(*m));
	char previous[2048];
	int r;
	if(!m)return ENOMEM;
	model_init(m);
	usb_composite_get_functions(previous,sizeof(previous));
	r=usb_composite_set_functions("adb");
	if(!r)r=usb_add_gadget_udc(&m->dev,&m->controller.gadget);
	if(!r){
		if(!enumerate(m,1))r=EIO;
		else{
			test_adb_cnxn(m,0,true);
			r=run_shell_streams(m,1,64U*1024U*1024U);
			if(!r)r=run_shell_streams(m,4,32U*1024U*1024U);
			if(!r)r=run_shell_streams(m,8,4U*1024U*1024U);
		}
		usb_del_gadget_udc(&m->controller.gadget);
	}
	(void)dwc3_stop_event_worker(&m->controller);
	usb_composite_set_functions(previous);
	free(m);
	return r;
}

REGISTER_DRIVER_SELFTEST(adb_shell_streams,"adb-shell-streams","ADB shell stream loopback",shell_stream_selftest,SELFTEST_EXPLICIT);

/* Fastboot USB wire: standard host fastboot tcp relay into the DWC3 model. */
#define FASTBOOT_WIRE_IMAGE_MAX (1U << 20)
#define FASTBOOT_WIRE_REPLY_MAX 4096U
#define FASTBOOT_WIRE_FRAME_MAX (FASTBOOT_WIRE_IMAGE_MAX + 8U)
#define FASTBOOT_WIRE_PORT 5554U
#define FASTBOOT_WIRE_ADDR 0x0a00020fU

typedef struct fastboot_wire_backend {
	uint8_t *image;
	size_t size, received;
	uint32_t digest;
	uint64_t token;
	bool flashed, erased, done;
} fastboot_wire_backend;

static fastboot_wire_backend wire_backend;

static uint32_t wire_digest(const void *data, size_t length)
{
	const uint8_t *bytes = data;
	uint32_t hash = 2166136261U;
	for (size_t i = 0; i < length; i++) {
		hash ^= bytes[i];
		hash *= 16777619U;
	}
	return hash;
}

static int wire_backend_getvar(void *private, const char *name, char *value,
			       size_t capacity)
{
	(void)private;
	if (!strcmp(name, "product") && capacity >= 5) {
		strcpy(value, "aux");
		return 0;
	}
	if (!strcmp(name, "version") && capacity >= 4) {
		strcpy(value, "0.4");
		return 0;
	}
	if (!strcmp(name, "wire-digest") && capacity >= 9) {
		snprintf(value, capacity, "%08x", wire_backend.digest);
		return 0;
	}
	if (!strcmp(name, "wire-state") && capacity >= 8) {
		strcpy(value, wire_backend.flashed ? "flashed" :
		       wire_backend.erased ? "erased" : "idle");
		return 0;
	}
	return ENOENT;
}

static int wire_backend_download_begin(void *private, uint64_t size,
				       uint64_t token)
{
	(void)private;
	if (!size || size > FASTBOOT_WIRE_IMAGE_MAX)
		return E2BIG;
	wire_backend.size = (size_t)size;
	wire_backend.received = 0;
	wire_backend.digest = 0;
	wire_backend.token = token;
	return 0;
}

static int wire_backend_download_data(void *private, const void *data,
				      size_t length, uint64_t token)
{
	(void)private;
	if (token != wire_backend.token)
		return ESTALE;
	if (length > wire_backend.size - wire_backend.received)
		return E2BIG;
	memcpy(wire_backend.image + wire_backend.received, data, length);
	wire_backend.received += length;
	return 0;
}

static int wire_backend_download_end(void *private, uint64_t token,
				     uint64_t size)
{
	(void)private;
	(void)size;
	if (token != wire_backend.token)
		return ESTALE;
	if (wire_backend.received != wire_backend.size)
		return EINVAL;
	wire_backend.digest = wire_digest(wire_backend.image,
					  wire_backend.received);
	return 0;
}

static int wire_backend_download_abort(void *private, uint64_t token)
{
	(void)private;
	if (token != wire_backend.token)
		return ESTALE;
	wire_backend.received = 0;
	return 0;
}

static int wire_backend_flash(void *private, const char *name, uint64_t token,
			      uint64_t size)
{
	(void)private;
	(void)name;
	if (size != wire_backend.size)
		return EINVAL;
	if (token != wire_backend.token)
		return ESTALE;
	if (wire_backend.received != wire_backend.size)
		return EINVAL;
	wire_backend.flashed = true;
	return 0;
}

static int wire_backend_erase(void *private, const char *name)
{
	(void)private;
	(void)name;
	wire_backend.erased = true;
	return 0;
}

static int wire_backend_oem(void *private, const char *command, char *value,
			    size_t capacity, uint64_t token)
{
	(void)private;
	(void)token;
	if (!strcmp(command, "wire-done")) {
		wire_backend.done = true;
		return 0;
	}
	if (!strcmp(command, "status")) {
		snprintf(value, capacity,
			 "install-state=%s\ninstall-flashes=%u\ninstall-failed=0\n"
			 "wire-digest=%08x\nwire-state=%s",
			 wire_backend.flashed ? "committed" : "idle",
			 wire_backend.flashed ? 1U : 0U, wire_backend.digest,
			 wire_backend.flashed ? "flashed" :
			 wire_backend.erased ? "erased" : "idle");
		return 0;
	}
	return ENOENT;
}

static volatile bool wire_stop_requested;
static bool wire_daemon_mode;
static file *wire_listener, *wire_stream;
static task *wire_task;
static spinlock wire_lock = spinlock_initiator;
static composition_model *wire_model;

static const fastboot_backend wire_backend_ops = {
	.getvar = wire_backend_getvar,
	.download_begin = wire_backend_download_begin,
	.download_data = wire_backend_download_data,
	.download_end = wire_backend_download_end,
	.download_abort = wire_backend_download_abort,
	.flash = wire_backend_flash,
	.erase = wire_backend_erase,
	.oem = wire_backend_oem,
};

static bool fastboot_wire_active(composition_model *m, dwc3_ep *in,
				 dwc3_ep *out, bool need_read)
{
	uintn_t flags = spinlock_lock_irqsave(&m->controller.lock);
	bool active = in->active || (!need_read && out->active);
	spinlock_unlock_irqrestore(&m->controller.lock, flags);
	return active;
}

static int fastboot_wire_claim_in(composition_model *m, dwc3_ep *in,
				  uint8_t *buffer, size_t capacity,
				  size_t *length, void **token)
{
	dwc3_request *request;
	uintn_t flags = spinlock_lock_irqsave(&m->controller.lock);
	request = in->active;
	if (!request) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return 0;
	}
	if (in->relay_owner) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return -EBUSY;
	}
	if (request->request.length > capacity) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return -E2BIG;
	}
	*length = request->request.length;
	memcpy(buffer, request->request.buf, *length);
	in->relay_owner = request;
	in->relay_complete = false;
	*token = request;
	spinlock_unlock_irqrestore(&m->controller.lock, flags);
	return 1;
}

static int fastboot_wire_claim_out(composition_model *m, dwc3_ep *out,
				   const uint8_t *data, size_t available,
				   size_t *length, void **token)
{
	dwc3_request *request;
	uintn_t flags = spinlock_lock_irqsave(&m->controller.lock);
	request = out->active;
	if (!request) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return 0;
	}
	if (out->relay_owner) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return -EBUSY;
	}
	*length = MIN(request->request.length, available);
	if (!*length) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return -EIO;
	}
	memcpy(request->request.buf, data, *length);
	out->relay_owner = request;
	out->relay_complete = false;
	*token = request;
	spinlock_unlock_irqrestore(&m->controller.lock, flags);
	return 1;
}

static bool fastboot_wire_finish(composition_model *m, dwc3_ep *ep,
				 void *token, size_t actual)
{
	dwc3_request *request = token;
	uintn_t flags = spinlock_lock_irqsave(&m->controller.lock);
	bool claimed = ep->relay_owner == request && ep->active == request;
	uint32_t raw = 0;
	if (!claimed || actual > request->request.length) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return false;
	}
	size_t remaining = actual;
	for (unsigned i = 0; i < request->total_trbs; i++) {
		size_t length = ep->trbs[i].size & DWC3_TRB_SIZE_MASK;
		size_t done = MIN(length, remaining);
		ep->trbs[i].size = (uint32_t)(length - done);
		ep->trbs[i].ctrl &= ~DWC3_TRB_CTRL_HWO;
		remaining -= done;
	}
	if (remaining) {
		spinlock_unlock_irqrestore(&m->controller.lock, flags);
		return false;
	}
	raw = (ep->physical << 1) | (DWC3_DEPEVT_XFERCOMPLETE << 6);
	if (actual < request->request.length)
		raw |= DWC3_DEPEVT_STATUS_SHORT << 12;
	ep->relay_complete = true;
	spinlock_unlock_irqrestore(&m->controller.lock, flags);
	if (model_event(m, raw))
		return true;
	flags = spinlock_lock_irqsave(&m->controller.lock);
	if (ep->relay_owner == request) {
		ep->relay_owner = NULL;
		ep->relay_complete = false;
	}
	spinlock_unlock_irqrestore(&m->controller.lock, flags);
	return false;
}

static void fastboot_wire_abandon(composition_model *m, dwc3_ep *ep,
				  void *token)
{
	uintn_t flags = spinlock_lock_irqsave(&m->controller.lock);
	if (ep->relay_owner == token) {
		ep->relay_owner = NULL;
		ep->relay_complete = false;
	}
	spinlock_unlock_irqrestore(&m->controller.lock, flags);
}

static int fastboot_wire_wait(composition_model *m, file *stream, dwc3_ep *in,
			      dwc3_ep *out, bool need_read, bool need_write)
{
	wait_queue *queues[8];
	uint64_t gen[ARRAY_SIZE(queues)];
	wait_queue_entry entries[ARRAY_SIZE(queues)];
	poll_table table = { .queues = queues, .generations = gen,
			     .capacity = ARRAY_SIZE(queues) };
	int r;

	poll_wait_ref(&m->wire_ready, &table, NULL, NULL, NULL, false);
	uint32_t events = file_poll(stream, &table);
	if ((events & (POLLERR | POLLHUP)) ||
	    (need_read && (events & POLLIN)) ||
	    (need_write && (events & POLLOUT)) ||
	    fastboot_wire_active(m, in, out, need_read) || table.error)
		return table.error;
	r = wait_queue_prepare_many(entries, queues, table.count, 60000, true);
	if (r)
		return r;
	if (poll_table_sources_changed(&table)) {
		wait_queue_cancel_prepared();
		return 0;
	}
	return wait_queue_sleep_prepared();
}

static int fastboot_wire_exact(file *stream, void *data, size_t length,
			       bool nonblock, uint64_t deadline)
{
	uint8_t *ptr = data;
	size_t done = 0;
	(void)nonblock;
	(void)deadline;
	while (done < length) {
		if (wire_stop_requested)
			return ECANCELED;
		size_t used = 0;
		int r = file_read(stream, ptr + done, length - done, &used);
		if (!r && used) {
			done += used;
			continue;
		}
		if (r && r != EAGAIN)
			return r;
		if (r == EAGAIN)
			task_msleep(1);
		else if (!used)
			return EPIPE;
	}
	return 0;
}

static int fastboot_wire_frame_write(file *stream, const uint8_t *data,
				     size_t length)
{
	uint8_t header[8];
	uint64_t value = length;
	for (int i = 7; i >= 0; i--) {
		header[i] = (uint8_t)value;
		value >>= 8;
	}
	size_t done = 0;
	while (done < sizeof(header)) {
		size_t used = 0;
		int r = file_write(stream, header + done, sizeof(header) - done,
				   &used);
		if (r == EAGAIN) {
			task_msleep(1);
			continue;
		}
		if (r)
			return r;
		if (!used) {
			task_msleep(1);
			continue;
		}
		done += used;
	}
	done = 0;
	while (done < length) {
		size_t used = 0;
		int r = file_write(stream, data + done, length - done, &used);
		if (r == EAGAIN) {
			task_msleep(1);
			continue;
		}
		if (r)
			return r;
		if (!used) {
			task_msleep(1);
			continue;
		}
		done += used;
	}
	return 0;
}

static int fastboot_wire_run(composition_model *m, file *stream,
			     usb_function *f)
{
	dwc3_ep *out = dwc3_ep_from_usb(f->endpoints[0]);
	dwc3_ep *in = dwc3_ep_from_usb(f->endpoints[1]);
	uint8_t *host = malloc(FASTBOOT_WIRE_FRAME_MAX);
	uint8_t *reply = malloc(FASTBOOT_WIRE_REPLY_MAX);
	uint8_t handshake[4];
	uint8_t header[8];
	size_t host_length = 0, host_filled = 0, host_offset = 0;
	bool done_reply = false;
	int r = 0;

	if (!host || !reply) {
		r = ENOMEM;
		goto out;
	}
	if ((r = fastboot_wire_exact(stream, handshake, sizeof(handshake),
				     false, 0)))
		goto out;
	if (memcmp(handshake, "FB01", sizeof(handshake))) {
		r = EPROTO;
		goto out;
	}
	log_info("fastboot USB relay handshake");
	size_t written = 0;
	while (written < sizeof(handshake)) {
		size_t used = 0;
		r = file_write(stream, handshake + written,
			       sizeof(handshake) - written, &used);
		if (r == EAGAIN) {
			task_msleep(1);
			continue;
		}
		if (r)
			goto out;
		if (!used) {
			task_msleep(1);
			continue;
		}
		written += used;
	}
	log_info("fastboot USB relay handshake reply");
	stream->flags |= FILE_NONBLOCK;
	for (;;) {
		size_t length = 0;
		void *token = NULL;
		int claimed;
		bool progress = false;
		if (wire_stop_requested) {
			r = ECANCELED;
			break;
		}
		claimed = fastboot_wire_claim_in(m, in, reply,
						 FASTBOOT_WIRE_REPLY_MAX,
						 &length, &token);
		if (claimed < 0) {
			r = -claimed;
			break;
		}
		if (claimed) {
			r = fastboot_wire_frame_write(stream, reply, length);
			log_info("fastboot USB relay IN %zu", length);
			if (r) {
				fastboot_wire_abandon(m, in, token);
				break;
			}
			if (!fastboot_wire_finish(m, in, token, length)) {
				fastboot_wire_abandon(m, in, token);
				r = EIO;
				break;
			}
			if (wire_backend.done)
				done_reply = true;
			progress = true;
		}
		if (host_length && host_filled == host_length) {
			claimed = fastboot_wire_claim_out(m, out,
							 host + host_offset,
							 host_filled - host_offset,
							 &length, &token);
			if (claimed < 0) {
				r = -claimed;
				break;
			}
			if (claimed) {
				log_info("fastboot USB relay OUT %zu", length);
				if (!fastboot_wire_finish(m, out, token, length)) {
					fastboot_wire_abandon(m, out, token);
					r = EIO;
					break;
				}
				host_offset += length;
				if (host_offset == host_filled) {
					host_filled = host_offset = 0;
					host_length = 0;
				}
				progress = true;
			}
		}
		if (!host_length) {
			size_t used = 0;
			int e = file_read(stream, header + host_filled,
					  sizeof(header) - host_filled, &used);
			if (!e && used) {
				host_filled += used;
				progress = true;
			} else if (e && e != EAGAIN) {
				r = e == EPIPE ? 0 : e;
				break;
			} else if (!e && !used) {
				r = 0;
				break;
			}
			if (host_filled == sizeof(header)) {
				uint64_t value = 0;
				for (size_t i = 0; i < sizeof(header); i++)
					value = (value << 8) | header[i];
				if (!value || value > FASTBOOT_WIRE_IMAGE_MAX) {
					r = EPROTO;
					break;
				}
				host_length = (size_t)value;
				log_info("fastboot USB relay host frame %zu",
					 host_length);
				host_filled = 0;
				host_offset = 0;
			}
		}
		if (host_length && host_filled < host_length) {
			size_t used = 0;
			int e = file_read(stream, host + host_filled,
					  host_length - host_filled, &used);
			if (!e && used) {
				host_filled += used;
				progress = true;
			} else if (e && e != EAGAIN) {
				r = e == EPIPE ? 0 : e;
				break;
			} else if (!e && !used) {
				r = 0;
				break;
			}
		}
		if (wire_backend.done) {
			if (done_reply)
				break;
			task_msleep(1);
			continue;
		}
		if (!progress) {
			r = fastboot_wire_wait(m, stream, in, out,
					       !host_length ||
					       host_filled < host_length, false);
			if (r)
				break;
		}
	}
out:
	free(reply);
	free(host);
	return r;
}

static int fastboot_usb_wire_selftest(void)
{
	composition_model *m = zalloc(sizeof(*m));
	struct sockaddr_in address = {
		.sin_family = AF_INET, .sin_port = htons(FASTBOOT_WIRE_PORT),
		.sin_addr = { .s_addr = htonl(FASTBOOT_WIRE_ADDR) },
	};
	socket_address bind_address = { .length = sizeof(address) };
	net_device *net = netdev_get_by_name("eth0");
	file *listener = NULL;
	char previous[2048];
	int r = ENOMEM;

	if (!m)
		goto done;
	memzero(&wire_backend, sizeof(wire_backend));
	wire_backend.image = malloc(FASTBOOT_WIRE_IMAGE_MAX);
	if (!wire_backend.image)
		goto done;
	if (!net) {
		r = ENODEV;
		goto done;
	}
	r = netdev_set_up(net, true);
	if (!r)
		r = ipv4_address_set(net, address.sin_addr.s_addr,
				     htonl(0xffffff00), htonl(0x0a0002ff));
	if (r)
		goto done;
	if (wire_daemon_mode) {
		for (unsigned i = 0; i < 3000 && !fastboot_bridge_claimed(); i++)
			task_msleep(10);
		if (!fastboot_bridge_claimed()) {
			r = ENOTCONN;
			goto done;
		}
	}
	model_init(m);
	m->wire_active = true;
	if (!wire_daemon_mode)
		fastboot_bridge_test_set_backend(&wire_backend_ops);
	usb_composite_get_functions(previous, sizeof(previous));
	r = usb_composite_set_functions("fastboot");
	if (!r)
		r = usb_add_gadget_udc(&m->dev, &m->controller.gadget);
	if (r)
		goto stop;
	if (!wire_daemon_mode) {
		check(!usb_composite_set_functions("default") && enumerate(m, 11) &&
		      model_function(m, "fastboot") && model_function(m, "adb"),
		      "the default composition of the install mode has fastboot");
		r = usb_composite_set_functions("fastboot");
		if (r)
			goto stop;
	}
	if (!enumerate(m, 1)) {
		r = EIO;
		goto stop;
	}
	spinlock_lock(&wire_lock);
	wire_model = m;
	spinlock_unlock(&wire_lock);
	if (!wire_daemon_mode) {
		static const char *const allow[] = { "system" };
		fastboot_bridge_test_authorize(allow, 1);
	}
	r = socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP, &listener);
	if (r)
		goto stop;
	socket *sock = socket_from_file(listener);
	memcpy(bind_address.data, &address, sizeof(address));
	r = socket_bind(sock, &bind_address);
	if (!r)
		r = socket_listen(sock, 1);
	if (r)
		goto stop;
	spinlock_lock(&wire_lock);
	wire_listener = listener;
	spinlock_unlock(&wire_lock);
	log_info("fastboot USB relay listening");
	while (!wire_stop_requested && !wire_backend.done) {
		file *stream = NULL;
		r = socket_accept(sock, 0, NULL, &stream);
		if (r)
			break;
		log_info("fastboot USB relay accepted");
		spinlock_lock(&wire_lock);
		wire_stream = stream;
		spinlock_unlock(&wire_lock);
		usb_function *f = model_function(m, "fastboot");
		r = f ? fastboot_wire_run(m, stream, f) : ENODEV;
		spinlock_lock(&wire_lock);
		wire_stream = NULL;
		spinlock_unlock(&wire_lock);
		file_unref(stream);
		if (r)
			break;
	}
stop:
	if (m->controller.gadget.registered)
		(void)usb_del_gadget_udc(&m->controller.gadget);
	(void)dwc3_stop_event_worker(&m->controller);
	(void)usb_composite_set_functions(previous);
	fastboot_bridge_test_set_backend(NULL);
	spinlock_lock(&wire_lock);
	if (wire_model == m)
		wire_model = NULL;
	wire_listener = NULL;
	spinlock_unlock(&wire_lock);
	if (wire_stop_requested &&
	    (r == ECANCELED || r == EPIPE || r == ECONNRESET))
		r = 0;
	check(wire_daemon_mode ? r == 0 :
	      wire_backend.done && wire_backend.flashed && wire_backend.erased,
	      "run a standard fastboot download, flash and erase over the USB model");
done:
	file_unref(listener);
	if (net)
		netdev_put(net);
	free(wire_backend.image);
	free(m);
	return r;
}

static int fastboot_wire_worker(void *private)
{
	(void)private;
	return fastboot_usb_wire_selftest();
}

static int fastboot_wire_start(ipcbus_kcall *call, void *private)
{
	uid_t uid;
	gid_t gid;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	if (wire_task)
		return -EBUSY;
	wire_daemon_mode = true;
	wire_stop_requested = false;
	wire_task = task_create_kernel_ex("fastboot-wire", fastboot_wire_worker,
					  NULL, TASK_PRIORITY_DEFAULT, false);
	if (!wire_task)
		return -ENOMEM;
	if (task_start(wire_task)) {
		task_free(wire_task);
		wire_task = NULL;
		return -EIO;
	}
	return 0;
}

static int fastboot_wire_stop(ipcbus_kcall *call, void *private)
{
	uid_t uid;
	gid_t gid;
	int code = 0;
	int join;
	file *listener = NULL, *stream = NULL;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	wire_stop_requested = true;
	spinlock_lock(&wire_lock);
	if (wire_listener)
		listener = file_ref(wire_listener);
	if (wire_stream)
		stream = file_ref(wire_stream);
	spinlock_unlock(&wire_lock);
	if (listener) {
		(void)socket_shutdown(socket_from_file(listener), SHUT_RDWR);
		file_unref(listener);
	}
	if (stream) {
		(void)socket_shutdown(socket_from_file(stream), SHUT_RDWR);
		file_unref(stream);
	}
	if (wire_task) {
		join = task_join(wire_task, &code);
		task_free(wire_task);
		wire_task = NULL;
		if (join)
			return -join;
	}
	return code ? -code : 0;
}

static int fastboot_wire_disconnect(ipcbus_kcall *call, void *private)
{
	composition_model *m;
	usb_function *function;
	uid_t uid;
	gid_t gid;
	int error;
	(void)private;
	ipcbus_kcall_creds(call, &uid, &gid);
	(void)gid;
	if (uid)
		return -EACCES;
	spinlock_lock(&wire_lock);
	m = wire_model;
	function = m ? model_function(m, "fastboot") : NULL;
	spinlock_unlock(&wire_lock);
	if (!function || !function->driver ||
	    !function->driver->set_configuration)
		return -ENOTCONN;
	error = function->driver->set_configuration(function, 0);
	if (!error)
		error = function->driver->set_configuration(function, 1);
	return error ? -error : 0;
}

static void fastboot_wire_user_init(void)
{
	static ipcbus_kmethod *start, *disconnect, *stop;
	if (ipcbus_kmethod_create("/test/usb/fastboot-wire", "Start",
				  fastboot_wire_start, NULL, &start))
		return;
	if (ipcbus_kmethod_create("/test/usb/fastboot-wire", "Disconnect",
				  fastboot_wire_disconnect, NULL, &disconnect))
		return;
	(void)ipcbus_kmethod_create("/test/usb/fastboot-wire", "Stop",
				    fastboot_wire_stop, NULL, &stop);
}

REGISTER_TASK_INIT(fastboot_wire_user_init);

REGISTER_DRIVER_SELFTEST(fastboot_usb_wire, "fastboot-usb-wire",
			 "Fastboot USB relay", fastboot_usb_wire_selftest,
			 SELFTEST_EXPLICIT);
