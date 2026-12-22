/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * Run as the desktop-session unit with --call, asks the manager for every
 * delegated component and checks the command line each one got; run as one of
 * those components, waits to be signalled.
 */

#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>

#define PROGRAM "/bin/delegation-test"
#define OUTPUT "/run/delegation/output"
#define LINE_MAX_ARGS 2048U

static int bus=-1;
static unsigned failures;

/* 0 and the pid and handle, or the errno the manager answered with. */
static int spawn_output(const char*role,const char*display,const char*const*args,
	size_t count,const int*outputs,size_t output_count,int64_t*pid,int64_t*handle){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"role");ipcbus_write_string(&writer,role);
	ipcbus_write_key(&writer,"display");ipcbus_write_string(&writer,display);
	ipcbus_write_key(&writer,"args");
	ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<count;i++)ipcbus_write_string(&writer,args[i]);
	ipcbus_write_array_end(&writer);
	/* One descriptor as the manager takes it; more go as the array it must refuse. */
	if(output_count){
		ipcbus_write_key(&writer,"output");
		if(output_count>1)ipcbus_write_array_begin(&writer);
		for(size_t i=0;i<output_count;i++)ipcbus_write_fd(&writer,outputs[i]);
		if(output_count>1)ipcbus_write_array_end(&writer);
	}
	ipcbus_write_map_end(&writer);
	if(writer.error)result=writer.error;
	else if(ipcbus_call_method_writer(bus,"/system/esysmgr","SpawnDelegated",&writer,&reply)<0)result=errno;
	else result=reply.status<0?-reply.status:0;
	ipcbus_writer_fini(&writer);
	if(!result&&(!ipcbus_view_int(ipcbus_view_get(reply.value,"pid"),pid)||
		!ipcbus_view_int(ipcbus_view_get(reply.value,"handle"),handle)))result=EPROTO;
	ipcbus_result_release(bus,&reply);
	return result;
}

static int spawn(const char*role,const char*display,const char*const*args,
	size_t count,int64_t*pid,int64_t*handle){
	return spawn_output(role,display,args,count,NULL,0,pid,handle);
}

static void stop(int64_t handle){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,handle);
	ipcbus_write_key(&writer,"signal");ipcbus_write_int(&writer,SIGKILL);
	ipcbus_write_map_end(&writer);
	if(!ipcbus_call_method_writer(bus,"/system/esysmgr","SignalDelegated",&writer,&reply))
		ipcbus_result_release(bus,&reply);
	ipcbus_writer_fini(&writer);
}

