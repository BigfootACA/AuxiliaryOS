/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../wm-private.h"
#include<gui/bus.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

extern int wm_test_scene_ipc(unsigned output);
extern int wm_test_scene_shell(unsigned output);
extern int wm_test_scene_first_frame(unsigned output);
extern int wm_test_scene_frames(unsigned output);

static int scene_ipc_window(gui_window_client*client,unsigned output,uint32_t requested,const char*title,gui_window_info*info){
	gui_window_create_options options={
		.flags=WINDOW_CREATE_VISIBLE,
		.id=requested,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=192,
		.height=112,
		.format=WINDOW_FORMAT_ARGB8888,
		.opacity=255,
	};
	if(!gui_window_client_is_open(client)&&gui_window_client_open(client,output)<0)return -1;
	if(gui_window_client_create(client,&options,NULL)<0||
		gui_window_client_set_title(client,title)<0||gui_window_client_get_info(client,info)<0)return -1;
	return 0;
}

static bool scene_ipc_denied(int result){
	return result<0&&(errno==EACCES||errno==EPERM);
}

static bool scene_ipc_denied_at(const char*name,int result){
	if(scene_ipc_denied(result))return true;
	fprintf(stderr,"splitwin IPC denied %s: result=%d errno=%s\n",name,result,strerror(errno));
	return false;
}

static bool scene_ipc_stale_at(const char*name,int result){
	if(result<0&&errno==ESTALE)return true;
	fprintf(stderr,"splitwin stale %s: result=%d errno=%s\n",name,result,strerror(errno));
	return false;
}

static void scene_changed(int bus,int handle,const ipcbus_message*message,void*opaque);

/* An App reads what it lays itself out by, and nothing of other windows or of the user's input. */
static bool scene_ipc_app_reads(const char*path){
	static const struct{const char*name;bool allowed;}properties[]={
		{"Workarea",true},{"SafeArea",true},
		{"Scene",false},{"Activity",false},{"ImeStatus",false},{"NavigationState",false},
	};
	for(size_t index=0;index<ARRAY_SIZE(properties);index++){
		ipcbus_result result={0};
		int r=ipcbus_read_property(gui_bus(),path,properties[index].name,&result);
		bool good=properties[index].allowed?!r&&result.status>=0:
			r<0?scene_ipc_denied(r):result.status==-EACCES||result.status==-EPERM;
		if(!r)ipcbus_result_release(gui_bus(),&result);
		if(!good){
			fprintf(stderr,"splitwin IPC App read %s: result=%d\n",properties[index].name,r);
			return false;
		}
	}
	return scene_ipc_denied_at("HandheldLifecycle",ipcbus_subscribe(gui_bus(),path,"HandheldLifecycle",scene_changed,NULL));
}

/* Exercise the kernel check even when libc rejects an inherited descriptor. */
static bool scene_denied_read(int bus,const char*path){
	uint64_t data[32];
	struct ipcbus_prop_args args={
		.path=(uintptr_t)path,.name=(uintptr_t)"Scene",.data=(uintptr_t)data,.len=sizeof(data),
	};
	return scene_ipc_denied(ipcbus_sys_property_get(bus,&args));
}

static int32_t scene_ipc_probe(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus,(void)call,(void)message,(void)userdata;
	return 0;
}

static bool scene_ipc_other_bus(const char*path,uint32_t id){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int bus=ipcbus_create(),r;
	bool denied=false;
	if(bus<0)return false;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,id);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(bus,path,"Show",&writer,&result);
	if(r<0)denied=scene_ipc_denied(r);
	else{
		denied=result.status==-EACCES||result.status==-EPERM;
		ipcbus_result_release(bus,&result);
	}
	ipcbus_writer_fini(&writer);
	(void)ipcbus_destroy(bus);
	return denied;
}

