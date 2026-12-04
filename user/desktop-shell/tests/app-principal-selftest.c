/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../app-principal.h"
#include"../launcher-apps.h"
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/window.h>
#include<unistd.h>

#define NET_ADMIN (UINT64_C(1)<<CAP_NET_ADMIN)
#define PROBE_PATH "/test/desktop-shell-principal"

static unsigned failures;
static const char*self;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int write_file(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	ssize_t length=(ssize_t)strlen(text);
	if(fd<0)return -1;
	if(write(fd,text,(size_t)length)!=length){
		(void)close(fd);
		return -1;
	}
	return close(fd);
}

static uint64_t effective_caps(void){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct data[2]={0};
	if(capget(&header,data)<0)return ~UINT64_C(0);
	return data[0].effective|(uint64_t)data[1].effective<<32;
}

/* What an app sees of itself after exec: exit 0 when it holds exactly want. */
static int probe(uint64_t want){
	if(getuid()!=WINDOW_SESSION_APP_UID||effective_caps()!=want||
		prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1)
		return 1;
	return 0;
}

static int32_t peer_caps(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;(void)data;
	return ipcbus_reply(call,ipcbus_peer_capable(msg,CAP_NET_ADMIN)?1:0,NULL)<0?-errno:0;
}

/* Runs an app principal with granted, then execs the probe; its exit status. */
static int run_app(uint64_t granted){
	char want[24];
	int status=0;
	pid_t child;
	snprintf(want,sizeof(want),"%llu",(unsigned long long)granted);
	fflush(stdout);
	if((child=fork())==0){
		char*argv[]={(char*)self,"--probe",want,NULL};
		if(desktop_shell_app_principal(granted)<0)_exit(2);
		execv(self,argv);
		_exit(3);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

/* Asks the probe method, as an app principal with granted, whether the bus saw CAP_NET_ADMIN. */
static int call_as_app(uint64_t granted){
	int status=0;
	pid_t child;
	fflush(stdout);
	if((child=fork())==0){
		ipcbus_result result={0};
		int bus,answer;
		if(desktop_shell_app_principal(granted)<0||(bus=ipcbus_create())<0)_exit(2);
		if(ipcbus_call_method(bus,PROBE_PATH,"Probe",NULL,&result)<0)_exit(3);
		answer=result.status;
		ipcbus_result_release(bus,&result);
		_exit(answer==1?0:1);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

/* Entries name /kifs/bin/X; the shell's own lists say /bin/X. */
static void test_program_names(void){
	check(desktop_shell_program_is("/kifs/bin/settings","/bin/settings")&&
		desktop_shell_program_is("/bin/settings","/bin/settings"),
		"an entry's /kifs program matches the shell's /bin name");
	check(!desktop_shell_program_is("/kifs/bin/settings-x","/bin/settings")&&
		!desktop_shell_program_is("/kifs/bin/other","/bin/settings")&&
		!desktop_shell_program_is("/kifsbin/settings","/bin/settings"),
		"other programs do not match");
}

static void test_entries(void){
	desktop_shell_launcher_apps apps={0};
	gui_desktop_entry entry;
	static const char settings[]="[Desktop Entry]\nType=Application\nName=Probe\n"
		"Exec=/bin/probe-app\nX-AuxiliaryOS-Capabilities=net_admin\n";
	static const char unknown[]="[Desktop Entry]\nType=Application\nName=Probe\n"
		"Exec=/bin/probe-app\nX-AuxiliaryOS-Capabilities=sys_admin\n";
	char path[256];
	check(!gui_desktop_entry_parse(&entry,settings,sizeof(settings)-1U,"probe")&&
		entry.capabilities==NET_ADMIN,"a desktop entry declares the network capability");
	check(gui_desktop_entry_parse(&entry,unknown,sizeof(unknown)-1U,"probe")<0&&errno==EINVAL,
		"a desktop entry asking for any other capability is rejected");
	snprintf(path,sizeof(path),"%s/principal-probe.desktop",DESKTOP_SHELL_APPLICATIONS_DIR);
	check((mkdir(DESKTOP_SHELL_APPLICATIONS_DIR,0755)==0||errno==EEXIST)&&!write_file(path,settings)&&
		!desktop_shell_launcher_apps_load(&apps,path)&&apps.count==1&&
		apps.items[0].capabilities==NET_ADMIN,
		"a system entry keeps the capability it declares");
	check(!desktop_shell_launcher_apps_add_entry(&apps,&(desktop_shell_launcher_app){
			.name="Fake",.program="/bin/probe-app",
		})&&apps.count==1&&!strcmp(apps.items[0].name,"Probe")&&
		apps.items[0].capabilities==NET_ADMIN,
		"a non-system entry for the same program cannot replace the system one");
	errno=0;
	check(desktop_shell_launcher_apps_add_spec(&apps,"Probe=/bin/other-app")<0&&errno==EPERM&&
		apps.count==1&&!strcmp(apps.items[0].program,"/bin/probe-app")&&
		apps.items[0].capabilities==NET_ADMIN,
		"-a cannot repoint a system entry by its name");
	{
		desktop_shell_launcher_apps cli={0};
		check(!desktop_shell_launcher_apps_add_spec(&cli,"Probe=/bin/probe-app")&&
			!cli.items[0].capabilities&&
			!desktop_shell_launcher_apps_add_entry(&cli,&apps.items[0])&&cli.count==1&&
			cli.items[0].system&&cli.items[0].capabilities==NET_ADMIN,
			"a system entry takes its program back from an earlier -a application");
		desktop_shell_launcher_apps_clear(&cli);
	}
	(void)unlink(path);
	desktop_shell_launcher_apps_clear(&apps);
	check(!write_file("/tmp/principal-probe.desktop",settings)&&
		!desktop_shell_launcher_apps_load(&apps,"/tmp/principal-probe.desktop")&&apps.count==1&&
		!apps.items[0].capabilities,
		"an entry outside the system image gets no capability for its declaration");
	(void)unlink("/tmp/principal-probe.desktop");
	desktop_shell_launcher_apps_clear(&apps);
	check(!desktop_shell_launcher_apps_add_spec(&apps,"Probe=/bin/probe-app")&&apps.count==1&&
		!apps.items[0].capabilities,"an app named on the command line gets no capability");
	desktop_shell_launcher_apps_clear(&apps);
}

int main(int argc,char**argv){
	int ready[2],status=0;
	char byte=0;
	pid_t server=-1;
	if(argc==3&&!strcmp(argv[1],"--probe"))
		return probe(strtoull(argv[2],NULL,10));
	self=argv[0];
	test_program_names();
	test_entries();
	check(run_app(NET_ADMIN)==0,
		"a granted app keeps only CAP_NET_ADMIN, as uid 989 under NO_NEW_PRIVS, across exec");
	check(run_app(0)==0,"an ordinary app keeps no capability across exec");
	fflush(stdout);
	/* A service that answers whether the kernel stamped CAP_NET_ADMIN on the call. */
	if(pipe(ready)==0&&(server=fork())==0){
		int bus=ipcbus_create(),method=-1;
		(void)close(ready[0]);
		if(bus>=0)method=ipcbus_create_method(bus,PROBE_PATH,"Probe",peer_caps,NULL);
		if(method<0||ipcbus_chmod(method,0555)<0||write(ready[1],"1",1)!=1)_exit(1);
		for(;;)if(ipcbus_poll(bus,1000)<0)_exit(0);
	}
	if(server>0)(void)close(ready[1]);
	check(server>0&&read(ready[0],&byte,1)==1,"publish a probe method");
	if(server>0){
		check(call_as_app(NET_ADMIN)==0,"the bus sees CAP_NET_ADMIN on a granted app's call");
		check(call_as_app(0)==1,"the bus sees no CAP_NET_ADMIN on an ordinary app's call");
		(void)close(ready[0]);
		(void)kill(server,SIGKILL);
		(void)waitpid(server,&status,0);
	}
	if(failures){
		printf("desktop-shell app principal selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("desktop-shell app principal selftest: all checks passed\n");
	return 0;
}
