/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../widget.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-dialog.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

typedef struct answer{
	unsigned calls;
	int status,fd;
	size_t files;
	char value[GUI_WIDGET_TEXT_MAX+1];
}answer;

static unsigned checks,failures;
static widget_service service;
static window_fake output;
static int client,peer;
static const char test_path[]="/test/widget-activity";

static void check(bool ok,const char*name){
	checks++;
	if(!ok){failures++;printf("FAIL: widget %s\n",name);}
}

static void done(int bus,int handle,const ipcbus_message*msg,void*opaque){
	answer*a=opaque;
	const char*text;
	ipcbus_view v;
	(void)bus;(void)handle;
	a->calls++;a->status=msg->error?-msg->error:msg->status;
	a->fd=-1;
	if(a->status)return;
	text=ipcbus_view_string(ipcbus_view_get(msg->value,"text"),NULL);
	if(!text)text=ipcbus_view_string(ipcbus_view_get(msg->value,"choice"),NULL);
	v=ipcbus_view_get(msg->value,"files");
	if((a->files=ipcbus_view_count(v))){
		ipcbus_view file=ipcbus_view_at(v,0);
		text=ipcbus_view_string(ipcbus_view_get(file,"displayName"),NULL);
		a->fd=ipcbus_view_take_fd(ipcbus_view_get(file,"fd"));
	}
	if(text)strlcpy(a->value,text,sizeof(a->value));
}

static void pump(void){
	for(unsigned i=0;i<4;i++){
		check(widget_step(&service,0)==0,"dispatch provider");
		check(ipcbus_poll(client,0)>=0&&ipcbus_poll(peer,0)>=0,"dispatch both callers");
	}
}

static void field(ipcbus_writer*w,const char*key,const char*str){
	ipcbus_write_key(w,key);ipcbus_write_string(w,str);
}

static void number(ipcbus_writer*w,const char*key,int64_t n){
	ipcbus_write_key(w,key);ipcbus_write_int(w,n);
}

static int submit(int bus,answer*a,int id,const char*param,int fd,bool forged){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	number(&w,"request",id);field(&w,"title","Widget test");
	if(forged)number(&w,"uid",0);
	switch(service.kind){
		case GUI_WIDGET_INPUT:field(&w,"initialText",param);break;
		case GUI_WIDGET_MESSAGE:
			ipcbus_write_key(&w,"choices");ipcbus_write_array_begin(&w);
			ipcbus_write_map_begin(&w);field(&w,"id","allow");field(&w,"label","First");ipcbus_write_map_end(&w);
			ipcbus_write_map_begin(&w);field(&w,"id",param);field(&w,"label","Second");ipcbus_write_map_end(&w);
			ipcbus_write_array_end(&w);break;
		case GUI_WIDGET_FILE:
			field(&w,"mode",param);
			ipcbus_write_key(&w,"files");ipcbus_write_array_begin(&w);
			ipcbus_write_map_begin(&w);field(&w,"displayName","fixture");
			if(fd<0)field(&w,"path","/etc/passwd");
			else{ipcbus_write_key(&w,"fd");ipcbus_write_fd(&w,fd);}
			ipcbus_write_map_end(&w);ipcbus_write_array_end(&w);break;
	}
	ipcbus_write_map_end(&w);
	int handle=ipcbus_call_method_async_writer(bus,test_path,"Start",&w,0,done,a);
	ipcbus_writer_fini(&w);
	return handle;
}

static void cancel(int bus,int id,answer*a){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	number(&w,"request",id);ipcbus_write_map_end(&w);
	check(ipcbus_call_method_async_writer(bus,test_path,"Cancel",&w,0,done,a)>=0,"send Cancel");
	ipcbus_writer_fini(&w);pump();
}