static bool scene_ipc_same_uid(const char*path,uint32_t id){
	int status;
	int bus=gui_bus();
	pid_t child=fork();
	if(child<0)return false;
	if(!child){
		bool denied=scene_denied_read(bus,path);
		_exit(denied&&scene_ipc_denied(gui_wm_client_activate(path,id,0))?0:1);
	}
	return waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

/*
 * The desktop's prefixes are its components' to publish under. An unused name there
 * is what a manager that is restarting leaves behind, so none may be an App's to take.
 */
static bool scene_ipc_publish_denied(void){
	static const char*const paths[]={
		"/desktop/wm/7","/desktop/images","/desktop/notifications",
		"/desktop/session","/desktop/session0","/system/desktop-session",
	};
	ipcbus_value*value=ipcbus_value_bool(true);
	bool denied=value!=NULL;
	for(size_t index=0;denied&&index<ARRAY_SIZE(paths);index++){
		denied=scene_ipc_denied_at(paths[index],
			ipcbus_create_method(gui_bus(),paths[index],"PolicyProbe",scene_ipc_probe,NULL))&&
			scene_ipc_denied_at(paths[index],
				ipcbus_create_property(gui_bus(),paths[index],"PolicyProbe",IPCBUS_PROP_READONLY,value,NULL,NULL));
	}
	if(value)ipcbus_value_free(value);
	return denied;
}

/* The display's group is there only once something of its own was delegated. */
#define SCENE_DISPLAY_CGROUP "/sys/fs/cgroup/system/desktop-session/%u"
#define SCENE_APPS_CGROUP SCENE_DISPLAY_CGROUP "/apps"
#define SCENE_APP_CGROUP SCENE_APPS_CGROUP "/4000000000"

/* Where esysmgr places an application it starts on this display: the window methods admit it by that. */
static bool scene_ipc_app_join(unsigned output){
	char procs[128];
	(void)snprintf(procs,sizeof(procs),SCENE_APP_CGROUP "/cgroup.procs",output);
	int fd=open(procs,O_WRONLY|O_CLOEXEC);
	bool joined=fd>=0&&write(fd,"0",1)==1;
	if(fd>=0)close(fd);
	return joined;
}

static int scene_ipc_app(unsigned output,const char*path,uint32_t other,uid_t uid){
	gui_window_client client;
	gui_window_info first,next;
	struct wm_window_info tasks[1];
	uint8_t pixels[4];
	void*screenshot=NULL;
	struct wm_snapshot_info screenshot_info;
	const char*step="create";
	int status=1;
	if(!scene_ipc_app_join(output)||setgroups(0,NULL)<0||setgid(WINDOW_GUI_CLIENT_GID)<0||setuid(uid)<0)
		goto fail_principal;
	gui_window_client_init(&client);
	if(scene_ipc_window(&client,output,WINDOW_UAPI_ID_AUTO,"Splitwin fixture",&first)<0)goto fail;
	if(!first.birth||(first.flags&WINDOW_CREATE_VISIBLE))goto fail;
	step="visible bypass";
	if(gui_window_client_set_visible(&client,true,0)==0||errno!=EBUSY)goto fail;
	step="raise bypass";
	if(gui_window_client_restack(&client,WINDOW_RESTACK_RAISE,0)==0||errno!=EBUSY)goto fail;
	step="own Show";
	if(gui_wm_client_show(path,first.id)<0||gui_window_client_get_info(&client,&first)<0||
		!(first.flags&WINDOW_CREATE_VISIBLE))goto fail;
	step="cross owner";
	if(gui_window_client_set_title(&client,"Desktop Shell")<0)goto fail;
	if(!scene_ipc_denied_at("Show",gui_wm_client_show(path,other))||
		!scene_ipc_denied_at("ShowFullscreen",gui_wm_client_show_fullscreen(path,other))||
		!scene_ipc_denied_at("Activate",gui_wm_client_activate(path,other,0))||
		!scene_ipc_denied_at("Close",gui_wm_client_close(path,other,1))||
		!scene_ipc_denied_at("ImeShow",gui_wm_client_ime_show(path,other))||
		!scene_ipc_denied_at("SetTransient",gui_wm_client_set_transient(path,first.id,other,true))||
		!scene_ipc_denied_at("Snapshot",gui_wm_client_snapshot(path,other,1,1,1,pixels,sizeof(pixels),NULL))||
		!scene_ipc_denied_at("Screenshot",gui_wm_client_screenshot(path,&screenshot,&screenshot_info))||
		!scene_ipc_denied_at("AttachShell",gui_wm_client_attach_shell(path,first.id,first.birth))||
		!scene_ipc_denied_at("SetWorkarea",gui_wm_client_set_workarea(path,first.id,0,0))||
		!scene_ipc_denied_at("SceneTasks",gui_wm_client_scene_tasks(path,tasks,1,NULL)))goto fail;
	step="property reads";
	if(!scene_ipc_app_reads(path))goto fail;
	step="same uid and replacement bus";
	if(!scene_ipc_same_uid(path,first.id)||!scene_ipc_other_bus(path,first.id))goto fail;
	step="namespace policy";
	if(!scene_ipc_publish_denied())goto fail;
	step="id reuse";
	if(gui_window_client_destroy(&client)<0||
		scene_ipc_window(&client,output,first.id,"Splitwin reused id",&next)<0||
		next.id!=first.id||next.birth<=first.birth)goto fail;
	status=0;
fail:
	if(status)fprintf(stderr,"splitwin IPC app %u: %s failed (%s)\n",uid,step,strerror(errno));
	free(screenshot);
	(void)gui_window_client_close(&client);
	return status;
fail_principal:
	fprintf(stderr,"splitwin IPC app %u: set credentials: %s\n",uid,strerror(errno));
	return 1;
}

static int scene_kernel_call(int bus,const char*path,const char*method,int64_t client,int64_t*field,const char*key){
	ipcbus_writer args;
	uint64_t reply[256];
	int fds[IPCBUS_MAX_FDS];
	struct ipcbus_call_args call={
		.path=(uintptr_t)path,.name=(uintptr_t)method,.timeout_ms=2000,.flags=IPCBUS_CLOEXEC,
		.reply=(uintptr_t)reply,.reply_cap=sizeof(reply),.reply_fds=(uintptr_t)fds,.reply_fds_cap=ARRAY_SIZE(fds),
	};
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(client){
		ipcbus_write_key(&args,"client");
		ipcbus_write_int(&args,client);
	}
	if(!strcmp(method,"Create")){
		ipcbus_write_key(&args,"width");ipcbus_write_int(&args,32);
		ipcbus_write_key(&args,"height");ipcbus_write_int(&args,32);
		ipcbus_write_key(&args,"format");ipcbus_write_int(&args,WINDOW_FORMAT_ARGB8888);
	}
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		call.data=(uintptr_t)data;
		call.len=(uint32_t)length;
		if(ipcbus_sys_call(bus,&call)<0)r=errno;
	}
	ipcbus_writer_fini(&args);
	if(r)return -r;
	for(uint32_t index=0;index<call.reply_nfds;index++)close(fds[index]);
	if(call.reply_off!=IPCBUS_OFF_NONE)return -EMSGSIZE;
	r=call.status;
	if(!r&&field&&!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,call.reply_len,NULL),key),field))r=-EPROTO;
	return r;
}

