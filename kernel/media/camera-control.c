/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"camera-internal.h"

#define CAMERA_ROOT "/kernel/camera"
#define CAMERA_TEST_SERVICE "camera-test"

static mutex devices_lock=mutex_initiator("camera-devices");
static mutex namespace_lock=mutex_initiator("camera-namespace");
static bool namespace_ready;
static uint64_t next_session;

void camera_int(ipcbus_writer*w,const char*key,int64_t val){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,val);
}

void camera_string(ipcbus_writer*w,const char*key,const char*val){
	ipcbus_write_key(w,key);
	ipcbus_write_string(w,val);
}

int camera_get_int(ipcbus_view map,const char*key,int64_t*value){
	return ipcbus_view_int(ipcbus_view_get(map,key),value)?0:EINVAL;
}

static int limit_value(ipcbus_view v){
	size_t len;
	if(ipcbus_view_string(v,&len)&&len>128)return E2BIG;
	for(size_t i=0;i<ipcbus_view_count(v);i++){
		if(ipcbus_view_key_at(v,i,&len)&&len>128)return E2BIG;
		int error=limit_value(ipcbus_view_at(v,i));
		if(error)return error;
	}
	return 0;
}

int camera_read_request(ipcbus_kcall*call,uint64_t gen,ipcbus_view*body){
	ipcbus_view root=ipcbus_kcall_request(call);
	int64_t abi,len,generation;
	if(ipcbus_view_type(root)!=IPCBUS_TYPE_MAP||
	   ipcbus_view_count(root)!=4||camera_get_int(root,"abi",&abi))
		return EINVAL;
	if(abi!=CAMERA_ABI)return EPROTO;
	if(camera_get_int(root,"len",&len)||camera_get_int(root,"gen",&generation))
		return EINVAL;
	*body=ipcbus_view_get(root,"body");
	if(ipcbus_view_type(*body)!=IPCBUS_TYPE_MAP)return EINVAL;
	if(len>CAMERA_BODY_LIMIT||ipcbus_view_size(*body)>CAMERA_BODY_LIMIT||
	   ipcbus_view_depth(*body)>8)return E2BIG;
	if(len<0||(size_t)len!=ipcbus_view_size(*body)||generation<0)return EINVAL;
	int error=limit_value(*body);
	if(error)return error;
	return (uint64_t)generation==gen?0:ESTALE;
}

int camera_envelope(ipcbus_writer*out,uint64_t gen,ipcbus_writer*body){
	const void*data;
	size_t len;
	int error=ipcbus_writer_finish(body,&data,&len);
	if(error)return error;
	if(len>CAMERA_BODY_LIMIT)return E2BIG;
	ipcbus_write_map_begin(out);
	camera_int(out,"abi",CAMERA_ABI);
	camera_int(out,"len",len);
	camera_int(out,"gen",gen);
	ipcbus_write_key(out,"body");
	ipcbus_fdset fds={.fds=body->fds,.count=body->nfds};
	ipcbus_write_view(out,ipcbus_view_root(data,len,&fds));
	ipcbus_write_map_end(out);
	return out->error;
}

int camera_reply(ipcbus_kcall*call,uint64_t gen,ipcbus_writer*body,file*fd){
	ipcbus_writer envelope;
	const void*data;
	size_t len;
	ipcbus_writer_init(&envelope,NULL,0);
	int error=camera_envelope(&envelope,gen,body);
	if(!error)error=ipcbus_writer_finish(&envelope,&data,&len);
	if(!error)error=ipcbus_kcall_reply_stage(call,data,len,fd?&fd:NULL,fd?1:0);
	ipcbus_writer_fini(&envelope);
	return error;
}

static void limits(ipcbus_writer*w){
	ipcbus_write_key(w,"limits");
	ipcbus_write_map_begin(w);
	camera_int(w,"sq_entries",CAMERA_SQ_ENTRIES);
	camera_int(w,"cq_entries",CAMERA_CQ_ENTRIES);
	camera_int(w,"max_inflight",CAMERA_INFLIGHT);
	camera_int(w,"max_param_bytes",CAMERA_MAX_PARAM);
	camera_int(w,"max_request_ns",CAMERA_MAX_NS);
	camera_int(w,"max_queue_frames",CAMERA_MAX_QUEUE);
	ipcbus_write_map_end(w);
}

