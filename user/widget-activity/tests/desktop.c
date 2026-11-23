/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/wm-client.h>
#include<gui/widget-activity.h>
#include<linux/input-event-codes.h>
#include<sys/window.h>
#include<tests/wait.h>
#include<fcntl.h>
#include<signal.h>
#include<string.h>

static unsigned checks,failures;
static struct wm_window_info windows[64];

static bool check(bool ok,const char*name){
	checks++;
	if(!ok){failures++;printf("FAIL: activity desktop %s (errno %d)\n",name,errno);}
	return ok;
}

static void stop(pid_t pid){
	if(pid>0){kill(pid,SIGTERM);while(waitpid(pid,NULL,0)<0&&errno==EINTR);}
}

static pid_t launch(const char*path,bool ready){
	int p[2];
	if(pipe(p)<0)return -1;
	pid_t pid=fork();
	if(!pid){
		close(p[0]);
		if(ready){char fd[24];snprintf(fd,sizeof(fd),"%d",p[1]);setenv("ESYSMGR_STARTUP_FD",fd,1);}
		else close(p[1]);
		char*const args[]={(char*)path,NULL};
		execv(path,args);_exit(127);
	}
	close(p[1]);
	if(pid>0&&ready){
		char buf[3];struct pollfd pollfd={.fd=p[0],.events=POLLIN};
		if(poll(&pollfd,1,10000)<=0||read(p[0],buf,3)!=3||memcmp(buf,"OK\n",3)){
			stop(pid);pid=-1;
		}
	}
	close(p[0]);return pid;
}

static uint32_t visible(pid_t pid,uint64_t*birth){
	size_t n=0;
	if(gui_wm_client_scene_tasks(NULL,windows,64,&n)<0)return 0;
	for(size_t i=0;i<n;i++)if(windows[i].owner_pid==pid&&windows[i].frame&&
		(windows[i].flags&WINDOW_STATE_VISIBLE)){
			if(birth)*birth=windows[i].birth;
			return windows[i].id;
		}
	return 0;
}

static uint32_t screenshot(void){
	struct wm_snapshot_info info;
	void*pixels=NULL;
	uint32_t hash=2166136261U;
	if(gui_wm_client_screenshot(NULL,&pixels,&info)<0)return 0;
	for(size_t i=0;i<info.data_size;i++)hash=(hash^((uint8_t*)pixels)[i])*16777619U;
	free(pixels);return hash;
}

static void answer(int bus,int handle,const ipcbus_message*msg,void*opaque){
	int*result=opaque;
	(void)bus;(void)handle;
	*result=msg->error?-msg->error:msg->status;
}

static void one(int bus,gui_widget_kind kind,const char*exe){
	ipcbus_writer w;
	int fd=-1,reply=1;
	pid_t pid=launch(exe,true);
	check(pid>0,exe);
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"request");ipcbus_write_int(&w,7);
	ipcbus_write_key(&w,"title");ipcbus_write_string(&w,"Test");
	if(kind==GUI_WIDGET_FILE){
		ipcbus_write_key(&w,"path");ipcbus_write_string(&w,"/etc/passwd");
	}else if(kind==GUI_WIDGET_INPUT){
		ipcbus_write_key(&w,"initialText");ipcbus_write_string(&w,"two\nlines");
	}else{
		ipcbus_write_key(&w,"choices");ipcbus_write_array_begin(&w);ipcbus_write_array_end(&w);
		ipcbus_write_key(&w,"uid");ipcbus_write_int(&w,0);
	}
	ipcbus_write_map_end(&w);
	int invalid=gui_widget_start(bus,kind,&w,answer,&reply);
	ipcbus_writer_fini(&w);
	if(invalid<0)reply=-errno;
	uint64_t deadline=test_wait_now()+2000;
	while(reply==1&&test_wait_now()<deadline)ipcbus_poll(bus,20);
	check(reply==-EINVAL,kind==GUI_WIDGET_FILE?"reject a path instead of caller authority":
		kind==GUI_WIDGET_INPUT?"reject multiline input":"reject forged caller identity");
	if(reply==1&&invalid>=0)ipcbus_close(invalid);
	if(pid<0)return;
	reply=1;
	uint32_t before=screenshot(),id=0,after=0;
	uint64_t birth=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"title");ipcbus_write_string(&w,"Test window");
	ipcbus_write_key(&w,"request");ipcbus_write_int(&w,7);
	if(kind==GUI_WIDGET_FILE){
		fd=open("/etc/passwd",O_RDONLY);
		ipcbus_write_key(&w,"files");ipcbus_write_array_begin(&w);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"displayName");ipcbus_write_string(&w,"fixture");
		ipcbus_write_key(&w,"fd");ipcbus_write_fd(&w,fd);
		ipcbus_write_map_end(&w);ipcbus_write_array_end(&w);
	}else if(kind==GUI_WIDGET_MESSAGE){
		ipcbus_write_key(&w,"choices");ipcbus_write_array_begin(&w);ipcbus_write_array_end(&w);
	}
	ipcbus_write_map_end(&w);
	int call=gui_widget_start(bus,kind,&w,answer,&reply);
	ipcbus_writer_fini(&w);
	if(fd>=0)close(fd);
	if(check(call>=0,"Start reaches the independent provider")){
		uint64_t until=test_wait_now()+12000;
		while(reply==1&&!(id=visible(pid,&birth))&&test_wait_now()<until)ipcbus_poll(bus,20);
		if(check(id!=0,"window belongs to the provider process")){
			do{after=screenshot();if(after&&after!=before)break;usleep(20000);}while(test_wait_now()<until);
			check(before&&after&&before!=after,"compositor captures the window");
			/* The WM keeps application controls owner-bound; process death tests cleanup. */
			stop(pid);pid=-1;
			while(reply==1&&test_wait_now()<until)ipcbus_poll(bus,20);
		}
		check(reply==-ECANCELED||reply==-EPIPE,
			"provider exit cancels the originating call");
		if(reply==1)ipcbus_close(call);
	}
	stop(pid);
}

