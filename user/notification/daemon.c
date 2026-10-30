/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include"../portal/portal.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

#define NOTIFICATION_OUTPUT_INITIAL_CAPACITY 4U

static int notification_clock_now(void*opaque,uint64_t*milliseconds){
	struct timespec time;
	(void)opaque;
	if(!milliseconds){errno=EINVAL;return -1;}
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return -1;
	if(time.tv_sec<0||time.tv_nsec<0||time.tv_nsec>=1000000000){errno=EIO;return -1;}
	if((uint64_t)time.tv_sec>UINT64_MAX/1000){errno=EOVERFLOW;return -1;}
	*milliseconds=(uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
	return 0;
}

const notification_clock_ops notification_posix_clock={.now_ms=notification_clock_now};

notification_output*notification_output_find(
	notification_daemon*daemon,unsigned index
){
	if(!daemon||index>WINDOW_OUTPUT_INDEX_MAX)return NULL;
	for(size_t slot=0;slot<daemon->output_count;slot++)
		if(daemon->outputs[slot]->index==index)return daemon->outputs[slot];
	return NULL;
}

notification_output*notification_output_get(
	notification_daemon*daemon,unsigned index
){
	notification_output**outputs;
	notification_output*output;
	size_t capacity;
	if(!daemon||index>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return NULL;}
	if((output=notification_output_find(daemon,index)))return output;
	if(daemon->output_count==daemon->output_capacity){
		capacity=daemon->output_capacity?:NOTIFICATION_OUTPUT_INITIAL_CAPACITY;
		if(capacity<=daemon->output_count){
			if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return NULL;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*outputs)){errno=EOVERFLOW;return NULL;}
		outputs=realloc(daemon->outputs,capacity*sizeof(*outputs));
		if(!outputs)return NULL;
		daemon->outputs=outputs,daemon->output_capacity=capacity;
	}
	if(!(output=calloc(1,sizeof(*output))))return NULL;
	output->index=index;
	daemon->outputs[daemon->output_count++]=output;
	return output;
}

int notification_output_remove(
	notification_daemon*daemon,notification_output*output
){
	size_t slot;
	if(!daemon||!output||output->active){errno=EINVAL;return -1;}
	for(slot=0;slot<daemon->output_count;slot++)if(daemon->outputs[slot]==output)break;
	if(slot==daemon->output_count){errno=ENOENT;return -1;}
	free(output);
	if(slot+1U<daemon->output_count)memmove(
		&daemon->outputs[slot],&daemon->outputs[slot+1U],
		(daemon->output_count-slot-1U)*sizeof(daemon->outputs[0])
	);
	daemon->outputs[--daemon->output_count]=NULL;
	return 0;
}

void notification_output_registry_clear(notification_daemon*daemon){
	if(!daemon)return;
	for(size_t index=0;index<daemon->output_count;index++)free(daemon->outputs[index]);
	free(daemon->outputs);
	daemon->outputs=NULL,daemon->output_count=0,daemon->output_capacity=0;
}

int notification_daemon_init(
	notification_daemon*daemon,const notification_daemon_config*config
){
	const notification_clock_ops*clock;
	if(!daemon||!config||config->default_output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	clock=config->clock?:&notification_posix_clock;
	if(!clock->now_ms){errno=EINVAL;return -1;}
	memset(daemon,0,sizeof(*daemon));
	if(notification_model_init(&daemon->model,config->default_output)<0)return -1;
	daemon->clock=clock,daemon->clock_opaque=config->clock_opaque;
	daemon->window_ops=config->window_ops,daemon->window_opaque=config->window_opaque;
	daemon->path=config->path?:NOTIFICATION_BUS_PATH;
	daemon->bus=daemon->changed=daemon->closed=-1;
	daemon->initialized=true;
	return 0;
}

/* ---------------------------------------------------------------- answers */

static int32_t notification_reply_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EPROTO;
	switch(error){
		case ENOENT:name=NOTIFICATION_ERROR "NotFound";break;
		case EINVAL:name=NOTIFICATION_ERROR "InvalidArguments";break;
		case ENOMEM:name=NOTIFICATION_ERROR "NoMemory";break;
		default:name=NOTIFICATION_ERROR "Failed";break;
	}
	(void)ipcbus_reply_error(call,-error,name,strerror(error));
	return -error;
}

