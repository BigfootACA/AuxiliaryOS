/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol.h"
#include<errno.h>
#include<string.h>

typedef struct notification_close_watch notification_close_watch;

/* What a submitter that waits hears on Closed, which only it is sent. */
struct notification_close_watch{
	uint32_t id;
	uint32_t closed_id;
	uint32_t action_index;
	bool closed;
	bool gone;
};

/* Calls name with what writer holds, which it finishes with: the answer stays in result unless it fails. */
static int notification_call(
	int bus,const char*path,const char*name,ipcbus_writer*writer,ipcbus_result*result
){
	int status;
	if(writer->error){
		errno=writer->error;
		ipcbus_writer_fini(writer);
		return -1;
	}
	status=ipcbus_call_method_writer(bus,path,name,writer,result);
	ipcbus_writer_fini(writer);
	if(status<0)return -1;
	if(result->status<0){
		errno=-result->status;
		ipcbus_result_release(bus,result);
		return -1;
	}
	return 0;
}

static int notification_call_id(
	int bus,const char*path,const char*name,ipcbus_writer*writer,uint32_t*id
){
	ipcbus_result result={0};
	int64_t number;
	if(notification_call(bus,path,name,writer,&result)<0)return -1;
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"id"),&number)||number<=0||number>UINT32_MAX){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	if(id)*id=(uint32_t)number;
	return 0;
}

static void notification_write_target(ipcbus_writer*writer,uint32_t output,uint32_t id){
	ipcbus_write_map_begin(writer);
	if(output!=NOTIFICATION_OUTPUT_DEFAULT){
		ipcbus_write_key(writer,"output");
		ipcbus_write_int(writer,output);
	}
	if(id){
		ipcbus_write_key(writer,"id");
		ipcbus_write_int(writer,id);
	}
}

int notification_client_submit(
	int bus,const char*path,const notification_message*message,uint32_t*id
){
	ipcbus_writer writer;
	if(!path||notification_message_validate(message)<0){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	notification_message_write(&writer,message);
	return notification_call_id(bus,path,"Submit",&writer,id);
}

static void notification_closed(int bus,int subscription,const ipcbus_message*message,void*userdata){
	notification_close_watch*watch=userdata;
	int64_t id,action=-1;
	(void)bus,(void)subscription;
	if(message->type==IPCBUS_MSG_HANGUP){watch->gone=true;return;}
	if(message->type!=IPCBUS_MSG_EVENT||
		!ipcbus_view_int(ipcbus_view_get(message->value,"id"),&id)||id<=0||id>UINT32_MAX)return;
	/* Before Submit answers its id is not known yet: what closed first is kept to compare. */
	if(watch->id&&(uint32_t)id!=watch->id)return;
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"action"),&action);
	watch->closed_id=(uint32_t)id;
	watch->action_index=action>=0&&action<NOTIFICATION_ACTION_MAX?(uint32_t)action:NOTIFICATION_ACTION_NONE;
	watch->closed=true;
}

int notification_client_submit_wait(
	int bus,const char*path,const notification_message*message,
	uint32_t*id,uint32_t*action_index
){
	notification_close_watch watch={.action_index=NOTIFICATION_ACTION_NONE};
	notification_message waiting;
	int subscription,saved,result=0;
	if(!path||!message){errno=EINVAL;return -1;}
	waiting=*message;
	waiting.flags|=NOTIFICATION_FLAG_WAIT;
	/* Subscribed first, so a notification closed at once is still heard. */
	if((subscription=ipcbus_subscribe(bus,path,"Closed",notification_closed,&watch))<0)return -1;
	if(notification_client_submit(bus,path,&waiting,&watch.id)<0){
		saved=errno;
		(void)ipcbus_close(subscription);
		errno=saved;
		return -1;
	}
	if(watch.closed&&watch.closed_id!=watch.id)watch.closed=false;
	while(!watch.closed&&!watch.gone)
		if(ipcbus_poll(bus,-1)<0&&errno!=EINTR){result=-1;break;}
	saved=errno;
	(void)ipcbus_close(subscription);
	if(result<0){errno=saved;return -1;}
	if(!watch.closed){errno=EPIPE;return -1;}
	if(id)*id=watch.id;
	if(action_index)*action_index=watch.action_index;
	return 0;
}

