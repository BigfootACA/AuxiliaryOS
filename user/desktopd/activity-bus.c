/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"activity-internal.h"
#include<gui/wm-protocol.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

#define DESKTOP_PKGD_PATH "/system/pkgd"
#define DESKTOP_USER_INTERACTION_MS 5000U
#define DESKTOP_DEFAULT_USER 1U

static int view_text(ipcbus_view map,const char*key,char*out,size_t size,bool required){
	ipcbus_view value=ipcbus_view_get(map,key);
	const char*text;
	size_t length;
	if(!value.at){
		if(required){errno=EINVAL;return -1;}
		out[0]=0;
		return 0;
	}
	if(!(text=ipcbus_view_string(value,&length))||length>=size||memchr(text,0,length)){
		errno=EINVAL;
		return -1;
	}
	memcpy(out,text,length);
	out[length]=0;
	return 0;
}

static int parse_intent(ipcbus_view request,gui_intent*intent,void**extras,bool*new_instance,uint64_t*task){
	ipcbus_view value=ipcbus_view_get(request,"intent"),field;
	const void*blob;
	const char*text;
	int64_t number;
	size_t length;
	memset(intent,0,sizeof(*intent));
	*extras=NULL;
	*new_instance=false;
	*task=0;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(view_text(value,"action",intent->action,sizeof(intent->action),true)<0||
	   view_text(value,"type",intent->type,sizeof(intent->type),false)<0||
	   view_text(value,"data",intent->data,sizeof(intent->data),false)<0||
	   view_text(value,"package",intent->package,sizeof(intent->package),false)<0||
	   view_text(value,"component",intent->component,sizeof(intent->component),false)<0)return -1;
	field=ipcbus_view_get(value,"categories");
	if(field.at){
		if(ipcbus_view_type(field)!=IPCBUS_TYPE_ARRAY){errno=EINVAL;return -1;}
		intent->category_count=ipcbus_view_count(field);
		if(intent->category_count>GUI_INTENT_CATEGORY_MAX){errno=E2BIG;return -1;}
		for(size_t i=0;i<intent->category_count;i++){
			text=ipcbus_view_string(ipcbus_view_at(field,i),&length);
			if(!text||length>=GUI_INTENT_ACTION_MAX||memchr(text,0,length)){errno=EINVAL;return -1;}
			memcpy(intent->categories[i],text,length);
			intent->categories[i][length]=0;
		}
	}
	field=ipcbus_view_get(value,"extras");
	if(field.at){
		if(!(blob=ipcbus_view_blob(field,&length))||!length||length>GUI_INTENT_EXTRAS_MAX){
			errno=EINVAL;
			return -1;
		}
		if(!(*extras=malloc(length)))return -1;
		memcpy(*extras,blob,length);
		intent->extras=*extras;
		intent->extras_len=length;
	}
	field=ipcbus_view_get(request,"newInstance");
	if(field.at&&!ipcbus_view_bool(field,new_instance)){errno=EINVAL;goto fail;}
	field=ipcbus_view_get(request,"task");
	if(field.at){
		if(!ipcbus_view_int(field,&number)||number<0){errno=EINVAL;goto fail;}
		*task=(uint64_t)number;
	}
	return 0;
fail:
	free(*extras);
	*extras=NULL;
	return -1;
}

