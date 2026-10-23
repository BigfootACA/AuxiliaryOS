/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/session.h>
#include<gui/bus.h>
#include<errno.h>
#include<time.h>

int gui_session_prefs_saved(void){
	ipcbus_writer writer;
	struct timespec now;
	int bus,result;
	if((bus=gui_bus())<0)return -1;
	/* Any value other than the last will do; the time keeps two savers apart. */
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_int(&writer,(int64_t)now.tv_sec*1000000000+now.tv_nsec);
	if(writer.error){
		errno=writer.error;
		ipcbus_writer_fini(&writer);
		return -1;
	}
	result=ipcbus_write_property_writer(bus,GUI_SESSION_PATH,"PrefsSaved",&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-1:0;
}

int gui_session_watch_prefs(ipcbus_event_cb callback,void*userdata){
	int bus;
	if(!callback){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	return ipcbus_watch_property(bus,GUI_SESSION_PATH,"PrefsSaved",callback,userdata);
}

static int gui_session_call(const char*method){
	ipcbus_result result={0};
	int bus,status;
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_call_method(bus,GUI_SESSION_PATH,method,NULL,&result)<0)return -1;
	status=result.status;
	ipcbus_result_release(bus,&result);
	if(status<0){errno=-status;return -1;}
	return 0;
}

int gui_session_logout(void){
	return gui_session_call("Logout");
}

int gui_session_continue(void){
	return gui_session_call("Continue");
}

int gui_session_shown(void){
	return gui_session_call("Shown");
}

int gui_session_watch_shown(ipcbus_event_cb callback,void*userdata){
	int bus;
	if(!callback){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	return ipcbus_watch_property(bus,GUI_SESSION_PATH,"DesktopShown",callback,userdata);
}
