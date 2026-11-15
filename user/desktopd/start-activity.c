/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"activity-internal.h"
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>

#define DESKTOP_TASK_MAX 32U
#define DESKTOP_DEFAULT_MAX 32U

struct gui_activity_task{
	uint64_t id;
	char component[GUI_INTENT_COMPONENT_MAX];
	char package[GUI_INTENT_ID_MAX];
	char owner[GUI_INTENT_ID_MAX];
	uint32_t user;
	uint64_t generation;
	bool live;
};

struct gui_intent_default{
	uint32_t user;
	char action[GUI_INTENT_ACTION_MAX];
	char mime[GUI_INTENT_MIME_MAX];
	char scheme[32];
	char component[GUI_INTENT_COMPONENT_MAX];
	char permission[GUI_INTENT_PERMISSION_MAX];
	uint64_t generation;
};

struct gui_activity_session{
	struct gui_activity_task tasks[DESKTOP_TASK_MAX];
	size_t task_count;
	struct gui_intent_default defaults[DESKTOP_DEFAULT_MAX];
	size_t default_count;
	uint64_t next_task;
	uint64_t next_operation;
	gui_intent_policy policy;
	void*policy_opaque;
};

static void fold_copy(char*out,size_t size,const char*text){
	strlcpy(out,text?text:"",size);
	for(char*p=out;*p;p++)if(*p>='A'&&*p<='Z')*p=(char)(*p-'A'+'a');
}

static void deny(gui_activity_launch*out,int error){
	if(!out)return;
	memset(out,0,sizeof(*out));
	strlcpy(out->result,"denied",sizeof(out->result));
	out->error=error;
}

gui_activity_session*desktop_activity_session_create(void){
	gui_activity_session*session=calloc(1,sizeof(*session));
	if(!session)return NULL;
	session->next_task=1;
	session->next_operation=1;
	return session;
}

void desktop_activity_session_destroy(gui_activity_session*session){free(session);}

void desktop_activity_set_policy(gui_activity_session*session,gui_intent_policy policy,void*opaque){
	if(!session)return;
	session->policy=policy;
	session->policy_opaque=opaque;
}

static const gui_intent_candidate*find_candidate(const gui_intent_candidate*candidates,size_t count,const char*component){
	for(size_t i=0;i<count;i++)if(!strcmp(candidates[i].component,component))return &candidates[i];
	return NULL;
}

static struct gui_intent_default*find_default(gui_activity_session*session,uint32_t user,
	const char*action,const char*mime,const char*scheme
){
	char folded_mime[GUI_INTENT_MIME_MAX],folded_scheme[32];
	fold_copy(folded_mime,sizeof(folded_mime),mime);
	fold_copy(folded_scheme,sizeof(folded_scheme),scheme);
	for(size_t i=0;i<session->default_count;i++){
		struct gui_intent_default*item=&session->defaults[i];
		if(item->user==user&&!strcmp(item->action,action)&&!strcmp(item->mime,folded_mime)&&
			!strcmp(item->scheme,folded_scheme))return item;
	}
	return NULL;
}

int desktop_set_intent_default(
	gui_activity_session*session,const gui_activity_catalog*catalog,
	uint32_t user,const char*action,const char*mime,const char*scheme,const char*component
){
	gui_intent*probe;
	gui_intent_candidate*candidates;
	struct gui_intent_default*slot;
	const gui_intent_candidate*chosen;
	const gui_activity_record*activity;
	size_t count=0;
	int result=-1;
	if(!session||!catalog||!action||!action[0]||!component||!component[0]){errno=EINVAL;return -1;}
	if(!(probe=calloc(1,sizeof(*probe)))||!(candidates=calloc(8,sizeof(*candidates)))){
		free(probe);return -1;
	}
	if(strlcpy(probe->action,action,sizeof(probe->action))>=sizeof(probe->action)){errno=ENAMETOOLONG;goto done;}
	if(mime&&strlcpy(probe->type,mime,sizeof(probe->type))>=sizeof(probe->type)){errno=ENAMETOOLONG;goto done;}
	if(scheme&&scheme[0]&&snprintf(probe->data,sizeof(probe->data),"%s:///",scheme)>=(int)sizeof(probe->data)){
		errno=ENAMETOOLONG;goto done;
	}
	if(gui_intent_match_for_default(catalog,user,probe,candidates,8,&count)<0)goto done;
	if(!(chosen=find_candidate(candidates,count,component))){errno=ENOENT;goto done;}
	activity=NULL;
	for(size_t i=0;catalog->items&&i<catalog->count;i++){
		const gui_activity_record*item=&catalog->items[i];
		if(!item->removed&&item->user==user&&!strcmp(item->component,chosen->component)){
			activity=item;break;
		}
	}
	if(!activity||!activity->exported||activity->user!=user||chosen->user!=user){
		errno=EPERM;goto done;
	}
	slot=find_default(session,user,action,mime,scheme);
	if(!slot){
		if(session->default_count>=DESKTOP_DEFAULT_MAX){errno=E2BIG;goto done;}
		slot=&session->defaults[session->default_count++];
	}
	memset(slot,0,sizeof(*slot));
	slot->user=user;
	strlcpy(slot->action,probe->action,sizeof(slot->action));
	fold_copy(slot->mime,sizeof(slot->mime),probe->type);
	if(scheme)fold_copy(slot->scheme,sizeof(slot->scheme),scheme);
	strlcpy(slot->component,chosen->component,sizeof(slot->component));
	strlcpy(slot->permission,chosen->permission,sizeof(slot->permission));
	slot->generation=chosen->generation;
	result=0;
done:
	free(candidates);free(probe);
	return result;
}

