/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * esysmgr as init
 *
 * It sets up what userspace expects to find, loads the units and starts
 * default, then runs the loop for good. SIGTERM reboots, SIGINT is
 * Ctrl-Alt-Del, SIGPWR a power failure, SIGUSR2 powers off, SIGHUP reloads
 * the units and SIGUSR1 logs what each is doing.
 *
 * A test mode the kernel passes starts the ktest group in place of
 * default, and esysmgr exits with the status of its ktest-run unit, which
 * the kernel reports before it powers off; --esysmgr-test instead boots
 * the system as it would, runs the esysmgr-test unit, and powers off once
 * it is done.
 */
#include<aux-boot-trace.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<termios.h>
#include<time.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/mount.h>
#include<sys/prctl.h>
#include<sys/reboot.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include"esysmgr.h"

bool test_mode;
static bool emulated_input_test_mode;
static bool desktop_app_e2e_mode;
uint64_t started_ms;
char**base_environ;

static void(*bus_hook)(unit*u);
static pid_t emulated_input_test_pid;

/*
 * The tests a kernel command line asks for: such a boot starts the ktest
 * group in place of default, its ktest-run unit told which test through
 * KTEST_MODE and KTEST_ARG, and esysmgr exits with that test's status.
 */
static const char*const ktest_modes[]={
	"--test","--fork-stress","--ipcbus-bench","--ipcbus-stress","--network-test",
	"--network-stress-test","--network-peer-server","--network-peer-client",
	"--desktop-smoke","--bootlogo-handoff","--desktop-pressure","--package-test",
	"--desktop-shell-input","--network-sandbox-test","--desktop-startup",
};
bool test_boot;

// what a group that ends the system ends it as, when there is no such group to start
static shutdown_kind ending_of(const char*name){
	if(!strcmp(name,"reboot")||!strcmp(name,"ctrl-alt-del"))return SHUTDOWN_REBOOT;
	if(!strcmp(name,"poweroff")||!strcmp(name,"power-failed"))return SHUTDOWN_POWEROFF;
	if(!strcmp(name,"halt"))return SHUTDOWN_HALT;
	return SHUTDOWN_NONE;
}

static void start_group(const char*name){
	unit*u=unit_find(name);
	int r;
	if(u){
		if((r=unit_start(u)))mgr_log(LOG_ERR,"cannot start %s: %s",name,strerror(r));
		return;
	}
	// units that failed to load still leave a way to end the system
	if(ending_of(name)!=SHUTDOWN_NONE){
		mgr_log(LOG_WARN,"there is no %s to start, ending the system all the same",name);
		shutdown_begin(ending_of(name));
	}else mgr_log(LOG_ERR,"there is no %s to start",name);
}

static void reload(void){
	char error[256];
	if(load_units(error,sizeof(error),false))mgr_log(LOG_ERR,"units not reloaded: %s",error);
	else mgr_log(LOG_DEBUG,"units reloaded");
	bus_sync_activators();
}

static void dump(void){
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		mgr_log(LOG_INFO,"%s %s %s %s%s%s",u->name,unit_type_name(u->type),unit_status_name(u->status),
			unit_result_name(u->result),u->reason?" ":"",u->reason?:"");
	}
}

static void on_signal(int sig){
	switch(sig){
		case SIGTERM:start_group("reboot");break;
		case SIGINT:start_group("ctrl-alt-del");break;
		case SIGPWR:start_group("power-failed");break;
		case SIGUSR2:start_group("poweroff");break;
		case SIGHUP:reload();break;
		case SIGUSR1:dump();break;
		default:break;
	}
}

static void test_done(mgr_timer*t){
	(void)t;
	shutdown_begin(SHUTDOWN_POWEROFF);
}

static void test_failed(const char*why){
	printf("esysmgr test: failed, %s\n",why);
	shutdown_begin(SHUTDOWN_POWEROFF);
}

static void emulated_input_test_done(void*ctx,pid_t pid,int status){
	int code=WIFEXITED(status)?WEXITSTATUS(status):1;
	(void)ctx;
	(void)pid;
	printf("esysmgr: the emulated input test ended with %d\n",code);
	shutdown_exit(code);
}