static void layout(ipcbus_writer*w,const camera_stream*stream){
	uint32_t size=stream->width*stream->height;
	uint64_t modifier=0;
	ipcbus_write_map_begin(w);
	camera_int(w,"fourcc",CAMERA_FOURCC);
	ipcbus_write_key(w,"modifier");ipcbus_write_blob(w,&modifier,sizeof(modifier));
	camera_int(w,"width",stream->width);
	camera_int(w,"height",stream->height);
	camera_int(w,"size",size);
	ipcbus_write_key(w,"planes");ipcbus_write_array_begin(w);
	ipcbus_write_map_begin(w);
	camera_int(w,"offset",0);
	camera_int(w,"pitch",stream->width);
	camera_int(w,"length",size);
	ipcbus_write_map_end(w);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static void format(camera_session*s,ipcbus_writer*w){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"route");ipcbus_write_array_begin(w);
	ipcbus_write_int(w,1);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"streams");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<s->nstreams;i++){
		camera_stream*stream=&s->streams[i];
		ipcbus_write_map_begin(w);
		camera_int(w,"id",stream->id);
		camera_string(w,"source",stream->source);
		ipcbus_write_key(w,"layout");layout(w,stream);
		camera_int(w,"min_slots",1);
		camera_int(w,"max_slots",CAMERA_SLOTS);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	limits(w);
	ipcbus_write_map_end(w);
}

static void state(camera_session*s,ipcbus_writer*w){
	static const char*const phases[]={"CREATED","CONFIGURED","RUNNING","FLUSHING","SUSPENDED","CLOSED"};
	ipcbus_write_map_begin(w);
	camera_string(w,"phase",phases[s->phase]);
	camera_int(w,"gen",s->gen);
	camera_int(w,"state_seq",s->state_seq);
	camera_int(w,"event_seq",s->event_seq);
	camera_int(w,"last_errno",s->error);
	camera_int(w,"reason",s->reason);
	camera_int(w,"seq",s->sequence);
	camera_int(w,"dropped_total",s->dropped_total);
	ipcbus_write_key(w,"dropped_by_reason");ipcbus_write_map_begin(w);
	camera_int(w,"NO_REQUEST",s->dropped[0]);
	camera_int(w,"BLOCKED",s->dropped[1]);
	camera_int(w,"CONTROL_LATE",s->dropped[2]);
	ipcbus_write_map_end(w);
	camera_int(w,"inflight",s->njobs);
	ipcbus_write_key(w,"bindings");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<CAMERA_SLOTS;i++)if(s->slots[i].buffer){
		ipcbus_write_map_begin(w);
		camera_int(w,"index",i);
		camera_int(w,"cookie",s->slots[i].cookie);
		camera_string(w,"state",s->slots[i].retiring?"retiring":s->slots[i].busy?"busy":"available");
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static int session_read(ipcbus_writer*w,const ipcbus_kread*read,camera_session*s,bool read_format){
	if(read&&!read->kernel&&read->bus!=s->owner_bus)return EACCES;
	ipcbus_writer body;
	ipcbus_writer_init(&body,NULL,0);
	mutex_lock_uninterruptible(&s->lock);
	if(read_format)format(s,&body);
	else state(s,&body);
	mutex_unlock(&s->lock);
	int error=camera_envelope(w,s->gen,&body);
	ipcbus_writer_fini(&body);
	return error;
}

static int format_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	return session_read(w,read,priv,true);
}

static int state_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	return session_read(w,read,priv,false);
}