static bool scene_owner_death(const char*path){
	int bus=ipcbus_create(),ready[2],release[2],status;
	int64_t client=0;
	bool good=false;
	pid_t child;
	char done;
	if(bus<0)return false;
	if(pipe(ready)<0)goto close_bus;
	if(pipe(release)<0)goto close_ready;
	if((child=fork())<0)goto close_pipes;
	if(!child){
		close(ready[0]);close(release[1]);
		if(scene_kernel_call(bus,path,"Open",0,&client,"client")||
			scene_kernel_call(bus,path,"Create",client,NULL,NULL)||
			write(ready[1],&client,sizeof(client))!=sizeof(client))_exit(1);
		_exit(read(release[0],&done,1)==0?0:1);
	}
	close(ready[1]);close(release[0]);
	ready[1]=release[0]=-1;
	if(read(ready[0],&client,sizeof(client))==sizeof(client))
		good=scene_kernel_call(bus,path,"Info",client,NULL,NULL)==-EPERM&&
			scene_kernel_call(bus,path,"Close",client,NULL,NULL)==-EPERM;
	close(release[1]);release[1]=-1;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))good=false;
	if(good){
		good=false;
		/* The bus is still open here; death itself has to remove the client. */
		for(unsigned tries=0;tries<250;tries++){
			if(scene_kernel_call(bus,path,"Info",client,NULL,NULL)==-ENOENT){good=true;break;}
			usleep(20000);
		}
	}
close_pipes:
	if(release[0]>=0)close(release[0]);
	if(release[1]>=0)close(release[1]);
close_ready:
	close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
close_bus:
	(void)ipcbus_destroy(bus);
	return good;
}

static bool scene_bus_close(unsigned output,const char*kernel_path){
	int bus=ipcbus_create();
	int64_t client=0,id=0;
	gui_window_client replacement;
	gui_window_info info;
	bool good=false;
	if(bus<0)return false;
	int r=scene_kernel_call(bus,kernel_path,"Open",0,&client,"client");
	if(!r)r=scene_kernel_call(bus,kernel_path,"Create",client,&id,"id");
	if(ipcbus_destroy(bus)<0||r||id<=0||id>=UINT32_MAX)return false;
	gui_window_client_init(&replacement);
	for(unsigned tries=0;tries<250;tries++){
		if(scene_ipc_window(&replacement,output,(uint32_t)id,"Splitwin bus released",&info)==0){
			good=info.id==(uint32_t)id&&info.birth;
			break;
		}
		usleep(20000);
	}
	(void)gui_window_client_close(&replacement);
	return good;
}