static void lifecycle(const char*param,int fd){
	answer a={0},b={0},wrong={0},duplicate={0},c={0};
	int handle=submit(client,&a,1,param,fd,false);
	check(handle>=0&&submit(peer,&b,1,param,fd,false)>=0,"two callers use the same request number");
	pump();
	check(service.count==2&&service.window&&service.queue[0]->uid==getuid()&&
		service.queue[0]->bus==ipcbus_bus_id(client),"kernel identity and private active window");
	if(service.count!=2)return;
	submit(client,&duplicate,1,param,fd,false);pump();
	check(duplicate.calls==1&&duplicate.status==-EEXIST&&service.count==2,"duplicate pending ID rejected");
	cancel(peer,2,&wrong);
	check(wrong.calls==1&&wrong.status==-ENOENT&&!a.calls&&!b.calls,"unknown cancellation returns no payload");
	cancel(peer,1,&c);
	check(!c.status&&b.calls==1&&b.status==-ECANCELED&&!a.calls&&service.count==1,
		"same-UID peer cannot cancel the first caller");
	service.queue[0]->deadline=widget_now();pump();
	check(a.calls==1&&a.status==-ETIMEDOUT&&!service.window&&!service.count,"expiry is not user cancel");
	a=(answer){0};handle=submit(client,&a,1,param,fd,false);pump();
	check(handle>=0&&service.count==1,"new request after expiry");
	if(handle>=0)ipcbus_close(handle);
	pump();check(!service.count&&!service.window&&!a.calls,"withdrawn call closes UI without stale reply");
	a=(answer){0};submit(client,&a,1,param,fd,true);pump();
	check(a.status==-EINVAL&&!service.count,"reject caller-supplied identity");
}

static void process_death(void){
	int ready[2],hold[2],status;
	if(pipe(ready)||pipe(hold)){check(false,"create caller pipes");return;}
	pid_t pid=fork();
	if(!pid){
		answer a={0};char c;
		close(ready[0]);close(hold[1]);
		int bus=ipcbus_create();
		if(bus<0||submit(bus,&a,1,"private",-1,false)<0)_exit(2);
		write(ready[1],"x",1);read(hold[0],&c,1);_exit(0);
	}
	close(ready[1]);close(hold[0]);char c;
	check(pid>0&&read(ready[0],&c,1)==1,"caller process submits");
	pump();check(service.count==1&&service.window,"request displayed before caller exit");
	close(hold[1]);close(ready[0]);
	if(pid>0)while(waitpid(pid,&status,0)<0&&errno==EINTR);
	pump();check(!service.window&&!service.count,"caller exit releases live request");
}

static void embedded_done(void*opaque,aux_lv_dialog_response response,const char*text){
	answer*a=opaque;
	a->calls++;a->status=response==AUX_LV_DIALOG_ACCEPT?0:-ECANCELED;
	strlcpy(a->value,text?:"",sizeof(a->value));
}

static void embedded(gui_widget_kind kind,answer*a){
	struct aux_lv_window_create options={.title="Owner",.width=400,.height=320,
		.ops=&window_fake_ops,.ops_opaque=&output};
	aux_lv_window*parent=aux_lv_window_create(&options);
	check(parent!=NULL,"embedded parent window");
	if(!parent)return;
	output.created=false;
	struct aux_lv_dialog_options opts={.kind=kind==GUI_WIDGET_INPUT?AUX_LV_DIALOG_INPUT:AUX_LV_DIALOG_MESSAGE,
		.title="Widget test",.initial_text="sample",.accept_label="First",.cancellable=true};
	aux_lv_dialog*d=aux_lv_dialog_show(parent,&opts,embedded_done,a);
	check(d!=NULL,"embedded dialog");
	if(d){
		if(kind==GUI_WIDGET_INPUT)lv_obj_send_event(aux_lv_dialog_input(d),LV_EVENT_READY,NULL);
		else aux_lv_dialog_complete(d,AUX_LV_DIALOG_ACCEPT);
		aux_lv_timer_handler();
	}
	aux_lv_window_destroy(parent);
}

