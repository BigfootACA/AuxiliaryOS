/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"display-core.h"
#include"present-bus.h"
#include<kernel/video/window-present.h>

#define PRESENT_BUS_HANDLES 64U

typedef enum present_handle_kind{
	PRESENT_BUFFER,PRESENT_FENCE,PRESENT_RESULT,
}present_handle_kind;

typedef struct present_handle{
	struct present_handle*next;
	uint64_t id;
	present_handle_kind kind;
	union{gfx_bo*bo;display_fence*fence;display_present*present;};
}present_handle;

typedef struct present_notice present_notice;
typedef struct present_notice_fence{
	display_fence_callback callback;
	present_notice*notice;
	bool release;
}present_notice_fence;

struct present_notice{
	present_notice*next;
	display_present_bus*client;
	display_present*present;
	work_struct work;
	present_notice_fence displayed,released;
	uint64_t present_id,release_id;
	unsigned refs,pending;
};

struct display_present_bus{
	mutex lock;
	device*dev;
	display_present_queue*queue;
	ipcbus_kchannel*events;
	present_handle*handles;
	present_notice*notices;
	uint64_t bus,client,next_id,output;
	unsigned count,refs;
	bool closing;
};

static void present_bus_put(display_present_bus*client){
	if(__atomic_sub_fetch(&client->refs,1,__ATOMIC_ACQ_REL))return;
	display_present_queue_put(client->queue);
	free(client);
}

static void present_notice_put(present_notice*notice){
	if(__atomic_sub_fetch(&notice->refs,1,__ATOMIC_ACQ_REL))return;
	display_present_put(notice->present);
	present_bus_put(notice->client);
	free(notice);
}

static void present_number(ipcbus_writer*w,const char*key,uint64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,(int64_t)value);
}

static int present_arg(ipcbus_view args,const char*key,uint64_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(args,key),&number)||number<0)return EINVAL;
	*value=(uint64_t)number;
	return 0;
}

static void present_fence_write(ipcbus_writer*w,display_fence*fence){
	display_fence_state state;
	display_fence_get_state(fence,&state);
	ipcbus_write_key(w,"complete");
	ipcbus_write_bool(w,state.complete);
	present_number(w,"error",state.error);
	present_number(w,"generation",state.generation);
	present_number(w,"sequence",state.sequence);
	present_number(w,"timestamp_ns",state.timestamp_ns);
	ipcbus_write_key(w,"source");
	ipcbus_write_string(w,state.source==DISPLAY_FRAME_TE?"te":state.source==DISPLAY_FRAME_VBLANK?"vblank":
		state.source==DISPLAY_FRAME_SOFTWARE?"software":"none");
}

static void present_notice_work(work_struct*work){
	present_notice*notice=container_of_work(work,present_notice,work);
	display_present_bus*client=notice->client;
	unsigned pending=__atomic_exchange_n(&notice->pending,0,__ATOMIC_ACQ_REL);
	mutex_lock_uninterruptible(&client->lock);
	for(unsigned i=0;!client->closing&&i<2;i++)if(pending&BIT(i)){
		ipcbus_writer w;
		const void*data;
		size_t length;
		display_fence*fence=display_present_fence(notice->present,i!=0);
		display_fence_state state;
		display_fence_get_state(fence,&state);
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		present_number(&w,"client",client->client);
		present_number(&w,"output_id",client->output);
		present_number(&w,"present_id",notice->present_id);
		present_number(&w,"cookie",display_present_cookie(notice->present));
		if(i)present_number(&w,"fence",notice->release_id);
		ipcbus_write_key(&w,"type");
		ipcbus_write_string(&w,i?"Released":state.error?"Error":"Presented");
		ipcbus_write_key(&w,"missed_target");
		ipcbus_write_bool(&w,display_present_missed(notice->present));
		present_fence_write(&w,fence);
		if(!i)present_number(&w,"present_ns",state.timestamp_ns);
		ipcbus_write_key(&w,"timestamp_kind");
		ipcbus_write_string(&w,i?"safe_release":state.error?"error":"retirement");
		ipcbus_write_map_end(&w);
		if(!ipcbus_writer_finish(&w,&data,&length))
			(void)ipcbus_kchannel_send_to(client->events,client->bus,data,length);
		ipcbus_writer_fini(&w);
		display_fence_put(fence);
	}
	mutex_unlock(&client->lock);
	present_notice_put(notice);
}

static void present_notice_signal(display_fence_callback*callback){
	present_notice_fence*watch=container_of(callback,present_notice_fence,callback);
	present_notice*notice=watch->notice;
	__atomic_fetch_or(&notice->pending,watch->release?2U:1U,__ATOMIC_RELEASE);
	__atomic_add_fetch(&notice->refs,1,__ATOMIC_RELAXED);
	if(!queue_work(system_wq,&notice->work))present_notice_put(notice);
	present_notice_put(notice);
}

