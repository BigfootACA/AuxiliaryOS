/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/widget-activity.h>
#include<errno.h>

const char*gui_widget_path(gui_widget_kind kind){
	switch(kind){
		case GUI_WIDGET_FILE:return "/system/activities/FileChooser";
		case GUI_WIDGET_INPUT:return "/system/activities/Input";
		case GUI_WIDGET_MESSAGE:return "/system/activities/Message";
		default:return NULL;
	}
}

int gui_widget_start(int bus,gui_widget_kind kind,ipcbus_writer*options,
	ipcbus_done_cb done,void*opaque){
	const char*path=gui_widget_path(kind);
	if(!path||!options||!done){errno=EINVAL;return -1;}
	return ipcbus_call_method_async_writer(bus,path,"Start",options,
		GUI_WIDGET_TIMEOUT_MAX+5000,done,opaque);
}
