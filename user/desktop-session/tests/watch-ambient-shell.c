/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <errno.h>
#include <gui/bus.h>
#include <gui/shell-prefs.h>
#include <gui/watch-ambient.h>
#include <gui/window-client.h>
#include <gui/wm-client.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/pidfd.h>
#include <unistd.h>

#include "../../notification/protocol.h"

#define OUTPUT "/kernel/window/0"
#define WM "/desktop/wm/0"

static unsigned failures;

typedef struct ambient_pixel_bounds{
	uint32_t count;
	uint32_t min_x;
	uint32_t min_y;
	uint32_t max_x;
	uint32_t max_y;
}ambient_pixel_bounds;

typedef struct ambient_surface_info{
	uint32_t id;
	uint64_t birth;
	int64_t x,y,scene_width,scene_height,safe_inset;
}ambient_surface_info;

static void check(bool ok,const char *what)
{
	printf("%s: %s\n",ok?"PASS":"FAIL",what);
	if(!ok)failures++;
}

static int call(const char *path,const char *method,ipcbus_value *args,ipcbus_result *result)
{
	int r=ipcbus_call_method(gui_bus(),path,method,args,result);
	ipcbus_value_free(args);
	return r<0?-errno:result->status;
}

static bool wait_ambient(bool wanted,int64_t *generation)
{
	for(unsigned i=0;i<600;i++){
		ipcbus_result result={0};
		bool active,found=false;
		int read_result=ipcbus_read_property(gui_bus(),GUI_WATCH_AMBIENT_IPC_PATH,
			GUI_WATCH_AMBIENT_STATE_PROPERTY,&result);
		if(read_result==0&&result.status==0&&
			ipcbus_view_bool(ipcbus_view_get(result.value,"active"),&active)&&active==wanted)
			found=ipcbus_view_int(ipcbus_view_get(result.value,"generation"),generation);
		ipcbus_result_release(gui_bus(),&result);
		if(found)return true;
		usleep(50000);
	}
	return false;
}

static int ambient_action(const char *method,int64_t generation)
{
	ipcbus_result result={.timeout_ms=1500};
	ipcbus_value *args=ipcbus_value_map();
	ipcbus_value_set(args,"generation",ipcbus_value_int(generation));
	int r=call(GUI_WATCH_AMBIENT_IPC_PATH,method,args,&result);
	ipcbus_result_release(gui_bus(),&result);
	return r;
}

static bool panel_is(int64_t expected,bool powered)
{
	ipcbus_result result={.timeout_ms=250};
	bool on;
	int64_t level;
	bool ok=!call(OUTPUT,"PanelBrightness",NULL,&result)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"level"),&level)&&level==expected&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"on"),&on)&&on==powered;
	ipcbus_result_release(gui_bus(),&result);
	return ok;
}

static bool ambient_surface(ambient_surface_info*surface)
{
	ipcbus_result result={0};
	ambient_surface_info info={0};
	int64_t surface_id,surface_birth;
	bool ok=ipcbus_read_property(gui_bus(),GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,&result)==0&&result.status==0&&
		ipcbus_view_int(ipcbus_view_get(result.value,"surfaceId"),&surface_id)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"surfaceBirth"),&surface_birth)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"x"),&info.x)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"y"),&info.y)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"sceneWidth"),&info.scene_width)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"sceneHeight"),&info.scene_height)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"safeInset"),&info.safe_inset)&&
		surface_id>0&&surface_id<=UINT32_MAX&&surface_birth>0;
	if(ok){
		info.id=(uint32_t)surface_id;
		info.birth=(uint64_t)surface_birth;
		*surface=info;
	}
	ipcbus_result_release(gui_bus(),&result);
	return ok;
}