static void present_notice_arm(present_notice*notice,bool release){
	present_notice_fence*watch=release?&notice->released:&notice->displayed;
	display_fence*fence=display_present_fence(notice->present,release);
	watch->notice=notice,watch->release=release,watch->callback.signal=present_notice_signal;
	__atomic_add_fetch(&notice->refs,1,__ATOMIC_RELAXED);
	if(display_fence_add_callback(fence,&watch->callback)==EALREADY)present_notice_signal(&watch->callback);
	display_fence_put(fence);
}

static void present_notice_reap(display_present_bus*client){
	for(present_notice**at=&client->notices;*at;){
		present_notice*notice=*at;
		display_fence*fence=display_present_fence(notice->present,true);
		display_fence_state state;
		display_fence_get_state(fence,&state);
		display_fence_put(fence);
		if(!state.complete){at=&notice->next;continue;}
		*at=notice->next;
		present_notice_put(notice);
	}
}

static present_handle*present_find(display_present_bus*client,uint64_t id,present_handle_kind kind){
	for(present_handle*h=client->handles;h;h=h->next)if(h->id==id&&h->kind==kind)return h;
	return NULL;
}

static present_handle*present_handle_new(display_present_bus*client,present_handle_kind kind){
	if(client->count==PRESENT_BUS_HANDLES||!client->next_id)return NULL;
	present_handle*h=zalloc(sizeof(*h));
	if(!h)return NULL;
	h->id=client->next_id++,h->kind=kind;
	h->next=client->handles,client->handles=h,client->count++;
	return h;
}

static void present_handle_free(display_present_bus*client,present_handle*h){
	for(present_handle**at=&client->handles;*at;at=&(*at)->next)if(*at==h){*at=h->next;break;}
	client->count--;
	if(h->kind==PRESENT_BUFFER)gfx_bo_put(h->bo);
	else if(h->kind==PRESENT_FENCE)display_fence_put(h->fence);
	else display_present_put(h->present);
	free(h);
}

display_present_bus*display_present_bus_create(device*dev,uint64_t bus,uint64_t client,ipcbus_kchannel*events){
	display_present_bus*state=zalloc(sizeof(*state));
	if(!state)return NULL;
	mutex_init(&state->lock,"display-present-bus");
	state->dev=dev,state->bus=bus,state->client=client,state->events=events;
	display_device*display=display_from_device(dev);
	display_record record;
	if(display&&!display_endpoint_record_get(display->endpoint,&record))state->output=record.id;
	state->refs=1,state->next_id=1;
	return state;
}

static int present_import(display_present_bus*client,ipcbus_view args,ipcbus_writer*w,bool fence){
	ipcbus_view bo=ipcbus_view_get(args,"bo");
	if(fence)bo=args;
	const char*path=ipcbus_view_string(ipcbus_view_get(bo,"window_path"),NULL);
	uint64_t owner,id;
	int r;
	if(!path||(r=present_arg(bo,fence?"window_client":"client",&owner))||owner>UINT32_MAX)return EINVAL;
	if((r=present_arg(bo,fence?"seq":"id",&id))||(!fence&&id>UINT32_MAX))return EINVAL;
	present_handle*h=present_handle_new(client,fence?PRESENT_FENCE:PRESENT_BUFFER);
	if(!h)return ENOSPC;
	if(fence)r=window_display_fence(client->dev,client->bus,path,(uint32_t)owner,id,&h->fence);
	else r=window_display_bo(client->dev,client->bus,path,(uint32_t)owner,(uint32_t)id,&h->bo);
	if(r){present_handle_free(client,h);return r;}
	present_number(w,fence?"fence":"buffer",h->id);
	return 0;
}

