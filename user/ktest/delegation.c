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
#include<sys/wait.h>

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

/*
 * The pause broker. --pause, run as the desktop-session unit, asks for an app
 * on two displays, a shell and then a window manager, which tries each of them;
 * --pkgd stands in for the package daemon that would start those apps.
 * --root-pause, the unit run as root, is the caller that names its display.
 */
#define TARGETS "/tmp/delegation-targets"
#define MANAGER_DONE "/tmp/delegation-manager-done"
#define SHELL_DONE "/tmp/delegation-shell-done"
#define HELPER "/tmp/delegation-helper-%d"
#define APP_UID 10100

static unsigned long long start_time(pid_t pid,char*state){
	char path[64],text[1024],*at;
	ssize_t length;
	int fd;
	*state=0;
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return 0;
	length=read(fd,text,sizeof(text)-1);
	close(fd);
	if(length<=0)return 0;
	text[length]=0;
	if(!(at=strrchr(text,')')))return 0;
	*state=at[2];
	for(unsigned field=2;field<22;field++)if(!(at=strchr(at+1,' ')))return 0;
	return strtoull(at+1,NULL,10);
}

/* Whether pid comes to be stopped, or stops being so, within five seconds. */
static bool stopped(pid_t pid,bool wanted){
	char state;
	for(unsigned i=0;i<500;i++){
		(void)start_time(pid,&state);
		if(state&&(state=='T')==wanted)return true;
		usleep(10000);
	}
	return false;
}

/* display is what only a manager the session started as root names. */
static int pause_on(const char*display,pid_t pid,unsigned long long started,bool paused){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,pid);
	ipcbus_write_key(&writer,"starttime");ipcbus_write_int(&writer,(int64_t)started);
	ipcbus_write_key(&writer,"pause");ipcbus_write_bool(&writer,paused);
	if(display){
		ipcbus_write_key(&writer,"display");ipcbus_write_string(&writer,display);
	}
	ipcbus_write_map_end(&writer);
	if(writer.error)result=writer.error;
	else if(ipcbus_call_method_writer(bus,"/system/esysmgr","PauseDelegated",&writer,&reply)<0)result=errno;
	else result=reply.status<0?-reply.status:0;
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(bus,&reply);
	return result;
}

static int pause_app(pid_t pid,unsigned long long started,bool paused){
	return pause_on(NULL,pid,started,paused);
}

static void expect(bool ok,const char*what){
	if(ok)return;
	printf("delegation: FAIL %s\n",what);
	failures++;
}

static bool read_line(const char*path,char*line,int size){
	FILE*file=fopen(path,"re");
	bool ok=file&&fgets(line,size,file);
	if(file)fclose(file);
	return ok;
}

static bool read_targets(int*pids){
	char line[64];
	return read_line(TARGETS,line,sizeof(line))&&
		sscanf(line,"%d %d %d %d",&pids[0],&pids[1],&pids[2],&pids[3])==4;
}

/* The second process of the app whose leader pid is. */
static pid_t helper_of(pid_t pid){
	char path[64],line[16];
	int helper=0;
	snprintf(path,sizeof(path),HELPER,(int)pid);
	if(!read_line(path,line,sizeof(line))||sscanf(line,"%d",&helper)!=1)return 0;
	return helper;
}

/* The manager may kill no app: the package daemon's stand-in does it. */
static bool kill_leader(pid_t pid){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	char state;
	bool sent;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,pid);
	ipcbus_write_map_end(&writer);
	sent=!ipcbus_call_method_writer(bus,"/system/pkgd","Kill",&writer,&reply)&&!reply.status;
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(bus,&reply);
	for(unsigned i=0;sent&&i<500;i++){
		if(!start_time(pid,&state))return true;
		usleep(10000);
	}
	return false;
}

/* An app that loses its leader while paused: its recorded pause still resumes it. */
static void leaderless_checks(pid_t leader){
	char state;
	unsigned long long started=start_time(leader,&state);
	pid_t helper=helper_of(leader);
	expect(helper>1&&!pause_app(leader,started,true)&&stopped(helper,true),
		"the whole app pauses");
	expect(kill_leader(leader)&&stopped(helper,true),"its leader dies and the rest stays paused");
	expect(!pause_app(leader,started,false)&&stopped(helper,false),
		"the resume of a dead leader continues what it left");
}

static void write_report(const char*path){
	FILE*file=fopen(path,"we");
	if(!file)return;
	fprintf(file,"%u\n",failures);
	fclose(file);
}

/* What the component found, once it wrote it; 1 when it never does. */
static unsigned reported(const char*path){
	for(unsigned i=0;i<1000;i++){
		char line[16];
		unsigned found;
		if(read_line(path,line,sizeof(line))&&sscanf(line,"%u",&found)==1)return found;
		usleep(10000);
	}
	printf("delegation: FAIL no report in %s\n",path);
	return 1;
}

