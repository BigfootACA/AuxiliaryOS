// SPDX-License-Identifier: GPL-2.0-or-later
/* HID report descriptors and sessions as ipcbus objects. */

#define TAG "hid-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/video/kiosk-guard.h>
#include"hid.h"

#define HID_BUS_PATH "/kernel/hid"
#define HID_SESSION_NAME "session"
#define HID_EVENT_CAPACITY 64U
#define HID_SESSION_PATH_MAX 160U
#define HID_TRANSITION_TIMEOUT_MS 1000U

typedef struct hid_report_packet hid_report_packet;

struct hid_report_packet{
	unsigned refs;
	size_t length;
	uint8_t data[];
};

struct hid_session{
	struct hid_ipcbus_object*object;
	struct hid_session*next;
	ipcbus_kwatch*watch;
	ipcbus_kchannel*events;
	ipcbus_kproperty*owner_bus_prop;
	ipcbus_kproperty*state;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*get_report;
	ipcbus_kmethod*set_report;
	ipcbus_kmethod*write;
	ipcbus_kmethod*close;
	hid_report_packet*queue[HID_EVENT_CAPACITY];
	work_struct wake_work;
	work_struct destroy_work;
	char path[HID_SESSION_PATH_MAX];
	uint64_t instance;
	uint64_t owner_bus;
	uint64_t sequence;
	uint64_t generation;
	unsigned head;
	unsigned tail;
	unsigned in_flight;
	uint64_t dropped;
	spinlock in_flight_lock;
	wait_queue in_flight_wait;
	bool closed;
	bool stopping;
	bool wake_pending;
	bool destroying;
	bool destroy_queued;
};

struct hid_ipcbus_object{
	hid_device*hid;
	struct hid_session*sessions;
	spinlock lock;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t id;
	uint64_t instance;
	uint64_t generation;
	char path[64];
	ipcbus_kproperty*device;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*descriptor;
	ipcbus_kproperty*descriptor_info;
	ipcbus_kproperty*report_info;
	ipcbus_kproperty*generation_prop;
	ipcbus_kproperty*capabilities;
	ipcbus_kchannel*changed;
	ipcbus_kmethod*snapshot;
	ipcbus_kmethod*open;
	work_struct changed_work;
	bool removed;
	struct hid_ipcbus_object*global_next;
};

static spinlock hid_pointer_lock=spinlock_initiator;
static mutex hid_root_lock=mutex_initiator("hid-ipcbus-root");
static workqueue*hid_event_wq,*hid_destroy_wq;
static ipcbus_collection hid_root;
static uint64_t next_object,next_instance,next_session;
static bool hid_root_ready;
static struct hid_ipcbus_object*hid_objects;

static int hid_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&hid_root_lock);
	if(!hid_root_ready){
		if(!(r=ipcbus_collection_init(&hid_root,HID_BUS_PATH)))
			hid_root_ready=true;
	}
	mutex_unlock(&hid_root_lock);
	return r;
}

static void hid_object_get(struct hid_ipcbus_object*object){
	spinlock_lock(&object->ref_lock);
	object->refs++;
	spinlock_unlock(&object->ref_lock);
}

static void hid_object_put(struct hid_ipcbus_object*object){
	bool wake=false,free_object=false;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static void hid_object_wait_sessions(struct hid_ipcbus_object*object){
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
}

static hid_report_packet*hid_packet_create(const uint8_t*data,size_t length){
	hid_report_packet*packet;
	if(!data||!length||length>SIZE_MAX-sizeof(*packet))return NULL;
	if(!(packet=malloc(sizeof(*packet)+length)))return NULL;
	packet->refs=1;
	packet->length=length;
	memcpy(packet->data,data,length);
	return packet;
}

static void hid_packet_put(hid_report_packet*packet){
	if(packet&&__atomic_sub_fetch(&packet->refs,1,__ATOMIC_ACQ_REL)==0)free(packet);
}

static unsigned hid_report_type_by_name(const char*name){
	if(!name)return UINT_MAX;
	if(!strcmp(name,"input"))return HID_INPUT_REPORT;
	if(!strcmp(name,"output"))return HID_OUTPUT_REPORT;
	if(!strcmp(name,"feature"))return HID_FEATURE_REPORT;
	return UINT_MAX;
}

static const char*hid_report_type_name(unsigned type){
	switch(type){
		case HID_INPUT_REPORT:return "input";
		case HID_OUTPUT_REPORT:return "output";
		case HID_FEATURE_REPORT:return "feature";
		default:return NULL;
	}
}

static bool hid_report_type_present(hid_device*hid,unsigned type){
	if(type>HID_FEATURE_REPORT)return false;
	for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++)
		if(hid->reports[type][id])return true;
	return false;
}