/*
 * The selftest as the service of unit, with an argument of its own and the
 * grants a unit file would give it: the one that scripts touch asks for the
 * admin role of the root shell it plays.
 */
static int start_emulated_input_selftest(const char*unit,const char*mode,
	unsigned long grants,void(*done)(void*ctx,pid_t pid,int status)){
	pid_t pid=fork();
	if(pid<0)return errno;
	if(!pid){
		char*argv[]={(char*)"emulated-input-selftest",(char*)mode,(char*)unit,NULL};
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,
			(unsigned long)unit,grants,0)<0)_exit(127);
		execv("/kifs/bin/emulated-input-selftest",argv);
		_exit(127);
	}
	emulated_input_test_pid=pid;
	child_watch(pid,done,NULL);
	return 0;
}

/*
 * The service of another unit goes first, and must be refused: the input
 * service is the one unit that may open a device or make a virtual one.
 */
static void emulated_input_denied_done(void*ctx,pid_t pid,int status){
	int code=WIFEXITED(status)?WEXITSTATUS(status):1;
	(void)ctx;
	(void)pid;
	printf("esysmgr: the emulated input denial test ended with %d\n",code);
	if(code||start_emulated_input_selftest("emulated-input","--test",
	   PR_AUX_GRANT_ADMIN,emulated_input_test_done))shutdown_exit(code?code:1);
}

static int start_emulated_input_test(void){
	return start_emulated_input_selftest("confd","--denied",0,
		emulated_input_denied_done);
}

static void boot_completed(mgr_timer*t){
	(void)t;
	reload();
	if (test_boot)
		start_group("ktest");
	else if (emulated_input_test_mode) {
		if (unit_find("emulated-input-test"))
			start_group("emulated-input-test");
		else
			shutdown_exit(1);
	}
	else if (desktop_app_e2e_mode) {
		if (unit_find("desktop-app-e2e"))
			start_group("desktop-app-e2e");
		else
			shutdown_exit(1);
	}
	else{
		bus_sync_activators();
		start_group("default");
		if(test_mode&&!unit_find("esysmgr-test"))test_failed("no esysmgr-test");
		else if(test_mode)start_group("esysmgr-test");
	}
}

// in a test, the end of esysmgr-test is the end of the system
static void on_change(unit*u){
	static mgr_timer end={.fn=test_done};
	static mgr_timer boot={.fn=boot_completed};
	static bool ended;
	static bool booted;
	if(bus_hook)bus_hook(u);
	config_unit_changed(u);
	if(!booted&&!strcmp(u->name,"kernel-boot")&&u->status==STAT_STARTED){
		booted=true;
		timer_arm_in(&boot,0);
	}
	// a test boot ends with its test, and esysmgr with the test's status
	if (test_boot && !ended && !strcmp(u->name, "ktest-run") &&
	    (u->status == STAT_STARTED || u->status == STAT_STOPPED)) {
		int code=service_exit_code(u);
		ended=true;
		printf("esysmgr: the test ended with %d\n",code);
		shutdown_exit(code<0?1:code);
		return;
	}
	if (emulated_input_test_mode && !ended &&
	    !strcmp(u->name, "emulated-input-test")) {
		if (u->status == STAT_STARTED && !emulated_input_test_pid) {
			if (start_emulated_input_test()) {
				ended = true;
				shutdown_exit(1);
			}
		} else if (u->status == STAT_STOPPED) {
			ended = true;
			shutdown_exit(1);
		}
		return;
	}
	if (desktop_app_e2e_mode && !ended &&
	    !strcmp(u->name, "desktop-app-e2e") &&
	    (u->status == STAT_STARTED || u->status == STAT_STOPPED)) {
		int code = service_exit_code(u);
		ended = true;
		shutdown_exit(code < 0 ? 1 : code);
		return;
	}
	if(!test_mode||ended||strcmp(u->name,"esysmgr-test"))return;
	if(u->status!=STAT_STARTED&&u->status!=STAT_STOPPED)return;
	ended=true;
	printf("esysmgr test: %s\n",u->status==STAT_STARTED?"passed":"failed");
	// not from inside the change being told of: the unit is still in the middle of it
	timer_arm_in(&end,0);
}

