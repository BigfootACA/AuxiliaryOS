/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../widget.h"
#include"../../gui/tests/window-fake.h"
#include<fcntl.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

struct selection{int fd;bool done;};

static void selected(int bus,int handle,const ipcbus_message*msg,void*opaque){
	struct selection*pick=opaque;
	(void)bus;(void)handle;
	pick->done=true;
	if(msg->status||msg->error)return;
	ipcbus_view files=ipcbus_view_get(msg->value,"files");
	if(ipcbus_view_count(files)!=1)return;
	ipcbus_view file=ipcbus_view_at(files,0);
	const char*label=ipcbus_view_string(ipcbus_view_get(file,"displayName"),NULL);
	if(label&&!strcmp(label,"example.txt"))pick->fd=ipcbus_view_take_fd(ipcbus_view_get(file,"fd"));
}

bool widget_matches_portal(int bus,const char*path,int portal_fd){
	static window_fake output;
	const char*test="/test/widget-file-compat";
	struct selection pick={.fd=-1};
	widget_service s={.ops=&window_fake_ops,.opaque=&output};
	struct stat a,b;
	int fd=open(path,O_RDONLY),call;
	bool matches=false;
	if(fd<0)return false;
	window_fake_init(&output,640,480);
	if(widget_open(&s,ipcbus_create(),GUI_WIDGET_FILE,test)<0)goto out;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"request");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"title");ipcbus_write_string(&w,"Choose fixture");
	ipcbus_write_key(&w,"files");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"displayName");ipcbus_write_string(&w,"example.txt");
	ipcbus_write_key(&w,"fd");ipcbus_write_fd(&w,fd);
	ipcbus_write_map_end(&w);ipcbus_write_array_end(&w);ipcbus_write_map_end(&w);
	call=ipcbus_call_method_async_writer(bus,test,"Start",&w,0,selected,&pick);
	ipcbus_writer_fini(&w);
	if(call>=0){
		for(unsigned i=0;i<4&&!s.window;i++)widget_step(&s,0);
		if(s.window)lv_obj_send_event(s.queue[0]->options[0].control,LV_EVENT_CLICKED,NULL);
		for(unsigned i=0;i<4&&!pick.done;i++){widget_step(&s,0);ipcbus_poll(bus,0);}
		if(!pick.done)ipcbus_close(call);
	}
	if(pick.fd>=0){
		matches=!fstat(portal_fd,&a)&&!fstat(pick.fd,&b)&&a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&
			(fcntl(portal_fd,F_GETFL)&O_ACCMODE)==(fcntl(pick.fd,F_GETFL)&O_ACCMODE);
		close(pick.fd);
	}
	widget_close(&s);
out:
	close(fd);window_fake_fini(&output);
	return matches;
}