static int hid_report_length(hid_device*hid,unsigned type,unsigned id,
	size_t*out){
	hid_report*report;
	size_t length;
	if(type>HID_FEATURE_REPORT||id>=HID_MAX_REPORT_IDS)return EINVAL;
	if(!(report=hid->reports[type][id])||!report->size)return EINVAL;
	length=(report->size+7U)/8U;
	if(hid->numbered[type])length++;
	if(length>HID_MAX_BUFFER_SIZE)return EOVERFLOW;
	*out=length;
	return 0;
}

static int hid_arg_int(ipcbus_view request,const char*name,int64_t minimum,
	int64_t maximum,int64_t*out){
	ipcbus_view value=ipcbus_view_get(request,name);
	if(!value.at||!ipcbus_view_int(value,out)||*out<minimum||*out>maximum)
		return EINVAL;
	return 0;
}

static int hid_property_string_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	return ipcbus_write_string(w,priv);
}

static int hid_object_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct hid_ipcbus_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,object->instance);
}

static int hid_object_generation_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct hid_ipcbus_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,__atomic_load_n(&object->generation,
		__ATOMIC_ACQUIRE));
}

static int hid_write_info(ipcbus_writer*w,hid_device*hid){
	input_id id=hid_get_id(hid);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,hid->name);
	ipcbus_write_key(w,"phys");ipcbus_write_string(w,hid->phys);
	ipcbus_write_key(w,"unique");ipcbus_write_null(w);
	ipcbus_write_key(w,"bus");ipcbus_write_int(w,id.bustype);
	ipcbus_write_key(w,"vendor");ipcbus_write_int(w,id.vendor);
	ipcbus_write_key(w,"product");ipcbus_write_int(w,id.product);
	ipcbus_write_map_end(w);
	return w->error;
}

static int hid_object_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct hid_ipcbus_object*object=priv;
	(void)read;
	return hid_write_info(w,object->hid);
}

static int hid_object_descriptor_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct hid_ipcbus_object*object=priv;
	hid_device*hid=object->hid;
	(void)read;
	if(hid->report_descriptor_length>IPCBUS_PROPERTY_MAX)return EMSGSIZE;
	return ipcbus_write_blob(w,hid->report_descriptor,
		hid->report_descriptor_length);
}

static int hid_write_descriptor_info(ipcbus_writer*w,hid_device*hid){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"length_bytes");
	ipcbus_write_int(w,hid->report_descriptor_length);
	ipcbus_write_key(w,"max_direct_bytes");
	ipcbus_write_int(w,IPCBUS_PROPERTY_MAX);
	ipcbus_write_key(w,"snapshot");ipcbus_write_bool(w,true);
	ipcbus_write_map_end(w);
	return w->error;
}

static int hid_object_descriptor_info_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct hid_ipcbus_object*object=priv;
	(void)read;
	return hid_write_descriptor_info(w,object->hid);
}

static size_t hid_report_count(hid_device*hid){
	size_t count=0;
	for(unsigned type=0;type<=HID_FEATURE_REPORT;type++)
		for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++)
			if(hid->reports[type][id])count++;
	return count;
}

static int hid_write_report_info(ipcbus_writer*w,hid_device*hid,bool snapshot){
	size_t count=hid_report_count(hid);
	if(!snapshot){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
		ipcbus_write_map_end(w);
		return w->error;
	}
	ipcbus_write_array_begin(w);
	for(unsigned type=0;type<=HID_FEATURE_REPORT;type++)
		for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
			size_t length;
			if(!hid->reports[type][id])continue;
			if(hid_report_length(hid,type,id,&length))continue;
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"id");ipcbus_write_int(w,id);
			ipcbus_write_key(w,"type");
			ipcbus_write_string(w,hid_report_type_name(type));
			ipcbus_write_key(w,"length_bytes");
			ipcbus_write_int(w,length);
			ipcbus_write_map_end(w);
		}
	ipcbus_write_array_end(w);
	return w->error;
}

static int hid_object_report_info_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct hid_ipcbus_object*object=priv;
	(void)read;
	return hid_write_report_info(w,object->hid,false);
}