static void text_results(void){
	answer a={0},local={0},bad={0};
	bool input=service.kind==GUI_WIDGET_INPUT;
	embedded(service.kind,&local);
	submit(client,&a,1,input?"sample":"deny",-1,false);pump();
	if(service.window){
		output.info.focused=false;
		lv_obj_send_event(input?service.input:service.queue[0]->options[0].control,
			input?LV_EVENT_READY:LV_EVENT_CLICKED,NULL);
		pump();
		check(!a.calls&&service.window,"background input cannot commit");
		output.info.focused=true;
		lv_obj_send_event(input?service.input:service.queue[0]->options[0].control,
			input?LV_EVENT_READY:LV_EVENT_CLICKED,NULL);
		pump();
	}
	check(local.calls==1&&!local.status&&a.calls==1&&!a.status&&
		!strcmp(a.value,input?local.value:"allow"),"activity agrees with embedded accept result");
	if(input){
		a=(answer){0};submit(client,&a,1,"",-1,false);pump();
		if(service.input)lv_obj_send_event(service.input,LV_EVENT_READY,NULL);
		pump();check(a.calls==1&&!a.status&&!a.value[0],"empty accepted text");
		submit(client,&bad,1,"a\nb",-1,false);pump();
		check(bad.status==-EINVAL,"reject multiline initial value");
		static char limit[GUI_WIDGET_TEXT_MAX+3];
		for(size_t i=0;i<GUI_WIDGET_TEXT_MAX;i+=2)memcpy(limit+i,"é",2);
		a=(answer){0};submit(client,&a,1,limit,-1,false);pump();
		if(service.input)lv_obj_send_event(service.input,LV_EVENT_READY,NULL);
		pump();check(a.calls==1&&!a.status&&!strcmp(a.value,limit),"exact UTF-8 byte limit accepts");
		strcpy(limit+GUI_WIDGET_TEXT_MAX,"é");
		a=(answer){0};submit(client,&a,1,limit,-1,false);pump();
		check(a.calls==1&&a.status==-EINVAL&&!service.count,"over-limit UTF-8 initial text rejected");
		a=(answer){0};submit(client,&a,1,"",-1,false);pump();
		if(service.input){
			lv_textarea_set_text(service.input,limit);
			lv_obj_send_event(service.input,LV_EVENT_READY,NULL);
		}
		pump();check(a.calls==1&&a.status==-E2BIG&&!service.count,"over-limit edited text returns E2BIG");
		if(service.count){answer ack={0};cancel(client,1,&ack);}
		process_death();
	}else{
		submit(client,&bad,1,"allow",-1,false);pump();
		check(bad.status==-EINVAL,"duplicate choice IDs rejected");
		a=(answer){0};submit(client,&a,1,"deny",-1,false);pump();
		if(service.window)lv_obj_send_event(service.queue[0]->options[1].control,LV_EVENT_CLICKED,NULL);
		pump();check(a.calls==1&&!a.status&&!strcmp(a.value,"deny"),"second choice returns its stable ID");
	}
}