/*
 * The host's name from /etc/hostname, as systemd takes it: the first line
 * that is neither blank nor a comment. Without one it stays the kernel's,
 * localhost.
 */
static void set_hostname(void){
	char*text=read_text("/etc/hostname",NULL),*line=text;
	while(line&&*line){
		char*end=strchrnul(line,'\n'),*next=*end?end+1:end;
		*end=0;
		while(*line==' '||*line=='\t')line++;
		for(char*tail=line+strlen(line);tail>line&&(tail[-1]==' '||tail[-1]=='\t'||tail[-1]=='\r');)*--tail=0;
		if(*line&&*line!='#'){
			if(strlen(line)>64||sethostname(line,strlen(line))<0)
				mgr_log(LOG_WARN,"cannot take %s from /etc/hostname for the host's name: %s",line,strlen(line)>64?"too long":strerror(errno));
			break;
		}
		line=next;
	}
	free(text);
}

// what userspace expects: /run, a umask, and the host's name
static void setup(void){
	struct stat st;
	umask(022);
	(void)mkdir("/run",0755);
	(void)mkdir("/run/esysmgr",0755);
	(void)mkdir_p("/var/lib/esysmgr",0755);
	// everyone's and sticky, however it was made: the umask would take those bits from a new one
	if(stat("/tmp",&st)<0)(void)mkdir("/tmp",01777);
	if(!stat("/tmp",&st)&&S_ISDIR(st.st_mode)&&(st.st_mode&07777)!=01777)(void)chmod("/tmp",01777);
	(void)mkdir_p(ESYSMGR_CGROUP,0755);
	/* PID 1 is the trusted manager identity used by delegated brokers. */
	(void)mkdir_p(ESYSMGR_CGROUP "/esysmgr",0755);
	(void)write_text(ESYSMGR_CGROUP "/esysmgr/cgroup.procs","0");
	// Ctrl-Alt-Del is a signal to us, not a reset
	(void)reboot(RB_DISABLE_CAD);
	set_hostname();
}

// nothing could be loaded: a shell on the console, so the system can be mended
static void emergency(void);

static void emergency_again(mgr_timer*t){
	(void)t;
	if(!shutting_down())emergency();
}

// a shell that ends is started again, a moment later so one that cannot start does not spin
static void emergency_ended(void*ctx,pid_t pid,int status){
	static mgr_timer again={.fn=emergency_again};
	(void)ctx;(void)pid;(void)status;
	timer_arm_in(&again,1000);
}

static void emergency(void){
	char*argv[]={"sh",NULL};
	pid_t pid;
	mgr_log(LOG_ERR,"starting an emergency shell");
	if((pid=fork())==0){
		sigset_t none;
		int fd;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK,&none,NULL);
		for(int sig=1;sig<32;sig++)if(sig!=SIGKILL&&sig!=SIGSTOP)signal(sig,SIG_DFL);
		setsid();
		// the console as its terminal, so ^C reaches what it runs
		if((fd=open("/dev/console",O_RDWR|O_NOCTTY))>=0){
			(void)ioctl(fd,TIOCSCTTY,0);
			dup2(fd,0);
			dup2(fd,1);
			dup2(fd,2);
			if(fd>2)close(fd);
		}
		execve("/bin/sh",argv,base_environ);
		_exit(127);
	}
	if(pid>0)child_watch(pid,emergency_ended,NULL);
	// no process for it: tried again as if one had ended
	else emergency_ended(NULL,0,0);
}

/*
 * What init does when it cannot be the manager at all: a shell on the
 * console, over and over, every child reaped meanwhile, without the event
 * loop it may not have. Returning, process 1 would take the kernel down.
 */