int desktop_clear_intent_default(gui_activity_session*session,uint32_t user,
	const char*action,const char*mime,const char*scheme
){
	struct gui_intent_default*slot;
	size_t index;
	if(!session||!action){errno=EINVAL;return -1;}
	slot=find_default(session,user,action,mime,scheme);
	if(!slot){errno=ENOENT;return -1;}
	index=(size_t)(slot-session->defaults);
	memmove(slot,slot+1,(session->default_count-index-1)*sizeof(*slot));
	session->default_count--;
	return 0;
}

static bool reuses_task(const char*mode){
	return !strcmp(mode,"singleTop")||!strcmp(mode,"singleTask");
}

static struct gui_activity_task*find_task(gui_activity_session*session,uint64_t id){
	for(size_t i=0;i<session->task_count;i++)
		if(session->tasks[i].live&&session->tasks[i].id==id)return &session->tasks[i];
	return NULL;
}

static struct gui_activity_task*find_component(gui_activity_session*session,uint32_t user,
	const char*component,uint64_t generation
){
	for(size_t i=0;i<session->task_count;i++){
		struct gui_activity_task*task=&session->tasks[i];
		if(task->live&&task->user==user&&task->generation==generation&&!strcmp(task->component,component))return task;
	}
	return NULL;
}

static size_t package_tasks(const gui_activity_session*session,uint32_t user,const char*package){
	size_t count=0;
	for(size_t i=0;i<session->task_count;i++){
		const struct gui_activity_task*task=&session->tasks[i];
		if(task->live&&task->user==user&&!strcmp(task->package,package))count++;
	}
	return count;
}

static struct gui_activity_task*allocate_task(gui_activity_session*session,const gui_intent_caller*caller,
	const gui_intent_candidate*chosen
){
	struct gui_activity_task*task=NULL;
	if(!session->next_task){errno=EAGAIN;return NULL;}
	if(session->task_count<DESKTOP_TASK_MAX)
		task=&session->tasks[session->task_count++];
	else{
		/* The WM owns the actual windows. Keep the launch identity table
		 * bounded by retiring its oldest bookkeeping slot instead of making
		 * every later launch fail permanently. A stale task hint then gets
		 * ENOENT and cannot address the replacement slot. */
		size_t oldest=0;
		for(size_t i=1;i<session->task_count;i++)
			if(session->tasks[i].id<session->tasks[oldest].id)oldest=i;
		task=&session->tasks[oldest];
	}
	memset(task,0,sizeof(*task));
	task->id=session->next_task++;
	task->live=true;
	task->user=caller->user;
	task->generation=chosen->generation;
	strlcpy(task->component,chosen->component,sizeof(task->component));
	strlcpy(task->package,chosen->package,sizeof(task->package));
	strlcpy(task->owner,caller->auth.package,sizeof(task->owner));
	return task;
}