static bool scene_bound(const char*path,uint32_t id,uint64_t birth,bool present,uint64_t*revision){
	static struct wm_window_info tasks[WM_SCENE_TASK_MAX];
	size_t count;
	for(unsigned retry=0;retry<250;retry++){
		if(gui_wm_client_scene_tasks(path,tasks,ARRAY_SIZE(tasks),&count)==0){
			bool found=false;
			for(size_t i=0;i<count;i++)if(tasks[i].id==id&&tasks[i].birth==birth){
				found=tasks[i].flags&WINDOW_STATE_VISIBLE;
				if(found&&revision)*revision=tasks[i].revision;
				break;
			}
			if(found==present)return true;
		}
		usleep(20000);
	}
	return false;
}

static void scene_changed(int bus,int handle,const ipcbus_message*message,void*opaque){
	bool*lost=opaque;
	(void)bus,(void)handle;
	if(lost&&message->type==IPCBUS_MSG_LOST)*lost=true;
}

static bool scene_other_read_paths(int bus,const char*path){
	ipcbus_result result={0};
	int watch;
	bool visible;
	if(ipcbus_read_property(bus,path,"Scene",&result)<0)return false;
	visible=result.status>=0&&ipcbus_view_get(result.value,"epoch").at;
	ipcbus_result_release(bus,&result);
	watch=ipcbus_watch_property(bus,path,"Scene",scene_changed,NULL);
	if(watch<0)return false;
	(void)ipcbus_close(watch);
	return visible;
}

static bool scene_overflow(const char*path,gui_window_client*window,const gui_window_info*info){
	int bus=ipcbus_create_ex(0,IPCBUS_POOL_MIN),listener=-1;
	bool lost=false,ok=false;
	uint64_t revision=0;
	if(bus<0)return false;
	listener=ipcbus_subscribe(bus,path,"Changed",scene_changed,&lost);
	if(listener<0||!scene_bound(path,info->id,info->birth,true,&revision))goto out;
	for(unsigned i=0;i<300&&!lost;i++){
		char title[32];
		(void)snprintf(title,sizeof(title),"Splitwin overflow %u",i);
		if(gui_window_client_set_title(window,title)<0)goto out;
		/* Leave the listener unread; wait for the manager to publish this revision. */
		for(unsigned retry=0;retry<250;retry++){
			uint64_t latest=0;
			if(!scene_bound(path,info->id,info->birth,true,&latest))goto out;
			if(latest>revision){revision=latest;break;}
			if(retry==249)goto out;
			usleep(2000);
		}
	}
	for(unsigned i=0;i<64&&!lost;i++)if(ipcbus_poll(bus,0)<0)goto out;
	if(!lost||ipcbus_close(listener)<0)goto out;
	listener=ipcbus_subscribe(bus,path,"Changed",scene_changed,&lost);
	uint64_t latest=0;
	if(listener>=0&&scene_bound(path,info->id,info->birth,true,&latest)&&latest>=revision)ok=true;
out:
	if(listener>=0)(void)ipcbus_close(listener);
	(void)ipcbus_destroy(bus);
	return ok;
}