void camera_notify(camera_session*s,unsigned event,unsigned error,unsigned reason){
	/* State is advanced under the same lock before notifying readers. */
	s->state_seq++;
	if(event)s->event_seq++;
	camera_ring_event(s,event,error,reason);
	if(!event)return;
	if(!s->committed||!ipcbus_kchannel_listening(s->events))return;
	ipcbus_writer body,event_value;
	const void*data;
	size_t len;
	ipcbus_writer_init(&body,NULL,0);
	ipcbus_writer_init(&event_value,NULL,0);
	ipcbus_write_map_begin(&body);
	camera_int(&body,"state_seq",s->state_seq);
	camera_int(&body,"event_seq",s->event_seq);
	camera_int(&body,"type",event);
	camera_int(&body,"errno",error);
	camera_int(&body,"reason",reason);
	ipcbus_write_map_end(&body);
	if(!camera_envelope(&event_value,s->gen,&body)&&!ipcbus_writer_finish(&event_value,&data,&len))
		ipcbus_kchannel_send_to(s->events,s->owner_bus,data,len);
	ipcbus_writer_fini(&event_value);
	ipcbus_writer_fini(&body);
}

void camera_session_stop(camera_session*s,unsigned error,unsigned reason){
	if(s->phase==CAMERA_CLOSED)return;
	s->phase=CAMERA_CLOSED;
	s->error=error;
	s->reason=reason;
	s->exit=true;
	camera_ring_cancel(s,-(int)error);
	camera_drop_bindings(s);
	camera_notify(s,reason==CAMERA_GRANT_REVOKED?CAMERA_REVOKED:
		reason==CAMERA_FAULT?CAMERA_ERROR:CAMERA_CLOSED_EVENT,error,reason);
	mutex_lock_uninterruptible(&devices_lock);
	if(s->device->active==s)s->device->active=NULL;
	mutex_unlock(&devices_lock);
}

static void bus_gone(uint64_t bus,void*priv){
	(void)bus;
	camera_session*s=priv;
	mutex_lock_uninterruptible(&s->lock);
	camera_session_stop(s,ECANCELED,CAMERA_BUS_GONE);
	mutex_unlock(&s->lock);
}

void camera_session_get(camera_session*s){
	__atomic_add_fetch(&s->refs,1,__ATOMIC_RELAXED);
}

void camera_session_put(camera_session*s){
	if(__atomic_sub_fetch(&s->refs,1,__ATOMIC_ACQ_REL))return;
	for(unsigned i=0;i<ARRAY_SIZE(s->methods);i++)
		ipcbus_kmethod_destroy(s->methods[i]);
	if(s->events)ipcbus_kchannel_destroy(s->events);
	if(s->state)ipcbus_kproperty_destroy(s->state);
	if(s->format)ipcbus_kproperty_destroy(s->format);
	ipcbus_kpublication_put(s->publication);
	if(s->owner_mm)mm_unref(s->owner_mm);
	if(s->map)shmem_kunmap(s->map);
	if(s->backing)file_unref(s->backing);
	free(s->param_copy);
	free(s);
}

enum camera_method{
	CAM_CONFIGURE,CAM_START,CAM_FLUSH,CAM_SUSPEND,CAM_RESUME,CAM_CLOSE,
	CAM_REGISTER,CAM_UNREGISTER,CAM_BIND,CAM_UNBIND,CAM_EXPORT,
};

