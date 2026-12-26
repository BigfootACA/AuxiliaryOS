/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<gui/utf8.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

typedef struct wm_scene_task{
	uint64_t birth,frame;
	int32_t owner_pid;
	uint32_t id;
	int32_t x,y;
	uint32_t width,height;
	uint32_t layouts;
	wm_frame_snap snap;
	bool active,visible,stopped,minimized,maximized,resizable;
	char title[WINDOW_TITLE_MAX];
	char application[WINDOW_APPLICATION_ID_MAX];
}wm_scene_task;

struct wm_scene{
	uint32_t desktop,top,width,height;
	bool mobile,unframed,locked,lock_pending,truncated;
	size_t count;
	wm_scene_task tasks[WM_SCENE_TASK_MAX];
};

static void scene_int(ipcbus_writer*w,const char*key,int64_t n){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,n);
}

static void scene_bool(ipcbus_writer*w,const char*key,bool value){
	ipcbus_write_key(w,key);
	ipcbus_write_bool(w,value);
}

static void scene_string(ipcbus_writer*w,const char*key,const char*s){
	ipcbus_write_key(w,key);
	ipcbus_write_string(w,s);
}

static void scene_ref(ipcbus_writer*w,const wm_scene_task*t){
	if(!t){
		ipcbus_write_null(w);
		return;
	}
	ipcbus_write_map_begin(w);
	scene_int(w,"id",t->id);
	scene_int(w,"birth",(int64_t)t->birth);
	ipcbus_write_map_end(w);
}

static void scene_rect(ipcbus_writer*w,int32_t x,int32_t y,uint32_t width,uint32_t height){
	ipcbus_write_map_begin(w);
	scene_int(w,"x",x);
	scene_int(w,"y",y);
	scene_int(w,"width",width);
	scene_int(w,"height",height);
	ipcbus_write_map_end(w);
}

static void scene_title(char out[64],const char*title,size_t length){
	size_t from=0,to=0,used;
	uint32_t code;
	while(from<length&&to<63){
		if(gui_utf8_decode(title+from,length-from,&used,&code)<0){
			if(to>60)break;
			memcpy(out+to,"\xef\xbf\xbd",3);
			to+=3;
			from++;
		}else{
			if(used>63-to)break;
			memcpy(out+to,title+from,used);
			to+=used;
			from+=used;
		}
	}
}

bool wm_scene_task_window(const wm_state*state,const gui_window_manager_window*window){
	if(!window->birth||(window->flags&WINDOW_STATE_MANAGER)||wm_is_shell_chrome(window))return false;
	for(size_t i=0;i<state->transient_count;i++)
		if(state->transients[i].child.id==window->id&&
			state->transients[i].child.birth==window->birth)return false;
	for(size_t i=0;i<state->frame_count;i++)
		if(state->frames[i]&&state->frames[i]->frame_id==window->id)return false;
	return window->width&&window->height&&window->x>=INT32_MIN&&window->x<=INT32_MAX&&window->y>=INT32_MIN&&window->y<=INT32_MAX;
}

static void scene_insert(wm_scene*scene,const wm_scene_task*task){
	size_t i=0,limit=scene->count;
	if(scene->count==WM_SCENE_TASK_MAX){
		scene->truncated=true;
		limit--;
		if(scene->tasks[limit].active)limit--;
		if(!task->active&&scene->tasks[limit].birth<task->birth)return;
		memmove(&scene->tasks[limit],&scene->tasks[limit+1],(scene->count-limit-1)*sizeof(*task));
		limit=scene->count-1;
	}else scene->count++;
	while(i<limit&&scene->tasks[i].birth<task->birth)i++;
	memmove(&scene->tasks[i+1],&scene->tasks[i],(limit-i)*sizeof(*task));
	memcpy(&scene->tasks[i],task,sizeof(*task));
}