static void hid_write_capabilities(ipcbus_writer*w,const char*const*properties,
	size_t nproperties,const char*const*methods,size_t nmethods,
	const char*const*channels,size_t nchannels){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nproperties;i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nmethods;i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nchannels;i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");
	ipcbus_write_int(w,HID_MAX_BUFFER_SIZE);
	ipcbus_write_map_end(w);
}

static int hid_object_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const properties[]={
		"Device","Instance","Info","ReportDescriptor",
		"ReportDescriptorInfo","ReportInfo","Generation","Capabilities",
	};
	static const char*const methods[]={"Snapshot","Open"};
	static const char*const channels[]={"Changed"};
	(void)read;(void)priv;
	hid_write_capabilities(w,properties,ARRAY_SIZE(properties),methods,
		ARRAY_SIZE(methods),channels,ARRAY_SIZE(channels));
	return w->error;
}

static int hid_session_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct hid_session*session=priv;
	struct hid_ipcbus_object*object=session->object;
	unsigned queued=0;
	if(kiosk_guard_input_check(false))return EPERM;
	spinlock_lock(&object->lock);
	for(unsigned at=session->tail;at!=session->head;
	    at=(at+1U)%HID_EVENT_CAPACITY)
		if(session->queue[at])queued++;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"queued_reports");ipcbus_write_int(w,queued);
	ipcbus_write_key(w,"dropped_reports");ipcbus_write_int(w,session->dropped);
	ipcbus_write_key(w,"sequence");ipcbus_write_int(w,session->sequence);
	ipcbus_write_key(w,"active");
	ipcbus_write_bool(w,!session->closed&&!object->removed);
	ipcbus_write_map_end(w);
	spinlock_unlock(&object->lock);
	(void)read;
	return w->error;
}

static int hid_session_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const properties[]={
		"OwnerBus","State","Capabilities",
	};
	static const char*const methods[]={
		"GetReport","SetReport","Write","Close",
	};
	static const char*const channels[]={"Events"};
	(void)read;(void)priv;
	hid_write_capabilities(w,properties,ARRAY_SIZE(properties),methods,
		ARRAY_SIZE(methods),channels,ARRAY_SIZE(channels));
	return w->error;
}

static int hid_session_enter(struct hid_session*session,ipcbus_kcall*call,
	hid_device**out){
	struct hid_ipcbus_object*object=session->object;
	int r=0;
	if((r=kiosk_guard_input_check(false))!=0)return r;
	spinlock_lock(&object->lock);
	if(ipcbus_kcall_bus(call)!=session->owner_bus)r=EACCES;
	else if(session->closed)r=ESTALE;
	else if(object->removed||!(object->hid))r=ENODEV;
	else *out=object->hid;
	spinlock_unlock(&object->lock);
	return r;
}

static int hid_get_request(ipcbus_view request,hid_device*hid,
	unsigned*type,unsigned*id,size_t*length){
	unsigned report_type;
	int64_t report_id,size;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	report_type=hid_report_type_by_name(ipcbus_view_string(
		ipcbus_view_get(request,"type"),NULL));
	if(report_type==UINT_MAX)return EINVAL;
	if((r=hid_arg_int(request,"report_id",0,UINT8_MAX,&report_id)))
		return r;
	if((r=hid_arg_int(request,"length",1,HID_MAX_BUFFER_SIZE,&size)))
		return r;
	if(!hid_report_type_present(hid,report_type))return EOPNOTSUPP;
	if((r=hid_report_length(hid,report_type,(unsigned)report_id,length)))
		return r;
	if((size_t)size!=*length)return EINVAL;
	*type=report_type,*id=(unsigned)report_id;
	return 0;
}

static int hid_session_get_report_call(ipcbus_kcall*call,void*priv){
	struct hid_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	hid_device*hid;
	ipcbus_writer w;
	const void*data;
	size_t length,actual=0;
	uint8_t*buffer=NULL;
	unsigned type,id;
	int r;
	if((r=hid_session_enter(session,call,&hid)))return -r;
	if((r=hid_get_request(request,hid,&type,&id,&length)))goto out;
	if(!(buffer=zalloc(length))){r=ENOMEM;goto out;}
	if(hid->numbered[type])buffer[0]=(uint8_t)id;
	if((r=hid_raw_request(hid,id,buffer,length,type,true,&actual)))goto out;
	if(!actual||actual>length){r=EIO;goto out;}
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_blob(&w,buffer,actual);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
out:
	free(buffer);
	return r?-r:0;
}