static int32_t start_activity(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	struct desktop_activity_bus*activity=opaque;
	struct desktop_activity_identity*identity=NULL;
	struct gui_intent_caller*caller=NULL;
	gui_intent*intent=NULL;
	gui_intent_candidate*candidates=NULL;
	gui_activity_launch result;
	ipcbus_writer writer;
	void*extras;
	bool new_instance;
	uint64_t task;
	int32_t status;
	(void)bus;
	if((message->flags&IPCBUS_MSGF_NOREPLY)||ipcbus_view_type(message->value)!=IPCBUS_TYPE_MAP)
		return -EINVAL;
	if(!(intent=calloc(1,sizeof(*intent))))return -ENOMEM;
	if(parse_intent(message->value,intent,&extras,&new_instance,&task)<0){free(intent);return -errno;}
	if(!(identity=calloc(1,sizeof(*identity)))||!(caller=calloc(1,sizeof(*caller)))||
	   !(candidates=calloc(GUI_ACTIVITY_CATALOG_MAX,sizeof(*candidates)))){
		status=-ENOMEM;
		goto done;
	}
	if(!activity->identity||activity->identity(activity->opaque,message->uid,
		DESKTOP_DEFAULT_USER,identity)<0){
		status=-(errno?errno:EPERM);
		goto done;
	}
	if(!identity->package[0]||strnlen(identity->package,sizeof(identity->package))>=sizeof(identity->package)||
	   identity->permission_count>DESKTOP_IDENTITY_PERMISSION_MAX||
	   identity->uri_grant_count>DESKTOP_IDENTITY_URI_GRANT_MAX){
		status=-EPERM;
		goto done;
	}
	caller->uid=message->uid;
	/* pkgd currently exposes one desktop catalog user; runtime UIDs are not
	 * catalog user IDs and must never be compared directly with one. */
	caller->user=DESKTOP_DEFAULT_USER;
	caller->auth=*identity;
	caller->background=true;
	caller->user_interaction=false;
	if(activity->state)(void)activity->state(
		activity->opaque,message->tgid,&caller->background,&caller->user_interaction
	);
	if(desktop_start_activity(
		activity->catalog,activity->session,caller,intent,new_instance,task,
		candidates,GUI_ACTIVITY_CATALOG_MAX,&result
	)<0){
		status=-(result.error?result.error:errno);
		goto done;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"operation");ipcbus_write_int(&writer,(int64_t)result.operation);
	ipcbus_write_key(&writer,"task");ipcbus_write_int(&writer,(int64_t)result.task);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,(int64_t)result.generation);
	ipcbus_write_key(&writer,"result");ipcbus_write_string(&writer,result.result);
	ipcbus_write_key(&writer,"component");ipcbus_write_string(&writer,result.component);
	ipcbus_write_key(&writer,"candidateCount");ipcbus_write_int(&writer,(int64_t)result.candidate_count);
	ipcbus_write_map_end(&writer);
	status=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
done:
	free(candidates);
	free(caller);
	free(identity);
	free(intent);
	free(extras);
	return status;
}

int desktop_activity_pkgd_identity(
	void*opaque,uid_t uid,uint32_t user,struct desktop_activity_identity*identity
){
	int bus=*(int*)opaque;
	ipcbus_writer writer;
	ipcbus_result answer={.timeout_ms=2000};
	ipcbus_view value,permissions,grants;
	const char*text;
	size_t length;
	int status,result=-1;
	(void)user;
	memset(identity,0,sizeof(*identity));
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,(int64_t)uid);
	ipcbus_write_map_end(&writer);
	status=ipcbus_call_method_writer(bus,DESKTOP_PKGD_PATH,"QueryIdentity",&writer,&answer);
	ipcbus_writer_fini(&writer);
	if(status<0)return -1;
	if(answer.status<0){errno=-answer.status;goto done;}
	value=answer.value;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;goto done;}
	text=ipcbus_view_string(ipcbus_view_get(value,"id"),&length);
	if(!text||!length||length>=sizeof(identity->package)||memchr(text,0,length)){errno=EINVAL;goto done;}
	memcpy(identity->package,text,length);
	identity->package[length]=0;
	permissions=ipcbus_view_get(value,"permissions");
	if(permissions.at){
		if(ipcbus_view_type(permissions)!=IPCBUS_TYPE_ARRAY){errno=EINVAL;goto done;}
		identity->permission_count=ipcbus_view_count(permissions);
		if(identity->permission_count>DESKTOP_IDENTITY_PERMISSION_MAX){errno=E2BIG;goto done;}
		for(size_t i=0;i<identity->permission_count;i++){
			text=ipcbus_view_string(ipcbus_view_at(permissions,i),&length);
			if(!text||!length||length>=GUI_INTENT_PERMISSION_MAX||memchr(text,0,length)){
				errno=EINVAL;
				goto done;
			}
			memcpy(identity->permissions[i],text,length);
			identity->permissions[i][length]=0;
		}
	}
	grants=ipcbus_view_get(value,"uriGrants");
	if(grants.at){
		if(ipcbus_view_type(grants)!=IPCBUS_TYPE_ARRAY){errno=EINVAL;goto done;}
		identity->uri_grant_count=ipcbus_view_count(grants);
		if(identity->uri_grant_count>DESKTOP_IDENTITY_URI_GRANT_MAX){errno=E2BIG;goto done;}
		for(size_t i=0;i<identity->uri_grant_count;i++){
			text=ipcbus_view_string(ipcbus_view_at(grants,i),&length);
			if(!text||!length||length>=GUI_INTENT_URI_MAX||memchr(text,0,length)){errno=EINVAL;goto done;}
			memcpy(identity->uri_grants[i],text,length);
			identity->uri_grants[i][length]=0;
		}
	}
	result=0;