static int32_t notification_reply_writer(ipcbus_call*call,ipcbus_writer*writer){
	int32_t result;
	if(writer->error)result=notification_reply_error(call,writer->error);
	else if(ipcbus_reply_writer(call,0,writer)<0)result=-errno;
	else result=0;
	ipcbus_writer_fini(writer);
	return result;
}

static int32_t notification_reply_id(ipcbus_call*call,uint32_t id){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,id);
	ipcbus_write_map_end(&writer);
	return notification_reply_writer(call,&writer);
}

/* The output a request names, the daemon's own for none. */
static int notification_request_output(
	const notification_daemon*daemon,ipcbus_view request,uint32_t*output
){
	if(notification_output_read(request,output)<0)return -1;
	if(*output==NOTIFICATION_OUTPUT_DEFAULT)*output=daemon->model.default_output;
	if(*output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	return 0;
}

static int notification_request_id(ipcbus_view request,const char*key,uint32_t maximum,uint32_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(request,key),&number)||number<0||number>maximum){
		errno=EINVAL;
		return -1;
	}
	*value=(uint32_t)number;
	return 0;
}

/* ---------------------------------------------------------------- methods */

static int32_t notification_on_submit(int bus,ipcbus_call*call,const ipcbus_message*request,void*userdata){
	notification_daemon*daemon=userdata;
	notification_message message;
	notification_output*output_state;
	notification_waiter*waiter=NULL;
	uint64_t now_ms;
	uint32_t output,id;
	bool prepared,wait;
	(void)bus;
	if(notification_message_read(request->value,&message)<0)return notification_reply_error(call,errno);
	wait=message.flags&NOTIFICATION_FLAG_WAIT;
	message.flags&=~NOTIFICATION_FLAG_WAIT;
	if(daemon->clock->now_ms(daemon->clock_opaque,&now_ms)<0)return notification_reply_error(call,errno);
	output=message.output==NOTIFICATION_OUTPUT_DEFAULT?daemon->model.default_output:message.output;
	if(output>WINDOW_OUTPUT_INDEX_MAX)return notification_reply_error(call,EINVAL);
	/* Room to wait is made first, so a notification shown is always one its submitter hears closing. */
	if(wait&&!(waiter=notification_waiter_add(daemon)))return notification_reply_error(call,errno);
	output_state=notification_output_find(daemon,output);
	prepared=!output_state||!output_state->active;
	if(notification_output_prepare(daemon,output)<0||!(output_state=notification_output_find(daemon,output))||
		notification_model_submit(&daemon->model,&message,now_ms,&id)<0){
		int saved=errno?:EIO;
		if(output_state&&prepared)(void)notification_output_disconnect(daemon,output_state);
		if(waiter)notification_waiter_remove(daemon,daemon->waiter_count-1U);
		return notification_reply_error(call,saved);
	}
	daemon->dirty=true;
	if(waiter)waiter->bus=request->bus,waiter->id=id;
	return notification_reply_id(call,id);
}

static int32_t notification_on_list(int bus,ipcbus_call*call,const ipcbus_message*request,void*userdata){
	notification_daemon*daemon=userdata;
	ipcbus_writer writer;
	uint32_t output;
	size_t count;
	(void)bus;
	if(notification_request_output(daemon,request->value,&output)<0)return notification_reply_error(call,errno);
	count=notification_model_snapshot(&daemon->model,output,daemon->snapshot,NOTIFICATION_SNAPSHOT_MAX);
	if(count>NOTIFICATION_SNAPSHOT_MAX)count=NOTIFICATION_SNAPSHOT_MAX;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	for(size_t index=0;index<count;index++)notification_summary_write(&writer,&daemon->snapshot[index]);
	ipcbus_write_array_end(&writer);
	return notification_reply_writer(call,&writer);
}