static int hid_session_set_report_call(ipcbus_kcall*call,void*priv){
	struct hid_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view data_view=ipcbus_view_get(request,"data");
	const char*type_name=ipcbus_view_string(ipcbus_view_get(request,"type"),NULL);
	const uint8_t*blob;
	size_t blob_length=0,expected=0,actual=0;
	hid_device*hid;
	uint8_t*copy=NULL;
	int64_t report_id;
	unsigned type;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=hid_session_enter(session,call,&hid)))return -r;
	type=hid_report_type_by_name(type_name);
	if(type==UINT_MAX){r=EINVAL;goto out;}
	if((r=hid_arg_int(request,"report_id",0,UINT8_MAX,&report_id)))goto out;
	blob=ipcbus_view_blob(data_view,&blob_length);
	if(!blob||!blob_length||blob_length>HID_MAX_BUFFER_SIZE){r=EINVAL;goto out;}
	if(!hid_report_type_present(hid,type)){r=EOPNOTSUPP;goto out;}
	if((r=hid_report_length(hid,type,(unsigned)report_id,&expected)))goto out;
	if(blob_length!=expected||blob[0]!=(uint8_t)report_id){r=EINVAL;goto out;}
	if(!(copy=malloc(blob_length))){r=ENOMEM;goto out;}
	memcpy(copy,blob,blob_length);
	if((r=hid_raw_request(hid,(unsigned)report_id,copy,blob_length,type,false,
	   &actual)))goto out;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"written");ipcbus_write_int(&w,actual);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
out:
	free(copy);
	return r?-r:0;
}

static int hid_session_write_call(ipcbus_kcall*call,void*priv){
	struct hid_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view data_view=ipcbus_view_get(request,"data");
	const uint8_t*blob;
	size_t blob_length=0,expected=0,actual=0;
	hid_device*hid;
	uint8_t*copy=NULL;
	unsigned id;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=hid_session_enter(session,call,&hid)))return -r;
	blob=ipcbus_view_blob(data_view,&blob_length);
	if(!blob||blob_length<2U||blob_length>HID_MAX_BUFFER_SIZE){r=EINVAL;goto out;}
	id=blob[0];
	if(!hid_report_type_present(hid,HID_OUTPUT_REPORT)){r=EOPNOTSUPP;goto out;}
	if((r=hid_report_length(hid,HID_OUTPUT_REPORT,id,&expected)))goto out;
	if(blob_length!=expected){r=EINVAL;goto out;}
	if(!(copy=malloc(blob_length))){r=ENOMEM;goto out;}
	memcpy(copy,blob,blob_length);
	if((r=hid_raw_request(hid,id,copy,blob_length,HID_OUTPUT_REPORT,false,
	   &actual)))goto out;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"written");ipcbus_write_int(&w,actual);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
out:
	free(copy);
	return r?-r:0;
}

static int hid_session_close_call(ipcbus_kcall*call,void*priv){
	struct hid_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	struct hid_ipcbus_object*object=session->object;
	int64_t instance;
	int r;
	if((r=hid_arg_int(request,"instance",1,INT64_MAX,&instance)))return -r;
	spinlock_lock(&object->lock);
	if(ipcbus_kcall_bus(call)!=session->owner_bus)r=EACCES;
	else if((uint64_t)instance!=session->instance)r=ENOENT;
	else __atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
	spinlock_unlock(&object->lock);
	return r?-r:0;
}

static void hid_session_destroy_body(struct hid_session*session);
static void hid_session_destroy_work(work_struct*work);

static void hid_session_queue_destroy(struct hid_session*session){
	if(!session||__atomic_exchange_n(&session->destroy_queued,true,
	   __ATOMIC_ACQ_REL))return;
	INIT_WORK(&session->destroy_work,hid_session_destroy_work);
	if(!queue_work(hid_destroy_wq?hid_destroy_wq:system_wq,
	   &session->destroy_work))log_error("cannot queue HID session destruction");
}

static void hid_session_destroy(struct hid_session*session){
	if(!session||__atomic_exchange_n(&session->destroying,true,
	   __ATOMIC_ACQ_REL))return;
	(void)cancel_work_sync(&session->destroy_work);
	hid_session_destroy_body(session);
}

static void hid_session_destroy_work(work_struct*work){
	struct hid_session*session=container_of_work(work,struct hid_session,
		destroy_work);
	if(__atomic_exchange_n(&session->destroying,true,__ATOMIC_ACQ_REL))return;
	hid_session_destroy_body(session);
}

