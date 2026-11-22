/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/session.h>
#include<gui/bus.h>
#include<errno.h>
#include<stdio.h>

static int gui_session_call_writer(
	const char*method,ipcbus_writer*writer,ipcbus_result*result
){
	int bus;
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_call_method_writer(bus,GUI_SESSION_PATH,method,writer,result)<0){
		ipcbus_writer_fini(writer);
		return -1;
	}
	ipcbus_writer_fini(writer);
	if(result->status<0){errno=-result->status;ipcbus_result_release(bus,result);return -1;}
	return 0;
}

static bool gui_session_number(ipcbus_view value,const char*key,int64_t*result){
	return ipcbus_view_int(ipcbus_view_get(value,key),result);
}

static int gui_session_operation(ipcbus_result*result,gui_session_operation_status*operation){
	int64_t value;
	if(!operation||!gui_session_number(result->value,"token",&value)||value<0)return errno=EPROTO,-1;
	operation->token=(uint64_t)value;
	if(!gui_session_number(result->value,"revision",&value)||value<0)return errno=EPROTO,-1;
	operation->revision=(uint64_t)value;
	if(!gui_session_number(result->value,"owner",&value)||value<0)return errno=EPROTO,-1;
	operation->owner=(uint64_t)value;
	if(!gui_session_number(result->value,"status",&value)||value<0||value>UINT32_MAX)return errno=EPROTO,-1;
	operation->status=(uint32_t)value;
	if(!gui_session_number(result->value,"error",&value)||value<INT32_MIN||value>INT32_MAX)return errno=EPROTO,-1;
	operation->error=(int32_t)value;
	return 0;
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

int gui_session_launch_app(const char*display,const char*app){
	ipcbus_writer writer;
	ipcbus_result result={0};
	char path[96];
	int bus,saved;
	if(!display||!app){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	if(snprintf(path,sizeof(path),"/system/desktop-session/%s",display)>=
		(int)sizeof(path)){errno=ENAMETOOLONG;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"app");ipcbus_write_string(&writer,app);
	ipcbus_write_map_end(&writer);
	if(writer.error){saved=writer.error;ipcbus_writer_fini(&writer);errno=saved;return -1;}
	if(ipcbus_call_method_writer(bus,path,"LaunchApp",&writer,&result)<0){
		saved=errno;ipcbus_writer_fini(&writer);errno=saved;return -1;
	}
	saved=result.status;
	ipcbus_result_release(bus,&result);
	ipcbus_writer_fini(&writer);
	if(saved<0){errno=-saved;return -1;}
	return 0;
}

int gui_session_watch_shown(ipcbus_event_cb callback,void*userdata){
	int bus;
	if(!callback){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	return ipcbus_watch_property(bus,GUI_SESSION_PATH,"DesktopShown",callback,userdata);
}

int gui_session_register_window(gui_session_window_registration*registration){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int bus;int64_t number;
	if(!registration||!registration->window||!registration->handle){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"window");ipcbus_write_int(&writer,registration->window);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,registration->handle);
	ipcbus_write_key(&writer,"display");ipcbus_write_int(&writer,registration->display);
	ipcbus_write_key(&writer,"workspace");ipcbus_write_int(&writer,registration->workspace);
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;ipcbus_writer_fini(&writer);return -1;}
	if(gui_session_call_writer("RegisterWindow",&writer,&result)<0)return -1;
	bus=gui_bus();
	if(!gui_session_number(result.value,"capability",&number)||number<=0){ipcbus_result_release(bus,&result);errno=EPROTO;return -1;}
	registration->capability=(uint64_t)number;
	if(gui_session_number(result.value,"revision",&number)&&number>=0)
		registration->revision=(uint64_t)number;
	ipcbus_result_release(bus,&result);
	return 0;
}

int gui_session_unregister_window(uint32_t window,uint64_t capability){
	ipcbus_writer writer;ipcbus_result result={0};int bus;
	if(!window||!capability){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"window");ipcbus_write_int(&writer,window);
	ipcbus_write_key(&writer,"capability");ipcbus_write_int(&writer,(int64_t)capability);
	ipcbus_write_map_end(&writer);
	if(gui_session_call_writer("UnregisterWindow",&writer,&result)<0)return -1;
	bus=gui_bus();ipcbus_result_release(bus,&result);return 0;
}

int gui_session_move_window_prepare(
	uint32_t window,uint32_t display,uint32_t workspace,const gui_session_rect*rect,
	uint64_t revision,uint64_t capability,gui_session_operation_status*operation
){
	ipcbus_writer writer;ipcbus_result result={0};int bus;
	if(!window||!capability||!operation){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"window");ipcbus_write_int(&writer,window);
	ipcbus_write_key(&writer,"display");ipcbus_write_int(&writer,display);
	ipcbus_write_key(&writer,"workspace");ipcbus_write_int(&writer,workspace);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,(int64_t)revision);
	ipcbus_write_key(&writer,"capability");ipcbus_write_int(&writer,(int64_t)capability);
	if(rect){
		ipcbus_write_key(&writer,"rect");ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"x");ipcbus_write_int(&writer,rect->x);
		ipcbus_write_key(&writer,"y");ipcbus_write_int(&writer,rect->y);
		ipcbus_write_key(&writer,"width");ipcbus_write_int(&writer,rect->width);
		ipcbus_write_key(&writer,"height");ipcbus_write_int(&writer,rect->height);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_map_end(&writer);
	if(gui_session_call_writer("MoveWindowPrepare",&writer,&result)<0)return -1;
	bus=gui_bus();
	if(gui_session_operation(&result,operation)<0){ipcbus_result_release(bus,&result);return -1;}
	ipcbus_result_release(bus,&result);return 0;
}