static noreturn void last_resort(void){
	char*argv[]={"sh",NULL};
	static char*env[]={"PATH=/bin:/sbin:/usr/bin:/usr/sbin","HOME=/","TERM=linux",NULL};
	for(;;){
		struct timespec pause={.tv_sec=1};
		pid_t shell=fork();
		if(!shell){
			sigset_t none;
			int fd;
			// loop_init may have blocked them before it failed: ^C reaches what the shell runs
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK,&none,NULL);
			for(int sig=1;sig<32;sig++)if(sig!=SIGKILL&&sig!=SIGSTOP)signal(sig,SIG_DFL);
			setsid();
			if((fd=open("/dev/console",O_RDWR|O_NOCTTY))>=0){
				(void)ioctl(fd,TIOCSCTTY,0);
				dup2(fd,0);
				dup2(fd,1);
				dup2(fd,2);
				if(fd>2)close(fd);
			}
			execve("/bin/sh",argv,env);
			_exit(127);
		}
		// every child, orphans too, until the shell ends
		for(pid_t got;shell>0&&(got=waitpid(-1,NULL,0))!=shell;)if(got<0&&errno!=EINTR)break;
		nanosleep(&pause,NULL);
	}
}

int esysmgr_applet_main(int argc,char**argv){
	// with room for what a test boot tells its test
	static char*env[]={"PATH=/bin:/sbin:/usr/bin:/usr/sbin","HOME=/","TERM=linux",NULL,NULL,NULL,NULL};
	unsigned env_count=3;
	char error[256];
	int r;
	if(getpid()!=1){
		fprintf(stderr,"esysmgr: is init, and runs only as process 1; esysctl talks to it\n");
		return 1;
	}
	aux_boot_milestone("boot progress: PID 1 entered esysmgr");
	if(argc>1){
		static char mode_env[64],arg_env[512];
		for (size_t i = 0;
		     i < sizeof(ktest_modes) / sizeof(*ktest_modes) &&
		     !test_boot;
		     i++)
			if (!strcmp(argv[1], ktest_modes[i])) {
				test_boot = true;
				snprintf(mode_env, sizeof(mode_env),
					 "KTEST_MODE=%s", argv[1]);
				snprintf(arg_env, sizeof(arg_env),
					 "KTEST_ARG=%s",
					 argc > 2 && argv[2] ? argv[2] : "");
				env[env_count++] = mode_env;
				env[env_count++] = arg_env;
			}
		emulated_input_test_mode = !strcmp(argv[1], "--emulated-input-test");
		desktop_app_e2e_mode = !strcmp(argv[1], "--desktop-app-e2e");
		test_mode=!strcmp(argv[1],"--esysmgr-test");
	}
	if(getenv("AUX_BOOT_TRACE"))env[env_count]="AUX_BOOT_TRACE=1";
	base_environ=env;
	started_ms=now_ms();
	setup();
	if((r=loop_init())){
		mgr_log(LOG_ERR,"no event loop: %s",strerror(r));
		last_resort();
	}
	loop_on_signal(on_signal);
	log_init();
	if((r=bus_init()))mgr_log(LOG_WARN,"no IPCBUS interface: %s",strerror(r));
	bus_hook=unit_on_change;
	unit_on_change=on_change;
	if(load_units(error,sizeof(error),true)){
		fprintf(stderr, "esysmgr: cannot load units: %s\n", error);
		mgr_log(LOG_ERR,"cannot load units: %s",error);
		if(test_mode)test_failed("no units");
		else if (test_boot)
			shutdown_exit(1);
		else if (emulated_input_test_mode)
			shutdown_exit(1);
		else emergency();
	} else if (test_boot) {
		mgr_log(LOG_NOTICE,"started, %zu units, for the test %s",units.count,argv[1]);
		/* A root that ships no test units has nothing to run, not a failure. */
		if(!unit_find("ktest-run")){
			printf("esysmgr: no ktest-run unit to run %s\n",argv[1]);
			shutdown_exit(0);
		}else start_group("kernel-boot");
	} else {
		mgr_log(LOG_NOTICE,"started, %zu units",units.count);
		aux_boot_milestone("boot progress: PID 1 loaded units");
		start_group("kernel-boot");
	}
	for(;;)loop_run_once(-1);
}
