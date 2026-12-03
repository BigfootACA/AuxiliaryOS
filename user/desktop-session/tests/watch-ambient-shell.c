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
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../notification/protocol.h"

#define OUTPUT "/kernel/window/0"
#define WM "/desktop/wm/0"

static unsigned failures;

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

static int64_t window_field(const char *title,const char *field)
{
	ipcbus_result result={.timeout_ms=250};
	ipcbus_value *args=ipcbus_value_map();
	int64_t value=-1;
	ipcbus_value_set(args,"system",ipcbus_value_bool(true));
	if(!call(WM,"List",args,&result)){
		for(size_t i=0;i<ipcbus_view_count(result.value);i++){
			ipcbus_view entry=ipcbus_view_at(result.value,i);
			const char *name=ipcbus_view_string(ipcbus_view_get(entry,"title"),NULL);
			if(name&&!strcmp(name,title)){
				ipcbus_view_int(ipcbus_view_get(entry,field),&value);
				break;
			}
		}
	}
	ipcbus_result_release(gui_bus(),&result);
	return value;
}

static bool lock_visible(void)
{
	int64_t flags=window_field("Lock Screen","flags");
	return flags>=0&&(flags&WINDOW_STATE_VISIBLE)&&(flags&WINDOW_STATE_FOCUSED);
}

static bool wait_ambient(bool wanted,int64_t *generation)
{
	for(unsigned i=0;i<600;i++){
		ipcbus_result result={0};
		bool active,found=false;
		if(ipcbus_read_property(gui_bus(),GUI_WATCH_AMBIENT_IPC_PATH,
			GUI_WATCH_AMBIENT_STATE_PROPERTY,&result)==0&&result.status==0&&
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
		char *args[]={(char *)path,(char *)applet,"--mode","mobile",NULL};
		if(applet)execv(path,args);
		else{
			args[1]=NULL;
			execv(path,args);
		}
		_exit(127);
	}
	return pid;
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

int main(void)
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
	int64_t generation=0,desktop_frame;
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
		size_t count;
		if(gui_wm_client_list(WM,NULL,0,&count)==0)break;
		usleep(20000);
	}
	notification=start_notificationd();
	for(unsigned i=0;i<250&&!notification_ready();i++)usleep(20000);
	shell=start("/usr/bin/desktopd","desktop-shell");
	ready=wait_ambient(true,&generation);
	check(ready&&lock_visible(),"idle ambient starts on the focused lock surface");
	check(panel_is(41,true),"the shell applies ambient brightness to the panel");
	ready=gui_window_output_caps(0,&caps)==0;
	options.format=caps.preferred_format;
	ready=ready&&gui_window_client_open(&late,0)==0&&
		gui_window_client_create(&late,&options,&id)==0&&
		gui_window_client_set_title(&late,"Late Activity")==0&&
		gui_window_client_restack(&late,WINDOW_RESTACK_RAISE,1)==0&&
		gui_window_client_get_info(&late,&info)==0;
	check(ready&&lock_visible()&&window_field("Lock Screen","z")>info.z,
		"a window created and raised during ambient stays below the lock");

	check(ambient_action(GUI_WATCH_AMBIENT_SCREEN_OFF_METHOD,generation)==0&&
		panel_is(41,false)&&lock_visible(),
		"screen off powers down the panel and retains the lock");
	(void)wait_ambient(true,&generation);
	check(ambient_action(GUI_WATCH_AMBIENT_SCREEN_ON_METHOD,generation)==0&&panel_is(41,true),
		"screen on powers the panel back on");
	desktop_frame=window_field("Desktop Shell","frame");
	check(submit_notification()==0&&wait_ambient(false,&generation)&&
		lock_visible()&&window_field("Desktop Shell","frame")==desktop_frame,
		"notification wake leaves the desktop behind the lock");
	check(panel_is(173,true),"wake restores the exact original backlight level");
	check(ambient_action(GUI_WATCH_AMBIENT_ENTER_METHOD,generation)==0&&
		gui_wm_client_inject_key(WM,KEY_ENTER,true)==0&&
		gui_wm_client_inject_key(WM,KEY_ENTER,false)==0&&
		wait_ambient(false,&generation)&&lock_visible(),
		"a key wakes ambient while the lock keeps focus");
out:
	gui_window_client_close(&late);
	stop(shell);
	stop(notification);
	stop(wm);
	stop(confd);
	if(!failures)puts("watch ambient shell selftest passed");
	return failures?1:0;
}
