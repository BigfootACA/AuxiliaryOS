/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The shell role of the test image's desktop-session unit.
 *
 * Only an application desktop-session launched may open a window, and only
 * the shell may ask for one. A test that wants a package on the screen has
 * the shell role ask: this program is that role, leaves a helper in its
 * cgroup when root made LAUNCH_MARKER, and becomes the shipped shell. Root
 * runs it with --launch APP, which the helper passes to LaunchApp.
 *
 * A session that is root starts the shipped shell itself, in the unit's own
 * group. There --launch joins that group and asks as the shell would.
 */
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#define LAUNCH_MARKER "/run/desktop-session-test-launch"
#define LAUNCH_PATH "/test/desktop-launch"
#define LAUNCH_TIMEOUT_MS 60000
#define SESSION_UNIT "desktop-session"
#define SESSION_CGROUP "/sys/fs/cgroup/system/" SESSION_UNIT "/cgroup.procs"
#define SHELL_PROGRAM "/bin/desktop-shell"

typedef struct launch_request{
	const char*app;
	int32_t status;
	bool done;
}launch_request;

static uint64_t now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}

// call a method with one argument, and give its status or a negative errno
static int32_t call_with(int bus,const char*path,const char*name,const char*key,ipcbus_value*value){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int32_t status;
	if(!args||ipcbus_value_set(args,key,value)<0){
		ipcbus_value_free(args);
		return -ENOMEM;
	}
	status=ipcbus_call_method(bus,path,name,args,&result)<0?-errno:result.status;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	return status;
}

static void request_up(int bus,int watch,const ipcbus_message*message,void*userdata){
	(void)bus;
	(void)watch;
	if(message&&message->type==IPCBUS_MSG_UP)*(bool*)userdata=true;
}

static void serve_request(int bus,const char*session){
	ipcbus_result next={0};
	const char*app;
	char name[64]={0};
	if(ipcbus_call_method(bus,LAUNCH_PATH,"Next",NULL,&next)<0)return;
	app=next.status<0?NULL:ipcbus_view_string(ipcbus_view_get(next.value,"app"),NULL);
	if(app)snprintf(name,sizeof(name),"%s",app);
	ipcbus_result_release(bus,&next);
	if(!name[0])return;
	int32_t status=call_with(bus,session,"LaunchApp","app",ipcbus_value_string(name));
	(void)call_with(bus,LAUNCH_PATH,"Done","status",ipcbus_value_int(status));
}

static int helper(const char*display,pid_t shell){
	char session[96];
	bool pending=false;
	int bus;
	if(prctl(PR_SET_PDEATHSIG,SIGKILL,0,0,0)<0||getppid()!=shell)return 1;
	if(snprintf(session,sizeof(session),"/system/desktop-session/%s",display)>=(int)sizeof(session))return 1;
	if((bus=ipcbus_create())<0||ipcbus_watch_method(bus,LAUNCH_PATH,"Next",request_up,&pending)<0){
		fprintf(stderr,"desktop-test-shell: %s\n",strerror(errno));
		return 1;
	}
	while(ipcbus_poll(bus,-1)>=0||errno==EINTR){
		if(!pending)continue;
		pending=false;
		serve_request(bus,session);
	}
	return 1;
}

static bool launch_wanted(void){
	struct stat st;
	return !lstat(LAUNCH_MARKER,&st)&&S_ISREG(st.st_mode)&&!st.st_uid&&!(st.st_mode&(S_IWGRP|S_IWOTH));
}

static int become_shell(int argc,char**argv){
	const char*display=NULL;
	pid_t shell=getpid(),child;
	for(int index=1;index+1<argc;index++)
		if(!strcmp(argv[index],"--display"))display=argv[index+1];
	if(display&&launch_wanted()){
		if((child=fork())<0){
			fprintf(stderr,"desktop-test-shell: fork: %s\n",strerror(errno));
			return 127;
		}
		if(!child)_exit(helper(display,shell));
	}
	// exec drops the role unless its holder asks to keep it
	if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,SESSION_UNIT,0,0)<0){
		fprintf(stderr,"desktop-test-shell: role: %s\n",strerror(errno));
		return 127;
	}
	argv[0]=SHELL_PROGRAM;
	execv(SHELL_PROGRAM,argv);
	fprintf(stderr,"desktop-test-shell: " SHELL_PROGRAM ": %s\n",strerror(errno));
	return 127;
}

static bool from_shell(int bus,const ipcbus_message*message){
	return ipcbus_peer_component(bus,message,SESSION_UNIT,"shell");
}

static int32_t on_next(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	const launch_request*request=userdata;
	ipcbus_value*answer;
	int32_t status=0;
	if(!from_shell(bus,message))return -EACCES;
	if(!(answer=ipcbus_value_map())||ipcbus_value_set(answer,"app",ipcbus_value_string(request->app))<0)
		status=-ENOMEM;
	else if(ipcbus_reply(call,0,answer)<0)status=-errno;
	ipcbus_value_free(answer);
	return status;
}

static int32_t on_done(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	launch_request*request=userdata;
	int64_t status;
	(void)call;
	if(!from_shell(bus,message))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"status"),&status))return -EINVAL;
	request->status=(int32_t)status;
	request->done=true;
	return 0;
}

// ask from the unit's own group; false when this session takes that only from its shell's component
static bool launch_direct(const char*app,int32_t*status){
	pid_t child=fork();
	int ended=0;
	*status=-EIO;
	if(child<0){
		*status=-errno;
		return true;
	}
	if(!child){
		int fd=open(SESSION_CGROUP,O_WRONLY|O_CLOEXEC),bus;
		int32_t answer;
		if(fd<0||write(fd,"0",1)!=1||(bus=ipcbus_create())<0)_exit(errno);
		answer=call_with(bus,"/system/" SESSION_UNIT "/0","LaunchApp","app",ipcbus_value_string(app));
		_exit(answer<0?-answer:0);
	}
	while(waitpid(child,&ended,0)<0)if(errno!=EINTR)return true;
	if(WIFEXITED(ended))*status=-WEXITSTATUS(ended);
	return *status!=-EACCES;
}

static int launch(const char*app){
	launch_request request={.app=app};
	uint64_t now=now_ms(),deadline=now+LAUNCH_TIMEOUT_MS;
	int bus;
	if(launch_direct(app,&request.status)){
		if(request.status>=0)return 0;
		fprintf(stderr,"desktop-test-shell: launch %s: %s\n",app,strerror(-request.status));
		return 1;
	}
	bus=ipcbus_create();
	if(bus<0||ipcbus_set_mode(bus,0555)<0||
		ipcbus_create_method(bus,LAUNCH_PATH,"Done",on_done,&request)<0||
		ipcbus_create_method(bus,LAUNCH_PATH,"Next",on_next,&request)<0){
		fprintf(stderr,"desktop-test-shell: launch %s: %s\n",app,strerror(errno));
		return 1;
	}
	while(!request.done&&now<deadline){
		if(ipcbus_poll(bus,(int)(deadline-now))<0&&errno!=EINTR)break;
		now=now_ms();
	}
	ipcbus_destroy(bus);
	if(request.done&&request.status>=0)return 0;
	fprintf(stderr,"desktop-test-shell: launch %s: %s\n",app,
		request.done?strerror(-request.status):"no desktop session took the request");
	return 1;
}

int desktop_test_shell_main(int argc,char**argv){
	if(argc==3&&!strcmp(argv[1],"--launch"))return launch(argv[2]);
	return become_shell(argc,argv);
}