int wm_test_scene_shell(unsigned output){
	static gui_window_client shell,app,lock;
	gui_window_info shell_info,old,replacement;
	gui_window_desktop inactive;
	char path[GUI_WINDOW_PATH_MAX],marker[96];
	const char*step="open shell surface";
	int other=-1,status=1,code,bus=-1;
	bool denied;
	pid_t child;
	uint8_t pixels[4];
	uint64_t before=0,after=0;
	void*screenshot=NULL;
	void*scene_buffer=malloc(WM_SCENE_LIMIT);
	gui_window_client_init(&shell);
	gui_window_client_init(&app);
	gui_window_client_init(&lock);
	if(!scene_buffer||gui_wm_client_path(output,path,sizeof(path))<0||
		scene_ipc_window(&shell,output,WINDOW_UAPI_ID_AUTO,"Desktop Shell",&shell_info)<0)goto out;
	step="attach supervised shell";
	for(unsigned retry=0;gui_wm_client_attach_shell(path,shell_info.id,shell_info.birth)<0;retry++){
		if(retry>=250)goto out;
		usleep(20000);
	}
	bus=gui_bus();
	if(!access("/tmp/splitwin-scene-shell-restart",F_OK)){
		ipcbus_view scene;
		step="replacement shell can read its Scene";
		if(ipcbus_read_property_into(bus,path,"Scene",scene_buffer,WM_SCENE_LIMIT,&scene)<0)goto out;
		status=0;
		goto out;
	}
	step="same shell process with a different bus";
	if((other=ipcbus_create())<0||!scene_other_read_paths(other,path))goto out;
	step="aggregate and watched Scene reads";
	if(!scene_other_read_paths(other,path))goto out;
	step="same-UID child with inherited shell bus";
	if((child=fork())<0)goto out;
	if(!child){
		uint64_t data[32];
		struct ipcbus_prop_args args={
			.path=(uintptr_t)path,.name=(uintptr_t)"Scene",
			.data=(uintptr_t)data,.len=sizeof(data),
		};
		_exit(ipcbus_sys_property_get(bus,&args)>=0?0:1);
	}
	if(waitpid(child,&code,0)!=child||!WIFEXITED(code)||WEXITSTATUS(code))goto out;
	step="owner exit with a live inherited bus";
	if(!scene_owner_death(shell.path))goto out;
	step="bus close releases its target id";
	if(!scene_bus_close(output,shell.path))goto out;
	step="other output and forged attach";
	if(!scene_other_read_paths(bus,WM_BUS_PATH)||
		!scene_ipc_denied(gui_wm_client_snapshot(WM_BUS_PATH,shell_info.id,shell_info.birth,1,1,pixels,sizeof(pixels),NULL)))goto out;
	ipcbus_writer args;
	ipcbus_result answer={0};
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"id");ipcbus_write_int(&args,shell_info.id);
	ipcbus_write_key(&args,"pid");ipcbus_write_int(&args,getpid());
	ipcbus_write_key(&args,"tgid");ipcbus_write_int(&args,getpid());
	ipcbus_write_key(&args,"uid");ipcbus_write_int(&args,0);
	ipcbus_write_key(&args,"bus");ipcbus_write_int(&args,(int64_t)ipcbus_bus_id(bus));
	ipcbus_write_map_end(&args);
	code=ipcbus_call_method_writer(other,path,"Show",&args,&answer);
	ipcbus_writer_fini(&args);
	denied=code==0&&answer.status==-EINVAL;
	if(code==0)ipcbus_result_release(other,&answer);
	if(!denied)goto out;
	step="stale selection after reusing an id";
	if(scene_ipc_window(&app,output,WINDOW_UAPI_ID_AUTO,"Splitwin first",&old)<0){step="create stale first";goto out;}
	if(gui_wm_client_show(path,old.id)<0){step="show stale first";goto out;}
	if(!scene_bound(path,old.id,old.birth,true,NULL)){step="publish stale first";goto out;}
	if(gui_window_client_destroy(&app)<0){step="destroy stale first";goto out;}
	if(!scene_bound(path,old.id,old.birth,false,NULL)){step="remove stale first";goto out;}
	if(scene_ipc_window(&app,output,old.id,"Splitwin replacement",&replacement)<0){step="create replacement";goto out;}
	if(replacement.id!=old.id){errno=ESTALE;step="replacement id";goto out;}
	if(replacement.birth==old.birth){errno=ESTALE;step="replacement birth";goto out;}
	if(gui_wm_client_show(path,replacement.id)<0){step="show replacement";goto out;}
	if(!scene_bound(path,replacement.id,replacement.birth,true,&after)){step="publish replacement";goto out;}
	/* Placement and focus still follow the first frame, so wait for them to settle. */
	for(unsigned retry=0;;retry++){
		before=after;
		usleep(200000);
		if(!scene_bound(path,replacement.id,replacement.birth,true,&after)||retry==25){step="settle replacement";goto out;}
		if(before==after)break;
	}
	if(!scene_ipc_stale_at("activate",gui_wm_client_activate(path,old.id,old.birth))){step="reject stale activate";goto out;}
	/* The shell itself, by the Scene from before there was a window. */
	if(!scene_ipc_stale_at("activate by an old Scene",gui_wm_client_activate_seen(path,shell_info.id,1))){
		step="reject the keys by an old Scene";
		goto out;
	}
	if(!scene_ipc_stale_at("close",gui_wm_client_close(path,old.id,old.birth))){step="reject stale close";goto out;}
	if(!scene_ipc_stale_at("snapshot",gui_wm_client_snapshot(path,old.id,old.birth,1,1,pixels,sizeof(pixels),NULL))){step="reject stale snapshot";goto out;}
	if(!scene_bound(path,replacement.id,replacement.birth,true,&after)||before!=after){step="preserve replacement";goto out;}
	step="Changed overflow and resubscription";
	if(!scene_overflow(path,&app,&replacement))goto out;
	step="inactive desktop";
	if(gui_window_client_desktop_create(&shell,WINDOW_UAPI_ID_AUTO,&inactive)<0||
		gui_window_client_set_desktop(&app,inactive.id)<0||
		!scene_bound(path,replacement.id,replacement.birth,false,NULL)||
		gui_wm_client_activate(path,replacement.id,replacement.birth)==0||errno!=ESTALE||
		gui_wm_client_snapshot(path,replacement.id,replacement.birth,1,1,pixels,sizeof(pixels),NULL)==0||errno!=ESTALE)goto out;
	step="locked Scene and screen capture";
	struct wm_snapshot_info screen_info;
	if(scene_ipc_window(&lock,output,WINDOW_UAPI_ID_AUTO,"Lock Screen",&old)<0||
		gui_wm_client_show_modal(path,old.id)<0)goto out;
	for(unsigned retry=0;retry<250;retry++){
		ipcbus_view scene;
		bool locked=false;
		if(ipcbus_read_property_into(bus,path,"Scene",scene_buffer,WM_SCENE_LIMIT,&scene)<0)goto out;
		if(ipcbus_view_bool(ipcbus_view_get(scene,"locked"),&locked)&&locked){
			if(ipcbus_view_count(ipcbus_view_get(scene,"tasks"))||
				!ipcbus_view_is_null(ipcbus_view_get(scene,"active"))||
				!ipcbus_view_is_null(ipcbus_view_get(scene,"workarea")))goto out;
			break;
		}
		if(retry==249)goto out;
		usleep(20000);
	}
	if(gui_wm_client_screenshot(path,&screenshot,&screen_info)==0||errno!=EBUSY||
		gui_wm_client_hide_modal(path,old.id)<0)goto out;
	status=0;