int widget_desktop_selftest_main(int argc,char**argv){
	int bus=ipcbus_create();
	pid_t wm=launch("/bin/window-manager",false);
	(void)argc;(void)argv;
	size_t n;
	uint64_t until=test_wait_now()+15000;
	while(gui_wm_client_scene_tasks(NULL,windows,64,&n)<0&&test_wait_now()<until)usleep(20000);
	if(check(bus>=0&&wm>0&&gui_wm_client_scene_tasks(NULL,windows,64,&n)==0,"real window manager starts")){
		one(bus,GUI_WIDGET_FILE,"/bin/file-chooser-activity");
		one(bus,GUI_WIDGET_INPUT,"/bin/input-activity");
		one(bus,GUI_WIDGET_MESSAGE,"/bin/message-activity");
	}
	stop(wm);if(bus>=0)ipcbus_destroy(bus);
	printf("widget desktop: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}

int widget_activation_selftest_main(int argc,char**argv){
	(void)argc;(void)argv;
	if(setgid(1000)<0||setuid(1000)<0)return 1;
	int bus=ipcbus_create();
	if(bus<0)return 1;
	for(gui_widget_kind kind=GUI_WIDGET_FILE;kind<=GUI_WIDGET_MESSAGE;kind++){
		ipcbus_writer w;
		int reply=1;
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"uid");ipcbus_write_int(&w,0);
		ipcbus_write_map_end(&w);
		int call=gui_widget_start(bus,kind,&w,answer,&reply);
		ipcbus_writer_fini(&w);
		if(call<0)reply=-errno;
		uint64_t limit=test_wait_now()+30000;
		while(reply==1&&test_wait_now()<limit)ipcbus_poll(bus,100);
		if(reply!=-EINVAL){
			ipcbus_result result={0};
			ipcbus_value*args=ipcbus_value_map();
			const char*unit=kind==GUI_WIDGET_FILE?"file-chooser-activity":
				kind==GUI_WIDGET_INPUT?"input-activity":"message-activity";
			ipcbus_value_set(args,"name",ipcbus_value_string(unit));
			int rc=ipcbus_call_method(bus,"/system/esysmgr","Get",args,&result);
			printf("%s: Start %d, unit %d, status %s, reason %s\n",unit,reply,rc<0?-errno:result.status,
				ipcbus_view_string(ipcbus_view_get(result.value,"status"),NULL)?:"unknown",
				ipcbus_view_string(ipcbus_view_get(result.value,"reason"),NULL)?:"unknown");
			ipcbus_result_release(bus,&result);ipcbus_value_free(args);
		}
		check(reply==-EINVAL,"unprivileged call activates the unit and reaches its parser");
		if(reply==1&&call>=0)ipcbus_close(call);
		if(reply==-EINVAL){
			ipcbus_result state={0};
			ipcbus_value*args=ipcbus_value_map();
			const char*unit=kind==GUI_WIDGET_FILE?"file-chooser-activity":
				kind==GUI_WIDGET_INPUT?"input-activity":"message-activity";
			ipcbus_value_set(args,"name",ipcbus_value_string(unit));
			int rc=ipcbus_call_method(bus,"/system/esysmgr","Get",args,&state);
			const char*status=ipcbus_view_string(ipcbus_view_get(state.value,"status"),NULL);
			check(rc>=0&&!state.status&&status&&!strcmp(status,"running"),"system service is running");
			ipcbus_result_release(bus,&state);ipcbus_value_free(args);
		}
	}
	ipcbus_destroy(bus);
	printf("widget activation: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