static bool ambient_pixels(ambient_pixel_bounds*bounds)
{
	gui_window_caps caps;
	struct wm_snapshot_info info;
	ambient_surface_info surface;
	uint32_t scale=1,snapshot_width,snapshot_height,left,right,top,bottom;
	void*pixels;
	if(!bounds||!ambient_surface(&surface)||
		gui_window_output_caps(0,&caps)<0||!caps.width||!caps.height)return false;
	while((uint64_t)caps.width/scale>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||
		(uint64_t)caps.height/scale>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT)scale++;
	snapshot_width=caps.width/scale;
	snapshot_height=caps.height/scale;
	if(!snapshot_width||!snapshot_height||
		(uint64_t)snapshot_width*snapshot_height>SIZE_MAX/sizeof(uint32_t))return false;
	if(!(pixels=malloc((size_t)snapshot_width*snapshot_height*sizeof(uint32_t))))return false;
	if(gui_wm_client_snapshot(WM,surface.id,surface.birth,
		snapshot_width,snapshot_height,pixels,
		(size_t)snapshot_width*snapshot_height*sizeof(uint32_t),&info)<0){
		free(pixels);
		return false;
	}
	*bounds=(ambient_pixel_bounds){
		.min_x=info.width,.min_y=info.height,.max_x=0,.max_y=0,
	};
	left=(uint32_t)((uint64_t)surface.x*info.width/caps.width);
	right=(uint32_t)((uint64_t)(surface.x+surface.scene_width)*info.width/caps.width);
	top=(uint32_t)((uint64_t)surface.y*info.height/caps.height);
	bottom=(uint32_t)((uint64_t)(surface.y+surface.scene_height)*info.height/caps.height);
	if(right>info.width)right=info.width;
	if(bottom>info.height)bottom=info.height;
	for(uint32_t y=0;y<info.height;y++){
		const uint32_t*row=(const uint32_t*)((const uint8_t*)pixels+
			(size_t)y*info.stride);
		for(uint32_t x=0;x<info.width;x++){
			uint32_t rgb=row[x]&UINT32_C(0x00ffffff);
			if(x<left||x>=right||y<top||y>=bottom||
				rgb<=UINT32_C(0x00080808))continue;
			bounds->count++;
			if(x<bounds->min_x)bounds->min_x=x;
			if(y<bounds->min_y)bounds->min_y=y;
			if(x>bounds->max_x)bounds->max_x=x;
			if(y>bounds->max_y)bounds->max_y=y;
		}
	}
	free(pixels);
	return bounds->count>0;
}

static bool wait_ambient_pixels(ambient_pixel_bounds*bounds)
{
	for(unsigned i=0;i<60;i++){
		if(ambient_pixels(bounds))return true;
		usleep(50000);
	}
	return false;
}

static bool wait_ambient_movement(
	const ambient_pixel_bounds*before,ambient_pixel_bounds*after
){
	for(unsigned i=0;i<60;i++){
		if(ambient_pixels(after)&&after->count&&
			(after->min_x!=before->min_x||after->min_y!=before->min_y))return true;
		usleep(50000);
	}
	if(after->count)printf(
		"ambient lit-pixel bounds stayed at %u,%u after %u,%u (%u pixels)\n",
		after->min_x,after->min_y,before->min_x,before->min_y,after->count
	);
	return false;
}

static bool window_unfocused(gui_window_client*client,gui_window_info*info)
{
	return client&&info&&gui_window_client_get_info(client,info)==0&&!info->focused;
}

static bool notification_ready(void)
{
	ipcbus_result result={.timeout_ms=250};
	ipcbus_value *args=ipcbus_value_map();
	bool ready=!call(NOTIFICATION_BUS_PATH,"List",args,&result);
	ipcbus_result_release(gui_bus(),&result);
	return ready;
}

static int submit_notification(void)
{
	ipcbus_result result={.timeout_ms=1500};
	ipcbus_value *args=ipcbus_value_map();
	ipcbus_value_set(args,"title",ipcbus_value_string("Ambient wake"));
	ipcbus_value_set(args,"transient",ipcbus_value_bool(true));
	int r=call(NOTIFICATION_BUS_PATH,"Submit",args,&result);
	ipcbus_result_release(gui_bus(),&result);
	return r;
}

static pid_t start(const char *path,const char *applet)
{
	pid_t pid=fork();
	if(!pid){
		char supervisor[32];
		char *args[8]={(char *)path,(char *)applet,"--mode","mobile",NULL};
		if(applet&&!strcmp(applet,"desktop-shell")){
			snprintf(supervisor,sizeof(supervisor),"%d",(int)getppid());
			args[4]="--session-pid";
			args[5]=supervisor;
		}
		if(applet&&!strcmp(applet,"desktop-shell")&&
			prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,"desktop-session",0,0)<0)
			_exit(127);
		if(applet)execv(path,args);
		else{
			args[1]=NULL;
			execv(path,args);
		}
		_exit(127);
	}
	return pid;
}

static int authorize_shell(pid_t shell)
{
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=1000};
	int fd,r;
	if((fd=pidfd_open(shell,0))<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"tgid");
	ipcbus_write_int(&writer,shell);
	ipcbus_write_key(&writer,"process");
	ipcbus_write_fd(&writer,fd);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(gui_bus(),WM,"AuthorizeShell",&writer,&result);
	if(r<0)r=-errno;
	else{
		r=result.status;
		ipcbus_result_release(gui_bus(),&result);
	}
	ipcbus_writer_fini(&writer);
	close(fd);
	if(r<0){errno=-r;return -1;}
	return 0;
}

static pid_t start_notificationd(void)
{
	pid_t pid=fork();
	if(!pid){
		char *args[]={"/bin/desktopd","notificationd",NULL};
		execv(args[0],args);
		_exit(127);
	}
	return pid;
}

static void stop(pid_t pid)
{
	if(pid<=0)return;
	kill(pid,SIGTERM);
	while(waitpid(pid,NULL,0)<0&&errno==EINTR){}
}