static void hid_session_destroy_body(struct hid_session*session){
	struct hid_ipcbus_object*object=session->object;
	struct hid_session**link;
	spinlock_lock(&object->lock);
	__atomic_store_n(&session->stopping,true,__ATOMIC_RELEASE);
	for(link=&object->sessions;*link&&*link!=session;link=&(*link)->next);
	if(*link)*link=session->next;
	spinlock_unlock(&object->lock);
	ipcbus_kwatch_cancel(session->watch);session->watch=NULL;
	(void)cancel_work_sync(&session->wake_work);
	for(unsigned i=0;i<HID_EVENT_CAPACITY;i++){
		hid_packet_put(session->queue[i]);
		session->queue[i]=NULL;
	}
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->write);session->write=NULL;
	ipcbus_kmethod_destroy(session->set_report);session->set_report=NULL;
	ipcbus_kmethod_destroy(session->get_report);session->get_report=NULL;
	ipcbus_kproperty_destroy(session->capabilities);session->capabilities=NULL;
	ipcbus_kproperty_destroy(session->state);session->state=NULL;
	ipcbus_kproperty_destroy(session->owner_bus_prop);
	session->owner_bus_prop=NULL;
	ipcbus_kchannel_destroy(session->events);session->events=NULL;
	hid_object_put(object);
	free(session);
}

static void hid_session_gone(uint64_t bus,void*priv){
	struct hid_session*session=priv;
	struct hid_ipcbus_object*object=session->object;
	(void)bus;
	spinlock_lock(&object->lock);
	__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
	spinlock_unlock(&object->lock);
	hid_session_queue_destroy(session);
}

static void hid_session_wake_work(work_struct*work){
	struct hid_session*session=container_of_work(work,struct hid_session,
		wake_work);
	struct hid_ipcbus_object*object=session->object;
	for(;;){
		hid_device*hid;
		hid_report_packet*packet;
		uint64_t sequence;
		uint64_t generation;
		unsigned report_id;
		ipcbus_kchannel*events;
		bool send=false;
		spinlock_lock(&object->lock);
		if(kiosk_guard_input_check(false)){
			__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
			session->head=session->tail=0;
			session->wake_pending=false;
			spinlock_unlock(&object->lock);
			break;
		}
		hid=object->hid;
		if(session->closed||session->stopping||!hid||
		   session->tail==session->head){
			session->wake_pending=false;
			spinlock_unlock(&object->lock);
			break;
		}
		packet=session->queue[session->tail];
		session->queue[session->tail]=NULL;
		session->tail=(session->tail+1U)%HID_EVENT_CAPACITY;
		sequence=++session->sequence;
		generation=session->generation;
		events=session->events;
		spinlock_lock(&session->in_flight_lock);
		session->in_flight++;
		spinlock_unlock(&session->in_flight_lock);
		report_id=hid->numbered[HID_INPUT_REPORT]&&packet->length?
			packet->data[0]:0;
		spinlock_unlock(&object->lock);
		ipcbus_writer w;
		const void*data;
		size_t length;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,sequence);
		ipcbus_write_key(&w,"monotonic_ns");
		ipcbus_write_int(&w,timer_read_milliseconds()*UINT64_C(1000000));
		ipcbus_write_key(&w,"report_id");ipcbus_write_int(&w,report_id);
		ipcbus_write_key(&w,"data");
		ipcbus_write_blob(&w,packet->data,packet->length);
		ipcbus_write_map_end(&w);
		if(!ipcbus_writer_finish(&w,&data,&length)){
			if(generation==__atomic_load_n(&session->generation,
				__ATOMIC_ACQUIRE)&&
				!__atomic_load_n(&session->closed,__ATOMIC_ACQUIRE)&&
				!__atomic_load_n(&session->stopping,__ATOMIC_ACQUIRE)&&
				!kiosk_guard_input_check(false)&&events)send=true;
			if(send)(void)ipcbus_kchannel_send(events,data,length);
		}
		ipcbus_writer_fini(&w);
		hid_packet_put(packet);
		spinlock_lock(&session->in_flight_lock);
		if(session->in_flight&&!--session->in_flight)
			wait_queue_wake_all(&session->in_flight_wait);
		spinlock_unlock(&session->in_flight_lock);
	}
}

static int hid_session_methods_create(struct hid_session*session){
	int r;
	if((r=ipcbus_kmethod_create_mode(session->path,"GetReport",0,0600,
	   hid_session_get_report_call,session,&session->get_report)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"SetReport",0,0600,
	   hid_session_set_report_call,session,&session->set_report)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Write",0,0600,
	   hid_session_write_call,session,&session->write)))return r;
	return ipcbus_kmethod_create_mode(session->path,"Close",0,0600,
		hid_session_close_call,session,&session->close);
}

