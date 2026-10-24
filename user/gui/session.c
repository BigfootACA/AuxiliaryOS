/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/session.h>
#include<gui/bus.h>
#include<errno.h>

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