done:
	ipcbus_result_release(bus,&answer);
	return result;
}

static uint64_t monotonic_ms(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0||time.tv_sec<0||
	   (uint64_t)time.tv_sec>UINT64_MAX/1000)return 0;
	return (uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
}

static void desktop_activity_wm_property_clear(desktop_activity_wm_property*property){
	free(property->data);
	property->data=NULL;
	property->size=0;
}

static void desktop_activity_wm_property_set(
	desktop_activity_wm_property*property,ipcbus_view value
){
	size_t size=ipcbus_view_size(value);
	uint8_t*data=NULL;
	if(value.at&&size&&(data=malloc(size)))memcpy(data,value.at,size);
	desktop_activity_wm_property_clear(property);
	property->data=data;
	property->size=data?size:0;
}

/* A message of an exact watch does not name its property: each has a callback. */
static void desktop_activity_wm_update(
	desktop_activity_wm_cache*cache,desktop_activity_wm_property*property,const ipcbus_message*message
){
	if(message->type==IPCBUS_MSG_LOST){
		desktop_activity_wm_property_clear(&cache->activity);
		desktop_activity_wm_property_clear(&cache->scene);
		cache->resubscribe=true;
		return;
	}
	if(message->type==IPCBUS_MSG_CHANGED)
		desktop_activity_wm_property_set(property,message->value);
	else if(message->type==IPCBUS_MSG_HANGUP)
		desktop_activity_wm_property_clear(property);
}

static void desktop_activity_wm_activity_changed(
	int bus,int subscription,const ipcbus_message*message,void*opaque
){
	desktop_activity_wm_cache*cache=opaque;
	(void)bus;
	(void)subscription;
	if(cache&&message)desktop_activity_wm_update(cache,&cache->activity,message);
}

static void desktop_activity_wm_scene_changed(
	int bus,int subscription,const ipcbus_message*message,void*opaque
){
	desktop_activity_wm_cache*cache=opaque;
	(void)bus;
	(void)subscription;
	if(cache&&message)desktop_activity_wm_update(cache,&cache->scene,message);
}

static void desktop_activity_wm_watch(desktop_activity_wm_cache*cache){
	int old_activity=cache->activity_watch;
	int old_scene=cache->scene_watch;
	int activity,scene;
	cache->activity_watch=-1;
	cache->scene_watch=-1;
	cache->resubscribe=false;
	if(old_activity>=0)(void)ipcbus_close(old_activity);
	if(old_scene>=0)(void)ipcbus_close(old_scene);
	activity=ipcbus_watch_property(
		cache->bus,WM_BUS_PATH,"Activity",desktop_activity_wm_activity_changed,cache
	);
	scene=ipcbus_watch_property(
		cache->bus,WM_BUS_PATH,"Scene",desktop_activity_wm_scene_changed,cache
	);
	if(activity<0||scene<0){
		if(activity>=0)(void)ipcbus_close(activity);
		if(scene>=0)(void)ipcbus_close(scene);
		cache->resubscribe=true;
		return;
	}
	cache->activity_watch=activity;
	cache->scene_watch=scene;
}

int desktop_activity_wm_cache_open(desktop_activity_wm_cache*cache,int bus){
	if(!cache||bus<0){errno=EINVAL;return -1;}
	*cache=(desktop_activity_wm_cache){
		.bus=bus,.activity_watch=-1,.scene_watch=-1
	};
	desktop_activity_wm_watch(cache);
	return 0;
}

void desktop_activity_wm_cache_close(desktop_activity_wm_cache*cache){
	if(!cache)return;
	if(cache->activity_watch>=0)(void)ipcbus_close(cache->activity_watch);
	if(cache->scene_watch>=0)(void)ipcbus_close(cache->scene_watch);
	desktop_activity_wm_property_clear(&cache->activity);
	desktop_activity_wm_property_clear(&cache->scene);
	*cache=(desktop_activity_wm_cache){
		.bus=-1,.activity_watch=-1,.scene_watch=-1
	};
}