static int place(gui_activity_session*session,const gui_intent_caller*caller,const gui_intent_candidate*chosen,
	bool new_instance,uint64_t task_hint,gui_activity_launch*out
){
	struct gui_activity_task*task=NULL;
	if(task_hint&&new_instance){errno=EINVAL;return -1;}
	if(!session->next_operation){errno=EOVERFLOW;return -1;}
	if(task_hint){
		task=find_task(session,task_hint);
		if(!task){errno=ENOENT;return -1;}
		if(task->user!=caller->user||strcmp(task->owner,caller->auth.package)||strcmp(task->package,chosen->package)){
			errno=EPERM;return -1;
		}
		if(reuses_task(chosen->launch_mode)){
			struct gui_activity_task*existing=find_component(session,caller->user,chosen->component,chosen->generation);
			if(existing&&existing->id!=task->id){errno=EEXIST;return -1;}
		}
		strlcpy(task->component,chosen->component,sizeof(task->component));
		task->generation=chosen->generation;
	}else if(!new_instance&&reuses_task(chosen->launch_mode)){
		task=find_component(session,caller->user,chosen->component,chosen->generation);
	}
	if(!task){
		if(chosen->instance_limit&&package_tasks(session,caller->user,chosen->package)>=chosen->instance_limit){
			errno=EEXIST;return -1;
		}
		if(!(task=allocate_task(session,caller,chosen)))return -1;
	}
	memset(out,0,sizeof(*out));
	out->operation=session->next_operation++;
	out->task=task->id;
	out->generation=chosen->generation;
	strlcpy(out->result,"started",sizeof(out->result));
	strlcpy(out->component,chosen->component,sizeof(out->component));
	return 0;
}

int desktop_start_activity(
	gui_activity_catalog*catalog,gui_activity_session*session,
	const gui_intent_caller*caller,const gui_intent*intent,
	bool new_instance,uint64_t task_hint,
	gui_intent_candidate*candidates,size_t capacity,gui_activity_launch*out
){
	const gui_intent_candidate*chosen;
	struct gui_intent_default*slot;
	const char*scheme=NULL;
	size_t count=0;
	char scheme_buf[32];
	if(!catalog||!session||!caller||!intent||!out){errno=EINVAL;return -1;}
	memset(out,0,sizeof(*out));
	if(gui_intent_resolve(catalog,caller,intent,session->policy,session->policy_opaque,
		candidates,capacity,&count)<0){
		deny(out,errno);return -1;
	}
	if(!count){errno=ENOENT;deny(out,ENOENT);return -1;}
	out->candidate_count=count;
	if(count==1)chosen=&candidates[0];
	else{
		const char*mark=strchr(intent->data,':');
		scheme_buf[0]=0;
		if(intent->data[0]=='/')scheme="file";
		else if(mark&&mark!=intent->data&&(size_t)(mark-intent->data)<sizeof(scheme_buf)){
			memcpy(scheme_buf,intent->data,(size_t)(mark-intent->data));
			scheme_buf[mark-intent->data]=0;
			for(char*p=scheme_buf;*p;p++)if(*p>='A'&&*p<='Z')*p=(char)(*p-'A'+'a');
			scheme=scheme_buf;
		}
		slot=find_default(session,caller->user,intent->action,intent->type,scheme);
		chosen=slot?find_candidate(candidates,count,slot->component):NULL;
		if(chosen&&(chosen->generation!=slot->generation||strcmp(chosen->permission,slot->permission)))chosen=NULL;
		if(!chosen){
			if(!session->next_operation){errno=EOVERFLOW;deny(out,EOVERFLOW);return -1;}
			out->operation=session->next_operation++;
			strlcpy(out->result,"chooser",sizeof(out->result));
			return 0;
		}
	}
	if(place(session,caller,chosen,new_instance,task_hint,out)<0){deny(out,errno);return -1;}
	out->candidate_count=count;
	return 0;
}

int desktop_activity_task_read(const gui_activity_session*session,uint64_t id,uint32_t*user,
	char*owner,size_t owner_size,char*component,size_t component_size
){
	const struct gui_activity_task*task;
	if(!session||!id){errno=EINVAL;return -1;}
	for(size_t i=0;i<session->task_count;i++){
		task=&session->tasks[i];
		if(!task->live||task->id!=id)continue;
		if(user)*user=task->user;
		if(owner&&strlcpy(owner,task->owner,owner_size)>=owner_size){errno=ENAMETOOLONG;return -1;}
		if(component&&strlcpy(component,task->component,component_size)>=component_size){errno=ENAMETOOLONG;return -1;}
		return 0;
	}
	errno=ENOENT;
	return -1;
}