static int present_submit_bus(display_present_bus*client,ipcbus_view args,ipcbus_writer*w){
	uint64_t generation,buffer,acquire,target,cookie;
	int r=present_arg(args,"generation",&generation);
	if(!r)r=present_arg(args,"buffer",&buffer);
	if(!r)r=present_arg(args,"acquire",&acquire);
	if(!r)r=present_arg(args,"target_sequence",&target);
	if(!r)r=present_arg(args,"cookie",&cookie);
	if(r)return r;
	present_handle*source=present_find(client,buffer,PRESENT_BUFFER);
	present_handle*producer=acquire?present_find(client,acquire,PRESENT_FENCE):NULL;
	if(!source||(acquire&&!producer))return ENOENT;
	if(client->count>PRESENT_BUS_HANDLES-3U)return ENOSPC;
	area damage={{0,0},{source->bo->width,source->bo->height}};
	ipcbus_view rect=ipcbus_view_get(args,"damage");
	if(rect.at){
		uint64_t x,y,width,height;
		if(present_arg(rect,"x",&x)||present_arg(rect,"y",&y)||present_arg(rect,"width",&width)||
			present_arg(rect,"height",&height)||!width||!height||x>source->bo->width||y>source->bo->height||
			width>source->bo->width-x||height>source->bo->height-y)return EINVAL;
		damage=(area){{x,y},{x+width,y+height}};
	}
	present_handle*result=present_handle_new(client,PRESENT_RESULT);
	present_handle*present=present_handle_new(client,PRESENT_FENCE);
	present_handle*release=present_handle_new(client,PRESENT_FENCE);
	present_notice*notice=zalloc(sizeof(*notice));
	if(!result||!present||!release||!notice){r=ENOMEM;goto fail;}
	if(!client->queue){
		display_device*display=display_from_device(client->dev);
		client->queue=display?display_present_queue_get(display->endpoint):NULL;
		if(!client->queue){r=errno?:ENODEV;goto fail;}
	}
	r=display_present_submit(client->queue,generation,source->bo,&damage,
		producer?producer->fence:NULL,target,cookie,&result->present);
	if(r)goto fail;
	present->fence=display_present_fence(result->present,false);
	release->fence=display_present_fence(result->present,true);
	notice->present=result->present,notice->client=client,notice->refs=1;
	notice->present_id=result->id,notice->release_id=release->id;
	display_present_get(notice->present);
	__atomic_add_fetch(&client->refs,1,__ATOMIC_RELAXED);
	INIT_WORK(&notice->work,present_notice_work);
	notice->next=client->notices,client->notices=notice;
	present_notice_arm(notice,false);
	present_notice_arm(notice,true);
	present_number(w,"present_id",result->id);
	present_number(w,"present_fence",present->id);
	present_number(w,"release_fence",release->id);
	return 0;
fail:
	free(notice);
	if(release)present_handle_free(client,release);
	if(present)present_handle_free(client,present);
	if(result)present_handle_free(client,result);
	return r;
}

int display_present_bus_call(display_present_bus*client,const char*method,ipcbus_kcall*call){
	ipcbus_view args=ipcbus_kcall_request(call);
	ipcbus_writer w;
	uint64_t id;
	const void*data;
	size_t length;
	int r=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	mutex_lock_uninterruptible(&client->lock);
	if(client->closing){r=ENODEV;goto out;}
	present_notice_reap(client);
	if(!strcmp(method,"ImportBuffer")||!strcmp(method,"FenceFromGfx2d")||!strcmp(method,"PresentBuffer")){
		if(!window_display_manager(client->dev,client->bus)){r=EPERM;goto out;}
		if(!strcmp(method,"PresentBuffer"))r=present_submit_bus(client,args,&w);
		else r=present_import(client,args,&w,!strcmp(method,"FenceFromGfx2d"));
	}else{
		bool result=!strcmp(method,"GetPresent")||!strcmp(method,"ReleasePresent");
		bool buffer=!strcmp(method,"ReleaseBuffer");
		r=present_arg(args,result?"present_id":buffer?"buffer":"fence",&id);
		present_handle*h=r?NULL:present_find(client,id,result?PRESENT_RESULT:buffer?PRESENT_BUFFER:PRESENT_FENCE);
		if(!r&&!h)r=ENOENT;
		if(r)goto out;
		if(!strncmp(method,"Release",7))present_handle_free(client,h);
		else if(result){
			display_fence*fence=display_present_fence(h->present,false);
			present_fence_write(&w,fence);
			display_fence_put(fence);
			ipcbus_write_key(&w,"missed_target");
			ipcbus_write_bool(&w,display_present_missed(h->present));
		}else{
			display_fence*fence=h->fence;
			display_fence_get(fence);
			if(!strcmp(method,"WaitFence")){
				int64_t timeout;
				if(!ipcbus_view_int(ipcbus_view_get(args,"timeout_ms"),&timeout)||timeout<0||timeout>1000)r=EINVAL;
				else{
					mutex_unlock(&client->lock);
					r=display_fence_wait(fence,(int)timeout);
					mutex_lock_uninterruptible(&client->lock);
					if(r!=EINTR)r=0;
				}
			}
			if(!r)present_fence_write(&w,fence);
			display_fence_put(fence);
		}
	}
out:
	mutex_unlock(&client->lock);
	ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

void display_present_bus_close(display_present_bus*client){
	if(!client)return;
	mutex_lock_uninterruptible(&client->lock);
	client->closing=true,client->events=NULL;
	present_notice*notices=client->notices;
	client->notices=NULL;
	while(client->handles)present_handle_free(client,client->handles);
	mutex_unlock(&client->lock);
	while(notices){
		present_notice*notice=notices;
		notices=notice->next;
		(void)display_present_cancel(notice->present);
		present_notice_put(notice);
	}
	present_bus_put(client);
}