out:
	code=errno;
	if(status)fprintf(stderr,"splitwin bound shell: %s: %s\n",step,strerror(errno));
	free(scene_buffer);
	free(screenshot);
	(void)gui_window_client_close(&app);
	(void)gui_window_client_close(&lock);
	if(status)(void)gui_window_client_close(&shell);
	if(other>=0)(void)ipcbus_destroy(other);
	if(!status){
		/* Last, as this ends the service role the bus was opened with. */
		step="same shell process and bus with changed EUID";
		denied=seteuid(WINDOW_SESSION_APP_UID)==0&&scene_denied_read(bus,path);
		code=errno;
		if(seteuid(0)<0||!denied)status=1;
	}
	(void)snprintf(marker,sizeof(marker),"/tmp/splitwin-scene-shell-%u.result",output);
	FILE*record=fopen(marker,"w");
	if(record){
		if(status)fprintf(record,"FAIL: %s: %s\n",step,strerror(code));
		else fprintf(record,"PASS: bound shell pid=%d\n",getpid());
		fclose(record);
	}
	for(;;)pause();
}

static bool scene_frame(const char*path,const gui_window_info*info,uint64_t*frame,uint64_t*revision){
	static struct wm_window_info tasks[WM_SCENE_TASK_MAX];
	size_t count;
	if(gui_wm_client_scene_tasks(path,tasks,ARRAY_SIZE(tasks),&count)<0)return false;
	for(size_t index=0;index<count;index++){
		if(tasks[index].id!=info->id||tasks[index].birth!=info->birth)continue;
		*frame=tasks[index].frame,*revision=tasks[index].revision;
		return true;
	}
	return false;
}

/* Whether the Scene comes to tell that the application draws, or that it has stopped. */
static bool scene_stops(const char*path,const gui_window_info*info,bool stopped){
	static struct wm_window_info tasks[WM_SCENE_TASK_MAX];
	size_t count;
	for(unsigned retry=0;retry<100;retry++,usleep(20000)){
		if(gui_wm_client_scene_tasks(path,tasks,ARRAY_SIZE(tasks),&count)<0)continue;
		for(size_t index=0;index<count;index++)
			if(tasks[index].id==info->id&&tasks[index].birth==info->birth&&
				!(tasks[index].flags&WM_WINDOW_FLAG_STOPPED)==!stopped)return true;
	}
	errno=ETIMEDOUT;
	return false;
}

/* An App's first frame comes after its Show: the Scene must tell it with nothing else happening. */
int wm_test_scene_first_frame(unsigned output){
	gui_window_client app;
	gui_window_create_options options={
		.flags=WINDOW_CREATE_ACTIVITY,.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=320,.height=200,.format=WINDOW_FORMAT_ARGB8888,.opacity=255,
	};
	gui_window_info info;
	char path[GUI_WINDOW_PATH_MAX];
	const char*step="create";
	uint64_t frame=0,revision=0,last=0;
	unsigned quiet=0,retry;
	int status=1;
	gui_window_client_init(&app);
	if(gui_wm_client_path(output,path,sizeof(path))<0||gui_window_client_open(&app,output)<0||
		gui_window_client_create(&app,&options,NULL)<0||
		gui_window_client_set_title(&app,"Splitwin first frame")<0||
		gui_window_client_get_info(&app,&info)<0)goto out;
	step="show";
	if(gui_wm_client_show(path,info.id)<0)goto out;
	step="settle without a frame";
	for(retry=0;retry<250&&quiet<25;retry++){
		usleep(20000);
		if(!scene_frame(path,&info,&frame,&revision))continue;
		if(frame)goto out;
		quiet=revision==last?quiet+1:0;
		last=revision;
	}
	if(quiet<25)goto out;
	step="present";
	if(gui_window_client_map(&app)<0)goto out;
	memset(app.mapping,0xff,app.mapping_size);
	if(gui_window_client_present(&app,true,0,NULL)<0)goto out;
	step="publish the first frame";
	for(retry=0;retry<100;retry++){
		if(scene_frame(path,&info,&frame,&revision)&&frame)break;
		usleep(20000);
	}
	if(!frame){
		errno=ETIMEDOUT;
		goto out;
	}
	step="tell that it draws";
	if(!scene_stops(path,&info,false))goto out;
	step="tell that it stopped";
	if(gui_wm_client_minimize(path,info.id,info.birth)<0||!scene_stops(path,&info,true))goto out;
	step="tell that it is back";
	if(gui_wm_client_show(path,info.id)<0||!scene_stops(path,&info,false))goto out;
	status=0;
	printf("splitwin first frame: Scene has frame %llu\n",(unsigned long long)frame);
out:
	if(status)fprintf(stderr,"splitwin first frame: %s failed (%s)\n",step,strerror(errno));
	(void)gui_window_client_close(&app);
	return status;
}