int notification_client_list(
	int bus,const char*path,uint32_t output,notification_summary*items,
	size_t capacity,size_t*count
){
	ipcbus_result result={0};
	ipcbus_writer writer;
	size_t length;
	if(!path||!count||(capacity&&!items)){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	notification_write_target(&writer,output,0);
	ipcbus_write_map_end(&writer);
	if(notification_call(bus,path,"List",&writer,&result)<0)return -1;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	length=ipcbus_view_count(result.value);
	if(length>capacity)length=capacity;
	for(size_t index=0;index<length;index++)
		if(notification_summary_read(ipcbus_view_at(result.value,index),&items[index])<0){
			ipcbus_result_release(bus,&result);
			errno=EPROTO;
			return -1;
		}
	ipcbus_result_release(bus,&result);
	*count=length;
	return 0;
}

int notification_client_dismiss(
	int bus,const char*path,uint32_t output,uint32_t id
){
	ipcbus_writer writer;
	if(!path||!id){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	notification_write_target(&writer,output,id);
	ipcbus_write_map_end(&writer);
	return notification_call_id(bus,path,"Dismiss",&writer,NULL);
}

int notification_client_activate(
	int bus,const char*path,uint32_t output,uint32_t id,uint32_t action_index
){
	ipcbus_writer writer;
	if(!path||!id||action_index>=NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	notification_write_target(&writer,output,id);
	ipcbus_write_key(&writer,"action");
	ipcbus_write_int(&writer,action_index);
	ipcbus_write_map_end(&writer);
	return notification_call_id(bus,path,"Activate",&writer,NULL);
}

int notification_client_read_policy(
	int bus,const char*path,notification_policy*policy
){
	ipcbus_result result={0};
	if(!path||!policy){errno=EINVAL;return -1;}
	result.timeout_ms=1000;
	if(ipcbus_read_property(bus,path,"Policy",&result)<0)return -1;
	if(result.status<0){
		errno=-result.status;
		ipcbus_result_release(bus,&result);
		return -1;
	}
	if(notification_policy_read(result.value,policy)<0){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}

int notification_client_watch_policy(
	int bus,const char*path,ipcbus_event_cb callback,void*userdata
){
	if(!path||!callback){errno=EINVAL;return -1;}
	return ipcbus_watch_property(bus,path,"Policy",callback,userdata);
}

int notification_client_set_dnd(
	int bus,const char*path,bool enabled,bool allow_critical
){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int saved;
	if(!path){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"enabled");
	ipcbus_write_bool(&writer,enabled);
	ipcbus_write_key(&writer,"allowCritical");
	ipcbus_write_bool(&writer,allow_critical);
	ipcbus_write_map_end(&writer);
	if(notification_call(bus,path,"SetDnd",&writer,&result)<0){
		saved=errno;
		ipcbus_result_release(bus,&result);
		errno=saved;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}

int notification_client_set_channel(
	int bus,const char*path,const notification_channel*channel
){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int saved;
	if(!path||!channel){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	notification_channel_write(&writer,channel);
	if(notification_call(bus,path,"SetChannel",&writer,&result)<0){
		saved=errno;
		ipcbus_result_release(bus,&result);
		errno=saved;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}

int notification_client_remove_channel(
	int bus,const char*path,const char*app,const char*category
){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int saved;
	if(!path||!app||!category||strlen(app)>NOTIFICATION_APP_MAX||
		strlen(category)>NOTIFICATION_CATEGORY_MAX){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"app");
	ipcbus_write_string(&writer,app);
	ipcbus_write_key(&writer,"category");
	ipcbus_write_string(&writer,category);
	ipcbus_write_map_end(&writer);
	if(notification_call(bus,path,"RemoveChannel",&writer,&result)<0){
		saved=errno;
		ipcbus_result_release(bus,&result);
		errno=saved;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}

int notification_client_watch(
	int bus,const char*path,ipcbus_event_cb callback,void*userdata
){
	if(!path||!callback){errno=EINVAL;return -1;}
	return ipcbus_subscribe(bus,path,"Changed",callback,userdata);
}