static int32_t notification_on_dismiss(int bus,ipcbus_call*call,const ipcbus_message*request,void*userdata){
	notification_daemon*daemon=userdata;
	uint32_t output,id;
	(void)bus;
	if(notification_request_output(daemon,request->value,&output)<0||
		notification_request_id(request->value,"id",UINT32_MAX,&id)<0||
		notification_model_dismiss_output(&daemon->model,output,id)<0)
		return notification_reply_error(call,errno);
	daemon->dirty=true;
	return notification_reply_id(call,id);
}

static int32_t notification_on_activate(int bus,ipcbus_call*call,const ipcbus_message*request,void*userdata){
	notification_daemon*daemon=userdata;
	uint32_t output,id,action_index;
	(void)bus;
	if(notification_request_output(daemon,request->value,&output)<0||
		notification_request_id(request->value,"id",UINT32_MAX,&id)<0||
		notification_request_id(request->value,"action",NOTIFICATION_ACTION_MAX-1U,&action_index)<0)
		return notification_reply_error(call,errno);
	for(size_t index=0;index<daemon->model.count;index++)
		if(daemon->model.items[index].id==id&&daemon->model.items[index].message.output!=output)
			return notification_reply_error(call,ENOENT);
	if(notification_daemon_activate(daemon,id,action_index)<0)return notification_reply_error(call,errno);
	return notification_reply_id(call,id);
}

int notification_daemon_open(notification_daemon*daemon){
	static const struct{
		const char*name;
		ipcbus_method_cb callback;
	}methods[]={
		{"Submit",notification_on_submit},
		{"List",notification_on_list},
		{"Dismiss",notification_on_dismiss},
		{"Activate",notification_on_activate},
	};
	int saved;
	if(!daemon||!daemon->initialized){errno=EINVAL;return -1;}
	if(daemon->bus>=0){errno=EBUSY;return -1;}
	if((daemon->bus=ipcbus_create())<0)return -1;
	/* The channels first: a method there tells callers the service is up. */
	if((daemon->changed=ipcbus_create_channel(daemon->bus,daemon->path,"Changed"))<0||
		(daemon->closed=ipcbus_create_channel(daemon->bus,daemon->path,"Closed"))<0)goto fail;
	for(size_t index=0;index<sizeof(methods)/sizeof(methods[0]);index++)
		if(ipcbus_create_method(daemon->bus,daemon->path,methods[index].name,methods[index].callback,daemon)<0)
			goto fail;
	daemon->running=true;
	return 0;
fail:
	saved=errno;
	(void)ipcbus_destroy(daemon->bus);
	daemon->bus=daemon->changed=daemon->closed=-1;
	errno=saved;
	return -1;
}

/* ----------------------------------------------------------------- events */

static void notification_closed_send(notification_daemon*daemon,const notification_waiter*waiter){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,waiter->id);
	ipcbus_write_key(&writer,"reason");
	ipcbus_write_string(&writer,waiter->close_reason==NOTIFICATION_CLOSE_ACTION?"action":"closed");
	ipcbus_write_key(&writer,"action");
	ipcbus_write_int(&writer,waiter->action_index==NOTIFICATION_ACTION_NONE?-1:(int64_t)waiter->action_index);
	ipcbus_write_map_end(&writer);
	/* A submitter gone meanwhile has nobody left to tell. */
	if(!writer.error)(void)ipcbus_send_channel_to_writer(daemon->closed,waiter->bus,&writer);
	ipcbus_writer_fini(&writer);
}

static void notification_waiters_refresh(notification_daemon*daemon){
	for(size_t index=0;index<daemon->waiter_count;){
		if(notification_model_contains(&daemon->model,daemon->waiters[index].id)){index++;continue;}
		notification_closed_send(daemon,&daemon->waiters[index]);
		notification_waiter_remove(daemon,index);
	}
}

static void notification_changed_send(notification_daemon*daemon){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(!writer.error)(void)ipcbus_send_channel_writer(daemon->changed,&writer);
	ipcbus_writer_fini(&writer);
}