static int scene_collect(wm_state*state,wm_scene*scene){
	gui_window_manager_status status;
	gui_window_desktop desktop,latest;
	uint64_t bottom;
	uint32_t desk_bottom=0,layouts=0;
	if(gui_window_client_desktop_get(&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&desktop)<0)return -1;
	scene->desktop=desktop.id;
	scene->mobile=state->mobile_layout;
	scene->locked=state->locked;
	scene->lock_pending=state->output_locked&&!state->lock_id;
	if(scene->locked)return 0;
	if(state->mobile_layout){
		scene->top=state->status_h;
		bottom=(uint64_t)state->nav_h+state->ime_h;
	}else{
		wm_state_workarea(state,&scene->top,&desk_bottom);
		bottom=desk_bottom;
	}
	if(state->output_height>(uint64_t)scene->top+bottom){
		scene->width=state->output_width;
		scene->height=state->output_height-scene->top-(uint32_t)bottom;
	}
	if((scene->unframed=wm_tablet_unframed(state)))layouts=wm_tablet_layouts(state);
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	for(uint32_t i=0;i<status.window_count;i++){
		gui_window_manager_window window;
		wm_scene_task task;
		if(gui_window_client_manager_window(&state->manager,0,i,0,status.generation,&window)<0)return -1;
		if(window.desktop_id!=desktop.id||!wm_scene_task_window(state,&window))continue;
		memset(&task,0,sizeof(task));
		task.layouts=layouts;
		task.birth=window.birth;
		task.id=window.id;
		task.frame=window.frame;
		task.owner_pid=window.owner_pid;
		memcpy(task.application,window.application,sizeof(task.application));
		task.x=(int32_t)window.x;
		task.y=(int32_t)window.y;
		task.width=window.width;
		task.height=window.height;
		task.visible=(window.flags&WINDOW_STATE_VISIBLE)!=0;
		task.stopped=window.activity&&!window_activity_draws(window.activity);
		task.active=task.visible&&window.id==status.focused_id;
		task.resizable=true;
		if(!(window.capabilities&WINDOW_WINDOW_CAPABILITY_SPLIT))task.layouts&=~WM_SCENE_LAYOUT_SPLIT;
		if(!(window.capabilities&WINDOW_WINDOW_CAPABILITY_FLOAT))task.layouts&=~WM_SCENE_LAYOUT_FLOAT;
		for(size_t j=0;j<state->fullscreen_count;j++)
			if(state->fullscreen_refs[j].id==window.id&&
				state->fullscreen_refs[j].birth==window.birth)task.resizable=false;
		for(size_t j=0;j<state->frame_count;j++){
			const wm_frame*frame=state->frames[j];
			if(!frame||!frame->alive||frame->client_id!=window.id||frame->client_birth!=window.birth)continue;
			task.maximized=frame->maximized;
			task.minimized=frame->minimized;
			task.snap=frame->snap;
			break;
		}
		scene_title(task.title,window.title,strnlen(window.title,sizeof(window.title)));
		scene_insert(scene,&task);
	}
	if(gui_window_client_desktop_get(&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&latest)<0)return -1;
	if(latest.id!=desktop.id){errno=EAGAIN;return -1;}
	return 0;
}

static const char*scene_placement(const wm_scene_task*task){
	if(task->snap==WM_FRAME_SNAP_LEFT)return "left";
	if(task->snap==WM_FRAME_SNAP_RIGHT)return "right";
	if(task->maximized)return "maximized";
	return "normal";
}

static void scene_write(ipcbus_writer*w,const wm_scene*scene,uint64_t epoch,uint64_t rev){
	const wm_scene_task*active=NULL;
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	scene_int(w,"epoch",(int64_t)epoch);
	scene_int(w,"rev",(int64_t)rev);
	scene_int(w,"desktop",scene->desktop);
	scene_string(w,"policy",scene->mobile?"mobile":"desktop");
	scene_string(w,"mode","single");
	ipcbus_write_key(w,"workarea");
	if(scene->width&&scene->height)scene_rect(w,0,(int32_t)scene->top,scene->width,scene->height);
	else ipcbus_write_null(w);
	for(size_t i=0;i<scene->count;i++)if(scene->tasks[i].active)active=&scene->tasks[i];
	ipcbus_write_key(w,"active");
	scene_ref(w,active);
	ipcbus_write_key(w,"split");
	ipcbus_write_null(w);
	ipcbus_write_key(w,"float");
	ipcbus_write_null(w);
	ipcbus_write_key(w,"tasks");
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<scene->count;i++){
		const wm_scene_task*t=&scene->tasks[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"ref");
		scene_ref(w,t);
		scene_string(w,"title",t->title);
		scene_string(w,"application",t->application);
		scene_int(w,"pid",t->owner_pid);
		scene_int(w,"frame",(int64_t)t->frame);
		scene_string(w,"placement",scene_placement(t));
		scene_bool(w,"visible",t->visible);
		if(t->stopped)scene_bool(w,"stopped",true);
		scene_bool(w,"minimized",t->minimized);
		scene_bool(w,"resizable",t->resizable);
		if(scene->unframed)scene_int(w,"layouts",t->layouts);
		ipcbus_write_key(w,"rect");
		scene_rect(w,t->x,t->y,t->width,t->height);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	scene_bool(w,"locked",scene->locked);
	scene_bool(w,"lockPending",scene->lock_pending);
	scene_bool(w,"truncated",scene->truncated);
	ipcbus_write_map_end(w);
}