static int run_tests(void)
{
	gui_window_client late;
	gui_window_caps caps;
	gui_window_info info;
	gui_window_create_options options={
		.id=WINDOW_UAPI_ID_AUTO,.width=120,.height=80,.opacity=255,
		.flags=WINDOW_CREATE_VISIBLE,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
	};
	shell_prefs prefs;
	pid_t confd=-1,wm=-1,notification=-1,shell=-1;
	int64_t generation=0;
	uint32_t lock_id=0;
	uint64_t lock_birth=0;
	ambient_surface_info surface;
	ambient_pixel_bounds first_ambient={0},resumed_ambient={0};
	uint32_t id;
	bool ready=false;

	setvbuf(stdout,NULL,_IONBF,0);
	gui_window_client_init(&late);
	confd=start("/bin/confd",NULL);
	shell_prefs_init(&prefs);
	prefs.lock_enabled=true;
	prefs.idle_lock_sec=2;
	for(unsigned i=0;i<150;i++){
		if(shell_prefs_save(&prefs,NULL)==0){ready=true;break;}
		usleep(20000);
	}
	check(ready,"configure the shell idle lock");
	if(!ready)goto out;
	wm=start("/usr/bin/desktopd","window-manager");
	for(unsigned i=0;i<250;i++){
		uint64_t activity_ms;
		if(gui_wm_client_activity_status(WM,&activity_ms)==0)break;
		usleep(20000);
	}
	notification=start_notificationd();
	for(unsigned i=0;i<250&&!notification_ready();i++)usleep(20000);
	shell=start("/usr/bin/desktopd","desktop-shell");
	check(authorize_shell(shell)==0,"authorize the desktop shell");
	ready=wait_ambient(true,&generation);
	check(ready&&panel_is(41,true)&&ambient_surface(&surface),
		"idle ambient starts on the focused lock surface");
	if(ready&&ambient_surface(&surface))
		lock_id=surface.id,lock_birth=surface.birth;
	check(panel_is(41,true),"the shell applies ambient brightness to the panel");
	check(wait_ambient_pixels(&first_ambient),
		"ambient draws lit pixels for its redacted clock");
	ready=gui_window_output_caps(0,&caps)==0;
	options.format=caps.preferred_format;
	ready=ready&&gui_window_client_open(&late,0)==0&&
		gui_window_client_create(&late,&options,&id)==0&&
		gui_window_client_set_title(&late,"Late Activity")==0&&
		gui_window_client_restack(&late,WINDOW_RESTACK_RAISE,1)==0&&
		gui_window_client_get_info(&late,&info)==0;
	check(ready&&window_unfocused(&late,&info),
		"a window created and raised during ambient stays below the lock");

	check(ambient_action(GUI_WATCH_AMBIENT_SCREEN_OFF_METHOD,generation)==0&&
		panel_is(41,false),
		"screen off powers down the panel and retains the lock");
	(void)wait_ambient(true,&generation);
	check(ambient_action(GUI_WATCH_AMBIENT_SCREEN_ON_METHOD,generation)==0&&panel_is(41,true),
		"screen on powers the panel back on");
	check(first_ambient.count&&wait_ambient_movement(&first_ambient,&resumed_ambient),
		"burn-in movement shifts the lit clock pixels");
	check(submit_notification()==0&&wait_ambient(false,&generation)&&
		window_unfocused(&late,&info),
		"notification wake leaves the desktop behind the lock");
	check(panel_is(173,true),"wake restores the exact original backlight level");
	check(ambient_action(GUI_WATCH_AMBIENT_ENTER_METHOD,generation)==0&&
		gui_wm_client_send_key(WM,(uint32_t)lock_id,(uint64_t)lock_birth,
			KEY_ENTER,true)==0&&
		wait_ambient(false,&generation)&&
		gui_wm_client_send_key(WM,(uint32_t)lock_id,(uint64_t)lock_birth,
			KEY_ENTER,false)==0&&
		window_unfocused(&late,&info),
		"a key wakes ambient while the lock keeps focus");
	check(ambient_action(GUI_WATCH_AMBIENT_ENTER_METHOD,generation)==0&&
		wait_ambient(true,&generation)&&panel_is(41,true),
		"ambient re-enters before ordinary shell teardown");
	stop(shell);
	shell=-1;
	check(panel_is(173,true),
		"ordinary shell teardown restores saved brightness and panel power");
out:
	gui_window_client_close(&late);
	stop(shell);
	stop(notification);
	stop(wm);
	stop(confd);
	if(!failures)puts("watch ambient shell selftest passed");
	return failures?1:0;
}

int main(void)
{
	pid_t worker;
	int status;
	if((worker=fork())<0)return 1;
	if(!worker)_exit(run_tests());
	while(waitpid(worker,&status,0)<0&&errno==EINTR){}
	return WIFEXITED(status)?WEXITSTATUS(status):1;
}