/* pids: an app of this display, one of another, a shell, and one to lose its leader. */
static void manager_checks(void){
	int pids[4];
	char state;
	if((bus=ipcbus_create())<0||!read_targets(pids))return;
	unsigned long long mine=start_time(pids[0],&state),other=start_time(pids[1],&state),
		shell=start_time(pids[2],&state);
	expect(kill(pids[0],SIGSTOP)<0&&errno==EPERM,"the manager cannot signal an app itself");
	expect(pause_app(pids[1],other,true)==EPERM,"an app of another display is refused");
	expect(pause_app(pids[2],shell,true)==EPERM,"a component is refused");
	expect(pause_app(pids[0],mine+1,true)==ESRCH,"another start time is refused");
	expect(!pause_app(pids[0],mine,true)&&stopped(pids[0],true),"its own app pauses");
	expect(!pause_app(pids[0],mine,false)&&stopped(pids[0],false),"and resumes");
	leaderless_checks(pids[3]);
	expect(!pause_app(pids[0],mine,true)&&stopped(pids[0],true),"and pauses again");
	write_report(MANAGER_DONE);
}

static void shell_checks(void){
	int pids[4];
	char state;
	if((bus=ipcbus_create())<0||!read_targets(pids))return;
	expect(pause_app(pids[0],start_time(pids[0],&state),true)==EACCES,"a shell may pause nothing");
	expect(pause_on("61",pids[0],start_time(pids[0],&state),true)==EACCES,
		"nor by naming a display");
	write_report(SHELL_DONE);
}

static int spawn_package(const char*display,const char*app,int64_t*pid,int64_t*handle){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"role");ipcbus_write_string(&writer,"app");
	ipcbus_write_key(&writer,"display");ipcbus_write_string(&writer,display);
	ipcbus_write_key(&writer,"app");ipcbus_write_string(&writer,app);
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

static int spawn_app(const char*display,int64_t*pid,int64_t*handle){
	return spawn_package(display,"fixture.app",pid,handle);
}

static void write_targets(const int64_t*pid){
	FILE*file=fopen(TARGETS,"we");
	if(!file)return;
	fprintf(file,"%d %d %d %d\n",(int)pid[0],(int)pid[1],(int)pid[2],(int)pid[3]);
	fclose(file);
}

static int pause_session(void){
	/* In the order of the targets, then the manager. */
	int64_t pid[5]={0},handle[5]={0},taken_pid=0,taken_handle=0;
	char state;
	unlink(TARGETS),unlink(MANAGER_DONE),unlink(SHELL_DONE);
	if((bus=ipcbus_create())<0)return 1;
	expect(!spawn_app("61",&pid[0],&handle[0])&&!spawn_app("62",&pid[1],&handle[1])&&
		!spawn_app("61",&pid[3],&handle[3]),"apps start on two displays");
	expect(!spawn_package("61","fixture.taken",&taken_pid,&taken_handle)&&
		taken_pid==pid[3]&&taken_handle==handle[3],"a launch a running app takes tells that app");
	write_targets(pid);
	expect(pause_app((pid_t)pid[0],start_time((pid_t)pid[0],&state),true)==EACCES,
		"the session itself may pause nothing");
	expect(!spawn("shell","61",NULL,0,&pid[2],&handle[2]),"a shell beside the app starts");
	failures+=reported(SHELL_DONE);
	write_targets(pid);
	expect(!spawn("wm","61",NULL,0,&pid[4],&handle[4]),"the manager starts");
	failures+=reported(MANAGER_DONE);
	expect(stopped((pid_t)pid[0],true),"the app stays paused while the manager runs");
	stop(handle[4]);
	expect(stopped((pid_t)pid[0],false),"a killed manager leaves no app stopped");
	for(size_t i=0;i<4;i++)stop(handle[i]);
	(void)ipcbus_destroy(bus);
	return failures?1:0;
}

/* A window manager the session runs as root, on a connection and a process of its own. */
static void root_manager(pid_t app,unsigned long long started,int ready){
	bool ok=(bus=ipcbus_create())>=0&&!pause_on("61",app,started,true);
	if(write(ready,ok?"y":"n",1)!=1)_exit(1);
	for(;;)pause();
}