static int notification_activate_direct(
	notification_daemon*daemon,uint32_t id,uint32_t action_index
){
	notification_item*item=NULL;
	if(!daemon||!id){errno=EINVAL;return -1;}
	for(size_t index=0;index<daemon->model.count;index++)
		if(daemon->model.items[index].id==id){item=&daemon->model.items[index];break;}
	if(!item){errno=ENOENT;return -1;}
	if(action_index>=item->message.action_count){errno=EINVAL;return -1;}
	for(size_t index=0;index<daemon->waiter_count;index++){
		notification_waiter*waiter=&daemon->waiters[index];
		if(waiter->id!=id)continue;
		waiter->close_reason=NOTIFICATION_CLOSE_ACTION;
		waiter->action_index=action_index;
	}
	if(notification_model_dismiss(&daemon->model,id)<0)return -1;
	daemon->dirty=true;
	return 1;
}

struct notification_portal_action{
	notification_daemon*daemon;
	uint32_t id,action;
	uint64_t sequence;
	size_t slot;
	int handle;
};

static bool notification_portal_valid(struct notification_portal_action*action){
	for(size_t i=0;i<action->daemon->model.count;i++){
		notification_item*item=&action->daemon->model.items[i];
		if(item->id==action->id&&item->sequence==action->sequence)return true;
	}
	return false;
}

static void notification_portal_done(int bus,int handle,const ipcbus_message*msg,void*opaque){
	struct notification_portal_action*action=opaque;
	int64_t choice=0;
	(void)bus;(void)handle;
	action->daemon->portal_actions[action->slot]=NULL;
	if(!msg->error&&!msg->status&&ipcbus_view_int(ipcbus_view_get(msg->value,"choice"),&choice)&&
		choice==1&&notification_portal_valid(action))
		(void)notification_activate_direct(action->daemon,action->id,action->action);
	free(action);
}

int notification_daemon_activate(notification_daemon*daemon,uint32_t id,uint32_t action_index){
	notification_item*item=NULL;
	struct notification_portal_action*action;
	ipcbus_writer w;
	size_t slot;
	for(size_t i=0;i<daemon->model.count;i++)if(daemon->model.items[i].id==id)item=&daemon->model.items[i];
	if(!item){errno=ENOENT;return -1;}
	if(action_index>=item->message.action_count){errno=EINVAL;return -1;}
	if(!(item->message.flags&NOTIFICATION_FLAG_PORTAL))return notification_activate_direct(daemon,id,action_index);
	for(slot=0;slot<NOTIFICATION_QUEUE_MAX;slot++){
		if(daemon->portal_actions[slot]&&daemon->portal_actions[slot]->id==id)return 0;
	}
	for(slot=0;slot<NOTIFICATION_QUEUE_MAX&&daemon->portal_actions[slot];slot++);
	if(slot==NOTIFICATION_QUEUE_MAX){errno=EBUSY;return -1;}
	if(!(action=calloc(1,sizeof(*action))))return -1;
	*action=(struct notification_portal_action){.daemon=daemon,.id=id,.action=action_index,
		.sequence=item->sequence,.slot=slot};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"kind");ipcbus_write_string(&w,"notification");
	ipcbus_write_key(&w,"title");ipcbus_write_string(&w,item->message.title);
	ipcbus_write_key(&w,"body");ipcbus_write_string(&w,item->message.body);
	ipcbus_write_key(&w,"requester");ipcbus_write_string(&w,item->message.app);
	ipcbus_write_key(&w,"choices");ipcbus_write_array_begin(&w);
	ipcbus_write_string(&w,"Cancel");ipcbus_write_string(&w,item->message.actions[action_index].label);
	ipcbus_write_array_end(&w);ipcbus_write_map_end(&w);
	ipcbus_set_timeout(daemon->bus,65000);
	action->handle=ipcbus_call_method_async_writer(daemon->bus,PORTAL_PATH,"Request",&w,0,notification_portal_done,action);
	ipcbus_set_timeout(daemon->bus,0);ipcbus_writer_fini(&w);
	if(action->handle<0){free(action);return -1;}
	daemon->portal_actions[slot]=action;
	return 0;
}