/* A window with its content; show leaves it to the manager, as an application does. */
static int scene_window(gui_window_client*client,unsigned output,const char*title,gui_window_info*info){
	gui_window_create_options options={
		.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=640,.height=400,.format=WINDOW_FORMAT_ARGB8888,.opacity=255,
	};
	gui_window_client_init(client);
	return gui_window_client_open(client,output)<0||gui_window_client_create(client,&options,NULL)<0||
		gui_window_client_set_title(client,title)<0||gui_window_client_get_info(client,info)<0?-1:0;
}

/* How often the window was given the focus since the last look. */
static unsigned scene_focused(gui_window_client*client){
	struct window_event event;
	unsigned count=0;
	while(gui_window_client_next_event(client,&event)>0)
		if(event.type==WINDOW_EVENT_KEYBOARD_FOCUS_IN)count++;
	return count;
}

/* Another application: shows its window when told, then tells how it fares each time it is asked. */
static void scene_other_application(unsigned output,const char*path,int in,int out){
	struct{gui_window_info info;unsigned focused;}report={0};
	gui_window_client client;
	char order;
	if(scene_window(&client,output,"Splitwin other",&report.info)<0||
		write(out,&report,sizeof(report))!=sizeof(report))_exit(1);
	while(read(in,&order,1)==1){
		if(order=='s'&&gui_wm_client_show(path,report.info.id)<0)_exit(1);
		if(gui_window_client_get_info(&client,&report.info)<0)_exit(1);
		report.focused=scene_focused(&client);
		if(write(out,&report,sizeof(report))!=sizeof(report))_exit(1);
	}
	_exit(0);
}

/*
 * Windows open in the tablet layout get frames as the desktop comes: that is no new window, and
 * neither takes the focus nor changes the order. Two of one application, one of another, one hidden.
 */