static int session_call(ipcbus_kcall*call,camera_session*s,enum camera_method method){
	ipcbus_view body;
	if(ipcbus_kcall_bus(call)!=s->owner_bus||ipcbus_kcall_mm(call)!=s->owner_mm)return -EACCES;
	int error=camera_read_request(call,s->gen,&body);
	if(error)return -error;
	if(method!=CAM_REGISTER&&method!=CAM_BIND&&ipcbus_kcall_nfiles(call))return -EINVAL;
	ipcbus_writer answer;
	ipcbus_writer_init(&answer,NULL,0);
	mutex_lock_uninterruptible(&s->lock);
	if(s->phase==CAMERA_CLOSED&&method!=CAM_CLOSE){error=EPIPE;goto out;}
	switch(method){
	case CAM_REGISTER:error=camera_register_buffers(s,call,body);goto out;
	case CAM_UNREGISTER:error=camera_unregister_buffers(s,call,body);goto out;
	case CAM_BIND:error=camera_bind_acquire(s,call,body);goto out;
	case CAM_UNBIND:error=camera_unbind_acquire(s,call,body);goto out;
	case CAM_EXPORT:error=camera_export_fence(s,call,body);goto out;
	default:break;
	}
	int64_t value=0;
	if(method==CAM_CONFIGURE){
		if(ipcbus_view_count(body)!=1||camera_get_int(body,"graph_gen",&value)){error=EINVAL;goto out;}
		if((uint64_t)value!=s->device->graph_gen){error=ESTALE;goto out;}
		if(s->phase!=CAMERA_CREATED){error=EINVAL;goto out;}
		format(s,&answer);
	}else{
		if(method==CAM_CLOSE&&ipcbus_view_count(body)==1){
			if(camera_get_int(body,"reason",&value)||
			   (value!=CAMERA_CLIENT_CLOSE&&value!=CAMERA_GRANT_REVOKED)){error=EINVAL;goto out;}
		}else if(ipcbus_view_count(body)){error=EINVAL;goto out;}
		ipcbus_write_map_begin(&answer);ipcbus_write_map_end(&answer);
	}
	/* Closing must take effect even if the caller cannot receive a reply. */
	if(method==CAM_CLOSE){
		bool revoked=value==CAMERA_GRANT_REVOKED;
		camera_session_stop(s,revoked?EACCES:ECANCELED,revoked?CAMERA_GRANT_REVOKED:CAMERA_CLIENT_CLOSE);
	}
	error=camera_reply(call,s->gen,&answer,NULL);
	if(error)goto out;
	switch(method){
	case CAM_CONFIGURE:s->phase=CAMERA_CONFIGURED;camera_notify(s,0,0,0);break;
	case CAM_START:error=camera_ring_run(s);break;
	case CAM_FLUSH:case CAM_SUSPEND:error=camera_ring_flush(s,method==CAM_SUSPEND);break;
	case CAM_RESUME:
		if(s->phase!=CAMERA_SUSPENDED)error=EINVAL;
		else{s->phase=CAMERA_CONFIGURED;camera_notify(s,CAMERA_RESUME_EVENT,0,0);}
		break;
	default:break;
	}
	if(!error)ipcbus_kcall_reply_commit(call);
out:
	mutex_unlock(&s->lock);
	ipcbus_writer_fini(&answer);
	return -error;
}

#define SESSION_METHOD(fn,op) \
	static int fn(ipcbus_kcall*call,void*priv){return session_call(call,priv,op);}
SESSION_METHOD(configure,CAM_CONFIGURE)
SESSION_METHOD(start,CAM_START)
SESSION_METHOD(flush,CAM_FLUSH)
SESSION_METHOD(suspend,CAM_SUSPEND)
SESSION_METHOD(resume,CAM_RESUME)
SESSION_METHOD(close_session,CAM_CLOSE)
SESSION_METHOD(register_buffers,CAM_REGISTER)
SESSION_METHOD(unregister_buffers,CAM_UNREGISTER)
SESSION_METHOD(bind_acquire,CAM_BIND)
SESSION_METHOD(unbind_acquire,CAM_UNBIND)
SESSION_METHOD(export_fence,CAM_EXPORT)

static int session_names(camera_session*s){
	static const struct{
		const char*name;
		ipcbus_kmethod_fn fn;
	}methods[]={
		{"Configure",configure},{"Start",start},{"Flush",flush},{"Suspend",suspend},
		{"Resume",resume},{"Close",close_session},{"RegisterBuffers",register_buffers},
		{"UnregisterBuffers",unregister_buffers},{"BindAcquire",bind_acquire},
		{"UnbindAcquire",unbind_acquire},{"ExportFence",export_fence},
	};
	int error=ipcbus_kpublication_channel(s->publication,s->path,"Events",s->owner_bus,&s->events);
	if(!error)error=ipcbus_kpublication_property(s->publication,s->path,"Format",s->owner_bus,format_read,s,&s->format);
	if(!error)error=ipcbus_kpublication_property(s->publication,s->path,"State",s->owner_bus,state_read,s,&s->state);
	for(unsigned i=0;!error&&i<ARRAY_SIZE(methods);i++)
		error=ipcbus_kpublication_method(s->publication,s->path,methods[i].name,s->owner_bus,methods[i].fn,s,&s->methods[i]);
	return error;
}