/* The process's arguments joined by spaces. */
static bool command_line(pid_t pid,char*out,size_t size){
	char path[64];
	ssize_t length;
	int fd;
	snprintf(path,sizeof(path),"/proc/%d/cmdline",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return false;
	length=read(fd,out,size-1);
	close(fd);
	if(length<=0)return false;
	for(ssize_t i=0;i<length-1;i++)if(!out[i])out[i]=' ';
	out[length]=0;
	return true;
}

static void arrives(const char*role,const char*display,const char*const*args,
	size_t count,const char*fixed){
	char wanted[LINE_MAX_ARGS],got[LINE_MAX_ARGS];
	int64_t pid=0,handle=0;
	int error=spawn(role,display,args,count,&pid,&handle);
	size_t used=(size_t)snprintf(wanted,sizeof(wanted),"%s%s",PROGRAM,fixed);
	for(size_t i=0;i<count&&used<sizeof(wanted);i++)
		used+=(size_t)snprintf(wanted+used,sizeof(wanted)-used," %s",args[i]);
	got[0]=0;
	if(error||!command_line((pid_t)pid,got,sizeof(got))||strcmp(got,wanted)){
		printf("delegation: FAIL %s: %s, got \"%s\" wanted \"%s\"\n",role,strerror(error),got,wanted);
		failures++;
	}
	if(!error)stop(handle);
}

static void refused(const char*what,const char*role,const char*const*args,size_t count,int wanted){
	int64_t pid=0,handle=0;
	int error=spawn(role,"80",args,count,&pid,&handle);
	if(!error)stop(handle);
	if(error!=wanted){
		printf("delegation: FAIL %s: %s\n",what,strerror(error));
		failures++;
	}
}

static void output_refused(const char*what,const char*role,const int*fds,size_t count){
	int64_t pid=0,handle=0;
	int error=spawn_output(role,"80",NULL,0,fds,count,&pid,&handle);
	if(!error)stop(handle);
	if(error!=EINVAL){
		printf("delegation: FAIL %s: %s\n",what,strerror(error));
		failures++;
	}
}

/* The session cannot create files in /run, so these are the harness's. */
static void outputs(void){
	int64_t pid=0,handle=0;
	char got[64]="";
	int fds[2],pipes[2];
	int log=open(OUTPUT,O_WRONLY|O_TRUNC|O_CLOEXEC),readable=open(OUTPUT,O_RDONLY|O_CLOEXEC);
	if(log<0||readable<0||pipe2(pipes,O_CLOEXEC)<0){
		printf("delegation: FAIL open the output fixtures: %s\n",strerror(errno));
		failures++;
		return;
	}
	int error=spawn_output("assistive","78",NULL,0,&log,1,&pid,&handle);
	/* The component says once, on its output, how many other files it holds. */
	for(unsigned wait=0;!error&&wait<500&&!strchr(got,'\n');wait++){
		ssize_t length=pread(readable,got,sizeof(got)-1,0);
		got[length>0?length:0]=0;
		if(!strchr(got,'\n'))(void)nanosleep(&(struct timespec){.tv_nsec=10000000},NULL);
	}
	if(error||strcmp(got,"delegated files 0\n")){
		printf("delegation: FAIL assistive output: %s, got \"%s\"\n",strerror(error),got);
		failures++;
	}
	if(!error)stop(handle);
	output_refused("an output for another role","shell",&log,1);
	output_refused("an output not open for writing","assistive",&readable,1);
	output_refused("an output that is no regular file","assistive",&pipes[1],1);
	int named=open(OUTPUT,O_PATH|O_CLOEXEC);
	output_refused("an output opened as a path only","assistive",&named,1);
	if(named>=0)close(named);
	fds[0]=fds[1]=log;
	output_refused("two outputs","assistive",fds,2);
	close(log);close(readable);close(pipes[0]);close(pipes[1]);
}

/* A component given a file as its output reports the descriptors beyond the standard ones. */
static void report(void){
	struct stat st,other;
	unsigned open_files=0;
	if(fstat(STDOUT_FILENO,&st)<0||!S_ISREG(st.st_mode))return;
	for(int fd=3;fd<1024;fd++)
		if(!fstat(fd,&other)&&other.st_dev==st.st_dev&&other.st_ino==st.st_ino)open_files++;
	printf("delegated files %u\n",open_files);
	fflush(stdout);
}

#define COUNT(array) (sizeof(array)/sizeof(*(array)))

static int call(void){
	char session[24],other[24],long_value[512];
	const char*many[200];
	snprintf(session,sizeof(session),"%d",(int)getpid());
	snprintf(other,sizeof(other),"%d",(int)getpid()+1);
	const char*wm[]={"--path","/desktop/wm/71","--mode","mobile","--watch-shape","square",
		"--watch-input","touch","--nav","buttons","--dpi","160","--cutout","0,0,0,0",
		"--hinge","7","--hinge-gap","12","--session-pid",session};
	const char*shell[]={"--wm","/desktop/wm/72","--kiosk","/bin/kiosk","--session-pid",session,
		"--input","/dev/input/event3","--input-display","72:/dev/input/event2",
		"--touchpad-wm","/desktop/wm/7","--mode","mobile","--watch-shape","square",
		"--watch-input","touch","--theme","light","--nav","buttons","--dpi","160",
		"--cutout","0,0,0,0","--once",
#ifdef CONFIG_SELFTEST
		"--exercise-handheld","--exercise-launcher",
#endif
	};
	const char*bootmenu[]={"--default","auxiliaryos","--timeout","-1"};
	const char*assistive[]={"--print"};
	if((bus=ipcbus_create())<0)return 1;
	arrives("wm","71",wm,COUNT(wm)," --display 71");
	arrives("shell","72",shell,COUNT(shell)," --display 72");
	arrives("bootmenu","73",bootmenu,COUNT(bootmenu)," --startup --display 73");
	arrives("assistive","74",assistive,COUNT(assistive)," --display 74");
	arrives("notification","75",NULL,0," --display 75");
	arrives("imaged","76",NULL,0,"");
	const char*unlisted[]={"--socket","/tmp/x"};
	const char*display[]={"--display","1"};
	const char*pid[]={"--session-pid",other};
	const char*climbing[]={"--kiosk","/bin/../tmp/x"};
	const char*foreign[]={"--wm","/desktop/wm/81"};
	const char*missing[]={"--mode"};
	const char*tail[]={"--default","x"};
	memset(long_value,'a',sizeof(long_value)-1);
	long_value[0]='/';
	long_value[sizeof(long_value)-1]=0;
	const char*longer[]={"--kiosk",long_value};
	for(size_t i=0;i<COUNT(many);i++)many[i]="--once";
	refused("an option the role does not list","shell",unlisted,COUNT(unlisted),EINVAL);
	refused("a second display","shell",display,COUNT(display),EINVAL);
	refused("another process as the session","shell",pid,COUNT(pid),EINVAL);
	refused("a path that climbs","shell",climbing,COUNT(climbing),EINVAL);
	refused("another display's manager","shell",foreign,COUNT(foreign),EINVAL);
	refused("an option without its value","shell",missing,COUNT(missing),EINVAL);
	refused("another role's option","wm",tail,COUNT(tail),EINVAL);
	refused("an argument too long","shell",longer,COUNT(longer),E2BIG);
	refused("too many arguments","shell",many,COUNT(many),E2BIG);
	outputs();
	/* Left running:the unit that asked for it ending takes it along. */
	int64_t left=0,handle=0;
	if(spawn("wm","77",NULL,0,&left,&handle)){
		printf("delegation: FAIL a component to leave behind\n");
		failures++;
	}
	(void)ipcbus_destroy(bus);
	return failures?1:0;
}

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--call"))return call();
	report();
	for(;;)pause();
}