static int hid_session_create(struct hid_ipcbus_object*object,
	ipcbus_kcall*call){
	struct hid_session*session=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t instance,bus=ipcbus_kcall_bus(call);
	int r;
	if(!(session=zalloc(sizeof(*session))))return -ENOMEM;
	INIT_WORK(&session->wake_work,hid_session_wake_work);
	spinlock_init(&session->in_flight_lock);
	session->in_flight_wait=wait_queue_initiator("hid-session-in-flight");
	session->owner_bus=bus;
	session->object=object;
	hid_object_get(object);
	do{
		instance=__atomic_add_fetch(&next_session,1,__ATOMIC_ACQ_REL);
	}while(!instance);
	session->instance=instance;
	if(snprintf(session->path,sizeof(session->path),"%s/"HID_SESSION_NAME
	   "/%llx",object->path,(unsigned long long)instance)>=
	   (int)sizeof(session->path)){
		r=ENAMETOOLONG;
		goto fail;
	}
	if((r=ipcbus_kchannel_create_mode(session->path,"Events",0400,
	   &session->events)))goto fail;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,bus);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"OwnerBus",
		IPCBUS_PROP_READONLY,0400,data,length,NULL,NULL,
		&session->owner_bus_prop);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"State",
	   IPCBUS_PROP_READONLY,0400,NULL,hid_session_state_read,session,
	   &session->state)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0400,NULL,hid_session_capabilities_read,session,
	   &session->capabilities)))goto fail;
	if((r=hid_session_methods_create(session)))goto fail;
	ipcbus_kproperty_set_owner_bus(session->owner_bus_prop,bus);
	ipcbus_kproperty_set_owner_bus(session->state,bus);
	ipcbus_kproperty_set_owner_bus(session->capabilities,bus);
	ipcbus_kchannel_set_owner_bus(session->events,bus);
	ipcbus_kmethod_set_owner_bus(session->get_report,bus);
	ipcbus_kmethod_set_owner_bus(session->set_report,bus);
	ipcbus_kmethod_set_owner_bus(session->write,bus);
	ipcbus_kmethod_set_owner_bus(session->close,bus);
	spinlock_lock(&object->lock);
	if(object->removed){
		spinlock_unlock(&object->lock);
		r=ENODEV;
		goto fail;
	}
	session->generation=1;
	session->next=object->sessions;
	object->sessions=session;
	spinlock_unlock(&object->lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,session->instance);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	if(!r)r=ipcbus_kcall_watch_bus(call,hid_session_gone,session,
		&session->watch);
	ipcbus_writer_fini(&w);
	if(r==EINVAL)r=0;
	if(r){
		spinlock_lock(&object->lock);
		__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
		spinlock_unlock(&object->lock);
		hid_session_queue_destroy(session);
	}
	return -r;
fail:
	hid_session_destroy(session);
	return -r;
}

static int hid_object_open_call(ipcbus_kcall*call,void*priv){
	if(kiosk_guard_input_check(false))return -EPERM;
	return hid_session_create(priv,call);
}

static int hid_object_snapshot_call(ipcbus_kcall*call,void*priv){
	struct hid_ipcbus_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if((r=kiosk_guard_input_check(false))!=0)return -r;
	if(!name||!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)
		return -EINVAL;
	if(!strcmp(name,"ReportDescriptor")){
		ipcbus_writer_init(&w,NULL,0);
		r=ipcbus_write_blob(&w,object->hid->report_descriptor,
			object->hid->report_descriptor_length);
	}else if(!strcmp(name,"ReportInfo")){
		ipcbus_writer_init(&w,NULL,0);
		r=hid_write_report_info(&w,object->hid,true);
	}else return -ENOENT;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static void hid_object_changed_work(work_struct*work){
	struct hid_ipcbus_object*object=container_of_work(work,
		struct hid_ipcbus_object,changed_work);
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!object->changed)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,__atomic_load_n(&object->generation,
		__ATOMIC_ACQUIRE));
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
}