static void file_results(void){
	answer a={0};
	char path[]="/tmp/widget-selection-XXXXXX",data[4]={0};
	int fd=mkstemp(path);
	check(fd>=0,"create a caller-owned file");
	if(fd<0)return;
	check(write(fd,"abc",3)==3&&lseek(fd,0,SEEK_SET)==0,"prepare selected file");
	int writable=fd;fd=open(path,O_RDONLY);unlink(path);
	lifecycle("open",fd);
	submit(client,&a,1,"open",fd,false);pump();
	if(service.window)lv_obj_send_event(service.queue[0]->options[0].control,LV_EVENT_CLICKED,NULL);
	pump();check(a.calls==1&&!a.status&&a.files==1&&!strcmp(a.value,"fixture")&&a.fd>=0&&
		read(a.fd,data,3)==3&&!strcmp(data,"abc")&&(fcntl(a.fd,F_GETFL)&O_ACCMODE)==O_RDONLY,
		"selected handle pins the original file and keeps caller rights");
	if(a.fd>=0)close(a.fd);
	a=(answer){0};submit(client,&a,1,"save",fd,false);pump();
	check(a.calls==1&&a.status==-EACCES,"save refuses a read-only file");
	a=(answer){0};submit(client,&a,1,"folder",fd,false);pump();
	check(a.calls==1&&a.status==-EINVAL,"folder refuses a regular file");
	a=(answer){0};submit(client,&a,1,"open",-1,false);pump();
	check(a.calls==1&&a.status==-EINVAL&&a.fd<0,"path alone cannot cause a privileged open");
	a=(answer){0};submit(client,&a,1,"save",writable,false);pump();
	if(service.window)lv_obj_send_event(service.queue[0]->options[0].control,LV_EVENT_CLICKED,NULL);
	pump();
	struct stat st;
	check(a.calls==1&&!a.status&&a.fd>=0&&!fstat(a.fd,&st)&&st.st_size==3,
		"writable selection does not truncate on approval");
	if(a.fd>=0)close(a.fd);
	int dir=open("/tmp",O_RDONLY|O_DIRECTORY);
	a=(answer){0};submit(client,&a,1,"folder",dir,false);pump();
	if(service.window)lv_obj_send_event(service.queue[0]->options[0].control,LV_EVENT_CLICKED,NULL);
	pump();check(a.calls==1&&!a.status&&a.fd>=0&&!fstat(a.fd,&st)&&S_ISDIR(st.st_mode),
		"folder selection returns the offered directory handle");
	if(a.fd>=0)close(a.fd);
	if(dir>=0)close(dir);
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	number(&w,"request",1);field(&w,"title","Choose files");
	ipcbus_write_key(&w,"multiple");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"files");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<2;i++){
		ipcbus_write_map_begin(&w);field(&w,"displayName",i?"second":"first");
		ipcbus_write_key(&w,"fd");ipcbus_write_fd(&w,i?writable:fd);ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);ipcbus_write_map_end(&w);
	a=(answer){0};
	check(ipcbus_call_method_async_writer(client,test_path,"Start",&w,0,done,&a)>=0,"submit multiple files");
	ipcbus_writer_fini(&w);pump();
	if(service.window){
		lv_obj_t*screen=aux_lv_window_screen(service.window);
		lv_obj_t*ok=lv_obj_get_child(screen,-2);
		lv_obj_send_event(ok,LV_EVENT_CLICKED,NULL);pump();
		check(!a.calls&&service.window,"empty multi-selection stays open");
		lv_obj_add_state(service.queue[0]->options[1].control,LV_STATE_CHECKED);
		lv_obj_add_state(service.queue[0]->options[0].control,LV_STATE_CHECKED);
		lv_obj_send_event(ok,LV_EVENT_CLICKED,NULL);pump();
	}
	check(a.calls==1&&!a.status&&a.files==2&&!strcmp(a.value,"first")&&a.fd>=0&&
		(fcntl(a.fd,F_GETFL)&O_ACCMODE)==O_RDONLY,"multiple files preserve offer order and rights");
	if(a.fd>=0)close(a.fd);
	close(writable);close(fd);
}

int main(void){
	window_fake_init(&output,640,480);
	client=ipcbus_create();peer=ipcbus_create();
	for(gui_widget_kind k=GUI_WIDGET_FILE;k<=GUI_WIDGET_MESSAGE;k++){
		service=(widget_service){.ops=&window_fake_ops,.opaque=&output};
		if(widget_open(&service,ipcbus_create(),k,test_path)<0){check(false,"register independent service");continue;}
		if(k==GUI_WIDGET_FILE)file_results();
		else{lifecycle(k==GUI_WIDGET_INPUT?"sample":"deny",-1);text_results();}
		widget_close(&service);
	}
	ipcbus_destroy(client);ipcbus_destroy(peer);window_fake_fini(&output);
	printf("widget activities: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