/* The unit's own root processes: they name the display, and their end resumes. */
static int root_session(void){
	int64_t pid[2]={0},handle[2]={0},shell=0,shell_handle=0;
	char state,ready_byte=0;
	int ready[2];
	/* No targets: the shell started here asks for nothing. */
	unlink(TARGETS);
	if((bus=ipcbus_create())<0)return 1;
	expect(!spawn_app("61",&pid[0],&handle[0])&&!spawn_app("62",&pid[1],&handle[1])&&
		!spawn("shell","61",NULL,0,&shell,&shell_handle),"apps and a shell start");
	pid_t app=(pid_t)pid[0],other=(pid_t)pid[1];
	unsigned long long mine=start_time(app,&state);
	expect(pause_app(app,mine,true)==EINVAL,"a root caller must name its display");
	expect(pause_on("061",app,mine,true)==EINVAL,"and name it exactly");
	expect(pause_on("62",app,mine,true)==EPERM,"an app of another display is refused to root");
	expect(pause_on("61",other,start_time(other,&state),true)==EPERM,"and so is that display's");
	expect(pause_on("61",(pid_t)shell,start_time((pid_t)shell,&state),true)==EPERM,
		"a component is refused to root");
	expect(pause_on("61",app,mine+1,true)==ESRCH,"another start time is refused to root");
	expect(!pause_on("61",app,mine,true)&&stopped(app,true),"root pauses an app");
	expect(!pause_on("61",app,mine,false)&&stopped(app,false),"and resumes it");
	pid_t manager=-1;
	if(!pipe2(ready,O_CLOEXEC)){
		if(!(manager=fork()))root_manager(app,mine,ready[1]);
		close(ready[1]);
		expect(manager>0&&read(ready[0],&ready_byte,1)==1&&ready_byte=='y'&&stopped(app,true),
			"a root manager pauses an app");
		close(ready[0]);
	}
	if(manager>0){
		(void)kill(manager,SIGKILL);
		(void)waitpid(manager,NULL,0);
	}
	expect(manager>0&&stopped(app,false),"the end of a root manager resumes what it paused");
	for(size_t i=0;i<2;i++)stop(handle[i]);
	stop(shell_handle);
	(void)ipcbus_destroy(bus);
	return failures?1:0;
}

/* An app's process, moved into the group open at group; its pid, or -1. */
static pid_t app_process(int group){
	char text[24];
	pid_t child;
	if(!(child=fork())){
		if(setresgid(APP_UID,APP_UID,APP_UID)<0||setresuid(APP_UID,APP_UID,APP_UID)<0)_exit(1);
		for(;;)pause();
	}
	int length=snprintf(text,sizeof(text),"%d",(int)child);
	return child>0&&write(group,text,(size_t)length)==length?child:-1;
}

static int32_t end_app(int method_bus,ipcbus_call*request,const ipcbus_message*message,void*userdata){
	int64_t pid;
	(void)method_bus;(void)request;(void)userdata;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"pid"),&pid)||pid<=1)return -EINVAL;
	return kill((pid_t)pid,SIGKILL)<0?-errno:0;
}

static int32_t launch(int method_bus,ipcbus_call*request,const ipcbus_message*message,void*userdata){
	static pid_t child;
	ipcbus_writer writer;
	char path[64];
	const char*id=ipcbus_view_string(ipcbus_view_get(message->value,"id"),NULL);
	bool taken=id&&!strcmp(id,"fixture.taken");
	int group;
	(void)method_bus;(void)userdata;
	if(!ipcbus_view_string(ipcbus_view_get(message->value,"display"),NULL))return -EINVAL;
	if((group=ipcbus_view_take_fd(ipcbus_view_get(message->value,"cgroup")))<0)return -EINVAL;
	if(taken)close(group);
	else{
		/* A leader and a helper, both in the app's group. */
		child=app_process(group);
		pid_t helper=app_process(group);
		close(group);
		if(child<0||helper<0)return -EIO;
		snprintf(path,sizeof(path),HELPER,(int)child);
		FILE*file=fopen(path,"we");
		if(!file)return -EIO;
		fprintf(file,"%d\n",(int)helper);
		fclose(file);
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,child);
	ipcbus_write_key(&writer,"reused");ipcbus_write_bool(&writer,taken);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_reply_writer(request,0,&writer);
	ipcbus_writer_fini(&writer);
	return 0;
}

/* As pkgd does: an app it does not wait for would stay as a zombie. */
static void reap_apps(int signal_number){
	int saved=errno;
	(void)signal_number;
	while(waitpid(-1,NULL,WNOHANG)>0);
	errno=saved;
}

/* Writes one byte to standard output once it serves. */
static int package_daemon(void){
	signal(SIGCHLD,reap_apps);
	umask(022);
	/* The manager, which is not root, calls Kill. */
	if((bus=ipcbus_create())<0||ipcbus_set_mode(bus,0777)<0||
		ipcbus_create_method(bus,"/system/pkgd","LaunchDelegated",launch,NULL)<0||
		ipcbus_create_method(bus,"/system/pkgd","Kill",end_app,NULL)<0||
		write(STDOUT_FILENO,"",1)!=1)return 1;
	for(;;)if(ipcbus_poll(bus,-1)<0&&errno!=EINTR)return 1;
}

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--call"))return call();
	if(argc==2&&!strcmp(argv[1],"--pause"))return pause_session();
	if(argc==2&&!strcmp(argv[1],"--root-pause"))return root_session();
	if(argc==2&&!strcmp(argv[1],"--pkgd"))return package_daemon();
	/* The components of the pause test, told apart by the display they were given. */
	if(argc>=3&&!access(TARGETS,R_OK)&&!strcmp(argv[argc-1],"61")){
		if(getuid()==951)manager_checks();
		else if(getuid()==952)shell_checks();
	}
	report();
	for(;;)pause();
}