static int gui_session_operation_call(
	const char*method,const gui_session_operation_status*operation,uint64_t capability
){
	ipcbus_writer writer;ipcbus_result result={0};int bus;
	if(!operation||!operation->token||!capability){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"token");ipcbus_write_int(&writer,(int64_t)operation->token);
	ipcbus_write_key(&writer,"capability");ipcbus_write_int(&writer,(int64_t)capability);
	ipcbus_write_map_end(&writer);
	if(gui_session_call_writer(method,&writer,&result)<0)return -1;
	bus=gui_bus();ipcbus_result_release(bus,&result);return 0;
}

int gui_session_move_window_commit(const gui_session_operation_status*operation,uint64_t capability){
	return gui_session_operation_call("MoveWindowCommit",operation,capability);
}

int gui_session_move_window_abort(const gui_session_operation_status*operation,uint64_t capability){
	return gui_session_operation_call("MoveWindowAbort",operation,capability);
}

int gui_session_move_window_status(
	const gui_session_operation_status*operation,uint64_t capability,
	gui_session_operation_status*status
){
	ipcbus_writer writer;ipcbus_result result={0};int bus;
	if(!operation||!operation->token||!capability||!status){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"token");ipcbus_write_int(&writer,(int64_t)operation->token);
	ipcbus_write_key(&writer,"capability");ipcbus_write_int(&writer,(int64_t)capability);
	ipcbus_write_map_end(&writer);
	if(gui_session_call_writer("MoveWindowStatus",&writer,&result)<0)return -1;
	bus=gui_bus();
	if(gui_session_operation(&result,status)<0){ipcbus_result_release(bus,&result);return -1;}
	ipcbus_result_release(bus,&result);
	return 0;
}

int gui_session_watch_topology(ipcbus_event_cb callback,void*userdata){
	int bus;
	if(!callback){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	return ipcbus_watch_property(bus,GUI_SESSION_PATH,"Topology",callback,userdata);
}

int gui_session_watch_windows(ipcbus_event_cb callback,void*userdata){
	int bus;
	if(!callback){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	return ipcbus_watch_property(bus,GUI_SESSION_PATH,"Windows",callback,userdata);
}