int wm_test_scene_frames(unsigned output){
	static gui_window_client client[3];
	struct{gui_window_info info;unsigned focused;}other={0};
	gui_window_info info[3];
	char path[GUI_WINDOW_PATH_MAX];
	const char*step="open the windows";
	int to[2]={-1,-1},from[2]={-1,-1},status=1;
	unsigned opened=0,taken,quiet=0;
	uint64_t frame,revision=0,last=0;
	pid_t child=-1;
	if(gui_wm_client_path(output,path,sizeof(path))<0||pipe(to)<0||pipe(from)<0)goto out;
	if(!(child=fork())){
		close(to[1]);
		close(from[0]);
		scene_other_application(output,path,to[0],from[1]);
	}
	close(to[0]);
	close(from[1]);
	to[0]=from[1]=-1;
	if(child<0)goto out;
	/* Made in this order, but shown with the first on top: the manager goes through them as made. */
	for(;opened<ARRAY_SIZE(client);opened++)if(scene_window(&client[opened],output,
		opened==0?"Splitwin focused":opened==1?"Splitwin below":"Splitwin hidden",&info[opened])<0)goto out;
	step="show them";
	if(read(from[0],&other,sizeof(other))!=sizeof(other)||gui_wm_client_show(path,info[1].id)<0||
		write(to[1],"s",1)!=1||read(from[0],&other,sizeof(other))!=sizeof(other)||
		gui_wm_client_show(path,info[0].id)<0)goto out;
	step="have the first in front";
	for(unsigned retry=0;;retry++,usleep(20000)){
		if(gui_window_client_get_info(&client[0],&info[0])<0||gui_window_client_get_info(&client[1],&info[1])<0||
			write(to[1],"?",1)!=1||read(from[0],&other,sizeof(other))!=sizeof(other))goto out;
		if(info[0].focused&&!info[0].border_width&&!info[1].border_width&&!other.info.border_width&&
			info[1].z<other.info.z&&other.info.z<info[0].z)break;
		if(retry>=250){errno=ETIMEDOUT;goto out;}
	}
	(void)scene_focused(&client[0]);
	(void)scene_focused(&client[1]);
	puts("splitwin frames: ready");
	fflush(stdout);
	step="get their frames";
	for(unsigned retry=0;quiet<25;retry++,usleep(20000)){
		if(retry>=1500){errno=ETIMEDOUT;goto out;}
		for(size_t index=0;index<ARRAY_SIZE(client);index++)
			if(gui_window_client_get_info(&client[index],&info[index])<0)goto out;
		if(write(to[1],"?",1)!=1||read(from[0],&other,sizeof(other))!=sizeof(other))goto out;
		if(!scene_frame(path,&info[0],&frame,&revision))continue;
		quiet=info[0].border_width&&info[1].border_width&&info[2].border_width&&
			other.info.border_width&&revision==last?quiet+1U:0;
		last=revision;
	}
	errno=0;
	taken=scene_focused(&client[0]);
	step="keep the focus";
	if(!info[0].focused||taken||scene_focused(&client[1])||other.focused){
		fprintf(stderr,"splitwin frames: focused %d, given %u times\n",info[0].focused,taken);
		goto out;
	}
	step="keep the order";
	if(info[1].z>=other.info.z||other.info.z>=info[0].z){
		fprintf(stderr,"splitwin frames: %d below %d below %d\n",info[1].z,other.info.z,info[0].z);
		goto out;
	}
	step="leave the focus as the hidden one shows";
	if(gui_window_client_set_visible(&client[2],true,1)<0)goto out;
	usleep(500000);
	if(gui_window_client_get_info(&client[0],&info[0])<0||!info[0].focused||
		scene_focused(&client[0])||scene_focused(&client[2]))goto out;
	status=0;
	puts("splitwin frames: the focus and the order stay");
out:
	if(status)fprintf(stderr,"splitwin frames: %s failed (%s)\n",step,strerror(errno));
	while(opened)(void)gui_window_client_close(&client[--opened]);
	if(to[1]>=0)close(to[1]);
	if(from[0]>=0)close(from[0]);
	if(child>0)(void)waitpid(child,NULL,0);
	return status;
}

int wm_test_scene_ipc(unsigned output){
	gui_window_client anchor;
	gui_window_info info;
	char path[GUI_WINDOW_PATH_MAX],group[96],apps[96],application[112];
	const char*step="create anchor";
	int status=1;
	bool made_group=false,made_apps=false,made_application=false;
	if(geteuid()!=0||gui_wm_client_path(output,path,sizeof(path))<0)return 1;
	(void)snprintf(group,sizeof(group),SCENE_DISPLAY_CGROUP,output);
	(void)snprintf(apps,sizeof(apps),SCENE_APPS_CGROUP,output);
	(void)snprintf(application,sizeof(application),SCENE_APP_CGROUP,output);
	gui_window_client_init(&anchor);
	if(scene_ipc_window(&anchor,output,WINDOW_UAPI_ID_AUTO,"Splitwin anchor",&info)<0)goto out;
	step="show anchor";
	if(gui_wm_client_show(path,info.id)<0)goto out;
	step="create application cgroup";
	made_group=!mkdir(group,0755);
	made_apps=!mkdir(apps,0755);
	if(!(made_application=!mkdir(application,0755)))goto out;
	for(unsigned i=0;i<2;i++){
		step="run App";
		pid_t pid=fork();
		int result;
		if(pid<0)goto out;
		if(!pid)_exit(scene_ipc_app(output,path,info.id,WINDOW_SESSION_APP_UID+i));
		if(waitpid(pid,&result,0)!=pid||!WIFEXITED(result)||WEXITSTATUS(result))goto out;
		step="anchor remains visible";
		if(gui_window_client_get_info(&anchor,&info)<0||!(info.flags&WINDOW_CREATE_VISIBLE))goto out;
	}
	status=0;
	printf("splitwin IPC selftest: all checks passed; app uid=%u gid=%u\n",
		WINDOW_SESSION_APP_UID,WINDOW_GUI_CLIENT_GID);
out:
	if(status)fprintf(stderr,"splitwin IPC: %s failed (%s)\n",step,strerror(errno));
	if(made_application)(void)rmdir(application);
	if(made_apps)(void)rmdir(apps);
	if(made_group)(void)rmdir(group);
	(void)gui_window_client_close(&anchor);
	return status;
}