/*
 * The manager owns both facts: which visible window has the caller's process
 * as owner, and when input last reached the seat. The property watcher keeps
 * a local snapshot so handling an activity request never waits on the manager.
 * Missing or malformed state leaves the caller in the background.
 */
int desktop_activity_wm_state(
	void*opaque,pid_t tgid,bool*background,bool*user_interaction
){
	desktop_activity_wm_cache*cache=opaque;
	ipcbus_view activity,windows,field,window;
	int64_t timestamp,events,pid,active_id;
	uint64_t now;
	bool focused=false,visible=false,recent=false;
	if(!cache||!background||!user_interaction){errno=EINVAL;return -1;}
	*background=true;
	*user_interaction=false;
	if(cache->resubscribe)desktop_activity_wm_watch(cache);
	if(!cache->activity.data||!cache->scene.data)return 0;
	activity=ipcbus_view_root(cache->activity.data,cache->activity.size,NULL);
	windows=ipcbus_view_root(cache->scene.data,cache->scene.size,NULL);
	field=ipcbus_view_get(activity,"timestamp");
	if(!ipcbus_view_int(field,&timestamp)||timestamp<0||
	   !ipcbus_view_int(ipcbus_view_get(activity,"events"),&events)||events<=0)return 0;
	now=monotonic_ms();
	recent=now&&(uint64_t)timestamp<=now&&
		now-(uint64_t)timestamp<DESKTOP_USER_INTERACTION_MS;
	if(ipcbus_view_type(windows)!=IPCBUS_TYPE_MAP||
	   !ipcbus_view_int(ipcbus_view_get(windows,"active"),&active_id)){
		ipcbus_view active=ipcbus_view_get(windows,"active");
		if(ipcbus_view_type(active)!=IPCBUS_TYPE_MAP||
		   !ipcbus_view_int(ipcbus_view_get(active,"id"),&active_id))return 0;
	}
	ipcbus_view tasks=ipcbus_view_get(windows,"tasks");
	if(ipcbus_view_type(tasks)!=IPCBUS_TYPE_ARRAY)return 0;
	for(size_t i=0;i<ipcbus_view_count(tasks);i++){
		window=ipcbus_view_at(tasks,i);
		bool task_visible=false;
		if(!ipcbus_view_int(ipcbus_view_get(window,"pid"),&pid)||pid!=tgid||
		   !ipcbus_view_bool(ipcbus_view_get(window,"visible"),&task_visible))continue;
		if(task_visible)visible=true;
		int64_t id;
		if(task_visible&&ipcbus_view_int(ipcbus_view_get(window,"ref"),&id))
			focused|=id==active_id;
		else{
			ipcbus_view ref=ipcbus_view_get(window,"ref");
			if(ipcbus_view_type(ref)==IPCBUS_TYPE_MAP&&
			   ipcbus_view_int(ipcbus_view_get(ref,"id"),&id))
				focused|=task_visible&&id==active_id;
		}
	}
	*background=!visible;
	*user_interaction=visible&&focused&&recent;
	return 0;
}

int desktop_activity_bus_open(
	struct desktop_activity_bus*activity,int bus,const char*path,
	gui_activity_catalog*catalog,gui_activity_session*session,
	desktop_activity_identity_cb identity,desktop_activity_state_cb state,void*opaque
){
	if(!activity||bus<0||!path||!catalog||!session||!identity||!state){errno=EINVAL;return -1;}
	memset(activity,0,sizeof(*activity));
	activity->method=-1;
	activity->catalog=catalog;
	activity->session=session;
	activity->identity=identity;
	activity->state=state;
	activity->opaque=opaque;
	if((activity->method=ipcbus_create_method(bus,path,"StartActivity",start_activity,activity))<0){
		activity->method=-1;
		return -1;
	}
	if(ipcbus_chmod(activity->method,0555)<0){
		int saved=errno;
		(void)ipcbus_close(activity->method);
		activity->method=-1;
		errno=saved;
		return -1;
	}
	return 0;
}

void desktop_activity_bus_close(struct desktop_activity_bus*activity){
	if(!activity)return;
	if(activity->method>=0)(void)ipcbus_close(activity->method);
	activity->method=-1;
}