static int parse_config(camera_device*device,ipcbus_view body,camera_stream*streams,unsigned*count){
	int64_t graph_gen,sensor,mode;
	ipcbus_view route=ipcbus_view_get(body,"route"),mode_value=ipcbus_view_get(body,"mode");
	if(ipcbus_view_count(body)!=3+!!route.at+!!mode_value.at||
	   camera_get_int(body,"graph_gen",&graph_gen)||camera_get_int(body,"sensor",&sensor))
		return EINVAL;
	if((uint64_t)graph_gen!=device->graph_gen)return ESTALE;
	if(!device->sensor||sensor!=1)return ENODEV;
	if(mode_value.at){
		if(!ipcbus_view_int(mode_value,&mode))return EINVAL;
		if(mode!=1)return ENOTSUP;
	}
	if(route.at){
		int64_t link;
		if(ipcbus_view_type(route)!=IPCBUS_TYPE_ARRAY)return EINVAL;
		if(ipcbus_view_count(route)!=1||!ipcbus_view_int(ipcbus_view_at(route,0),&link)||link!=1)
			return ENOTSUP;
	}
	ipcbus_view array=ipcbus_view_get(body,"streams");
	if(ipcbus_view_type(array)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	*count=ipcbus_view_count(array);
	if(!*count)return EINVAL;
	if(*count>CAMERA_MAX_STREAMS)return E2BIG;
	for(unsigned i=0;i<*count;i++){
		ipcbus_view stream=ipcbus_view_at(array,i),crop=ipcbus_view_get(stream,"crop");
		int64_t id,format_id,width,height,x,y,w,h;
		const char*source=ipcbus_view_string(ipcbus_view_get(stream,"source"),NULL);
		const char*usage=ipcbus_view_string(ipcbus_view_get(stream,"usage"),NULL);
		if(ipcbus_view_type(stream)!=IPCBUS_TYPE_MAP||ipcbus_view_count(stream)!=7||
		   !source||!usage||camera_get_int(stream,"id",&id)||camera_get_int(stream,"format_id",&format_id)||
		   camera_get_int(stream,"width",&width)||camera_get_int(stream,"height",&height)||
		   ipcbus_view_type(crop)!=IPCBUS_TYPE_MAP||ipcbus_view_count(crop)!=4||
		   camera_get_int(crop,"x",&x)||camera_get_int(crop,"y",&y)||
		   camera_get_int(crop,"w",&w)||camera_get_int(crop,"h",&h))return EINVAL;
		if(strcmp(source,"pix")||format_id!=1)return ENOTSUP;
		if(id<0||id>=CAMERA_NO_SLOT||width!=64||height!=64||x||y||w!=width||h!=height)return ERANGE;
		const char*role=!strcmp(usage,"preview")?"preview":!strcmp(usage,"record")?"record":
			!strcmp(usage,"analysis")?"analysis":!strcmp(usage,"internal")?"internal":NULL;
		if(!role)return EINVAL;
		for(unsigned j=0;j<i;j++)if(id==streams[j].id)return EINVAL;
		streams[i]=(camera_stream){.id=id,.width=width,.height=height,.source="pix",.usage=role};
	}
	return 0;
}

static void create_reply(camera_session*s,ipcbus_writer*w){
	ipcbus_write_map_begin(w);
	camera_int(w,"sid",s->gen);
	camera_string(w,"path",s->path);
	camera_int(w,"gen",s->gen);
	ipcbus_write_key(w,"ring");ipcbus_write_fd(w,0);
	ipcbus_write_key(w,"regions");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<CAMERA_REGION_COUNT;i++){
		camera_region*r=&s->regions[i];
		ipcbus_write_map_begin(w);
		camera_int(w,"kind",i);
		camera_int(w,"fd_index",0);
		camera_int(w,"offset",r->offset);
		camera_int(w,"length",r->length);
		camera_int(w,"prot",VM_READ|(r->writable?VM_WRITE:0));
		camera_int(w,"stride",r->stride);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	limits(w);
	ipcbus_write_map_end(w);
}

static int create_session(ipcbus_kcall*call,void*priv){
	camera_device*device=priv;
	uint64_t bus=ipcbus_kcall_bus(call);
	mm_struct*mm=ipcbus_kcall_mm(call);
	const char*unit=ipcbus_kcall_role_unit(call);
	if(!bus||(mm&&(!unit||strcmp(unit,CAMERA_TEST_SERVICE))))return -EACCES;
	ipcbus_view body;
	int error=camera_read_request(call,device->graph_gen,&body);
	if(error)return -error;
	if(ipcbus_kcall_nfiles(call))return -EINVAL;
	camera_stream streams[CAMERA_MAX_STREAMS];
	unsigned count;
	error=parse_config(device,body,streams,&count);
	if(error)return -error;
	camera_session*s=zalloc(sizeof(*s));
	if(!s)return -ENOMEM;
	s->refs=1;
	s->device=device;
	s->owner_bus=bus;
	if(mm)s->owner_mm=mm_ref(mm);
	s->nstreams=count;
	s->state_seq=1;
	memcpy(s->streams,streams,count*sizeof(*streams));
	mutex_init(&s->lock,"camera-session");
	s->poll_wait=(wait_queue)wait_queue_initiator("camera-ring");
	mutex_lock_uninterruptible(&devices_lock);
	if(device->active)error=EBUSY;
	else if(next_session==INT64_MAX)error=EOVERFLOW;
	else{
		s->gen=++next_session;
		device->active=s;
	}
	mutex_unlock(&devices_lock);
	if(error){
		camera_session_put(s);
		if(device->test_after_create)device->test_after_create(device->test_data);
		return -error;
	}
	snprintf(s->path,sizeof(s->path),"%s/sessions/%llu",device->path,(unsigned long long)s->gen);
	mutex_lock_uninterruptible(&s->lock);
	s->publication=ipcbus_kpublication_new(CAMERA_TEST_SERVICE,s->owner_mm);
	if(!s->publication)error=ENOMEM;
	file*ring=error?NULL:camera_ring_create(s,&error);
	if(!error)error=ipcbus_kcall_watch_bus(call,bus_gone,s,&s->watch);
	ipcbus_writer answer;
	ipcbus_writer_init(&answer,NULL,0);
	if(!error){
		create_reply(s,&answer);
		error=camera_reply(call,s->gen,&answer,ring);
	}
	if(!error)error=session_names(s);
	if(!error&&device->before_publish)device->before_publish(call,device->test_data);
	if(!error)error=ipcbus_kpublication_reply(s->publication,call);
	if(!error)__atomic_store_n(&s->committed,true,__ATOMIC_RELEASE);
	else camera_session_stop(s,ECANCELED,CAMERA_CLIENT_CLOSE);
	mutex_unlock(&s->lock);
	ipcbus_writer_fini(&answer);
	if(error)ipcbus_kcall_reply_discard(call);
	if(ring)file_unref(ring);
	camera_session_put(s);
	if(device->test_after_create)device->test_after_create(device->test_data);
	return -error;
}

static void array(ipcbus_writer*w,const char*key){
	ipcbus_write_key(w,key);
	ipcbus_write_array_begin(w);
}

static void rectangle(ipcbus_writer*w,const char*name){
	ipcbus_write_key(w,name);ipcbus_write_map_begin(w);
	camera_int(w,"x",0);camera_int(w,"y",0);
	camera_int(w,"w",64);camera_int(w,"h",64);
	ipcbus_write_map_end(w);
}

static void graph_body(ipcbus_writer*w,camera_device*d){
	array(w,"entities");
	if(d->sensor)for(unsigned i=1;i<=2;i++){
		ipcbus_write_map_begin(w);
		camera_int(w,"id",i);
		camera_string(w,"function",i==1?"sensor":"output");
		camera_string(w,"name",i==1?"mtcam-sensor":"mtcam-output");
		array(w,"pads");
		ipcbus_write_map_begin(w);
		camera_int(w,"index",0);
		camera_string(w,"dir",i==1?"source":"sink");
		array(w,"formats");ipcbus_write_int(w,1);ipcbus_write_array_end(w);
		ipcbus_write_map_end(w);
		ipcbus_write_array_end(w);
		array(w,"controls");ipcbus_write_array_end(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	array(w,"links");
	if(d->sensor){
		ipcbus_write_map_begin(w);
		camera_int(w,"id",1);
		for(unsigned i=1;i<=2;i++){
			ipcbus_write_key(w,i==1?"src":"dst");ipcbus_write_map_begin(w);
			camera_int(w,"entity",i);camera_int(w,"pad",0);
			ipcbus_write_map_end(w);
		}
		ipcbus_write_key(w,"immutable");ipcbus_write_bool(w,true);
		ipcbus_write_key(w,"enabled");ipcbus_write_bool(w,true);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
}

static void sensors_body(ipcbus_writer*w,camera_device*d){
	array(w,"items");
	if(d->sensor){
		ipcbus_write_map_begin(w);
		camera_int(w,"entity",1);camera_string(w,"model","mtcam-sensor");
		camera_string(w,"position","external");camera_int(w,"orientation_deg",0);
		camera_string(w,"cfa","none");
		rectangle(w,"pixel_array");rectangle(w,"active_area");
		array(w,"modes");ipcbus_write_map_begin(w);
		camera_int(w,"id",1);camera_int(w,"width",64);camera_int(w,"height",64);
		camera_int(w,"bit_depth",8);camera_int(w,"lane_count",0);camera_int(w,"link_hz",0);
		camera_int(w,"min_period_ns",16666667);camera_int(w,"max_period_ns",16666667);
		ipcbus_write_map_end(w);ipcbus_write_array_end(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
}

static void caps_body(ipcbus_writer*w,camera_device*d){
	array(w,"formats");
	if(d->sensor){
		uint64_t modifier=0;
		ipcbus_write_map_begin(w);
		camera_int(w,"id",1);camera_string(w,"source","pix");camera_int(w,"fourcc",CAMERA_FOURCC);
		ipcbus_write_key(w,"modifier");ipcbus_write_blob(w,&modifier,sizeof(modifier));
		camera_int(w,"min_width",64);camera_int(w,"max_width",64);camera_int(w,"step_width",1);
		camera_int(w,"min_height",64);camera_int(w,"max_height",64);camera_int(w,"step_height",1);
		camera_int(w,"alignment",1);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	array(w,"controls");ipcbus_write_array_end(w);
	array(w,"stream_sets");
	if(d->sensor){
		ipcbus_write_map_begin(w);
		camera_string(w,"source","pix");
		camera_int(w,"max_streams",CAMERA_MAX_STREAMS);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	limits(w);
}

static void device_state_body(ipcbus_writer*w,camera_device*d){
	mutex_lock_uninterruptible(&devices_lock);
	bool active=d->active&&__atomic_load_n(&d->active->committed,__ATOMIC_ACQUIRE);
	mutex_unlock(&devices_lock);
	camera_int(w,"graph_gen",d->graph_gen);
	camera_string(w,"power",d->sensor?"IDLE":"ABSENT");
	camera_int(w,"sessions",active);
	camera_int(w,"last_errno",d->sensor?0:ENODEV);
	camera_int(w,"reason",d->sensor?CAMERA_REASON_NONE:CAMERA_REMOVED);
}

static int device_snapshot(ipcbus_writer*w,const ipcbus_kread*read,camera_device*d,
	void(*write_body)(ipcbus_writer*,camera_device*)){
	(void)read;
	ipcbus_writer body;
	ipcbus_writer_init(&body,NULL,0);
	ipcbus_write_map_begin(&body);
	write_body(&body,d);
	ipcbus_write_map_end(&body);
	int error=camera_envelope(w,d->graph_gen,&body);
	ipcbus_writer_fini(&body);
	return error;
}

#define DEVICE_PROPERTY(fn,body) \
	static int fn(ipcbus_writer*w,const ipcbus_kread*r,void*d){return device_snapshot(w,r,d,body);}
DEVICE_PROPERTY(graph_read,graph_body)
DEVICE_PROPERTY(sensors_read,sensors_body)
DEVICE_PROPERTY(caps_read,caps_body)
DEVICE_PROPERTY(device_state_read,device_state_body)

int camera_device_publish(camera_device*d){
	ipcbus_kpublication*pub=ipcbus_kpublication_new(CAMERA_TEST_SERVICE,NULL);
	ipcbus_kproperty*props[4]={0};
	ipcbus_kchannel*events=NULL;
	ipcbus_kmethod*create=NULL;
	if(!pub)return ENOMEM;
	int error=ipcbus_kpublication_property(pub,d->path,"Graph",0,graph_read,d,&props[0]);
	if(!error)error=ipcbus_kpublication_property(pub,d->path,"Sensors",0,sensors_read,d,&props[1]);
	if(!error)error=ipcbus_kpublication_property(pub,d->path,"Capabilities",0,caps_read,d,&props[2]);
	if(!error)error=ipcbus_kpublication_property(pub,d->path,"State",0,device_state_read,d,&props[3]);
	if(!error)error=ipcbus_kpublication_channel(pub,d->path,"Events",0,&events);
	if(!error)error=ipcbus_kpublication_method(pub,d->path,"CreateSession",0,create_session,d,&create);
	if(!error)ipcbus_kpublication_open(pub);
	else{
		for(unsigned i=0;i<ARRAY_SIZE(props);i++)if(props[i])ipcbus_kproperty_destroy(props[i]);
		if(events)ipcbus_kchannel_destroy(events);
	}
	ipcbus_kpublication_put(pub);
	return error;
}

static int version_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	camera_int(w,"abi",CAMERA_ABI);
	camera_int(w,"min",CAMERA_ABI);
	camera_int(w,"max",CAMERA_ABI);
	ipcbus_write_map_end(w);
	return w->error;
}

static int devices_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	ipcbus_writer body;
	ipcbus_writer_init(&body,NULL,0);
	ipcbus_write_map_begin(&body);
	camera_int(&body,"graph_gen",1);
	array(&body,"ids");ipcbus_write_array_end(&body);
	ipcbus_write_map_end(&body);
	int error=camera_envelope(w,1,&body);
	ipcbus_writer_fini(&body);
	return error;
}

static int camera_init(void){
	mutex_lock_uninterruptible(&namespace_lock);
	if(namespace_ready){mutex_unlock(&namespace_lock);return 0;}
	ipcbus_kpublication*pub=ipcbus_kpublication_new("mediad",NULL);
	ipcbus_kproperty*version=NULL,*devices=NULL;
	ipcbus_kchannel*events=NULL;
	int error=pub?ipcbus_kpublication_property(pub,CAMERA_ROOT,"Version",0,version_read,NULL,&version):ENOMEM;
	if(!error)error=ipcbus_kpublication_property(pub,CAMERA_ROOT,"Devices",0,devices_read,NULL,&devices);
	if(!error)error=ipcbus_kpublication_channel(pub,CAMERA_ROOT,"Events",0,&events);
	if(!error){
		ipcbus_kpublication_open(pub);
		namespace_ready=true;
	}
	else{
		if(version)ipcbus_kproperty_destroy(version);
		if(devices)ipcbus_kproperty_destroy(devices);
	}
	ipcbus_kpublication_put(pub);
	mutex_unlock(&namespace_lock);
	return error;
}

REGISTER_IPCBUS_NAMESPACE(camera,CAMERA_ROOT,camera_init);