void hid_ipcbus_report(hid_device*hid,const uint8_t*data,size_t length){
	struct hid_ipcbus_object*object;
	hid_report_packet*packet;
	uint64_t generation;
	if(!hid||!data||!length)return;
	if(kiosk_guard_input_check(false))return;
	spinlock_lock(&hid_pointer_lock);
	object=hid->ipcbus;
	if(object)hid_object_get(object);
	spinlock_unlock(&hid_pointer_lock);
	if(!object)return;
	packet=hid_packet_create(data,length);
	spinlock_lock(&object->lock);
	if(kiosk_guard_input_check(false)){
		spinlock_unlock(&object->lock);
		if(packet)hid_packet_put(packet);
		hid_object_put(object);
		return;
	}
	for(struct hid_session*session=object->sessions;session;
	    session=session->next){
		unsigned next;
		if(session->closed||session->stopping)continue;
		if(!packet){session->dropped++;continue;}
		next=(session->head+1U)%HID_EVENT_CAPACITY;
		if(next==session->tail){session->dropped++;continue;}
		__atomic_add_fetch(&packet->refs,1,__ATOMIC_RELAXED);
		session->queue[session->head]=packet;
		session->head=next;
		if(!session->wake_pending){
			session->wake_pending=true;
			if(!queue_work(hid_event_wq?hid_event_wq:system_wq,
			   &session->wake_work)){
				session->wake_pending=false;
				session->head=(session->head+HID_EVENT_CAPACITY-1U)%
					HID_EVENT_CAPACITY;
				session->queue[session->head]=NULL;
				hid_packet_put(packet);
			}
		}
	}
	generation=__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	if(generation>INT64_MAX)
		__atomic_store_n(&object->generation,1,__ATOMIC_RELEASE);
	spinlock_unlock(&object->lock);
	if(packet)hid_packet_put(packet);
	(void)queue_work(hid_event_wq?hid_event_wq:system_wq,
		&object->changed_work);
	hid_object_put(object);
}

int hid_ipcbus_guard_transition(void){
	struct hid_ipcbus_object*object;
	int result=0;
	spinlock_lock(&hid_pointer_lock);
	for(object=hid_objects;object;object=object->global_next){
		uint64_t deadline=timer_read_milliseconds()+HID_TRANSITION_TIMEOUT_MS;
		spinlock_lock(&object->lock);
		for(struct hid_session*session=object->sessions;session;
			session=session->next){
			uint64_t generation=__atomic_add_fetch(&session->generation,1,
				__ATOMIC_ACQ_REL);
			if(!generation)__atomic_store_n(&session->generation,1,
				__ATOMIC_RELEASE);
			__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
			for(unsigned i=0;i<HID_EVENT_CAPACITY;i++){
				hid_packet_put(session->queue[i]);
				session->queue[i]=NULL;
			}
			session->head=session->tail=0;
			session->wake_pending=false;
			spinlock_lock(&session->in_flight_lock);
			while(session->in_flight){
				uint64_t now=timer_read_milliseconds();
				if(now>=deadline){
					log_error("HID guard transition timed out waiting for session %llu",
						(unsigned long long)session->instance);
					result=ETIMEDOUT;
					break;
				}
				if(wait_queue_wait_guarded_uninterruptible_timeout(
					&session->in_flight_wait,&session->in_flight_lock,
					deadline-now)){
					log_error("HID guard transition wait failed for session %llu",
						(unsigned long long)session->instance);
					result=ETIMEDOUT;
					break;
				}
			}
			spinlock_unlock(&session->in_flight_lock);
			/* Revoke drains named, prefix, and monitor queues. */
			ipcbus_kchannel_revoke(session->events);
		}
		spinlock_unlock(&object->lock);
	}
	spinlock_unlock(&hid_pointer_lock);
	return result;
}

static void hid_object_members_destroy(struct hid_ipcbus_object*object){
	(void)cancel_work_sync(&object->changed_work);
	ipcbus_kmethod_destroy(object->open);object->open=NULL;
	ipcbus_kmethod_destroy(object->snapshot);object->snapshot=NULL;
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->generation_prop);
	object->generation_prop=NULL;
	ipcbus_kproperty_destroy(object->report_info);object->report_info=NULL;
	ipcbus_kproperty_destroy(object->descriptor_info);
	object->descriptor_info=NULL;
	ipcbus_kproperty_destroy(object->descriptor);object->descriptor=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->device);object->device=NULL;
}