static void notification_portal_cancel(notification_daemon*daemon,bool all){
	for(size_t i=0;i<NOTIFICATION_QUEUE_MAX;i++){
		struct notification_portal_action*action=daemon->portal_actions[i];
		if(action&&(all||!notification_portal_valid(action))){
			ipcbus_close(action->handle);daemon->portal_actions[i]=NULL;free(action);
		}
	}
}

static int notification_poll_dispatch(
	notification_daemon*daemon,struct pollfd*fds,
	const notification_poll_map*map,size_t count
){
	for(size_t index=0;index<count;index++){
		short events=fds[index].revents;
		if(map[index].kind==NOTIFICATION_POLL_OUTPUT&&
			notification_output_pending(daemon->outputs[map[index].index]))events|=POLLIN;
		if(!events)continue;
		if(map[index].kind==NOTIFICATION_POLL_BUS){
			if(events&POLLIN&&ipcbus_poll(daemon->bus,0)<0&&errno!=EINTR)return -1;
			if(events&(POLLERR|POLLHUP|POLLNVAL)){errno=EIO;return -1;}
			continue;
		}
		if(map[index].kind==NOTIFICATION_POLL_OUTPUT){
			notification_output*output=daemon->outputs[map[index].index];
			if(events&POLLIN&&notification_output_poll(daemon,output)<0)return -1;
			if(events&(POLLERR|POLLHUP|POLLNVAL)){
				if(notification_output_disconnect(daemon,output)<0)return -1;
			}
		}
	}
	return 0;
}

int notification_daemon_step(notification_daemon*daemon,int timeout_ms){
	uint64_t now_ms;
	int expiry_timeout,result;
	size_t count;
	if(!daemon||!daemon->running||daemon->bus<0){errno=EINVAL;return -1;}
	if(daemon->clock->now_ms(daemon->clock_opaque,&now_ms)<0||
		notification_model_timeout(&daemon->model,now_ms,&expiry_timeout)<0)return -1;
	if(expiry_timeout>=0&&(timeout_ms<0||expiry_timeout<timeout_ms))timeout_ms=expiry_timeout;
	int bus_timeout=ipcbus_timeout(daemon->bus);
	if(bus_timeout>=0&&(timeout_ms<0||bus_timeout<timeout_ms))timeout_ms=bus_timeout;
	if(notification_poll_build(daemon,&count)<0)return -1;
	for(size_t index=0;index<daemon->output_count;index++)
		if(notification_output_pending(daemon->outputs[index]))timeout_ms=0;
	do result=poll(daemon->poll_fds,count,timeout_ms);
	while(result<0&&errno==EINTR&&daemon->running);
	if(result<0&&errno==EINTR&&!daemon->running)return 0;
	if(result<0)return -1;
	if(result>=0&&notification_poll_dispatch(
		daemon,daemon->poll_fds,daemon->poll_map,count
	)<0)return -1;
	if(daemon->clock->now_ms(daemon->clock_opaque,&now_ms)<0)return -1;
	if(notification_model_expire(&daemon->model,now_ms))daemon->dirty=true;
	notification_portal_cancel(daemon,false);
	notification_waiters_refresh(daemon);
	if(daemon->dirty){
		notification_changed_send(daemon);
		if(notification_outputs_refresh(daemon)<0)return -1;
	}
	return daemon->running?1:0;
}

int notification_daemon_destroy(notification_daemon*daemon){
	int saved=0;
	if(!daemon||!daemon->initialized)return 0;
	daemon->running=false;
	notification_portal_cancel(daemon,true);
	notification_outputs_destroy(daemon);
	free(daemon->waiters),free(daemon->poll_fds),free(daemon->poll_map);
	daemon->waiters=NULL,daemon->poll_fds=NULL,daemon->poll_map=NULL;
	daemon->waiter_count=daemon->waiter_capacity=daemon->poll_capacity=0;
	if(daemon->bus>=0&&ipcbus_destroy(daemon->bus)<0)saved=errno;
	daemon->bus=daemon->changed=daemon->closed=-1;
	daemon->initialized=false;
	if(saved){errno=saved;return -1;}
	return 0;
}