int wm_scene_open(wm_state*state){
	ipcbus_writer writer;
	if(!(state->scene=calloc(2,sizeof(*state->scene))))return -1;
	state->scene->locked=true;
	state->scene->mobile=state->mobile_layout;
	state->scene_epoch=ipcbus_bus_id(state->bus);
	if(!state->scene_epoch||state->scene_epoch>INT64_MAX){errno=EOVERFLOW;return -1;}
	state->scene_rev=1;
	scene_write(&writer,state->scene,state->scene_epoch,state->scene_rev);
	state->scene_property=ipcbus_create_property_writer(
		state->bus,state->bus_path,"Scene",IPCBUS_PROP_READONLY,&writer,NULL,NULL
	);
	ipcbus_writer_fini(&writer);
	state->scene_dirty=true;
	return state->scene_property<0?-1:0;
}

/* Whether a window is up in latest that was not in old. */
static bool scene_shows(const wm_scene*old,const wm_scene*latest){
	for(size_t i=0;i<latest->count;i++){
		const wm_scene_task*task=&latest->tasks[i];
		bool was=false;
		if(!task->visible)continue;
		for(size_t j=0;j<old->count&&!was;j++)
			was=old->tasks[j].visible&&old->tasks[j].id==task->id&&old->tasks[j].birth==task->birth;
		if(!was)return true;
	}
	return false;
}

int wm_scene_known(wm_state*state,uint64_t rev){
	if(!state->scene){errno=EAGAIN;return -1;}
	if(rev<state->scene_shown_rev||rev>state->scene_rev)goto stale;
	/* One that came up a moment ago need not be in the Scene yet. */
	memset(state->scene+1,0,sizeof(*state->scene));
	if(scene_collect(state,state->scene+1)<0)return -1;
	if(!scene_shows(state->scene,state->scene+1))return 0;
stale:
	errno=ESTALE;
	return -1;
}

int wm_scene_publish(wm_state*state){
	wm_scene*scene;
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int error;
	if(!state->scene_dirty||!state->scene)return 0;
	scene=state->scene+1;
	memset(scene,0,sizeof(*scene));
	if(scene_collect(state,scene)<0)return -1;
	if(!memcmp(state->scene,scene,sizeof(*scene))){
		state->scene_dirty=false;
		return 0;
	}
	if(state->scene_rev>=INT64_MAX){errno=EOVERFLOW;return -1;}
	scene_write(&writer,scene,state->scene_epoch,state->scene_rev+1);
	error=ipcbus_writer_finish(&writer,&data,&length);
	if(!error&&length>WM_SCENE_LIMIT)error=E2BIG;
	if(!error&&ipcbus_property_set_writer(state->scene_property,&writer)<0)error=errno;
	ipcbus_writer_fini(&writer);
	if(error){errno=error;return -1;}
	if(scene->lock_pending!=state->scene->lock_pending)state->changes|=WM_CHANGE_LOCK;
	state->scene_rev++;
	if(scene_shows(state->scene,scene))state->scene_shown_rev=state->scene_rev;
	memcpy(state->scene,scene,sizeof(*scene));
	state->scene_dirty=false;
	state->changes|=WM_CHANGE_SCENE;
	return 0;
}