static int hid_object_create(hid_device*hid){
	struct hid_ipcbus_object*object;
	uint64_t id,instance;
	int r=0;
	if(!(object=zalloc(sizeof(*object))))return ENOMEM;
	spinlock_init(&object->lock);
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("hid-ipcbus-refs");
	object->refs=1;
	object->hid=hid;
	object->generation=1;
	object->instance=instance=__atomic_add_fetch(&next_instance,1,
		__ATOMIC_ACQ_REL);
	object->id=id=__atomic_add_fetch(&next_object,1,__ATOMIC_ACQ_REL);
	if(snprintf(object->path,sizeof(object->path),HID_BUS_PATH"/%llu",
	   (unsigned long long)id)>=(int)sizeof(object->path)){
		free(object);
		return ENAMETOOLONG;
	}
	INIT_WORK(&object->changed_work,hid_object_changed_work);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0444,NULL,hid_property_string_read,
		object->path,&object->device);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Instance",
		IPCBUS_PROP_READONLY,0444,NULL,hid_object_instance_read,object,
		&object->instance_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,hid_object_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"ReportDescriptor",
		IPCBUS_PROP_READONLY,0400,NULL,hid_object_descriptor_read,object,
		&object->descriptor);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,
		"ReportDescriptorInfo",IPCBUS_PROP_READONLY,0444,NULL,
		hid_object_descriptor_info_read,object,&object->descriptor_info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"ReportInfo",
		IPCBUS_PROP_READONLY,0444,NULL,hid_object_report_info_read,object,
		&object->report_info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Generation",
		IPCBUS_PROP_READONLY,0444,NULL,hid_object_generation_read,object,
		&object->generation_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,hid_object_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0400,
		&object->changed);
	if(!r)r=ipcbus_kmethod_create_mode(object->path,"Snapshot",0,0400,
		hid_object_snapshot_call,object,&object->snapshot);
	if(!r)r=ipcbus_kmethod_create_mode(object->path,"Open",0,0600,
		hid_object_open_call,object,&object->open);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&hid_root,object->path,
	   (uint32_t)instance)))goto fail;
	spinlock_lock(&hid_pointer_lock);
	if(hid->ipcbus)r=EEXIST;
	else{
		hid->ipcbus=object;
		object->global_next=hid_objects;
		hid_objects=object;
	}
	spinlock_unlock(&hid_pointer_lock);
	if(r){
		ipcbus_collection_remove(&hid_root,object->path);
		goto fail;
	}
	return 0;
fail:
	hid_object_members_destroy(object);
	free(object);
	return r;
}

int hid_ipcbus_connect(hid_device*hid){
	int r;
	if(!hid)return EINVAL;
	if((r=hid_root_prepare()))return r;
	return hid_object_create(hid);
}

int hid_ipcbus_path(hid_device*hid,char*buffer,size_t size){
	struct hid_ipcbus_object*object;
	int r=0;
	if(!hid||!buffer||!size)return EINVAL;
	spinlock_lock(&hid_pointer_lock);
	object=hid->ipcbus;
	if(!object)r=ENOENT;
	else if(strlen(object->path)>=size)r=ENAMETOOLONG;
	else strcpy(buffer,object->path);
	spinlock_unlock(&hid_pointer_lock);
	return r;
}

void hid_ipcbus_disconnect(hid_device*hid){
	struct hid_ipcbus_object*object;
	struct hid_ipcbus_object**link;
	if(!hid)return;
	spinlock_lock(&hid_pointer_lock);
	object=hid->ipcbus;
	hid->ipcbus=NULL;
	for(link=&hid_objects;*link&&*link!=object;link=&(*link)->global_next);
	if(*link)*link=object->global_next;
	spinlock_unlock(&hid_pointer_lock);
	if(!object)return;
	spinlock_lock(&object->lock);
	object->removed=true;
	for(struct hid_session*session=object->sessions;session;
	    session=session->next){
	__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
		hid_session_queue_destroy(session);
	}
	spinlock_unlock(&object->lock);
	ipcbus_collection_remove(&hid_root,object->path);
	hid_object_members_destroy(object);
	hid_object_wait_sessions(object);
	spinlock_lock(&object->lock);
	object->hid=NULL;
	spinlock_unlock(&object->lock);
	hid_object_put(object);
}

static void hid_ipcbus_init(void){
	hid_event_wq=alloc_ordered_workqueue("hid-ipcbus-events",0);
	hid_destroy_wq=alloc_ordered_workqueue("hid-ipcbus-destroy",0);
	if(!hid_event_wq||!hid_destroy_wq)
		log_error("HID ipcbus work queues unavailable");
}

REGISTER_IPCBUS_NAMESPACE(hid,HID_BUS_PATH,hid_root_prepare);
REGISTER_TASK_INIT(hid_ipcbus_init);
