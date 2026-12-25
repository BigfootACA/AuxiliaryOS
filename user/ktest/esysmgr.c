/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The service manager, from outside: ktest --esysmgr runs as the
 * esysmgr-test unit when the kernel boots with esysmgr_test, and drives
 * the test-* units through /system/esysmgr on IPCBUS and through esysctl:
 * starting and stopping, restarts given up on, run-once services and their
 * stop action, readiness, required units failing, timers, sockets,
 * daemons, processes that try to get away, conflicts, conditions, who a
 * service runs as, and IPCBUS activation. The other --esysmgr-* modes are
 * what some of those units run.
 */
#include<tests/wait.h>
#include<aux/permissions.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<pty.h>
#include<signal.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<arpa/inet.h>
#include<net/if.h>
#include<netinet/in.h>
#include<sys/ioctl.h>
#include<sys/capability.h>
#include<sys/mount.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/un.h>
#include<sys/wait.h>
#include<gui/live-wallpaper-client.h>
#include<gui/live-wallpaper-protocol.h>
#include<ipcbus.h>
#include<task-role.h>

extern void ktest_check(bool ok,const char*what);
extern int ktest_service_creds(void);
extern bool kernel_sockets_denied(int bus);
#define check ktest_check

#define MGR "/system/esysmgr"

static int bus=-1;
static int call(const char *method, const char *name);
static int write_file(const char *path, const char *text);
static bool status_field(pid_t pid,const char*field,char*out,size_t len);
static void get_field(const char *name,const char *field,char *out,size_t len);
static bool reaches(const char *name,const char *status,int timeout_ms);
static char *read_file(const char *path);
static bool pid1_has_periodic_switches(unsigned duration_ms,unsigned period_ms,
	unsigned tolerance_ms,unsigned minimum);
static bool field_is(const char*name,const char*field,const char*want);

static int role_probe(void)
{
	return task_role(getpid());
}

static int unit_pid(const char *name)
{
	char got[32];

	get_field(name,"main-pid",got,sizeof(got));
	return atoi(got);
}

static int unit_role(const char *name)
{
	char unit[64];
	pid_t pid=unit_pid(name);
	if(pid<=0||task_role_unit(pid,unit,sizeof(unit))<0)return -1;
	return task_role(pid);
}

static bool client_command(const char*path,const char*arg){
	int status;
	pid_t child=fork();
	if(!child){
		int fd=open("/dev/null",O_WRONLY|O_CLOEXEC);
		if(fd>=0){dup2(fd,STDOUT_FILENO);close(fd);}
		char*argv[]={(char*)path,(char*)arg,NULL};
		char*env[]={"PATH=/bin:/usr/bin",NULL};
		execve(path,argv,env);_exit(127);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static void test_device_service(void){
	int status;
	pid_t child=fork();
	if(!child){
		ipcbus_result result={0};
		char role[32];
		if(setgroups(0,NULL)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000)||
		   !status_field(getpid(),"AuxRole",role,sizeof(role))||strcmp(role,"none"))_exit(3);
		int client=ipcbus_create();
		if(client<0)_exit(4);
		int r=ipcbus_read_property(client,"/kernel/devices","Blocks",&result);
		bool denied=r<0&&errno==EACCES;
		ipcbus_result_release(client,&result);
		r=ipcbus_call_method(client,"/system/device","Blocks",NULL,&result);
		int64_t generation;
		bool mediated=r==0&&result.status==0&&ipcbus_view_int(result.value,&generation)&&
			client_command("/bin/devctl","list");
		ipcbus_result_release(client,&result);
		ipcbus_destroy(client);
		_exit((denied?0:1)|(mediated?0:2));
	}
	bool ran=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status);
	check(ran&&WEXITSTATUS(status)<3&&!(WEXITSTATUS(status)&1),
		"ordinary device client cannot read the kernel block generation");
	check(ran&&WEXITSTATUS(status)<3&&!(WEXITSTATUS(status)&2),
		"ordinary device client reads the block generation through deviced");
	check(!call("Start","test-role-power")&&reaches("test-role-power","started",3000)&&
		field_is("test-role-power","result","success"),
		"a service-role client cannot change power policy");
	check(!call("Start","test-role-device")&&reaches("test-role-device","started",3000)&&
		field_is("test-role-device","result","success"),
		"a service-role client receives only redacted device details and cannot read system-only kernel state");
}

static void test_usb_service(void){
	pid_t child=fork();
	int status;
	if(!child){
		if(setgroups(0,NULL)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000))_exit(7);
		int client=ipcbus_create();
		if(client<0)_exit(7);
		ipcbus_result res={0};
		int rc=ipcbus_read_property(client,"/kernel/usb/storage","Composition",&res);
		bool denied=rc<0&&errno==EACCES;
		ipcbus_result_release(client,&res);
		rc=ipcbus_call_method(client,"/system/usb","Functions",NULL,&res);
		bool functions=!rc&&!res.status&&ipcbus_view_type(res.value)==IPCBUS_TYPE_STRING;
		ipcbus_result_release(client,&res);
		ipcbus_value*request=ipcbus_value_string("adb");
		rc=ipcbus_call_method(client,"/system/usb","SetComposition",request,&res);
		bool restricted=(rc<0?errno:-res.status)==EACCES;
		ipcbus_value_free(request);
		ipcbus_result_release(client,&res);
		ipcbus_destroy(client);
		_exit((denied?0:1)|(functions?0:2)|(restricted?0:4));
	}
	bool ran=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status);
	check(ran&&!(WEXITSTATUS(status)&1),"ordinary USB client cannot read kernel composition");
	check(ran&&!(WEXITSTATUS(status)&2),"ordinary USB client reads composition through usbd");
	check(ran&&!(WEXITSTATUS(status)&4),"ordinary USB client cannot select a non-ADB composition");
	check(!call("Start","test-role-usb")&&reaches("test-role-usb","started",3000)&&
		field_is("test-role-usb","result","success"),
		"a service-role client cannot use USB admission, storage, or raw USB state");
}

static void test_firmware_summary(void){
	ipcbus_result res={0};
	int status;
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000))_exit(1);
		int client=ipcbus_create();
		if(client<0)_exit(1);
		int rc=ipcbus_call_method(client,"/kernel/firmware/smbios","Show",NULL,&res);
		bool denied=(rc<0?errno:-res.status)==EACCES;
		ipcbus_result_release(client,&res);
		rc=ipcbus_call_method(client,"/system/device","Firmware",NULL,&res);
		int64_t bytes=0;
		const char*source=ipcbus_view_string(ipcbus_view_get(res.value,"source"),NULL);
		bool summary=!rc&&!res.status&&source&&*source&&
			ipcbus_view_int(ipcbus_view_get(res.value,"size"),&bytes)&&bytes>0&&
			!ipcbus_view_get(res.value,"serial").at&&!ipcbus_view_get(res.value,"table").at;
		ipcbus_result_release(client,&res);
		ipcbus_destroy(client);
		_exit(denied&&summary?0:1);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"ordinary firmware clients receive only the deviced summary");
}

static bool battery_capacity(int client,int64_t expected){
	ipcbus_result res={0};
	bool match=false;
	if(ipcbus_read_property(client,"/system/power","Battery",&res)<0)return false;
	for(size_t i=0;i<ipcbus_view_count(res.value);i++){
		ipcbus_view row=ipcbus_view_at(res.value,i);
		const char*id=ipcbus_view_string(ipcbus_view_get(row,"id"),NULL);
		int64_t actual;
		if(id&&!strcmp(id,"servicebattery")&&ipcbus_view_int(ipcbus_view_get(row,"capacity"),&actual)&&actual==expected)match=true;
	}
	ipcbus_result_release(client,&res);
	return match;
}

/* Which of the power setters admit a client holding only group, or none for 0: one bit each. */
static void test_power_group(gid_t group,unsigned admitted,const char*message){
	static const char*const setters[]={"SetGovernor","SetLimits","SetLevel","SetChargeLimit","SetThermalPolicy"};
	int status;
	pid_t child=fork();
	if(!child){
		unsigned reached=0;
		if(setgroups(group?1:0,&group)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000))_exit(127);
		int client=ipcbus_create();
		if(client<0)_exit(127);
		/* Without arguments an admitted call gets no further than EINVAL. */
		for(unsigned i=0;i<sizeof(setters)/sizeof(*setters);i++){
			ipcbus_result res={0};
			int rc=ipcbus_call_method(client,"/system/power",setters[i],NULL,&res);
			int error=rc<0?errno:-res.status;
			if(error==EINVAL)reached|=1U<<i;
			else if(error!=EACCES)_exit(126);
			ipcbus_result_release(client,&res);
		}
		ipcbus_destroy(client);
		_exit((int)reached);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		(unsigned)WEXITSTATUS(status)==admitted,message);
}

static void test_power_service(void){
	int status;
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000))_exit(7);
		int client=ipcbus_create();
		if(client<0)_exit(7);
		ipcbus_result res={0};
		int rc=ipcbus_read_property(client,"/kernel/power/supply/servicebattery","Values",&res);
		bool denied=rc<0&&errno==EACCES;
		ipcbus_result_release(client,&res);
		bool mediated=battery_capacity(client,41)&&client_command("/bin/cpupower","info");
		rc=ipcbus_call_method(client,"/system/power","SetGovernor",NULL,&res);
		bool limited=(rc<0?errno:-res.status)==EACCES;
		ipcbus_result_release(client,&res);
		ipcbus_destroy(client);
		_exit((denied?0:1)|(mediated?0:2)|(limited?0:4));
	}
	bool ran=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status);
	check(ran&&!(WEXITSTATUS(status)&1),"ordinary power client cannot read native battery values");
	check(ran&&!(WEXITSTATUS(status)&2),"ordinary power client reads battery capacity through powerd");
	check(ran&&!(WEXITSTATUS(status)&4),"a client outside power cannot set a governor");
	ipcbus_result res={0};
	bool updated=false;
	if(ran&&!(WEXITSTATUS(status)&2)&&
	   !ipcbus_call_method(bus,"/kernel/test/servicebattery","Discharge",NULL,&res)&&!res.status){
		test_wait_loop_state("powerd receives a supply change","capacity wanted=37"){
			if((updated=battery_capacity(bus,37)))break;
			usleep(20000);
		}
	}
	ipcbus_result_release(bus,&res);
	check(updated,"native battery changes update powerd's published battery");
	test_power_group(0,0,"a client without a power grant reaches no setter");
	test_power_group(AUX_DVFS_GID,0x03,"the dvfs group sets governors and limits only");
	test_power_group(AUX_BACKLIGHT_GID,0x04,"the backlight group sets brightness only");
	test_power_group(IPCBUS_GROUP_POWER,0x1f,"the power group reaches every setter");
}

/* The shell runs as desktop-session, which the kernel's own supply events leave out. */
static void test_battery_watch(void){
	const char*path="/etc/esysmgr/units/desktop-session.yaml";
	char alias[256];
	ssize_t aliased=readlink(path,alias,sizeof(alias)-1);
	(void)call("Stop","desktop-session");
	unlink(path);
	check(!write_file(path,"name: desktop-session\ntype: service\nrestart: none\nservice:\n"
		"  mode: foreground\n  console: log\n  actions:\n    start:\n"
		"      command: /bin/desktop-shell-battery-selftest --watch\n"
		"      user: root\n      group: \"989\"\n")&&!call("DaemonReload",NULL),
		"load a battery watcher as desktop-session");
	check(!call("Start","desktop-session")&&reaches("desktop-session","stopped",30000)&&
		field_is("desktop-session","result","success"),
		"the desktop session hears of a new battery level and of charging");
	unlink(path);
	if(aliased>0){
		alias[aliased]=0;
		(void)symlink(alias,path);
	}
	check(!call("DaemonReload",NULL),"restore the desktop-session unit after the battery watcher");
}

static void test_roles(void)
{
	char result[32], reason[256];
	const char*missing_user="/etc/esysmgr/units/test-role-missing-user.yaml";
	int status;
	bool stopped;

	unlink(missing_user);
	check(!write_file(missing_user,""),
		"mask the missing-user role fixture before loading units");
	check(prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_SERVICE, "/tmp/ktest-role", 0, 0) < 0 &&
		errno == EPERM,
		"a non-manager cannot grant a role");
	mkdir("/run/esysmgr", 0755);
	mkdir("/run/esysmgr/units", 0755);
	write_file("/run/esysmgr/units/test-role-policy.yaml",
		"name: test-role-policy\ntype: service\nservice: {mode: once, security: {role: service, grants: [admin]}}\n");
	check(call("DaemonReload", NULL) < 0,
		"an out-of-trust unit cannot claim a service role");
	unlink("/run/esysmgr/units/test-role-policy.yaml");
	symlink("/kifs/etc/esysmgr/units/role-probe.yaml","/run/esysmgr/units/role-probe.yaml");
	mkdir("/run/esysmgr/units/role-probe.yaml.d",0755);
	write_file("/run/esysmgr/units/role-probe.yaml.d/limit.yaml","description: ignored override\n");
	check(call("DaemonReload",NULL)<0,"immutable aliases reject writable drop-ins visibly");
	unlink("/run/esysmgr/units/role-probe.yaml.d/limit.yaml");
	rmdir("/run/esysmgr/units/role-probe.yaml.d");
	unlink("/run/esysmgr/units/role-probe.yaml");
	check(!call("DaemonReload", NULL),
		"a trusted unit with no grants is accepted");
	if(!access("/kifs/etc/esysmgr/units/test-reservation-conflict.yaml",R_OK)){
		unlink("/etc/esysmgr/units/test-reservation-conflict.yaml");
		check(call("DaemonReload",NULL)<0,"a reservation conflict fails before committing a reload");
		check(call("Get","test-reservation-conflict")<0,"a failed reload does not install its staged units");
		write_file("/etc/esysmgr/units/test-reservation-conflict.yaml","");
		check(!call("DaemonReload",NULL),"masking a conflicting reservation restores reload");
		unlink("/etc/esysmgr/units/test-provider-display.yaml");
		write_file("/etc/esysmgr/units/test-provider-display.yaml","");
		check(!call("DaemonReload",NULL),"a reload can remove a reserved unit");
		unlink("/etc/esysmgr/units/test-reservation-conflict.yaml");
		check(!call("DaemonReload",NULL),"a removed unit releases its reserved path");
		write_file("/etc/esysmgr/units/test-reservation-conflict.yaml","");
		check(!call("DaemonReload",NULL),"remove the replacement reservation unit");
		unlink("/etc/esysmgr/units/test-provider-display.yaml");
		symlink("/kifs/etc/esysmgr/units/test-provider-display.yaml","/etc/esysmgr/units/test-provider-display.yaml");
		check(!call("DaemonReload",NULL),"restore the original immutable reservation unit");
	}
	check(reaches("confd","running",3000)&&unit_role("confd")==1,
		"the test image starts the confd unit with the service role");
	status = call("Start", "test-role-untrusted");
	stopped = reaches("test-role-untrusted", "stopped", 3000);
	get_field("test-role-untrusted", "result", result, sizeof(result));
	get_field("test-role-untrusted", "reason", reason, sizeof(reason));
	check(status == -EPERM && stopped && !strcmp(result, "failed") &&
		strstr(reason, "Operation not permitted"),
		"a pending service role cannot execute a writable test image");
}

static void test_delegated_broker(void){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	int status;
	check(args&&
		!ipcbus_value_set(args,"role",ipcbus_value_string("wm"))&&
		!ipcbus_value_set(args,"display",ipcbus_value_string("0"))&&
		!ipcbus_call_method(bus,MGR,"SpawnDelegated",args,&res)&&
		res.status==-EACCES,
		"a caller outside desktop-session cannot delegate a component");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
	args=ipcbus_value_map();
	status=args&&!ipcbus_value_set(args,"handle",ipcbus_value_int(1))&&
		!ipcbus_value_set(args,"signal",ipcbus_value_int(SIGTERM))&&
		!ipcbus_call_method(bus,MGR,"SignalDelegated",args,&res)?res.status:-EIO;
	check(status==-EACCES,"a caller outside desktop-session cannot signal a delegated process");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
	args=ipcbus_value_map();
	status=args&&!ipcbus_value_set(args,"pid",ipcbus_value_int(1))&&
		!ipcbus_value_set(args,"starttime",ipcbus_value_int(0))&&
		!ipcbus_value_set(args,"pause",ipcbus_value_bool(true))&&
		!ipcbus_call_method(bus,MGR,"PauseDelegated",args,&res)?res.status:-EIO;
	check(status==-EACCES,"a caller that is no window manager cannot pause an app, root or not");
	ipcbus_result_release(bus,&res);
	status=args&&!ipcbus_value_set(args,"display",ipcbus_value_string("0"))&&
		!ipcbus_call_method(bus,MGR,"PauseDelegated",args,&res)?res.status:-EIO;
	check(status==-EACCES,"root outside desktop-session cannot pause an app by naming a display");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
}

/* The package daemon's stand-in, serving once this returns its pid. */
static pid_t delegation_pkgd(void){
	int ready[2];
	char byte;
	pid_t child;
	if(pipe(ready)<0)return -1;
	if(!(child=fork())){
		dup2(ready[1],STDOUT_FILENO);
		close(ready[0]),close(ready[1]);
		char*const argv[]={"delegation-test","--pkgd",NULL};
		execv("/bin/delegation-test",argv);
		_exit(127);
	}
	close(ready[1]);
	if(child>0&&read(ready[0],&byte,1)!=1){
		(void)waitpid(child,NULL,0);
		child=-1;
	}
	close(ready[0]);
	return child;
}

/* A window manager pauses only its display's apps, and they resume when it goes. */
static void test_delegated_pause(void){
	const char*path="/etc/esysmgr/units/desktop-session.yaml";
	/* A session that delegates its manager, and one that runs as root. */
	static const char*const starts[][3]={
		{"--pause","950","a window manager pauses its own apps only, and they resume when it goes"},
		{"--root-pause","root","a root manager names its display, and its end resumes its apps"},
	};
	char unit[1024];
	const char*format=
		"name: desktop-session\ntype: service\nrestart: none\nservice:\n  mode: foreground\n  console: log\n"
		"  delegated-roles:\n"
		"    - name: wm\n      type: component\n      executable: /bin/delegation-test\n"
		"      component: wm\n      uid: \"951\"\n      gid: \"989\"\n      capabilities: []\n"
		"    - name: shell\n      type: component\n      executable: /bin/delegation-test\n"
		"      component: shell\n      uid: \"952\"\n      gid: \"989\"\n      capabilities: []\n"
		"    - name: app\n      type: app\n      executable: /bin/pkgd\n      component: apps\n"
		"  actions:\n    start:\n      command: /bin/delegation-test %s\n"
		"      user: \"%s\"\n      group: \"989\"\n";
	char alias[256];
	ssize_t aliased=readlink(path,alias,sizeof(alias)-1);
	char state[32];
	get_field("pkgd","status",state,sizeof(state));
	bool packaged=!strcmp(state,"running");
	if(packaged)(void)call("Stop","pkgd");
	pid_t pkgd=delegation_pkgd();
	check(pkgd>0,"the package daemon's stand-in serves");
	for(size_t i=0;i<sizeof(starts)/sizeof(*starts);i++){
		(void)call("Stop","desktop-session");
		unlink(path);
		snprintf(unit,sizeof(unit),format,starts[i][0],starts[i][1]);
		check(!write_file(path,unit)&&!call("DaemonReload",NULL),
			"load a pausing fixture as desktop-session");
		check(!call("Start","desktop-session")&&reaches("desktop-session","stopped",60000)&&
			field_is("desktop-session","result","success"),starts[i][2]);
	}
	if(pkgd>0){
		(void)kill(pkgd,SIGKILL);
		(void)waitpid(pkgd,NULL,0);
	}
	unlink(path);
	if(aliased>0){
		alias[aliased]=0;
		(void)symlink(alias,path);
	}
	check(!call("DaemonReload",NULL),"restore the reserved unit after the pause fixture");
	/* core requires pkgd, so stopping it stopped the boot chain above. */
	if(packaged)check(!call("Start","pkgd")&&!call("Start","default")&&
		reaches("core","started",10000)&&reaches("kernel-boot","started",10000)&&
		reaches("default","started",10000),"the boot chain is back after the stand-in");
}

/* Whether the component the fixture leaves running is still there. */
static bool delegated_left(void){
	static const char wanted[]="/bin/delegation-test\0--display\0""77";
	bool found=false;
	for(int pid=2;pid<65536&&!found;pid++){
		char path[32],line[sizeof(wanted)+1];
		int fd;
		snprintf(path,sizeof(path),"/proc/%d/cmdline",pid);
		if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)continue;
		found=read(fd,line,sizeof(line))==(ssize_t)sizeof(wanted)&&!memcmp(line,wanted,sizeof(wanted));
		close(fd);
	}
	return found;
}

/* A desktop-session whose program only asks for components and reads their command lines. */
static void test_delegated_arguments(void){
	static const char*const roles[]={"wm","shell","bootmenu","assistive","notification","imaged"};
	/* The trusted unit is aliased here, and only this directory overrides it. */
	const char*path="/etc/esysmgr/units/desktop-session.yaml";
	char alias[256];
	ssize_t aliased=readlink(path,alias,sizeof(alias)-1);
	char unit[4096];
	size_t used=(size_t)snprintf(unit,sizeof(unit),
		"name: desktop-session\ntype: service\nrestart: none\nservice:\n  mode: foreground\n  console: path\n"
		"  delegated-roles:\n");
	for(size_t i=0;i<sizeof(roles)/sizeof(*roles)&&used<sizeof(unit);i++)
		used+=(size_t)snprintf(unit+used,sizeof(unit)-used,
			"    - name: %s\n      type: component\n      executable: /bin/delegation-test\n"
			"      component: %s\n      uid: \"951\"\n      gid: \"989\"\n      capabilities: []\n",
			roles[i],roles[i]);
	if(used<sizeof(unit))
		used+=(size_t)snprintf(unit+used,sizeof(unit)-used,
			"  actions:\n    start:\n      command: /bin/delegation-test --call\n"
			"      user: \"950\"\n      group: \"989\"\n");
	(void)call("Stop","desktop-session");
	unlink(path);
	/* The session, unprivileged, writes what the harness made for it, on a mount of its own. */
	(void)mkdir("/run/delegation",0755);
	check(!mount("tmpfs","/run/delegation","tmpfs",0,NULL)&&!write_file("/run/delegation/output","")&&
		!chown("/run/delegation/output",950,989),"make the output the fixture hands on");
	check(used<sizeof(unit)&&!write_file(path,unit)&&!call("DaemonReload",NULL),
		"load a delegating fixture as desktop-session");
	check(!call("Start","desktop-session")&&reaches("desktop-session","stopped",30000)&&
		field_is("desktop-session","result","success"),
		"every role's listed options reach its component, and nothing else does");
	check(!delegated_left(),"the session ending stops the components it asked for");
	/* Busy would mean a descriptor of an output handed over, accepted or refused, was kept. */
	check(!umount("/run/delegation"),"the manager keeps no descriptor of an output it was handed");
	(void)rmdir("/run/delegation");
	unlink(path);
	if(aliased>0){
		alias[aliased]=0;
		(void)symlink(alias,path);
	}
	check(!call("DaemonReload",NULL),"restore the desktop-session unit");
}

static uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static void sleep_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(int64_t)(ms%1000)*1000000};
	while(nanosleep(&ts,&ts)<0&&errno==EINTR);
}

// a method of the manager's with {"name": name}: its status, or -errno when
// the call failed; message is the error answer's text, when there is room
static int call_error(const char*method,const char*name,char*message,
		size_t len){
	ipcbus_value*args=NULL;
	ipcbus_result res={0};
	const char*why=NULL;
	int r;
	if(message&&len)message[0]=0;
	if(name){
		args=ipcbus_value_map();
		ipcbus_value_set(args,"name",ipcbus_value_string(name));
	}
	r=ipcbus_call_method(bus,MGR,method,args,&res);
	ipcbus_value_free(args);
	if(r<0){
		if(message&&len)snprintf(message,len,"%s",strerror(errno));
		return -errno;
	}
	r=res.status;
	if(r&&message&&len&&ipcbus_error_name(res.value,res.flags,&why)&&why)
		snprintf(message,len,"%s",why);
	ipcbus_result_release(bus,&res);
	return r;
}

static int call(const char*method,const char*name){
	return call_error(method,name,NULL,0);
}

static int drop_bounding(int cap)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result res = {0};
	int r;

	ipcbus_value_set(args, "capability", ipcbus_value_int(cap));
	r = ipcbus_call_method(bus, MGR, "TestDropBounding", args, &res);
	ipcbus_value_free(args);
	if (r < 0)
		return -errno;
	r = res.status;
	ipcbus_result_release(bus, &res);
	return r;
}

// what the manager holds: how many descriptors, and of what kind
struct fd_census{
	int total,sockets,pipes,other;
};

// how many descriptors the manager holds, -1 when it does not say
static int fd_usage(struct fd_census*census){
	ipcbus_result res={0};
	int64_t total=-1;
	if(census)memset(census,0,sizeof(*census));
	if(!ipcbus_call_method(bus,MGR,"TestFdUsage",NULL,&res)){
		if(!res.status){
			(void)ipcbus_view_int(ipcbus_view_get(res.value,"total"),&total);
			if(census){
				int64_t n;
				if(ipcbus_view_int(ipcbus_view_get(res.value,"socket"),&n))census->sockets=(int)n;
				if(ipcbus_view_int(ipcbus_view_get(res.value,"pipe"),&n))census->pipes=(int)n;
				if(ipcbus_view_int(ipcbus_view_get(res.value,"other"),&n))census->other=(int)n;
			}
		}
		ipcbus_result_release(bus,&res);
	}
	return (int)total;
}

// a field of Get's answer as text, "" when it has none
static void get_field(const char*name,const char*field,char*out,size_t len){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	const char*s=NULL;
	int64_t n;
	bool b;
	out[0]=0;
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(!ipcbus_call_method(bus,MGR,"Get",args,&res)){
		ipcbus_view v=ipcbus_view_get(res.value,field);
		if((s=ipcbus_view_string(v,NULL)))snprintf(out,len,"%s",s);
		else if(ipcbus_view_int(v,&n))snprintf(out,len,"%lld",(long long)n);
		else if(ipcbus_view_bool(v,&b))snprintf(out,len,"%s",b?"true":"false");
		else if(v.at&&ipcbus_view_count(v))snprintf(out,len,"%zu",ipcbus_view_count(v));
	}
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
}

// a file of a unit's control group, on one line, for a message
static void cgroup_file(const char*name,const char*file,char*out,size_t len){
	char path[320];
	ssize_t n;
	int fd;
	snprintf(path,sizeof(path),"/sys/fs/cgroup/system/%s/%s",name,file);
	out[0]=0;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0){
		snprintf(out,len,"(%s)",strerror(errno));
		return;
	}
	n=read(fd,out,len-1);
	close(fd);
	out[n>0?n:0]=0;
	for(char*c=out;*c;c++)if(*c=='\n')*c=' ';
}

// Preserve the early diagnostic while the local guard bounds the transition.
static bool reaches(const char*name,const char*status,int timeout_ms){
	char got[32];
	for(uint64_t end=now_ms()+(uint64_t)timeout_ms;;){
		get_field(name,"status",got,sizeof(got));
		if(!strcmp(got,status))return true;
		if(now_ms()>=end){
			char reason[160],main[32],pids[32],events[64],procs[128];
			get_field(name,"reason",reason,sizeof(reason));
			get_field(name,"main-pid",main,sizeof(main));
			get_field(name,"pids",pids,sizeof(pids));
			cgroup_file(name,"cgroup.events",events,sizeof(events));
			cgroup_file(name,"cgroup.procs",procs,sizeof(procs));
			printf("  %s is %s, not %s%s%s\n",name,got,status,reason[0]?": ":"",reason);
			// what is left of it, to tell a service still stopping from a group that did not empty
			printf("  main-pid %s, %s pids, cgroup.events %s, cgroup.procs %s\n",main[0]?main:"-",pids[0]?pids:"0",events,procs);
			return false;
		}
		sleep_ms(20);
	}
}

static bool unit_reaches(const char*name,const char*status,int timeout_ms){
	char got[32];
	uint64_t end=now_ms()+(uint64_t)timeout_ms;
	for(;;){
		get_field(name,"status",got,sizeof(got));
		if(!strcmp(got,status))return true;
		if(now_ms()>=end)return false;
		sleep_ms(20);
	}
}

static bool field_is(const char*name,const char*field,const char*want){
	char got[160];
	get_field(name,field,got,sizeof(got));
	if(strcmp(got,want))printf("  %s %s is %s, not %s\n",name,field,got,want);
	return !strcmp(got,want);
}

static bool field_has(const char*name,const char*field,const char*part){
	char got[160];
	get_field(name,field,got,sizeof(got));
	if(!strstr(got,part))printf("  %s %s is %s, without %s\n",name,field,got,part);
	return strstr(got,part)!=NULL;
}

static bool exists(const char*path){
	struct stat st;
	return !stat(path,&st);
}

static bool appears(const char*path,int timeout_ms){
	uint64_t report=now_ms()+(uint64_t)timeout_ms;
	test_wait_while(!exists(path)){
		if(now_ms()>=report){
			printf("  waiting for %s\n",path);
			report=UINT64_MAX;
		}
		sleep_ms(20);
	}
	return true;
}

static pid_t main_pid(const char*name){
	char got[32];
	get_field(name,"main-pid",got,sizeof(got));
	return (pid_t)atoi(got);
}

static int count_pids(const char*name){
	char got[32];
	get_field(name,"pids",got,sizeof(got));
	return atoi(got);
}

static bool gone(pid_t pid){
	test_wait_loop_state("service process disappears","pid=%d absent=0",pid){
		if(kill(pid,0)<0&&errno==ESRCH)return true;
		sleep_ms(10);
	}
}

// a bounded status wait, so a missing transition fails instead of holding the suite
static bool wait_status(const char*name,const char*status,int timeout_ms){
	char got[32];
	uint64_t end=now_ms()+(uint64_t)timeout_ms;
	for(;;){
		get_field(name,"status",got,sizeof(got));
		if(!strcmp(got,status))return true;
		if(now_ms()>=end){
			printf("  %s did not reach %s within %d ms (is %s)\n",
				name,status,timeout_ms,got);
			return false;
		}
		sleep_ms(20);
	}
}

static bool wait_new_pid(const char*name,pid_t before,int timeout_ms,pid_t*out){
	uint64_t end=now_ms()+(uint64_t)timeout_ms;
	for(;;){
		pid_t pid=main_pid(name);
		if(pid>0&&pid!=before){
			if(out)*out=pid;
			return true;
		}
		if(now_ms()>=end)return false;
		sleep_ms(20);
	}
}

static bool wait_pid_gone(pid_t pid,int timeout_ms){
	uint64_t end=now_ms()+(uint64_t)timeout_ms;
	for(;;){
		if(kill(pid,0)<0&&errno==ESRCH)return true;
		if(now_ms()>=end)return false;
		sleep_ms(10);
	}
}

#define SESSIONS "/system/esysmgr/sessions"

static int write_file(const char *path, const char *text);

static int session_call(const char*method,ipcbus_value*args,ipcbus_result*res){
	if(ipcbus_call_method(bus,SESSIONS,method,args,res)<0)return -errno;
	return res->status;
}

static int session_call_new_bus(const char*method,ipcbus_value*args){
	ipcbus_result res={0};
	int other=ipcbus_create(),r;
	if(other<0)return -errno;
	r=ipcbus_call_method(other,SESSIONS,method,args,&res)<0?-errno:res.status;
	ipcbus_result_release(other,&res);
	ipcbus_destroy(other);
	return r;
}

// A task's real user: /proc/<pid> itself reports root for every task here.
static uid_t task_uid(pid_t pid){
	char path[64],text[512],*line;
	ssize_t n;
	int fd;
	snprintf(path,sizeof(path),"/proc/%d/status",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return (uid_t)-1;
	n=read(fd,text,sizeof(text)-1);
	close(fd);
	if(n<=0)return (uid_t)-1;
	text[n]=0;
	line=strstr(text,"\nUid:");
	line=line?line+5:text+4;
	while(*line==' '||*line=='\t')line++;
	return (uid_t)strtoul(line,NULL,10);
}

static bool move_to_group(const char*group,pid_t pid){
	char path[320],text[32];
	int fd,len=snprintf(text,sizeof(text),"%d",(int)pid);
	bool ok;
	snprintf(path,sizeof(path),"%s/cgroup.procs",group);
	if(len<=0||(fd=open(path,O_WRONLY|O_CLOEXEC))<0)return false;
	ok=write(fd,text,(size_t)len)==len;
	close(fd);
	return ok;
}

static int64_t create_scope(ipcbus_result*res){
	ipcbus_value*args=ipcbus_value_map();
	int64_t scope=0;
	if(!args)return 0;
	ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
	ipcbus_value_set(args,"leader",ipcbus_value_int(0));
	if(session_call("CreateScope",args,res)||
	   !ipcbus_view_int(ipcbus_view_get(res->value,"scope"),&scope))scope=0;
	ipcbus_value_free(args);
	return scope;
}

static void remove_scope(int64_t scope){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	if(!args)return;
	ipcbus_value_set(args,"scope",ipcbus_value_int(scope));
	(void)session_call("Remove",args,&res);
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
}

static void session_state(uint64_t scope,bool*want,bool*populated,uint64_t*tasks){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	int64_t count=0;
	*want=args&&!ipcbus_value_set(args,"scope",ipcbus_value_int((int64_t)scope))&&
		!session_call("State",args,&res);
	if(*want)*want=ipcbus_view_bool(ipcbus_view_get(res.value,"populated"),populated);
	if(*want)ipcbus_view_int(ipcbus_view_get(res.value,"tasks"),&count);
	if(*want)*tasks=count<0?0:(uint64_t)count;
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
}

static __attribute__((noinline)) void test_session_access(void){
	ipcbus_value*args;
	ipcbus_result res={0};
	int status;
	pid_t child;
	int64_t scope=create_scope(&res);
	check(scope>0,"a scope for the access checks");
	if(scope){
		child=fork();
		if(!child)for(;;)pause();
		check(child>0,"a process another service might attach");
		if(child>0){
			check(move_to_group("/sys/fs/cgroup",child),
				"a process outside the caller's service");
			args=ipcbus_value_map();
			ipcbus_value_set(args,"scope",ipcbus_value_int(scope));
			ipcbus_value_set(args,"pid",ipcbus_value_int(child));
			check(session_call("Join",args,&res)==-EACCES,
				"a service cannot attach a process outside itself");
			ipcbus_value_free(args);
			kill(child,SIGKILL);
			while(waitpid(child,NULL,0)<0&&errno==EINTR);
		}
		remove_scope(scope);
	}
	ipcbus_result_release(bus,&res);

	args=ipcbus_value_map();
	ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
	ipcbus_value_set(args,"leader",ipcbus_value_int(0));
	ipcbus_value_set(args,"display",ipcbus_value_string("0"));
	check(session_call_new_bus("CreateScope",args)==-EACCES,
		"only the desktop session makes a scope among its applications");
	ipcbus_value_free(args);

	child=fork();
	if(!child){
		args=ipcbus_value_map();
		ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(args,"leader",ipcbus_value_int(0));
		if(!move_to_group("/sys/fs/cgroup",getpid()))_exit(2);
		status=session_call_new_bus("CreateScope",args);
		ipcbus_value_free(args);
		_exit(status==-EACCES?0:1);
	}
	status=0;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a root process outside a service cannot make a scope");
}

static __attribute__((noinline)) void test_session_quota(void){
	ipcbus_result res;
	/* More than a whole service may hold; were only that bound left, the other owner below would fail. */
	static int64_t scopes[257];
	size_t count=0;
	int status=0,other=0;
	ipcbus_value*args;
	pid_t child;
	while(count<sizeof(scopes)/sizeof(*scopes)){
		memset(&res,0,sizeof(res));
		scopes[count]=create_scope(&res);
		status=res.status;
		ipcbus_result_release(bus,&res);
		if(!scopes[count])break;
		count++;
	}
	check(count<sizeof(scopes)/sizeof(*scopes)&&status==-ENOSPC,
		"an owner has a bound on its live session scopes");
	child=fork();
	if(!child){
		args=ipcbus_value_map();
		ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(args,"leader",ipcbus_value_int(0));
		other=session_call_new_bus("CreateScope",args);
		ipcbus_value_free(args);
		_exit(other==0?0:1);
	}
	status=0;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"another owner of the service still makes a scope");
	while(count)remove_scope(scopes[--count]);
}

static __attribute__((noinline)) void test_session_owner_death(void){
	ipcbus_value*args;
	ipcbus_result res;
	char group[320]={0},child_group[352],text[320];
	const char*path;
	int pipefd[2],other,status;
	pid_t child,blocker=-1;
	bool child_created=false,joined=false,gone=false;
	if(pipe(pipefd)<0){
		check(false,"a pipe to an owner process");
		return;
	}
	child=fork();
	if(!child){
		close(pipefd[0]);
		memset(&res,0,sizeof(res));
		args=ipcbus_value_map();
		ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(args,"leader",ipcbus_value_int(0));
		other=ipcbus_create();
		if(other<0||ipcbus_call_method(other,SESSIONS,"CreateScope",args,&res)||res.status)_exit(1);
		path=ipcbus_view_string(ipcbus_view_get(res.value,"group"),NULL);
		if(!path||snprintf(text,sizeof(text),"%s",path)>=(int)sizeof(text))_exit(1);
		ipcbus_result_release(other,&res);
		ipcbus_destroy(other);
		if(write(pipefd[1],text,strlen(text)+1)!=(ssize_t)(strlen(text)+1))_exit(1);
		for(;;)pause();
	}
	close(pipefd[1]);
	check(child>0&&read(pipefd[0],group,sizeof(group))>0&&group[0],
		"a scope owned by another process");
	close(pipefd[0]);
	if(!pipe(pipefd)){
		blocker=fork();
		if(!blocker){
			close(pipefd[0]);
			if(!move_to_group(group,getpid())||write(pipefd[1],"",1)!=1)_exit(2);
			for(;;)pause();
		}
		close(pipefd[1]);
		joined=blocker>0&&read(pipefd[0],text,1)==1;
		close(pipefd[0]);
	}
	check(joined,"a live child holds the scope");
	if(snprintf(child_group,sizeof(child_group),"%s/empty-child",group)<(int)sizeof(child_group)&&
		mkdir(child_group,0755)==0)child_created=true;
	check(child_created,"an empty child cgroup can hold the scope removal");
	if(child>0){
		kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
	}
	// the manager kills what is left, so the group cannot be expected to outlive its owner for any time
	if(blocker>0){
		while(waitpid(blocker,&status,0)<0&&errno==EINTR);
		check(WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL,"owner cleanup kills what is left in the scope");
	}
	test_wait_while(group[0]){
		if(access(group,F_OK)<0&&errno==ENOENT){gone=true;break;}
		sleep_ms(20);
	}
	check(gone,"a scope is removed when its owner exits");
	if(child_created)check(access(child_group,F_OK)<0&&errno==ENOENT,
		"empty child cgroups are removed with their scope");
}

static __attribute__((noinline)) void test_session_cross_owner(void){
	ipcbus_value*args;
	ipcbus_result res={0};
	char group[320];
	pid_t child;
	int status;
	int64_t scope=create_scope(&res);
	ipcbus_result_release(bus,&res);
	check(scope>0,"a scope to keep from another service");
	if(!scope)return;
	check(!call("Start","test-sleep")&&reaches("test-sleep","running",2000),
		"another service to own the scope's peer");
	get_field("test-sleep","cgroup",group,sizeof(group));
	child=fork();
	if(!child){
		if(!group[0]||!move_to_group(group,getpid()))_exit(2);
		status=0;
		for(unsigned i=0;i<3;i++){
			static const char*const methods[]={"Signal","State","Remove"};
			args=ipcbus_value_map();
			ipcbus_value_set(args,"scope",ipcbus_value_int(scope));
			if(i==0)ipcbus_value_set(args,"signal",ipcbus_value_int(SIGTERM));
			if(session_call_new_bus(methods[i],args)!=-EACCES)status=1;
			ipcbus_value_free(args);
		}
		_exit(status);
	}
	status=0;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"another service cannot use someone else's scope");
	(void)call("Stop","test-sleep");
	remove_scope(scope);
}

static __attribute__((noinline)) void test_session_optin(void){
	ipcbus_value*args;
	char group[320];
	pid_t child;
	int status=0;
	check(!call("Start","test-sleep")&&reaches("test-sleep","running",2000),
		"a service that does not make session scopes");
	get_field("test-sleep","cgroup",group,sizeof(group));
	child=fork();
	if(!child){
		if(!group[0]||!move_to_group(group,getpid()))_exit(2);
		args=ipcbus_value_map();
		ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(args,"leader",ipcbus_value_int(0));
		status=session_call_new_bus("CreateScope",args);
		ipcbus_value_free(args);
		_exit(status==-EACCES?0:1);
	}
	status=0;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"cannot make a scope without asking for session scopes");
	(void)call("Stop","test-sleep");
}

static void on_scope_empty(int handle,int sub,const ipcbus_message*message,void*data){
	int64_t id;
	bool populated=true;
	(void)handle;(void)sub;
	if(message->type==IPCBUS_MSG_EVENT&&
	   ipcbus_view_int(ipcbus_view_get(message->value,"scope"),&id)&&
	   ipcbus_view_bool(ipcbus_view_get(message->value,"populated"),&populated)&&!populated)
		*(int64_t*)data=id;
}

static __attribute__((noinline)) void test_session_leader(void){
	ipcbus_value*args;
	ipcbus_result res;
	char group[320];
	char ready;
	pid_t child;
	int64_t scope=0,empty=0;
	int status=0,sub=-1,fds[2];
	child=fork();
	if(!child)_exit(0);
	if(child>0){
		siginfo_t info={0};
		while(waitid(P_PID,child,&info,WEXITED|WNOWAIT)<0&&errno==EINTR);
		args=ipcbus_value_map();
		ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(args,"leader",ipcbus_value_int(child));
		memset(&res,0,sizeof(res));
		status=session_call("CreateScope",args,&res);
		check(status==-ESRCH,"an exited unreaped leader reports ESRCH");
		ipcbus_value_free(args);
		ipcbus_result_release(bus,&res);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
	}
	child=fork();
	if(!child){
		if(setgid(65534)||setuid(65534))_exit(2);
		for(;;)pause();
	}
	test_wait_while(child>0&&task_uid(child)!=65534)sleep_ms(10);
	args=ipcbus_value_map();
	ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
	ipcbus_value_set(args,"leader",ipcbus_value_int(child));
	status=session_call("CreateScope",args,&res);
	check(child>0&&status==-EPERM,"a scope leader must belong to the user it names");
	ipcbus_value_free(args);
	if(child>0){
		kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
	}

	check(!call("Start","test-sleep")&&reaches("test-sleep","running",2000),
		"another service for a foreign leader");
	get_field("test-sleep","cgroup",group,sizeof(group));
	if(pipe(fds)<0){
		check(false,"a pipe for the foreign leader");
		return;
	}
	child=fork();
	if(!child){
		close(fds[0]);
		if(!group[0]||!move_to_group(group,getpid()))_exit(2);
		if(write(fds[1],"1",1)!=1)_exit(2);
		close(fds[1]);
		for(;;)pause();
	}
	close(fds[1]);
	check(child>0&&read(fds[0],&ready,1)==1,"the foreign leader joined its service");
	close(fds[0]);
	args=ipcbus_value_map();
	ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
	ipcbus_value_set(args,"leader",ipcbus_value_int(child));
	memset(&res,0,sizeof(res));
	status=session_call("CreateScope",args,&res);
	check(child>0&&status==-EACCES,"a scope leader must belong to the calling service");
	ipcbus_value_free(args);
	if(child>0){
		kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
	}
	(void)call("Stop","test-sleep");

	sub=ipcbus_subscribe(bus,MGR "/sessions","Changed",on_scope_empty,&empty);
	check(sub>=0,"session scope state has a Changed signal");
	child=fork();
	if(!child)for(;;)pause();
	args=ipcbus_value_map();
	ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
	ipcbus_value_set(args,"leader",ipcbus_value_int(child));
	memset(&res,0,sizeof(res));
	if(!session_call("CreateScope",args,&res))
		(void)ipcbus_view_int(ipcbus_view_get(res.value,"scope"),&scope);
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
	args=ipcbus_value_map();
	ipcbus_value_set(args,"scope",ipcbus_value_int(scope));
	memset(&res,0,sizeof(res));
	status=session_call("Remove",args,&res);
	check(scope>0&&status==-EBUSY,"a scope with processes in it cannot be removed");
	ipcbus_value_free(args);
	ipcbus_result_release(bus,&res);
	if(child>0){
		kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
	}
	test_wait_while(sub>=0&&empty!=scope)
		(void)ipcbus_poll(bus,20);
	check(scope>0&&empty==scope,"Changed announces that the scope became empty");
	if(sub>=0)ipcbus_close(sub);
	if(scope>0){
		args=ipcbus_value_map();
		ipcbus_value_set(args,"scope",ipcbus_value_int(scope));
		memset(&res,0,sizeof(res));
		check(!session_call("Remove",args,&res),"it can once it is empty");
		ipcbus_value_free(args);
		ipcbus_result_release(bus,&res);
	}
}

static __attribute__((noinline)) void test_session_wide_service(void){
	static pid_t fillers[300];
	ipcbus_value*args;
	char group[320];
	pid_t tester;
	size_t count=0;
	int status=0;
	check(!call("Start","test-sessions")&&reaches("test-sessions","running",2000),
		"a service that may make session scopes");
	get_field("test-sessions","cgroup",group,sizeof(group));
	for(;group[0]&&count<sizeof(fillers)/sizeof(*fillers);count++){
		fillers[count]=fork();
		if(!fillers[count]){
			if(!move_to_group(group,getpid()))_exit(2);
			for(;;)pause();
		}
		if(fillers[count]<0)break;
	}
	tester=fork();
	if(!tester){
		if(!group[0]||!move_to_group(group,getpid()))_exit(2);
		args=ipcbus_value_map();
		ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(args,"leader",ipcbus_value_int(0));
		status=session_call_new_bus("CreateScope",args);
		ipcbus_value_free(args);
		_exit(status==0?0:1);
	}
	status=0;
	check(count==sizeof(fillers)/sizeof(*fillers)&&tester>0&&waitpid(tester,&status,0)==tester&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"a process in a service with more than 256 processes is still its own service");
	for(size_t i=0;i<count;i++)if(fillers[i]>0)kill(fillers[i],SIGKILL);
	for(size_t i=0;i<count;i++)if(fillers[i]>0)while(waitpid(fillers[i],NULL,0)<0&&errno==EINTR);
	(void)call("Stop","test-sessions");
}

/*
 * A scope lives and dies with the owner, not with its service: the owner
 * exits here while another process keeps the service running, and is not
 * reaped yet, so its pid stays taken until the scope has gone.
 */
static __attribute__((noinline)) void test_session_owner_not_service(void){
	ipcbus_value*args;
	ipcbus_result res={0};
	char group[320]={0},service_group[320];
	int pipefd[2],keeper_pipe[2];
	pid_t sibling,owner,blockers[16]={0},joiner=-1;
	int64_t scope=0;
	bool gone=false;
	check(!call("Start","test-sessions")&&reaches("test-sessions","running",2000),
		"a service that outlives a session's owner");
	get_field("test-sessions","cgroup",service_group,sizeof(service_group));
	if(pipe(pipefd)<0||pipe(keeper_pipe)<0){
		check(false,"a pipe from the scope owner");
		return;
	}
	sibling=fork();
	if(!sibling){
		ipcbus_value*keeper_args;
		ipcbus_result keeper_res={0};
		int keeper_bus;
		char ready='k';
		close(keeper_pipe[0]);
		if(!service_group[0]||!move_to_group(service_group,getpid()))_exit(2);
		keeper_args=ipcbus_value_map();
		if(!keeper_args)_exit(3);
		ipcbus_value_set(keeper_args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(keeper_args,"leader",ipcbus_value_int(0));
		keeper_bus=ipcbus_create();
		if(keeper_bus<0||ipcbus_call_method(keeper_bus,SESSIONS,"CreateScope",keeper_args,&keeper_res)<0||
			keeper_res.status){
			ipcbus_value_free(keeper_args);
			_exit(4);
		}
		ipcbus_result_release(keeper_bus,&keeper_res);
		ipcbus_value_free(keeper_args);
		ipcbus_destroy(keeper_bus);
		if(write(keeper_pipe[1],&ready,1)!=1)_exit(5);
		for(;;)pause();
	}
	owner=fork();
	if(!owner){
		const char*path;
		int other;
		close(pipefd[0]);
		if(!service_group[0]||!move_to_group(service_group,getpid()))_exit(2);
		args=ipcbus_value_map();
		ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
		ipcbus_value_set(args,"leader",ipcbus_value_int(0));
		other=ipcbus_create();
		if(other<0||ipcbus_call_method(other,SESSIONS,"CreateScope",args,&res)||res.status)_exit(3);
		path=ipcbus_view_string(ipcbus_view_get(res.value,"group"),NULL);
		if(!path||snprintf(group,sizeof(group),"%s",path)>=(int)sizeof(group))_exit(4);
		ipcbus_result_release(other,&res);
		ipcbus_destroy(other);
		if(write(pipefd[1],group,strlen(group)+1)!=(ssize_t)(strlen(group)+1))_exit(5);
		for(;;)pause();
	}
	close(pipefd[1]);
	close(keeper_pipe[1]);
	{
		char ready=0;
		check(sibling>0&&read(keeper_pipe[0],&ready,1)==1&&ready=='k',
			"an active session scope keeps the service owner alive");
	}
	close(keeper_pipe[0]);
	check(sibling>0&&owner>0&&read(pipefd[0],group,sizeof(group))>0&&group[0],
		"a scope owned by a process that leaves its service");
	close(pipefd[0]);
	if(group[0]){
		const char*id=strrchr(group,'/');
		if(id)scope=strtoll(id+1,NULL,10);
	}
	for(size_t i=0;i<sizeof(blockers)/sizeof(*blockers);i++){
		int status=0;
		blockers[i]=fork();
		if(!blockers[i]){
			if(!move_to_group(group,getpid()))_exit(2);
			(void)raise(SIGSTOP);
			for(;;)pause();
		}
		if(blockers[i]<0||waitpid(blockers[i],&status,WUNTRACED)!=blockers[i]||
		   !WIFSTOPPED(status))break;
	}
	check(blockers[0]>0&&scope>0,"stopped tasks keep the scope populated during cleanup");
	check(owner>0&&move_to_group("/sys/fs/cgroup",owner),
		"owner cgroup changes are observed while its service remains populated");
	check(sibling>0&&!kill(sibling,0),
		"the service and its other active scope survive owner departure");
	joiner=fork();
	if(!joiner){
		ipcbus_value*join=ipcbus_value_map();
		int result;
		if(!join||!move_to_group(service_group,getpid()))_exit(2);
		ipcbus_value_set(join,"scope",ipcbus_value_int(scope));
		result=session_call_new_bus("Join",join);
		ipcbus_value_free(join);
		_exit(result<0?0:1);
	}
	if(joiner>0){
		int join_status=0;
		bool rejected=waitpid(joiner,&join_status,0)==joiner&&WIFEXITED(join_status)&&
			!WEXITSTATUS(join_status);
		check(rejected,"owner departure begins killing a still-populated scope");
		check(rejected,"a closing scope rejects a new same-service join");
	}
	test_wait_while(group[0]){
		if(access(group,F_OK)<0&&errno==ENOENT){gone=true;break;}
		sleep_ms(20);
	}
	check(gone&&!kill(sibling,0),"the closing scope is removed while its service and another scope stay active");
	(void)call("Stop","test-sessions");
	if(owner>0){
		kill(owner,SIGKILL);
		while(waitpid(owner,NULL,0)<0&&errno==EINTR);
	}
	for(size_t i=0;i<sizeof(blockers)/sizeof(*blockers);i++)if(blockers[i]>0){
		(void)kill(blockers[i],SIGCONT);
		kill(blockers[i],SIGKILL);
		while(waitpid(blockers[i],NULL,0)<0&&errno==EINTR);
	}
	if(sibling>0){
		kill(sibling,SIGKILL);
		while(waitpid(sibling,NULL,0)<0&&errno==EINTR);
	}
}

static bool session_task_in_scope(pid_t pid){
	char path[64];
	char*text;
	bool found;
	if(pid<=0)return false;
	snprintf(path,sizeof(path),"/proc/%d/cgroup",(int)pid);
	if(!(text=read_file(path)))return false;
	found=strstr(text,"/sessions/")!=NULL;
	free(text);
	return found;
}

static __attribute__((noinline)) void test_session_create_exit_race(void){
	char service_group[320];
	unsigned moved=0;
	check(!call("Start","test-sessions")&&reaches("test-sessions","running",2000),
		"a service for concurrent scope creation");
	get_field("test-sessions","cgroup",service_group,sizeof(service_group));
	for(unsigned attempt=0;attempt<128&&service_group[0];attempt++){
		int ready[2];
		pid_t owner;
		if(pipe(ready)<0)break;
		owner=fork();
		if(!owner){
			ipcbus_value*args;
			close(ready[0]);
			if(!move_to_group(service_group,getpid())||write(ready[1],"r",1)!=1)_exit(2);
			args=ipcbus_value_map();
			if(!args)_exit(3);
			ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
			ipcbus_value_set(args,"leader",ipcbus_value_int(getpid()));
			(void)session_call_new_bus("CreateScope",args);
			ipcbus_value_free(args);
			_exit(0);
		}
		close(ready[1]);
		if(owner>0){
			char started=0;
			uint64_t deadline=now_ms()+1000;
			bool joined=false;
			if(read(ready[0],&started,1)==1&&started=='r'){
				while(now_ms()<deadline&&!(joined=session_task_in_scope(owner))){
					if(kill(owner,0)<0&&errno==ESRCH)break;
					sleep_ms(1);
				}
			}
			if(joined){
				moved++;
				(void)kill(owner,SIGKILL);
			}
			while(waitpid(owner,NULL,0)<0&&errno==EINTR);
		}
		close(ready[0]);
	}
	check(moved>0&&reaches("test-sessions","running",1000),
		"CreateScope stays safe when its owner exits just after joining its scope");
	(void)call("Stop","test-sessions");
}

static __attribute__((noinline)) void test_session_name(void){
	static const char unit[]="name: sessions\ntype: service\nservice:\n  mode: once\n"
		"  actions:\n    start:\n      execute: [/bin/true]\n";
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	write_file("/run/esysmgr/units/sessions.yaml",unit);
	check(call("DaemonReload",NULL)<0,"a unit may not take the session scope tree's name");
	check(call("Start","sessions")<0,"and nothing starts under it");
	unlink("/run/esysmgr/units/sessions.yaml");
	check(!call("DaemonReload",NULL),"the unit files load again once it is gone");
}

static bool session_leader_group(pid_t child,const char*group){
	static char proc[64],cg[256],want[256];
	int fd;
	bool ok;

	if(!group)return false;
	proc[0]=cg[0]=want[0]=0;
	snprintf(proc,sizeof(proc),"/proc/%d/cgroup",(int)child);
	if((fd=open(proc,O_RDONLY))>=0){
		ssize_t n=read(fd,cg,sizeof(cg)-1);
		close(fd);
		if(n>0)cg[n]=0;
	}
	ok=!strncmp(group,"/sys/fs/cgroup/system/",strlen("/sys/fs/cgroup/system/"));
	if(ok)snprintf(want,sizeof(want),"/system%s",group+strlen("/sys/fs/cgroup/system"));
	return ok&&strstr(cg,want);
}

static void test_sessions(void){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result*res=calloc(1,sizeof(*res));
	const char*group=NULL;
	int64_t scope=0;
	uint64_t tasks=0;
	bool populated=false,ok;
	pid_t child;
	int r;
	if(!res){
		ipcbus_value_free(args);
		return;
	}
	child=fork();
	if(child==0)for(;;)pause();
	check(child>0,"a process for a session scope");
	if(child<0){
		free(res);
		return;
	}
	ipcbus_value_set(args,"user",ipcbus_value_int(getuid()));
	ipcbus_value_set(args,"leader",ipcbus_value_int(child));
	r=session_call("CreateScope",args,res);
	group=r?NULL:ipcbus_view_string(ipcbus_view_get(res->value,"group"),NULL);
	check(!r&&group&&ipcbus_view_int(ipcbus_view_get(res->value,"scope"),&scope)&&scope>0,
		"a session scope is made for a user and its leader");
	if(group)check(session_leader_group(child,group),
		"the leader is in the session's control group");
	if(!r){
		session_state((uint64_t)scope,&ok,&populated,&tasks);
		check(ok&&populated&&tasks,"the scope reports its leader");
		check(!pid1_has_periodic_switches(10000,100,25,6),
			"PID 1 has no periodic wakeup while an active session scope exists");
	}
	if(!r)ipcbus_result_release(bus,res);
	kill(child,SIGKILL);
	while(waitpid(child,NULL,0)<0&&errno==EINTR);
	if(!r){
		ipcbus_value_free(args);
		args=ipcbus_value_map();
		ipcbus_value_set(args,"scope",ipcbus_value_int(scope));
		check(!session_call("Remove",args,res),"an empty session scope is removed");
		ipcbus_result_release(bus,res);
	}
	ipcbus_value_free(args);
	free(res);
	test_session_access();
	test_session_quota();
	test_session_owner_death();
	test_session_cross_owner();
	test_session_optin();
	test_session_leader();
	test_session_wide_service();
	test_session_owner_not_service();
	test_session_create_exit_race();
	test_session_name();
	check(!pid1_has_periodic_switches(1500,100,25,6),
		"esysmgr has no periodic wakeup while it owns no session scopes");
}

// esysctl with args, as uid; its exit status
static int esysctl(uid_t uid,const char*a,const char*b){
	char*argv[]={"esysctl",(char*)a,(char*)b,NULL},*envp[]={"PATH=/bin:/sbin",NULL};
	int status=0,null;
	pid_t pid=fork();
	if(!pid){
		if((null=open("/dev/null",O_WRONLY))>=0)dup2(null,1);
		if(uid&&setuid(uid))_exit(126);
		execve("/bin/esysctl",argv,envp);
		_exit(127);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void test_foreground(void){
	char cg[128],path[64];
	pid_t pid;
	check(!call("Start","test-sleep")&&reaches("test-sleep","running",2000),"a foreground service runs");
	pid=main_pid("test-sleep");
	check(pid>0&&!kill(pid,0),"and has its main process");
	snprintf(path,sizeof(path),"/proc/%d/cgroup",(int)pid);
	{
		int fd=open(path,O_RDONLY);
		ssize_t n=fd>=0?read(fd,cg,sizeof(cg)-1):-1;
		if(fd>=0)close(fd);
		cg[n>0?n:0]=0;
	}
	check(!strcmp(cg,"0::/system/test-sleep\n"),"in a control group of its own");
	check(!call("Stop","test-sleep")&&reaches("test-sleep","stopped",3000)&&field_is("test-sleep","result","success")&&gone(pid),
		"and stopping it ends its process");
	check(call("Start","no-such-unit")<0,"a unit that is not there cannot be started");
}

static void test_restart_limit(void){
	check(!call("Start","test-crash"),"a service that fails at once");
	test_wait_while(!field_has("test-crash","reason","given up"))sleep_ms(20);
	check(reaches("test-crash","stopped",3000)&&field_is("test-crash","result","failed")&&field_has("test-crash","reason","given up"),
		"is restarted as often as its limit says, then given up on");
	// one that never ran, for what it requires: no run ended, and its reason stays its own
	check(!call("Start","test-requires-gone"),"a service that requires what there is not");
	test_wait_while(!field_has("test-requires-gone","reason","which there is not"))sleep_ms(20);
	check(reaches("test-requires-gone","stopped",1000)&&field_is("test-requires-gone","restarting","false")&&
		field_has("test-requires-gone","reason","which there is not"),"fails without being restarted, saying why");
}

static void test_once(void){
	unlink("/run/test-once");
	check(!call("Start","test-once")&&reaches("test-once","started",3000)&&exists("/run/test-once"),
		"a service from JSON runs once and is started");
	check(!call("Stop","test-once")&&reaches("test-once","stopped",3000)&&!exists("/run/test-once"),"its stop action runs when it stops");
}

static void test_ready(void){
	uint64_t start=now_ms();
	char status[32];
	call("Start","test-ready");
	get_field("test-ready","status",status,sizeof(status));
	check(!strcmp(status,"starting"),"a service that says when it is ready is starting until then");
	check(reaches("test-ready","running",3000)&&now_ms()-start>=250,
		"and running once it has said so");
	call("Stop","test-ready");
	check(reaches("test-ready","stopped",3000),"and stops");
}

static void test_ready_watch_failure(void){
	const char*path="/run/esysmgr/units/test-ready-watch-fail.yaml";
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	check(!write_file(path,"name: test-ready-watch-fail\ntype: service\nservice:\n"
		"  mode: foreground\n  startup-pipe: true\n  test-fail: ready-watch\n"
		"  actions:\n    start:\n      command: /bin/sleep 1000\n"),
		"a foreground service can inject a readiness watch failure");
	check(!call("DaemonReload",NULL),"the readiness watch failure fixture loads");
	check(!call("Start","test-ready-watch-fail")&&
		reaches("test-ready-watch-fail","stopped",3000)&&
		field_is("test-ready-watch-fail","result","failed")&&
		field_has("test-ready-watch-fail","reason","cannot watch readiness"),
		"a failed readiness watch closes its pipe and fails service startup");
	unlink(path);
	check(!call("DaemonReload",NULL),"the readiness watch failure fixture is removed");
}

static void test_requires(void){
	check(!call("Start","test-needs-broken")&&reaches("test-needs-broken","stopped",3000)&&
		field_is("test-needs-broken","result","failed")&&field_has("test-needs-broken","reason","test-broken"),
		"a unit whose required unit fails fails too, rather than waiting for good");
	check(field_is("test-broken","result","failed"),"as the required unit did");
	// the manager waits for the child to exec, so what it could not run is told at once
	check(call("Start","test-no-exec")==-ENOENT&&reaches("test-no-exec","stopped",3000)&&
		field_is("test-no-exec","result","failed")&&field_has("test-no-exec","reason","could not run /nonexistent/test-no-exec"),
		"a command that is not there fails, and the call that asked for it says so");
}

static void test_timer(void){
	unlink("/run/test-timed");
	check(!call("Start","test-timer")&&appears("/run/test-timed",3000)&&reaches("test-timed","started",1000),
		"a timer starts its unit when it fires");
	call("Stop","test-timer");
	call("Stop","test-timed");
	// written down by a child, not by the manager waiting on the storage, and so a moment later
	unlink("/var/lib/esysmgr/timers/test-persistent");
	{
		char*kept=NULL;
		bool written=!call("Start","test-persistent")&&reaches("test-persistent","running",2000)&&
			appears("/var/lib/esysmgr/timers/test-persistent",3000)&&(kept=read_file("/var/lib/esysmgr/timers/test-persistent"));
		check(written&&atoll(kept)>=1577836800LL,"a persistent timer keeps when it began, the clock being set");
		free(kept);
	}
	call("Stop","test-persistent");
}

static void test_socket(void){
	struct sockaddr_un addr={.sun_family=AF_UNIX};
	char buf[64]={0};
	ssize_t n=0;
	int fd;
	check(!call("Start","test-socket")&&reaches("test-socket","running",2000)&&exists("/run/test-socket"),"a socket listens");
	{
		struct stat st;
		check(!lstat("/run/test-socket",&st)&&S_ISSOCK(st.st_mode)&&(st.st_mode&0777)==0660&&st.st_uid==1000&&st.st_gid==1001,
			"with the mode, owner and group its unit gives it");
	}
	strcpy(addr.sun_path,"/run/test-socket");
	fd=socket(AF_UNIX,SOCK_STREAM,0);
	if(fd>=0&&!connect(fd,(struct sockaddr*)&addr,sizeof(addr))){
		{
			test_wait _do_wait=test_wait_begin("do/while n<0&&errno==EINTR",__FILE__,__LINE__);
			do n=read(fd,buf,sizeof(buf)-1);while(((n<0&&errno==EINTR) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
	}
	if(fd>=0)close(fd);
	check(n>0&&!strcmp(buf,"hello from test-echo\n"),"a connection starts its service, which answers it");
	check(reaches("test-echo","stopped",3000)&&reaches("test-socket","running",100),"and the socket listens on once it is done");
	call("Stop","test-socket");
	check(reaches("test-socket","stopped",2000)&&!exists("/run/test-socket"),"a socket stopped is gone");
}

static void test_listeners(void){
	check(!call("Start","test-listen-a")&&!call("Start","test-listen-b")&&!call("Start","test-listen-c")&&
		reaches("test-listen-a","running",2000)&&reaches("test-listen-b","running",2000)&&reaches("test-listen-c","running",2000),
		"three sockets for one service listen");
	check(!call("DaemonReload",NULL)&&reaches("test-listen-a","running",100),"and listen on once the unit files are read again");
	check(!call("Start","test-listeners")&&reaches("test-listeners","started",3000),
		"the service started by hand after that is given all 33 of their descriptors");
	call("Stop","test-listeners");
	call("Stop","test-listen-a");
	call("Stop","test-listen-b");
	call("Stop","test-listen-c");
	check(reaches("test-listen-c","stopped",2000),"and they stop");
}

// a connection nothing takes, its service ending well each time, does not have it started for good
static void test_trigger_limit(void){
	struct sockaddr_un addr={.sun_family=AF_UNIX};
	socklen_t len=(socklen_t)(offsetof(struct sockaddr_un,sun_path)+1+strlen("test-trigger"));
	int fd;
	uint64_t began;
	unsigned grace;
	bool connected,started;
	memcpy(addr.sun_path+1,"test-trigger",strlen("test-trigger"));
	unlink("/run/test-trigger-runs");
	check(!call("Start","test-trigger")&&reaches("test-trigger","running",2000),"a socket whose service takes nobody listens");
	fd=socket(AF_UNIX,SOCK_STREAM,0);
	began=now_ms();
	connected=fd>=0&&!connect(fd,(struct sockaddr*)&addr,len);
	started=connected&&appears("/run/test-trigger-runs",30000);
	grace=(unsigned)(now_ms()-began)*4U;
	if(grace<2000)grace=2000;
	if(grace>30000)grace=30000;
	check(started&&reaches("test-trigger","stopped",(int)grace)&&
		field_is("test-trigger","result","failed"),
		"and fails once it started it too often for one who waits");
	if(fd>=0)close(fd);
	call("Stop","test-trigger");
	unlink("/run/test-trigger-runs");
}

static void test_escape(void){
	pid_t pid;
	check(!call("Start","test-escape")&&reaches("test-escape","running",2000),"a service that leaves a process in a session of its own");
	test_wait_while(count_pids("test-escape")<2)sleep_ms(20);
	pid=main_pid("test-escape");
	check(count_pids("test-escape")>=2,"has it in its control group still");
	check(!call("Stop","test-escape")&&reaches("test-escape","stopped",5000)&&gone(pid),"and stopping ends it all");
}

static void test_daemon(void){
	check(!call("Start","test-daemon")&&reaches("test-daemon","running",3000),"a daemon is running once its start ends");
	test_wait_while(count_pids("test-daemon")<1)sleep_ms(20);
	check(count_pids("test-daemon")>=1,"with what it left behind as its processes");
	check(!call("Stop","test-daemon")&&reaches("test-daemon","stopped",5000),"which stopping ends");
}

static void test_conflicts(void){
	call("Start","test-sleep");
	check(reaches("test-sleep","running",2000),"a service runs");
	check(!call("Start","test-conflicts")&&reaches("test-conflicts","running",3000)&&reaches("test-sleep","stopped",3000),
		"and starting what conflicts with it stops it");
	call("Stop","test-conflicts");
	check(reaches("test-conflicts","stopped",3000),"which stops in turn");
}

static void test_conditions(void){
	check(!call("Start","test-skipped")&&reaches("test-skipped","stopped",2000)&&field_is("test-skipped","result","skipped"),
		"a unit whose conditions do not hold is skipped");
}

/*
 * What a unit that waits on the window manager's ready object relies on:
 * every listed bus object must be there, and one below a level of its own
 * counts as one that is.
 */
static void test_bus_object_wait(void){
	ipcbus_value*value=ipcbus_value_bool(true);
	int first=-1,second=-1;
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	write_file("/run/esysmgr/units/test-bus-wait.yaml",
		"name: test-bus-wait\ntype: service\n"
		"conditions:\n  bus-object:\n    - /test/bus-wait\n    - /test/bus-wait/0/ready\n  retry: 1\n"
		"service:\n  mode: once\n  actions:\n    start:\n      command: /bin/true\n");
	check(!call("DaemonReload",NULL)&&!call("Start","test-bus-wait")&&
		field_is("test-bus-wait","status","start-waiting"),
		"a unit whose bus objects are not there waits for them");
	first=ipcbus_create_property(bus,"/test/bus-wait","State",IPCBUS_PROP_READONLY,value,NULL,NULL);
	sleep_ms(1500);
	check(first>=0&&field_is("test-bus-wait","status","start-waiting"),
		"one of two bus objects is not enough");
	second=ipcbus_create_property(bus,"/test/bus-wait/0/ready","State",IPCBUS_PROP_READONLY,value,NULL,NULL);
	check(second>=0&&reaches("test-bus-wait","started",3000),
		"a bus object below a level of its own releases the unit once it appears");
	call("Stop","test-bus-wait");
	check(reaches("test-bus-wait","stopped",3000)&&field_is("test-bus-wait","result","success"),
		"the unit it released ends cleanly");
	if(second>=0)ipcbus_close(second);
	if(first>=0)ipcbus_close(first);
	ipcbus_value_free(value);
	unlink("/run/esysmgr/units/test-bus-wait.yaml");
	check(!call("DaemonReload",NULL),"the temporary bus wait unit is dropped on reload");
}

static void test_whoami(void){
	check(!call("Start","test-whoami")&&reaches("test-whoami","started",3000),
		"a service starts as its user and group");
	call("Stop","test-whoami");
	check(reaches("test-whoami", "stopped", 3000) &&
		field_is("test-whoami", "result", "success"),
		"it ran with the user, group and privilege state it was told");
	check(access("/tmp/esysmgr-whoami-ordinary-child",F_OK)==0,
		"an ordinary unit exec child keeps declared permitted capabilities");
	unlink("/tmp/esysmgr-whoami-ordinary-child");
	check(!call("Start","test-whoami-service")&&
		reaches("test-whoami-service","started",3000),
		"a service role starts as its user and group");
	call("Stop","test-whoami-service");
	check(reaches("test-whoami-service", "stopped", 3000) &&
		field_is("test-whoami-service", "result", "success"),
		"a service role clears inherited and ambient capabilities");
	check(access("/tmp/esysmgr-whoami-service-child",F_OK)==0,
		"a service-role exec child drops permitted and ambient capabilities");
	unlink("/tmp/esysmgr-whoami-service-child");
}

static int32_t pong(int b,ipcbus_call*c,const ipcbus_message*msg,void*ud);

/*
 * Whether uid:gid may make a method under prefix, asked from a child of
 * its own: 0 when it may, the errno it was refused with when it may
 * not, -1 when the child could not get that far.
 */
static int naming_error(const char*prefix,uid_t uid,gid_t gid){
	pid_t pid=fork();
	int status=0,e;
	if(!pid){
		int b,method;
		if(setgroups(0,NULL)||setgid(gid)||setuid(uid)||(b=ipcbus_create())<0)_exit(2);
		method=ipcbus_create_method(b,prefix,"Named",pong,NULL);
		e=method<0?errno:0;
		(void)ipcbus_destroy(b);
		_exit(e>0&&e<128?e:0);
	}
	if(pid<0||waitpid(pid,&status,0)<0||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void test_activation(void){
	ipcbus_result res={0};
	const char*answer;
	int status=0;
	check(field_is("test-activated","status","stopped"),
		"the activated service has never started");
	pid_t pid=fork();
	if(!pid){
		int b,method,error;
		if(setgroups(0,NULL)||setgid(1001)||setuid(1001)||(b=ipcbus_create())<0)_exit(2);
		method=ipcbus_create_method(b,"/test/esysmgr","Hijack",pong,NULL);
		error=errno;
		(void)ipcbus_destroy(b);
		_exit(method<0&&error==EACCES?0:1);
	}
	if(pid>0)while(waitpid(pid,&status,0)<0&&errno==EINTR);
	check(pid>0&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"unit loading protects an activation prefix before the first service start");
	/* A prefix belongs to the account its unit runs as: a stranger may
	 * not take it, and that account must still be able to serve it. */
	check(naming_error("/test/activate-account",1001,1001)==EACCES,
		"a stranger may not name anything under another service's prefix");
	check(naming_error("/test/activate-account",993,993)==0,
		"and the account a service runs as may name what it serves");
	/* Its primary group is shared with other accounts, which the unit
	 * does not name, so it must not let them in. */
	check(naming_error("/test/activate-account",1002,993)==EACCES,
		"an account sharing only the service's primary group may not");
	check(naming_error("/test/activate-account-group",1003,993)==0,
		"but a group the service names lets its members in");
	check(naming_error("/test/activate-bus-group",1003,994)==0,
		"a bus-group lets its members into the service's prefix");
	check(naming_error("/test/activate-bus-group",1003,993)==EACCES,
		"and then the group the service runs as does not");
	check(naming_error("/test/activate-bus-group",993,993)==0,
		"while the account it runs as still may");
	check(naming_error("/test/activate-bus-group-unknown",1003,993)==EACCES&&
		naming_error("/test/activate-bus-group-unknown",993,993)==EACCES,
		"an unknown bus-group leaves the prefix to root, not to the group it runs as");
	check(!ipcbus_call_method(bus,"/test/esysmgr","Ping",NULL,&res)&&(answer=ipcbus_view_string(res.value,NULL))&&!strcmp(answer,"pong"),
		"calling a method nobody serves starts the service that does");
	ipcbus_result_release(bus,&res);
	check(reaches("test-activated","running",1000),"which is running");
	int r=ipcbus_call_method(bus,"/test/esysmgr","Missing",NULL,&res);
	check(r<0&&errno==ENOENT,
		"a running service rejects an absent method without activation timeout");
	if(!r)ipcbus_result_release(bus,&res);
	call("Stop","test-activated");
	check(reaches("test-activated","stopped",3000),"and stops");
}

static void test_restart_and_reload(void){
	pid_t before,after;
	call("Start","test-sleep");
	reaches("test-sleep","running",2000);
	before=main_pid("test-sleep");
	check(!call("Restart","test-sleep")&&reaches("test-sleep","running",3000),"a restart");
	test_wait_while((after=main_pid("test-sleep"))==before)sleep_ms(20);
	check(after>0&&after!=before&&gone(before),"stops it and starts it again");
	check(call("Reload","test-sleep")==-ENOTSUP,"a service with no reload action cannot be reloaded");
	check(!call("DaemonReload",NULL),"the unit files are read again");
	check(reaches("test-sleep","running",100),"leaving what runs running");
	call("Stop","test-sleep");
	reaches("test-sleep","stopped",3000);
}

static void test_watchdog(void){
	char reason[160];
	pid_t healthy,first=0,second=0,third=0;
	uint64_t started,elapsed;
	check(!call("Start","test-watchdog-healthy")&&
		wait_status("test-watchdog-healthy","running",2000),"a watchdog service starts");
	healthy=main_pid("test-watchdog-healthy");
	sleep_ms(2600);
	check(healthy==main_pid("test-watchdog-healthy")&&
		field_is("test-watchdog-healthy","status","running"),"heartbeats keep it running");
	check(!call("Stop","test-watchdog-healthy")&&
		wait_status("test-watchdog-healthy","stopped",3000),"and it stops");
	check(!call("Start","test-watchdog")&&
		wait_status("test-watchdog","running",2000),"a service with a watchdog runs");
	first=main_pid("test-watchdog");
	check(wait_new_pid("test-watchdog",first,4000,&second)&&wait_pid_gone(first,2000),
		"a missed heartbeat restarts it");
	check(wait_new_pid("test-watchdog",second,4000,&third)&&wait_pid_gone(second,2000),
		"and it is restarted again");
	check(wait_status("test-watchdog","stopped",6000)&&
		field_is("test-watchdog","result","failed")&&
		field_has("test-watchdog","reason","given up")&&wait_pid_gone(third,2000),
		"until its restart limit is reached");
	check(!call("Start","test-watchdog-closed")&&
		wait_status("test-watchdog-closed","running",2000),"a service that closes its heartbeat fd runs");
	first=main_pid("test-watchdog-closed");
	check(wait_new_pid("test-watchdog-closed",first,3000,&second)&&
		wait_pid_gone(first,2000),"a closed heartbeat pipe fails closed and restarts");
	check(wait_new_pid("test-watchdog-closed",second,3000,&third)&&
		wait_pid_gone(second,2000),"the closed heartbeat pipe reaches the restart limit");
	check(wait_status("test-watchdog-closed","stopped",4000)&&
		field_is("test-watchdog-closed","result","failed")&&
		field_has("test-watchdog-closed","reason","given up")&&
		wait_pid_gone(third,2000),"a closed heartbeat pipe cannot disable supervision");
	check(!call("Start","test-watchdog-exit")&&
		wait_status("test-watchdog-exit","stopped",6000)&&
		field_is("test-watchdog-exit","result","success"),
		"a service that closes its heartbeat and ends normally is not restarted");
	get_field("test-watchdog-exit","reason",reason,sizeof(reason));
	check(!strstr(reason,"watchdog timed out"),"and is not reported as a watchdog timeout");
	check(!call("Start","test-watchdog-none")&&
		wait_status("test-watchdog-none","running",2000),"a watchdog with restart none runs");
	first=main_pid("test-watchdog-none");
	check(wait_status("test-watchdog-none","stopped",3000)&&
		field_is("test-watchdog-none","result","failed")&&
		field_has("test-watchdog-none","reason","watchdog timed out")&&
		wait_pid_gone(first,2000),"restart none leaves a watchdog failure stopped");
	started=now_ms();
	check(!call("Start","test-watchdog-delay")&&
		wait_status("test-watchdog-delay","running",2000),"a delayed watchdog service runs");
	first=main_pid("test-watchdog-delay");
	bool changed=wait_new_pid("test-watchdog-delay",first,5000,&second);
	elapsed=now_ms()-started;
	check(changed&&wait_pid_gone(first,2000),"and it restarts after its timeout");
	check(elapsed>=1500,"the watchdog restart waits for its restart delay");
	check(!call("Stop","test-watchdog-delay")&&
		wait_status("test-watchdog-delay","stopped",3000),"and it stops");
}

// once the manager took this line off the terminal, it waits there for the next
static bool manager_held(int master,int slave,int timeout_ms){
	uint64_t end=now_ms()+(uint64_t)timeout_ms;
	int left=1;
	if(write(master,"x\n",2)!=2)return false;
	while(ioctl(slave,FIONREAD,&left)||left){
		if(now_ms()>=end)return false;
		sleep_ms(5);
	}
	return true;
}

static bool wait_zombie(pid_t pid,int timeout_ms){
	uint64_t end=now_ms()+(uint64_t)timeout_ms;
	char path[32];
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	for(;;){
		char*text=read_file(path),*at=text?strrchr(text,')'):NULL;
		bool ended=at&&at[1]==' '&&at[2]=='Z';
		free(text);
		if(ended)return true;
		if(now_ms()>=end)return false;
		sleep_ms(10);
	}
}

/*
 * The main process of a daemon ends after a timer round began and before that
 * round reaches the watchdog. The manager is held reading a terminal as the
 * last time of a timer until both are due, then again by the first of them
 * while the process ends.
 */
static void test_watchdog_daemon(void){
	static const char busy[]="/var/lib/esysmgr/timers/test-watchdog-busy";
	static const char late[]="/var/lib/esysmgr/timers/test-watchdog-late";
	static const char go[]="/run/test-watchdog-go";
	int master=-1,slave=-1;
	char tty[64];
	unlink(busy),unlink(late),unlink(go);
	bool ready=!openpty(&master,&slave,tty,NULL,NULL)&&!symlink(tty,busy)&&!symlink(tty,late)&&
		!call("Start","test-watchdog-due")&&!call("Start","test-watchdog-daemon");
	uint64_t due=now_ms()+2100;
	pid_t main=ready?main_pid("test-watchdog-daemon"):0,starter=main>0?fork():-1;
	if(!starter){
		if((bus=ipcbus_create())>=0)call("Start","test-watchdog-busy");
		_exit(0);
	}
	bool held=starter>0&&manager_held(master,slave,1500);
	while(held&&now_ms()<due)sleep_ms(10);
	if(master>=0)(void)!write(master,"\4",1);
	held=held&&manager_held(master,slave,3000);
	bool ended=held&&!write_file(go,"")&&wait_zombie(main,3000);
	if(master>=0)(void)!write(master,"\4",1);
	check(ended,"the main process of a daemon ends just before its watchdog is due");
	check(wait_status("test-watchdog-daemon","stopped",8000)&&
		field_is("test-watchdog-daemon","result","failed")&&
		field_has("test-watchdog-daemon","reason","watchdog timed out"),
		"and the silent worker it left is still timed out");
	if(starter>0)waitpid(starter,NULL,0);
	// opening it made it the manager's terminal, and closing it would hang the manager up
	pid_t taker=fork();
	if(!taker)_exit(setsid()<0||ioctl(slave,TIOCSCTTY,1));
	if(taker>0)waitpid(taker,NULL,0);
	if(master>=0)close(master);
	if(slave>=0)close(slave);
	call("Stop","test-watchdog-daemon");
	call("Stop","test-watchdog-due");
	call("Stop","test-watchdog-busy");
	call("Stop","test-watchdog-late");
	unlink(busy),unlink(late),unlink(go);
}

static size_t file_size(const char*path){
	struct stat st;
	return stat(path,&st)?0:(size_t)st.st_size;
}

static int write_file(const char *path, const char *text)
{
	int fd=open(path, O_WRONLY|O_CREAT|O_TRUNC, 0644);
	int r;
	if(fd<0){
		printf("  cannot open %s: %s\n",path,strerror(errno));
		return -1;
	}
	r=write(fd,text,strlen(text))==(ssize_t)strlen(text)?0:-1;
	if(r)printf("  cannot write %s: %s\n",path,strerror(errno));
	close(fd);
	return r;
}

static void test_stopping(void){
	uint64_t start;
	unlink("/run/test-stop-post");
	call("Start","test-stop-post");
	check(reaches("test-stop-post","running",2000)&&!call("Stop","test-stop-post")&&reaches("test-stop-post","stopped",3000),
		"a service with a stop-post stops");
	check(file_size("/run/test-stop-post")==2&&reaches("test-stop-post","stopped",100),"having run its stop-post once");
	call("Start","test-stuck-stop");
	reaches("test-stuck-stop","running",2000);
	start=now_ms();
	check(!call("Stop","test-stuck-stop")&&reaches("test-stuck-stop","stopped",6000)&&
		now_ms()-start>=1000,
		"a stop action that never ends is cut short by the stopping timeout");
	call("Start","test-slow-post");
	reaches("test-slow-post","starting",2000);
	check(!call("Stop","test-slow-post")&&reaches("test-slow-post","stopped",5000)&&
		field_is("test-slow-post","result","success"),
		"stopped in its start-post, its main process is told to go too, not left for the timeout");
}

static void test_restart_takes_reload(void){
	static const char unit[]="name: test-edited\ntype: service\nservice:\n  mode: once\n  environs:\n    TEST_VALUE: \"%d\"\n"
		"  actions:\n    start:\n      execute: [/bin/sh, -c, \"echo $TEST_VALUE > /run/test-edited\"]\n";
	char text[512],got[8]={0};
	int fd;
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	snprintf(text,sizeof(text),unit,1);
	write_file("/run/esysmgr/units/test-edited.yaml",text);
	check(!call("DaemonReload",NULL)&&!call("Start","test-edited")&&reaches("test-edited","started",3000),"a unit written at run time starts");
	snprintf(text,sizeof(text),unit,2);
	write_file("/run/esysmgr/units/test-edited.yaml",text);
	check(!call("DaemonReload",NULL)&&!call("Restart","test-edited")&&reaches("test-edited","started",3000),"and restarts once changed");
	if((fd=open("/run/test-edited",O_RDONLY))>=0){
		if(read(fd,got,sizeof(got)-1)<0)got[0]=0;
		close(fd);
	}
	check(!strcmp(got,"2\n"),"as it is now");
	call("Stop","test-edited");
	reaches("test-edited","stopped",3000);
	unlink("/run/esysmgr/units/test-edited.yaml");
	check(!call("DaemonReload",NULL)&&call("Start","test-edited")<0,"and is gone once its file is");
}

static void test_unit_directory_loading(void){
	static const char parent[]="name: test-load-parent\ntype: group\n";
	static const char child[]="name: test-load-child\ntype: group\nwanted-by: [test-load-parent]\n";
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	write_file("/run/esysmgr/units/test-load-parent.yaml",parent);
	write_file("/run/esysmgr/units/test-load-child.yaml",child);
	check(!call("DaemonReload",NULL)&&call("Start","test-load-parent")==0&&
		reaches("test-load-child","started",2000)&&reaches("test-load-parent","started",1000),
		"directory unit files and wanted-by links load together");
	call("Stop","test-load-parent");
	check(!call("Stop","test-load-child")&&reaches("test-load-child","stopped",2000),
		"stop the wanted child before removing its directory definition");
	unlink("/run/esysmgr/units/test-load-parent.yaml");
	unlink("/run/esysmgr/units/test-load-child.yaml");
	check(!call("DaemonReload",NULL)&&call("Start","test-load-parent")<0,"and their directory definitions go");
}

static void test_second_review(void){
	struct stat st;
	const char *const invalid =
	    "name: test-minus-one\ntype: service\n"
	    "service:\n  mode: once\n  actions:\n"
	    "    start:\n      command: /bin/true\n      user: \"-1\"\n";
	unlink("/run/test-ticked");
	check(!call("Start","test-ticker")&&reaches("test-ticker","running",1000),"a timer that goes off again and again");
	test_wait_while(file_size("/run/test-ticked")<6)sleep_ms(50);
	check(file_size("/run/test-ticked")>=6,"runs a run-once service each time, not only the first");
	call("Stop","test-ticker");
	call("Stop","test-ticked");
	check(!stat("/tmp",&st)&&(st.st_mode&07777)==01777,"/tmp is everyone's, sticky");
	write_file("/run/esysmgr/units/test-minus-one.yaml", invalid);
	check(call("DaemonReload",NULL)<0,
		"user -1 is no user and is refused when the unit loads");
	unlink("/run/esysmgr/units/test-minus-one.yaml");
	check(!call("DaemonReload",NULL),
		"the unit files load again after the invalid identity is gone");
}

// what init has resident, in kB, from its status; -1 when that cannot be read
static long init_rss(void){
	char buf[2048],*at;
	int fd=open("/proc/1/status",O_RDONLY);
	ssize_t n=fd>=0?read(fd,buf,sizeof(buf)-1):-1;
	if(fd>=0)close(fd);
	if(n<=0)return -1;
	buf[n]=0;
	return (at=strstr(buf,"VmRSS:"))?strtol(at+6,NULL,10):-1;
}

// reading the unit files again and again leaves init no bigger: what one reload takes, the next gives back
static void test_third_review(void){
	pid_t pid,after;
	// a run-once service run again by its timer leaves what requires it running
	check(!call("Start","test-ticked-user")&&reaches("test-ticked-user","running",2000),"a service that requires a run-once one");
	pid=main_pid("test-ticked-user");
	unlink("/run/test-ticked");
	call("Start","test-ticker");
	test_wait_while(file_size("/run/test-ticked")<6)sleep_ms(50);
	call("Stop","test-ticker");
	after=main_pid("test-ticked-user");
	check(file_size("/run/test-ticked")>=6&&pid>0&&after==pid&&reaches("test-ticked-user","running",100),
		"is not restarted each time that one is run again");
	call("Stop","test-ticked-user");
	reaches("test-ticked-user","stopped",3000);
	// a restart action, where there is one, is the restart
	unlink("/run/test-restartable");
	call("Start","test-restartable");
	reaches("test-restartable","running",2000);
	pid=main_pid("test-restartable");
	check(!call("Restart","test-restartable")&&appears("/run/test-restartable",2000)&&main_pid("test-restartable")==pid&&
		reaches("test-restartable","running",100),"a service that says how it restarts restarts so, staying up");
	call("Stop","test-restartable");
	reaches("test-restartable","stopped",3000);
}

#define TEST_MOUNT "/run/test-mount"

// what is mounted on path, on top, as "source fstype"; "" for nothing
static void mounted(const char*path,char*out,size_t len){
	static char text[16384];
	char src[256],target[256],type[64];
	ssize_t n;
	int fd=open("/proc/self/mounts",O_RDONLY|O_CLOEXEC);
	out[0]=0;
	if(fd<0)return;
	n=read(fd,text,sizeof(text)-1);
	close(fd);
	text[n>0?n:0]=0;
	for(char*line=text,*next;*line;line=next){
		next=strchr(line,'\n');
		next=next?next+1:line+strlen(line);
		if(sscanf(line,"%255s %255s %63s",src,target,type)==3&&!strcmp(target,path))snprintf(out,len,"%s %s",src,type);
	}
}

// a mount unit mounts and unmounts its own, takes up its own left there, and leaves what is not its alone
static void test_mounts(void){
	char got[512];
	(void)mkdir(TEST_MOUNT,0755);
	check(!call("Start","test-mount")&&reaches("test-mount","running",2000),"a mount unit starts");
	mounted(TEST_MOUNT,got,sizeof(got));
	check(!strcmp(got,"test-mount tmpfs"),"and its file system is there");
	check(!call("Stop","test-mount")&&reaches("test-mount","stopped",2000),"stopped");
	mounted(TEST_MOUNT,got,sizeof(got));
	check(!got[0],"it is gone");
	// someone else's there
	check(!mount("other",TEST_MOUNT,"tmpfs",0,NULL),"something else mounted where it mounts");
	call("Start","test-mount");
	mounted(TEST_MOUNT,got,sizeof(got));
	check(reaches("test-mount","stopped",2000)&&field_is("test-mount","result","failed")&&
		field_has("test-mount","reason","mounted on")&&!strcmp(got,"other tmpfs"),
		"is not taken for its own: it fails to start, and leaves it there");
	(void)umount2(TEST_MOUNT,0);
	// its own there, as one it could not unmount, or mounted by hand
	check(!mount("test-mount",TEST_MOUNT,"tmpfs",0,NULL),"what it mounts mounted by hand");
	check(!call("Start","test-mount")&&reaches("test-mount","running",2000),"is taken up as its own");
	check(!call("Stop","test-mount")&&reaches("test-mount","stopped",2000),"and stopped");
	mounted(TEST_MOUNT,got,sizeof(got));
	check(!got[0],"goes when it stops");
}

static void test_mount_write_gate(void){
	static const char*const units[]={
		"test-gate-explicit-rw","test-gate-defaults","test-gate-rw-ro"
	};
	static const char*const options[]={"rw","defaults","rw,ro"};
	char text[512],path[128],target[128];
	const char*source=access("/dev/vdc1",F_OK)==0?"/dev/vdc1":"/dev/vda1";
	struct statfs fs;
	if(access(source,F_OK)<0)return;
	mkdir("/run/esysmgr/units",0755);
	for(size_t i=0;i<sizeof(units)/sizeof(*units);i++){
		snprintf(target,sizeof(target),"/run/%s",units[i]);
		(void)mkdir(target,0755);
		snprintf(path,sizeof(path),"/run/esysmgr/units/%s.yaml",units[i]);
		snprintf(text,sizeof(text),"name: %s\ntype: mount\nmount:\n"
			"  source: %s\n  target: %s\n  fstype: fat\n"
			"  options: %s\n",units[i],source,target,options[i]);
		check(write_file(path,text)==0,"write an eSysMgr gated mount unit");
	}
	check(!call("DaemonReload",NULL),"load eSysMgr gated mount fixtures");
	check(!call("Start",units[0])&&reaches(units[0],"stopped",2000)&&
		field_is(units[0],"result","failed")&&
		field_has(units[0],"reason","Read-only file system"),
		"an explicit rw mount fails closed when the FAT gate returns EROFS");
	check(!call("Start",units[1])&&reaches(units[1],"running",2000)&&
		statfs("/run/test-gate-defaults",&fs)==0&&(fs.f_flags&ST_RDONLY),
		"defaults without rw follows the gate and mounts read-only");
	check(!call("Start",units[2])&&reaches(units[2],"running",2000)&&
		statfs("/run/test-gate-rw-ro",&fs)==0&&(fs.f_flags&ST_RDONLY),
		"a later ro overrides explicit rw for an eSysMgr unit");
	for(size_t i=1;i<sizeof(units)/sizeof(*units);i++){
		(void)call("Stop",units[i]);
		(void)reaches(units[i],"stopped",2000);
	}
	for(size_t i=0;i<sizeof(units)/sizeof(*units);i++){
		snprintf(path,sizeof(path),"/run/esysmgr/units/%s.yaml",units[i]);
		unlink(path);
	}
	check(!call("DaemonReload",NULL),"remove eSysMgr gated mount fixtures");
}
// times on the monotonic clock beyond start and interval, and a calendar on a clock of its own
static void test_timer_times(void){
	char got[64];
	struct timespec ts;
	long long due,offset;
	// on its unit going down, again and again
	unlink("/run/test-down-counter");
	check(!call("Start","test-after-down")&&reaches("test-after-down","running",2000),"a timer that counts from its unit going down");
	check(!call("Start","test-down-counter"),"its unit started by hand");
	test_wait_while(file_size("/run/test-down-counter")<8)sleep_ms(50);
	check(file_size("/run/test-down-counter")>=8,"starts it again a moment after each time it ends");
	call("Stop","test-after-down");
	reaches("test-after-down","stopped",2000);
	reaches("test-down-counter","stopped",2000);
	// due a second after boot, long past
	unlink("/run/test-boot-target");
	call("Start","test-boot-timer");
	check(appears("/run/test-boot-target",2000)&&reaches("test-boot-timer","stopped",2000),
		"one due after boot, started past it, goes off at once and is done");
	check(file_size("/run/test-boot-target")==2,"once");
	call("Stop","test-boot-target");
	// midnight eight hours ahead
	check(!call("Start","test-tz")&&reaches("test-tz","running",2000),"a calendar on a clock eight hours ahead");
	get_field("test-tz","timezone-offset-sec",got,sizeof(got));
	offset=atoll(got);
	get_field("test-tz","next-due-ms",got,sizeof(got));
	due=atoll(got);
	clock_gettime(CLOCK_REALTIME,&ts);
	// due at midnight on its clock, give or take the second the look took
	due=((long long)ts.tv_sec*1000+ts.tv_nsec/1000000+due+500)/1000+offset;
	check(offset==28800&&(due%86400<=1||due%86400>=86399),"is due at midnight on its own clock");
	call("Stop","test-tz");
	reaches("test-tz","stopped",2000);
}

// all of a bounded file, NULL when it cannot be read completely
static char*read_file(const char*path){
	enum{READ_FILE_MAX=1024*1024};
	size_t capacity=4096,used=0;
	ssize_t read_count;
	char*buffer=malloc(capacity);
	int file_descriptor=open(path,O_RDONLY|O_CLOEXEC);
	if(!buffer){
		if(file_descriptor>=0)close(file_descriptor);
		return NULL;
	}
	if(file_descriptor<0){
		free(buffer);
		return NULL;
	}
	for(;;){
		if(used+1==capacity){
			char extra;
			char*grown;
			if(capacity==READ_FILE_MAX){
				do read_count=read(file_descriptor,&extra,1);
				while(read_count<0&&errno==EINTR);
				if(read_count<0){
					fprintf(stderr,"cannot read %s: %s\n",
						path,strerror(errno));
					goto fail;
				}
				if(read_count){
					fprintf(stderr,"cannot read %s: file is too large\n",
						path);
					goto fail;
				}
				break;
			}
			grown=realloc(buffer,capacity*2);
			if(!grown){
				fprintf(stderr,"cannot read %s: out of memory\n",path);
				goto fail;
			}
			buffer=grown;
			capacity*=2;
		}
		read_count=read(file_descriptor,buffer+used,
			capacity-used-1);
		if(read_count>0){
			used+=(size_t)read_count;
			continue;
		}
		if(read_count<0&&errno==EINTR)continue;
		if(read_count<0){
			fprintf(stderr,"cannot read %s: %s\n",path,
				strerror(errno));
			goto fail;
		}
		break;
	}
	close(file_descriptor);
	buffer[used]=0;
	return buffer;
fail:
	close(file_descriptor);
	free(buffer);
	return NULL;
}

// whether interface has address, dotted, among its IPv4 addresses
static bool has_address(const char*interface,const char*address){
	struct ifreq reqs[32];
	struct ifconf conf={.ifc_len=sizeof(reqs),.ifc_req=reqs};
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool found=false;
	if(fd<0)return false;
	if(ioctl(fd,SIOCGIFCONF,&conf)==0)for(size_t i=0;i<(size_t)conf.ifc_len/sizeof(*reqs);i++){
		char text[INET_ADDRSTRLEN];
		struct sockaddr_in*in=(struct sockaddr_in*)&reqs[i].ifr_addr;
		if(strcmp(reqs[i].ifr_name,interface)||!inet_ntop(AF_INET,&in->sin_addr,text,sizeof(text)))continue;
		found|=!strcmp(text,address);
	}
	close(fd);
	return found;
}

static bool file_is(const char*path,const char*text){
	char*got=read_file(path);
	bool same=got&&!strcmp(got,text);
	free(got);
	return same;
}

static void test_read_file(void){
	const char*path="/run/esysmgr-read-file-test";
	const size_t length=9000;
	char*expected=calloc(length+1,1);
	char*got;
	if(!expected){
		check(false,"a large read-file fixture is allocated");
		return;
	}
	for(size_t index=0;index<length;index++)
		expected[index]=(char)('a'+index%26);
	check(write_file(path,expected)==0,"a large read-file fixture is written");
	check(file_is(path,expected),"read_file returns every chunk of a large file");
	unlink(path);
	got=read_file(path);
	check(!got,"read_file rejects a missing path");
	free(got);
	got=read_file("/proc/self/mem");
	check(!got,"read_file rejects a failed read");
	free(got);
	free(expected);
}

// a property's bytes, which stay the same when netd is not configured
static unsigned char*property_copy(const char*path,const char*name,size_t*len){
	ipcbus_result res={0};
	ipcbus_writer writer={0};
	unsigned char*copy=NULL;
	*len=0;
	if(!ipcbus_read_property(bus,path,name,&res)){
		if(res.status<0||!res.value.at){
			ipcbus_result_release(bus,&res);
			return NULL;
		}
		size_t size=0;
		const void*bytes;
		ipcbus_writer_init(&writer,NULL,0);
		if(!ipcbus_write_view(&writer,res.value)&&
		   !ipcbus_writer_finish(&writer,&bytes,&size)&&
		   (copy=malloc(size?size:1))){
			if(size)memcpy(copy,bytes,size);
			*len=size;
		}
	}
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(bus,&res);
	return copy;
}

typedef struct netd_state{
	unsigned char*profiles;
	unsigned char*connections;
	unsigned char*generation;
	size_t profiles_len,connections_len,generation_len;
}netd_state;

static bool netd_state_read(netd_state*s){
	memset(s,0,sizeof(*s));
	s->profiles=property_copy("/system/network/Profiles","Items",
		&s->profiles_len);
	s->connections=property_copy("/system/network/Connections","Items",
		&s->connections_len);
	s->generation=property_copy("/system/network","Generation",
		&s->generation_len);
	return s->profiles&&s->connections&&s->generation;
}

static bool property_is(const char*path,const char*name,
		const unsigned char*before,size_t before_len){
	size_t len;
	unsigned char*now=property_copy(path,name,&len);
	bool same=now&&len==before_len&&(!len||!memcmp(now,before,len));
	free(now);
	return same;
}

static bool netd_state_is(const netd_state*s){
	return property_is("/system/network/Profiles","Items",s->profiles,
			s->profiles_len)&&
		property_is("/system/network/Connections","Items",s->connections,
			s->connections_len)&&
		property_is("/system/network","Generation",s->generation,
			s->generation_len);
}

static void netd_state_free(netd_state*s){
	free(s->profiles);
	free(s->connections);
	free(s->generation);
}

static bool netd_denied(int b,const char*method){
	ipcbus_result res={0};
	int r=ipcbus_call_method(b,"/system/network",method,NULL,&res);

	if(!r)ipcbus_result_release(b,&res);
	return r<0&&errno==EACCES;
}

static int netd_unprivileged(void){
	int b;
	bool ok;

	if(setuid(1003))return 1;
	if((b=ipcbus_create())<0)return 2;
	ok=netd_denied(b,"Snapshot")&&netd_denied(b,"GetProfile")&&
		netd_denied(b,"GetPolicy");
	ipcbus_destroy(b);
	return ok?0:3;
}

static bool network_helper_available(const char*name){
	ipcbus_result res={0};
	bool available=false;
	int rc=ipcbus_call_method(bus,"/system/network","HelperStatus",NULL,&res);
	if(rc==0&&res.status>=0)
		(void)ipcbus_view_bool(ipcbus_view_get(res.value,name),&available);
	ipcbus_result_release(bus,&res);
	return available;
}

static bool wait_network_helper(const char*name,bool want,int timeout_ms){
	uint64_t end=now_ms()+(uint64_t)timeout_ms;
	for(;;){
		if(network_helper_available(name)==want)return true;
		if(now_ms()>=end)return false;
		sleep_ms(20);
	}
}

// netd alone configures interfaces; the manager no longer has network units
static void test_netd_ownership(void){
	static const char netdev[]=
		"name: test-removed-netdev\n"
		"type: netdev\n"
		"netdev:\n"
		"  name: tnremoved0\n"
		"  kind: dummy\n";
	static const char network[]=
		"name: test-removed-network\n"
		"type: network\n"
		"network:\n"
		"  interface: eth0\n";
	static const char netdev_section[]=
		"name: test-removed-netdev-section\n"
		"type: group\n"
		"netdev:\n"
		"  name: tnremoved0\n"
		"  kind: dummy\n";
	static const char network_section[]=
		"name: test-removed-network-section\n"
		"type: group\n"
		"network:\n"
		"  interface: eth0\n";
	static const char*const paths[]={
		"/run/esysmgr/units/test-removed-netdev.yaml",
		"/run/esysmgr/units/test-removed-network.yaml",
		"/run/esysmgr/units/test-removed-netdev-section.yaml",
		"/run/esysmgr/units/test-removed-network-section.yaml",
	};
	netd_state before={0};
	char error[512];
	int status=0;
	pid_t pid;
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	check(reaches("netd","running",2000)&&has_address("eth0","10.0.2.15"),
		"netd owns the default wired interface and holds its DHCP lease");
	check(netd_state_read(&before),
		"its profiles, connections and generation can be read");
	pid=fork();
	if(!pid)_exit(netd_unprivileged());
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"netd keeps snapshots and configuration root-only");

	write_file("/run/esysmgr/units/test-removed-netdev.yaml",netdev);
	check(file_is(paths[0],netdev),"a netdev unit is written as intended");
	check(call_error("DaemonReload",NULL,error,sizeof(error))==-EINVAL&&
		!strcmp(error, "/run/esysmgr/units/test-removed-netdev.yaml: "
			"test-removed-netdev uses the removed netdev unit type; "
			"netd owns interface configuration"),
		"esysmgr names the removed netdev type in its reload error");
	check(call("Start","test-removed-netdev")==-ENOENT&&
		!if_nametoindex("tnremoved0"),
		"a netdev unit cannot start or create a link");
	check(netd_state_is(&before),
		"a rejected netdev unit leaves netd profiles, connections "
		"and generation alone");
	call("Stop","test-removed-netdev");
	unlink(paths[0]);
	check(!call("DaemonReload",NULL),
		"the manager reloads without the netdev unit");

	write_file("/run/esysmgr/units/test-removed-network.yaml",network);
	check(file_is(paths[1],network),"a network unit is written as intended");
	check(call_error("DaemonReload",NULL,error,sizeof(error))==-EINVAL&&
		!strcmp(error, "/run/esysmgr/units/test-removed-network.yaml: "
			"test-removed-network uses the removed network unit type; "
			"netd owns interface configuration"),
		"esysmgr names the removed network type in its reload error");
	check(call("Start","test-removed-network")==-ENOENT,
		"a network unit cannot start");
	check(netd_state_is(&before),
		"a rejected network unit leaves netd profiles, connections "
		"and generation alone");
	call("Stop","test-removed-network");
	unlink(paths[1]);
	check(!call("DaemonReload",NULL),
		"the manager reloads without the network unit");

	write_file("/run/esysmgr/units/test-removed-netdev-section.yaml",
		netdev_section);
	check(file_is(paths[2],netdev_section),
		"a netdev section is written as intended");
	check(call_error("DaemonReload",NULL,error,sizeof(error))==-EINVAL&&
		!strcmp(error, "/run/esysmgr/units/test-removed-netdev-section.yaml: "
			"test-removed-netdev-section has a key netdev it may not"),
		"a netdev section is not consumed under another type");
	check(netd_state_is(&before),
		"a rejected netdev section leaves netd unchanged");
	call("Stop","test-removed-netdev-section");
	unlink(paths[2]);
	check(!call("DaemonReload",NULL),
		"the manager reloads without the netdev section");

	write_file("/run/esysmgr/units/test-removed-network-section.yaml",
		network_section);
	check(file_is(paths[3],network_section),
		"a network section is written as intended");
	check(call_error("DaemonReload",NULL,error,sizeof(error))==-EINVAL&&
		!strcmp(error, "/run/esysmgr/units/test-removed-network-section.yaml: "
			"test-removed-network-section has a key network it may not"),
		"a network section is not consumed under another type");
	check(netd_state_is(&before),
		"a rejected network section leaves netd unchanged");
	call("Stop","test-removed-network-section");
	unlink(paths[3]);
	check(!call("DaemonReload",NULL),
		"the manager reloads without the network section");

	check(field_is("netd","status","running")&&has_address("eth0","10.0.2.15")&&
		netd_state_is(&before),"and netd keeps the boot lease unchanged");
	netd_state_free(&before);
}

static void test_modem_events(void){
	char status[32];
	uint64_t end;
	pid_t before=0,after=0;
	bool woke=false;
	end=now_ms()+1500;
	while(now_ms()<end){
		get_field("modemd","status",status,sizeof(status));
		if(!strcmp(status,"running")||network_helper_available("modemd")){
			woke=true;
			break;
		}
		sleep_ms(20);
	}
	check(!woke,"an idle netd leaves the modem helper asleep");
	if(!strcmp(status,"running")){
		(void)call("Stop","modemd");
		(void)unit_reaches("modemd","stopped",3000);
	}
	check(!call("Start","modemd")&&unit_reaches("modemd","running",3000),
		"the modem helper starts on request");
	before=main_pid("modemd");
	check(wait_network_helper("modemd",true,3000),
		"netd sees the modem helper activate");
	check(!call("Stop","modemd")&&unit_reaches("modemd","stopped",3000),
		"the modem helper stops cleanly");
	check(wait_network_helper("modemd",false,3000),
		"netd sees the modem helper disappear");
	check(!call("Start","modemd")&&unit_reaches("modemd","running",3000),
		"the modem helper starts again");
	for(int i=0;i<250;i++){
		after=main_pid("modemd");
		if(after>0&&after!=before)break;
		sleep_ms(20);
	}
	check(after>0&&after!=before&&wait_network_helper("modemd",true,3000),
		"netd tracks the restarted modem helper");
	(void)call("Stop","modemd");
	(void)unit_reaches("modemd","stopped",3000);
}

// a field of a process status, its value without the label, as text
static bool status_field(pid_t pid,const char*field,char*out,size_t len){
	char path[64];
	char*text;
	size_t used=0,flen=strlen(field);
	bool found=false;
	out[0]=0;
	if(pid<=0)return false;
	snprintf(path,sizeof(path),"/proc/%d/status",(int)pid);
	if(!(text=read_file(path)))return false;
	for(char*line=text;line&&*line;){
		char*end=strchr(line,'\n');
		if(!strncmp(line,field,flen)&&line[flen]==':'){
			const char*value=line+flen+1;
			while(*value==' '||*value=='\t')value++;
			for(size_t i=0;value[i]&&value[i]!='\n'&&used+1<len;i++)
				out[used++]=value[i];
			out[used]=0;
			found=true;
			break;
		}
		if(!end)break;
		line=end+1;
	}
	free(text);
	return found;
}

static bool pid1_has_periodic_switches(unsigned duration_ms,unsigned period_ms,
	unsigned tolerance_ms,unsigned minimum){
	char text[32];
	uint64_t previous,last_change=now_ms(),deadline=last_change+duration_ms;
	unsigned matches=0;
	/* Ignore unrelated wakes; detect the repeated deadline cadence itself. */
	if(!status_field(1,"AuxCtxSwitches",text,sizeof(text)))return true;
	previous=strtoull(text,NULL,10);
	while(now_ms()<deadline){
		uint64_t current,now;
		sleep_ms(20);
		if(!status_field(1,"AuxCtxSwitches",text,sizeof(text)))return true;
		current=strtoull(text,NULL,10);
		if(current==previous)continue;
		now=now_ms();
		if(now-last_change>=period_ms-tolerance_ms&&
		   now-last_change<=period_ms+tolerance_ms)matches++;
		last_change=now;
		previous=current;
	}
	printf("esysmgr: PID 1 observed %u %u-ms wake intervals\n",matches,period_ms);
	return matches>=minimum;
}

/*
 * dhcpd, dnsd, modemd and ntpd are esysmgr units with their own accounts;
 * the manager sets who they run as and what they may do at exec, so nothing
 * in them drops privileges itself. dnsd retains its declared bind-service
 * capability; its loopback sockets come from dnsd-socket.
 */
static bool masks_are(pid_t pid, unsigned long long want, bool service_role)
{
	static const char *const names[] = {"CapInh", "CapPrm", "CapEff",
					    "CapAmb"};
	char value[64];
	unsigned long long bounding;

	for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
		unsigned long long expected = service_role && (i == 0 || i == 3) ?
			0 : want;
		if (!status_field(pid, names[i], value, sizeof(value)) ||
		    strtoull(value, NULL, 16) != expected) {
			printf("  %s is %s, not %016llx\n", names[i],
			       value[0] ? value : "-", expected);
			return false;
		}
	}
	if (!status_field(pid, "CapBnd", value, sizeof(value))) {
		printf("  CapBnd is %s, not %016llx\n",
		       value[0] ? value : "-", want);
		return false;
	}
	bounding = strtoull(value, NULL, 16);
	if (bounding != want) {
		printf("  CapBnd is %s, not %016llx\n", value, want);
		return false;
	}
	return true;
}

static bool time_state_published(void)
{
	ipcbus_result res = {0};
	const char *state;
	bool online = false, synchronized = false, verified = false, ok;
	bool state_synchronized, state_unverified;

	if (ipcbus_read_property(bus, "/system/time", "State", &res) < 0 ||
	    res.status < 0)
		ok = false;
	else {
		state = ipcbus_view_string(
			ipcbus_view_get(res.value, "state"), NULL);
		state_synchronized = state && !strcmp(state, "synchronized");
		state_unverified = state && !strcmp(state, "unverified");
		ok = state && *state &&
		     ipcbus_view_bool(ipcbus_view_get(res.value, "online"),
				      &online) &&
		     ipcbus_view_bool(
			     ipcbus_view_get(res.value, "synchronized"),
			     &synchronized) &&
		     ipcbus_view_bool(ipcbus_view_get(res.value, "verified"),
				      &verified) &&
		     !(state_synchronized && !synchronized) &&
		     !(state_unverified && synchronized) &&
		     !(synchronized && !verified);
	}
	ipcbus_result_release(bus, &res);
	return ok;
}

static bool ntpd_cannot_set_time(void)
{
	int status;
	pid_t pid = fork();

	if (!pid) {
		struct timespec now;

		if (setgroups(0, NULL) || setgid(994) || setuid(994))
			_exit(120);
		if (clock_gettime(CLOCK_REALTIME, &now))
			_exit(121);
		now.tv_sec += 3600;
		_exit(clock_settime(CLOCK_REALTIME, &now) < 0 &&
				      errno == EPERM
			      ? 0
			      : 1);
	}
	return pid > 0 && waitpid(pid, &status, 0) == pid &&
	       WIFEXITED(status) && !WEXITSTATUS(status);
}

static void test_network_controller(const char*unit,const char*control){
	char role[96],expected[96];
	snprintf(expected,sizeof(expected),"service %s",unit);
	check(status_field(unit_pid(unit),"AuxRole",role,sizeof(role))&&!strcmp(role,expected),expected);
	ipcbus_result res={0};
	int rc=ipcbus_call_method(bus,control,"Ping",NULL,&res);
	check((rc<0?errno:-res.status)==EACCES,"network helpers accept control only from netd");
	int status=0;
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000))_exit(1);
		int client=ipcbus_create();
		if(client<0||!kernel_sockets_denied(client))_exit(1);
		ipcbus_result reply={0};
		bool available=false;
		rc=ipcbus_call_method(client,"/system/network","HelperStatus",NULL,&reply);
		bool ok=!rc&&!reply.status&&ipcbus_view_bool(ipcbus_view_get(reply.value,unit),&available)&&available;
		ipcbus_result_release(client,&reply);
		ipcbus_destroy(client);
		_exit(ok?0:1);
	}
	char description[128];
	snprintf(description,sizeof(description),"ordinary clients reach %s through netd and cannot use its kernel backend",unit);
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),description);
	ipcbus_result_release(bus,&res);
}

static void test_network_domain(void){
	char caps[64],role[64];
	pid_t netd=unit_pid("netd");
	uint64_t ids=(1U<<6)|(1U<<7)|(1U<<8);
	check(status_field(netd,"CapEff",caps,sizeof(caps))&&!(strtoull(caps,NULL,16)&ids)&&
		status_field(netd,"CapBnd",caps,sizeof(caps))&&!(strtoull(caps,NULL,16)&ids),
		"netd cannot change identity or acquire identity-changing capabilities");
	int status;
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000)||
		   !status_field(getpid(),"AuxRole",role,sizeof(role))||strcmp(role,"none"))_exit(3);
		int client=ipcbus_create();
		if(client<0)_exit(3);
		ipcbus_result res={0};
		bool denied=kernel_sockets_denied(client);
		int rc=ipcbus_call_method(client,"/system/network","SocketSnapshot",NULL,&res);
		bool mediated=rc==0&&res.status>=0&&ipcbus_view_type(res.value)==IPCBUS_TYPE_MAP&&
			client_command("/bin/iw","dev")&&client_command("/bin/rfkill","list");
		ipcbus_result_release(client,&res);
		ipcbus_destroy(client);
		_exit((denied?0:1)|(mediated?0:2));
	}
	bool ran=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status);
	check(ran&&!(WEXITSTATUS(status)&1),"ordinary network client cannot read the kernel socket inventory");
	check(ran&&!(WEXITSTATUS(status)&2),"ordinary network client reads its socket inventory through netd");
}

static void test_service_accounts(void){
	static const struct{
		const char*unit;
		unsigned uid;
		unsigned long long caps;
		bool service_role;
	}units[]={
		{"dhcpd",993U,1ULL<<13,true},
		{"dnsd",992U,1ULL<<10,true},
		{"modemd",991U,0ULL,true},
		{"ntpd",994U,1ULL<<25,true},
	};
	for(size_t i=0;i<sizeof(units)/sizeof(*units);i++){
		const char*unit=units[i].unit;
		char state[32];
		char uid[64] = "", gid[64] = "", nnp[64] = "", want[64];
		pid_t pid;
		bool started, ids_ok, caps_ok;
		get_field(unit,"status",state,sizeof(state));
		if(strcmp(state,"running"))call("Start",unit);
		started=reaches(unit,"running",2000);
		pid=started?main_pid(unit):0;
		ids_ok = status_field(pid, "Uid", uid, sizeof(uid)) &&
			 status_field(pid, "Gid", gid, sizeof(gid)) &&
			 status_field(pid, "NoNewPrivs", nnp, sizeof(nnp)) &&
			 strtoul(uid, NULL, 10) == units[i].uid &&
			 strtoul(gid, NULL, 10) == units[i].uid &&
			 strtoul(nnp, NULL, 10) == 1;
		caps_ok = masks_are(pid, units[i].caps, units[i].service_role);
		snprintf(want,sizeof(want),"%u",units[i].uid);
		if (!ids_ok)
			printf("  %s runs as uid/gid %s/%s, not %s\n", unit,
			       uid[0] ? uid : "-", gid[0] ? gid : "-", want);
		check(started && ids_ok && caps_ok,
		      "each network service has exactly its declared capability sets");
	}
	check(count_pids("netd")==1,
		"netd runs no children: the services are units of their own");
	test_network_controller("dhcpd","/system/network/Dhcp/Control");
	test_network_controller("dnsd","/system/network/Dns/Control");
	test_network_controller("modemd","/system/network/Modem/Control");
	test_network_domain();
	check(field_is("dhcpd","status","running")&&field_is("dnsd","status","running"),
		"the DHCP and DNS services are separate running units");
	check(time_state_published(),
	      "the time service publishes its state on IPCBUS");
	check(naming_error("/system/time",1001,1001)==EACCES,
	      "the time state prefix is private to the time service");
	check(naming_error("/system/time",994,994)==0,
	      "and the time service account may publish there");
	check(ntpd_cannot_set_time(),
	      "without CAP_SYS_TIME the time service account cannot set the clock");
	call("Stop","ntpd");
}

#define USBD_PROBE "/run/ktest-usbd-result"
#define USBD_BACKING "/run/ktest-usbd-lun"
static void test_usbd_proxy(void)
{
	const char *steps[]={
		"read the original Composition","SetComposition accepts the alternate value",
		"read back the alternate Composition","restore and read back Composition",
		"AddLun adds the backing file","Eject ejects the test LUN",
		"RemoveLun removes the test LUN","ConfirmComposition rejects a stale generation",
		"State reports the link and each function","TestComposition reaches its argument check",
	};
	char what[128],*status=NULL;
	int errors[ARRAY_SIZE(steps)];
	int out=open(USBD_PROBE,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	int backing=open(USBD_BACKING,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0644);
	bool ready=out>=0&&backing>=0&&!fchown(out,IPCBUS_UID_USBD,IPCBUS_GROUP_USBD)&&
		!ftruncate(backing,4096);
	if(out>=0)close(out);
	if(backing>=0)close(backing);
	int r=ready?call("Reload","usbd"):-EIO;
	uint64_t deadline=now_ms()+30000;
	while(!r&&now_ms()<deadline){
		status=read_file(USBD_PROBE);
		if(status&&strchr(status,'\n'))break;
		free(status);
		status=NULL;
		sleep_ms(25);
	}
	bool complete=status&&sscanf(status,"%d %d %d %d %d %d %d %d %d %d",
		&errors[0],&errors[1],&errors[2],&errors[3],&errors[4],
		&errors[5],&errors[6],&errors[7],&errors[8],&errors[9])==ARRAY_SIZE(errors);
	check(complete,"independent usbd client records the synchronous method results");
	for(size_t i=0;complete&&i<ARRAY_SIZE(steps);i++){
		int expected=i==7?ESTALE:i==9?EINVAL:0;
		bool ok=errors[i]==expected;
		if(i>0&&i<4)ok=ok&&!errors[0]&&(i==1||!errors[1]);
		if(ok)check(true,steps[i]);
		else{
			snprintf(what,sizeof(what),"%s (errno %d)",steps[i],errors[i]);
			check(false,what);
		}
	}
	free(status);
	if(out>=0)unlink(USBD_PROBE);
	if(backing>=0)unlink(USBD_BACKING);
}

static void test_usbd_service_fence(void)
{
	char state[32] = "", uid[64] = "", gid[64] = "";
	pid_t pid = 0;
	bool started, caps;
	char *status;

	get_field("usbd", "status", state, sizeof(state));
	started = !strcmp(state, "running") ||
		(!call("Start", "usbd") && reaches("usbd", "running", 2000));
	if (started)
		pid = main_pid("usbd");
	caps = pid > 0 && masks_are(pid, 0, true);
	check(started && pid > 0 && status_field(pid, "Uid", uid, sizeof(uid)) &&
		strtoul(uid, NULL, 10) == IPCBUS_UID_USBD &&
		status_field(pid, "Gid", gid, sizeof(gid)) &&
		strtoul(gid, NULL, 10) == IPCBUS_GROUP_USBD && caps,
		"production usbd runs as its DAC account without capabilities");

	test_usbd_proxy();

	(void)unlink("/run/test-usbd-caller.rc");
	int start_status = call("Start", "test-usbd-caller");
	check(!start_status, "the capless root caller service starts");
	started = !start_status;
	if (started)
		started = reaches("test-usbd-caller", "started", 30000);
	check(started, "the capless root caller reaches started");
	status = read_file("/run/test-usbd-caller.rc");
	check(started && status && (!strcmp(status, "allowed") ||
		!strcmp(status, "denied")),
		"the capless root caller records its SetComposition result");
	check(status && !strcmp(status, "denied"),
		"another capless root service cannot call SetComposition");
	free(status);
}

static ipcbus_value*live_render_args_frame(int64_t sequence,int64_t frame){
	ipcbus_value*args=ipcbus_value_map();
	if(!args)return NULL;
	if(ipcbus_value_set(args,"width",ipcbus_value_int(8))<0||
		ipcbus_value_set(args,"height",ipcbus_value_int(4))<0||
		ipcbus_value_set(args,"frame",ipcbus_value_int(frame))<0||
		ipcbus_value_set(args,"sequence",ipcbus_value_int(sequence))<0){
		ipcbus_value_free(args);
		return NULL;
	}
	return args;
}

static ipcbus_value*live_render_args(int64_t sequence){
	return live_render_args_frame(sequence,sequence);
}

static ipcbus_value*live_blocking_args(int64_t sequence){
	return live_render_args_frame(sequence,INT64_MAX);
}

static int live_render_frame(int client,int64_t sequence,int64_t frame,bool release){
	ipcbus_value*args=live_render_args_frame(sequence,frame);
	ipcbus_result result={.timeout_ms=2000};
	ipcbus_shm_ref shm={.fd=-1};
	ipcbus_view value;
	void*mapping=NULL;
	int64_t number;
	int status=-1;
	if(!args)goto out;
	if(ipcbus_call_method(client,LIVE_WALLPAPER_BUS_PATH,
		"Render",args,&result)<0){
		status=-errno;
		goto out;
	}
	if(result.status<0){
		status=result.status;
		goto out_result;
	}
	value=result.value;
	if(!ipcbus_view_shm(ipcbus_view_get(value,"pixels"),&shm)||
		!ipcbus_view_int(ipcbus_view_get(value,"bytes"),&number)||
		number!=8*4*4||ipcbus_view_take_shm(ipcbus_view_get(value,"pixels"),&shm)<0||
		ipcbus_shm_map(&shm,false,&mapping)<0)goto out_result;
	if(((uint8_t*)mapping)[3]!=UINT8_MAX||
		(!((uint8_t*)mapping)[0]&&!((uint8_t*)mapping)[1]&&
		!((uint8_t*)mapping)[2]))goto out_map;
	status=0;
out_map:
	if(mapping)ipcbus_shm_unmap(&shm,mapping);
	if(shm.fd>=0)close(shm.fd);
out_result:
	ipcbus_result_release(client,&result);
	if(status||!release)goto out;
	{
		ipcbus_value*release_args=ipcbus_value_map();
		ipcbus_result ack={.timeout_ms=2000};
		if(!release_args||ipcbus_value_set(release_args,"sequence",
			ipcbus_value_int(sequence))<0||
			ipcbus_call_method(client,LIVE_WALLPAPER_BUS_PATH,"Release",
				release_args,&ack)<0||ack.status<0){
				status=ack.status<0?ack.status:-errno;
				ipcbus_value_free(release_args);
				ipcbus_result_release(client,&ack);
		}else{
			ipcbus_value_free(release_args);
			ipcbus_result_release(client,&ack);
		}
	}
out:
	ipcbus_value_free(args);
	return status;
}

static int live_render_once(int client,int64_t sequence,bool release){
	return live_render_frame(client,sequence,sequence,release);
}

static void test_live_wallpaper_service(void){
	char uid[64]={0},gid[64]={0},state[32];
	pid_t children[LIVE_WALLPAPER_QUEUE_DEPTH];
	int status,client;
	pid_t renderer_pid;
	bool started;
	get_field("live-wallpaperd","status",state,sizeof(state));
	if(strcmp(state,"running")){
		int start_result=call("Start","live-wallpaperd");
		for(unsigned i=0;i<150&&strcmp(state,"running");i++){
			sleep_ms(20);
			get_field("live-wallpaperd","status",state,sizeof(state));
		}
		if(strcmp(state,"running")){
			char reason[160]={0};
			get_field("live-wallpaperd","reason",reason,sizeof(reason));
			printf("  live-wallpaperd start=%d status=%s reason=%s\n",
				start_result,state,reason);
		}
	}
	started=!strcmp(state,"running");
	renderer_pid=started?main_pid("live-wallpaperd"):0;
	status_field(renderer_pid,"Uid",uid,sizeof(uid));
	status_field(renderer_pid,"Gid",gid,sizeof(gid));
	check(started&&strtoul(uid,NULL,10)==LIVE_WALLPAPER_UID&&
		strtoul(gid,NULL,10)==LIVE_WALLPAPER_UID,
		"a bus-own service imports its publication as a dedicated non-root account");
	if(!started)return;
	client=ipcbus_create();
	check(client>=0&&live_render_once(client,1,true)==0,
		"running renderer publishes both methods and returns a real frame");
	if(client>=0)ipcbus_destroy(client);
	client=ipcbus_create();
	check(client>=0&&live_render_frame(client,3,INT64_MAX-1U,true)==0,
		"a legal slow render completes before the client deadline");
	if(client>=0)ipcbus_destroy(client);
	{
		pid_t denied=fork();
		if(!denied){
			int child=ipcbus_create();
			if(child>=0&&setresuid(991,991,991)==0){
				ipcbus_value*args=live_render_args(2);
				ipcbus_result reply={.timeout_ms=500};
				int denied_call=args&&ipcbus_call_method(child,LIVE_WALLPAPER_BUS_PATH,
					"Render",args,&reply)<0&&errno==EACCES;
				ipcbus_value_free(args);ipcbus_result_release(child,&reply);
				ipcbus_destroy(child);_exit(denied_call?0:1);
			}
			_exit(1);
		}
		waitpid(denied,&status,0);
		check(denied>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"a non-renderer UID is denied by the wallpaper method ACL");
	}
	{
		live_wallpaper_client client_a={0},client_b={0};
		int b_result;
		check(!live_wallpaper_client_open(&client_a)&&
			!live_wallpaper_client_open(&client_b),
			"two desktop clients obtain independent renderer channels");
		if(client_a.available&&client_b.available){
			check(live_render_once(client_a.bus,401,false)==0&&
				live_render_once(client_b.bus,501,false)==0&&
				live_render_once(client_b.bus,502,false)==0&&
				live_render_once(client_b.bus,503,false)==-EAGAIN,
				"client A and client B hold distinct renderer slots");
			live_wallpaper_client_close(&client_a);
			sleep_ms(120);
			b_result=live_render_once(client_b.bus,503,false);
			check(b_result==0,
				"client A hangup reclaims only A's renderer slot");
			check(live_render_once(client_b.bus,504,false)==-EAGAIN&&
				main_pid("live-wallpaperd")==renderer_pid,
				"client B slots and the renderer survive client A hangup");
		}
		live_wallpaper_client_close(&client_a);
		live_wallpaper_client_close(&client_b);
	}
	for(unsigned i=0;i<LIVE_WALLPAPER_QUEUE_DEPTH;i++){
		children[i]=fork();
		if(!children[i]){
			live_wallpaper_client child={0};
			_exit(!live_wallpaper_client_open(&child)&&
				live_render_once(child.bus,100+i,false)==0?0:1);
		}
	}
	for(unsigned i=0;i<LIVE_WALLPAPER_QUEUE_DEPTH;i++){
		waitpid(children[i],&status,0);
		if(i==0)check(WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"crashed clients filled renderer slots before exit");
	}
	sleep_ms(200);
	client=ipcbus_create();
	check(client>=0&&live_render_once(client,200,true)==0,
		"renderer reclaims every crashed client's slot before its lease expires");
	if(client>=0)ipcbus_destroy(client);
	{
		pid_t before=main_pid("live-wallpaperd");
		ipcbus_value*args=live_blocking_args(700);
		ipcbus_result result={.timeout_ms=2000};
		client=ipcbus_create();
		check(client>=0&&args&&ipcbus_call_method(client,LIVE_WALLPAPER_BUS_PATH,
			"Render",args,&result)<0,
			"a blocked renderer call is interrupted by the external watchdog");
		ipcbus_value_free(args);
		if(client>=0){
			ipcbus_result_release(client,&result);
			ipcbus_destroy(client);
		}
		check(reaches("live-wallpaperd","running",5000)&&
			main_pid("live-wallpaperd")>0&&main_pid("live-wallpaperd")!=before,
			"a blocked renderer is killed and restarted by esysmgr");
		client=ipcbus_create();
		check(client>=0&&live_render_once(client,701,true)==0,
			"a render succeeds after watchdog restart and slot recovery");
		if(client>=0)ipcbus_destroy(client);
	}
}

static void test_reload_leak(void){
	long settled,after;
	bool ok=true;
	for(int i=0;i<50&&ok;i++)ok=!call("DaemonReload",NULL);
	settled=init_rss();
	for(int i=0;i<300&&ok;i++)ok=!call("DaemonReload",NULL);
	after=init_rss();
	printf("  init holds %ld kB after 50 reloads, %ld kB after 300 more\n",settled,after);
	check(ok&&settled>0&&after>0&&after-settled<=64,"three hundred reloads leave init no bigger");
	// and a service started and stopped, its process, group, watches and timers with it
	for(int i=0;i<20&&ok;i++)ok=!call("Start","test-sleep")&&reaches("test-sleep","running",2000)&&!call("Stop","test-sleep")&&reaches("test-sleep","stopped",3000);
	settled=init_rss();
	for(int i=0;i<200&&ok;i++)ok=!call("Start","test-sleep")&&reaches("test-sleep","running",2000)&&!call("Stop","test-sleep")&&reaches("test-sleep","stopped",3000);
	after=init_rss();
	printf("  init holds %ld kB after 20 runs of a service, %ld kB after 200 more\n",settled,after);
	check(ok&&settled>0&&after>0&&after-settled<=64,"two hundred runs of a service leave init no bigger");
}

#define SCALE_UNITS 1000

// many units, each after the one before and all wanted by one: how long they take to start
static void test_scale(void){
	char path[128],text[256];
	uint64_t start,took;
	bool ok=true;
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	for(int i=0;i<SCALE_UNITS&&ok;i++){
		if(i)snprintf(text,sizeof(text),"name: test-scale-%d\ntype: group\nafter: [test-scale-%d]\nwanted-by: [test-scale]\n",i,i-1);
		else snprintf(text,sizeof(text),"name: test-scale-0\ntype: group\nwanted-by: [test-scale]\n");
		snprintf(path,sizeof(path),"/run/esysmgr/units/test-scale-%d.yaml",i);
		write_file(path,text);
		ok=file_size(path)>0;
	}
	write_file("/run/esysmgr/units/test-scale.yaml","name: test-scale\ntype: group\n");
	start=now_ms();
	check(ok&&!call("DaemonReload",NULL),"a thousand units more are read");
	printf("  reading them took %llu ms\n",(unsigned long long)(now_ms()-start));
	start=now_ms();
	ok=!call("Start","test-scale");
	snprintf(text,sizeof(text),"test-scale-%d",SCALE_UNITS-1);
	ok=ok&&reaches(text,"started",60000)&&reaches("test-scale","started",1000);
	took=now_ms()-start;
	printf("  starting them in order took %llu ms\n",(unsigned long long)took);
	unsigned started=0;
	for(unsigned i=0;i<SCALE_UNITS&&ok;i++){
		char name[32];
		snprintf(name,sizeof(name),"test-scale-%u",i);
		ok=field_is(name,"status","started");
		if(ok)started++;
		if(started&&started%100==0)printf("  checked %u/%u started units\n",started,SCALE_UNITS);
	}
	check(ok&&started==SCALE_UNITS,"all thousand units in the dependency chain reach started");
	start=now_ms();
	for(int i=0;i<SCALE_UNITS;i++){
		char name[32];
		snprintf(name,sizeof(name),"test-scale-%d",i);
		call("Stop",name);
	}
	ok=reaches(text,"stopped",60000);
	printf("  stopping them took %llu ms\n",(unsigned long long)(now_ms()-start));
	for(int i=0;i<SCALE_UNITS;i++){
		snprintf(path,sizeof(path),"/run/esysmgr/units/test-scale-%d.yaml",i);
		unlink(path);
	}
	unlink("/run/esysmgr/units/test-scale.yaml");
	check(ok&&!call("DaemonReload",NULL),"and go again");
}

/*
 * Many services at once: each of them costs the manager a bounded number of
 * descriptors, so that it does not run out of them and leave a service that
 * could not be started.
 */
static void test_fd_budget(void){
	enum{UNITS=80};
	char name[64],path[128],text[256];
	struct fd_census was,now;
	int before,after;
	bool ok=true;
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	for(unsigned i=0;i<UNITS&&ok;i++){
		snprintf(name,sizeof(name),"test-fd-%u",i);
		snprintf(path,sizeof(path),"/run/esysmgr/units/%s.yaml",name);
		snprintf(text,sizeof(text),"name: %s\ntype: service\nservice:\n  mode: foreground\n  console: log\n"
			"  actions:\n    start:\n      command: /bin/sleep 1000\n",name);
		ok=write_file(path,text)==0;
	}
	check(ok&&!call("DaemonReload",NULL),"eighty services are read");
	before=fd_usage(&was);
	printf("  the manager holds %d descriptors before: %d sockets, %d pipes, %d other\n",
		before,was.sockets,was.pipes,was.other);
	for(unsigned i=0;i<UNITS&&ok;i++){
		snprintf(name,sizeof(name),"test-fd-%u",i);
		if(call("Start",name))ok=false;
		if((i+1)%20==0){
			int held=fd_usage(NULL);
			printf("  %u services cost the manager %d descriptors\n",i+1,held-before);
		}
	}
	for(unsigned i=0;i<UNITS&&ok;i++){
		snprintf(name,sizeof(name),"test-fd-%u",i);
		if(!reaches(name,"running",10000))ok=false;
	}
	after=fd_usage(&now);
	printf("  the manager holds %d descriptors after: %d sockets, %d pipes, %d other\n",
		after,now.sockets,now.pipes,now.other);
	printf("  eighty services cost it %d descriptors\n",after-before);
	check(ok,"eighty services run at once");
	check(before>0&&after-before<=UNITS*4,"each of them costs the manager at most four descriptors");
	for(unsigned i=0;i<UNITS;i++){
		snprintf(name,sizeof(name),"test-fd-%u",i);
		call("Stop",name);
		snprintf(path,sizeof(path),"/run/esysmgr/units/%s.yaml",name);
		unlink(path);
	}
	check(!call("DaemonReload",NULL),"and go again");
}

static void test_cycle(void){
	check(!call("Start","test-cycle-a")&&reaches("test-cycle-a","running",3000)&&reaches("test-cycle-b","running",100),
		"units that wait on each other to start start all the same");
	call("Stop","test-cycle-b");
	check(reaches("test-cycle-a","stopped",3000)&&reaches("test-cycle-b","stopped",3000),"and to stop, stop");
}

static void test_esysctl(void){
	check(!esysctl(0,"list",NULL)&&!esysctl(0,"status","test-sleep"),"esysctl lists units and says how one is");
	check(!esysctl(0,"start","test-sleep")&&reaches("test-sleep","running",2000),"and starts one");
	check(esysctl(1000,"stop","test-sleep")==1&&reaches("test-sleep","running",100),"but not for a user other than root");
	check(!esysctl(0,"stop","test-sleep")&&reaches("test-sleep","stopped",3000),"which root may");
	check(esysctl(0,"status","no-such-unit")==1,"and fails for a unit there is not");
}

static void test_gate(void){
	ipcbus_value*value=ipcbus_value_string("probing");
	ipcbus_result res={0};
	int prop=-1;
	int64_t stamp;
	check(reaches("core","started",1000)&&reaches("kernel-boot","started",1000),"core and kernel boot gate precede default");
	check(!ipcbus_read_property(bus,"/kernel/boot","State",&res)&&
		ipcbus_view_string(res.value,NULL)&&!strcmp(ipcbus_view_string(res.value,NULL),"completed"),
		"kernel boot completion is readable by late subscribers");
	ipcbus_result_release(bus,&res);
	check(!ipcbus_read_property(bus,"/kernel/boot","Timestamp",&res)&&
		ipcbus_view_int(res.value,&stamp)&&stamp>0,"boot completion has a monotonic timestamp");
	ipcbus_result_release(bus,&res);
	/* plain root means no role, whichever shell started this test */
	check(!prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0),"the gate test runs with no role");
	check(!ipcbus_call_method(bus,"/kernel/boot","CoreReady",NULL,&res)&&res.status==-EPERM,
		"core-ready is refused to ordinary root, only init and full root admin may report it");
	ipcbus_result_release(bus,&res);
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	write_file("/run/esysmgr/units/test-gate.yaml",
		"name: test-gate\ntype: gate\ntimeout: 1\n"
		"gate: {path: /test/boot, property: State, value: completed}\n");
	write_file("/run/esysmgr/units/test-gated.yaml",
		"name: test-gated\ntype: group\nrequires: [test-gate]\n");
	check(!call("DaemonReload",NULL)&&!call("Start","test-gated")&&
		reaches("test-gate","starting",100)&&field_is("test-gated","status","start-waiting"),
		"a missing boot property holds dependent units");
	prop=ipcbus_create_property(bus,"/test/boot","State",IPCBUS_PROP_READONLY,value,NULL,NULL);
	check(prop>=0&&field_is("test-gate","status","starting"),"a probing state keeps the gate closed");
	ipcbus_value_free(value);
	value=ipcbus_value_string("completed");
	check(prop>=0&&!ipcbus_property_set(prop,value)&&reaches("test-gated","started",500),
		"property completion wakes the gate and its dependent");
	check(!call("Stop","test-gate")&&reaches("test-gate","stopped",500)&&
		!call("Start","test-gated")&&reaches("test-gated","started",500),"a completed property satisfies a new watch");
	call("Stop","test-gate");
	reaches("test-gate","stopped",500);
	if(prop>=0)ipcbus_close(prop);
	check(!call("Start","test-gated"),"restart a gate whose publisher disappeared");
	sleep_ms(1200);
	check(field_is("test-gate","status","starting")&&field_is("test-gated","status","start-waiting"),
		"the warning deadline never releases dependent units");
	prop=ipcbus_create_property(bus,"/test/boot","State",IPCBUS_PROP_READONLY,value,NULL,NULL);
	check(prop>=0&&reaches("test-gated","started",500),"a publisher returning after the warning releases the gate");
	call("Stop","test-gate");
	reaches("test-gate","stopped",500);
	if(prop>=0)ipcbus_close(prop);
	unlink("/run/esysmgr/units/test-gate.yaml");
	unlink("/run/esysmgr/units/test-gated.yaml");
	check(!call("DaemonReload",NULL),"temporary gates are released on reload");
	ipcbus_value_free(value);
}

static void test_dropbox_startup(void)
{
	int mounted;
	if(access("/dev/vda",F_OK)<0)return;
	mkdir("/data",0755);
	mounted=mount("/dev/vda","/data","ext4",0,"rw")==0;
	if(!mounted)
		fprintf(stderr,"esysmgr Dropbox fixture: ext4 rw mount failed: %s (%d)\n",
			strerror(errno),errno);
	check(mounted,"the esysmgr Dropbox startup fixture mounts ext4 storage");
	if(!mounted)return;
	check(!call("DaemonReload",NULL)&&!call("Start","dropbox")&&
		reaches("dropbox","running",10000),
		"esysmgr starts the deployed Dropbox unit after storage is ready");
	check(field_is("dropbox", "status", "running"),
		"Dropbox startup pipe transitions the deployed unit to running");
	check(!call("Stop","dropbox")&&reaches("dropbox","stopped",3000),
		"Dropbox releases its storage pin when esysmgr stops it");
	check(!call("Stop","dropbox-storage-ready")&&
		reaches("dropbox-storage-ready","stopped",3000),
		"the Dropbox storage gate stops");
	/* logd holds the volume while it appends the security log. */
	uint64_t until=now_ms()+3000;
	while((mounted=umount("/data")<0)&&errno==EBUSY&&now_ms()<until)sleep_ms(10);
	if(mounted)
		fprintf(stderr,"esysmgr Dropbox fixture: umount failed: %s (%d)\n",
			strerror(errno),errno);
	check(!mounted,"the esysmgr Dropbox startup fixture releases ext4 storage");
}

static void test_capability_user(void){
	static const char unit[] =
	    "name: test-capability-user\ntype: service\n"
	    "service:\n  mode: foreground\n"
	    "  capabilities: [net_raw, net_bind_service]\n"
	    "  actions:\n    start:\n      command: /bin/sleep 5\n"
	    "      user: \"1000\"\n      group: \"1000\"\n";
	char uid[64] = "";
	pid_t pid;
	mkdir("/run/esysmgr",0755);
	mkdir("/run/esysmgr/units",0755);
	write_file("/run/esysmgr/units/test-capability-user.yaml",unit);
	check(!call("DaemonReload",NULL)&&!call("Start","test-capability-user")&&
		reaches("test-capability-user","running",3000),
		"capabilities with a non-root start user do not require other actions");
	pid=main_pid("test-capability-user");
	check(pid > 0 && status_field(pid, "Uid", uid, sizeof(uid)) &&
		  strtoul(uid, NULL, 10) == 1000U &&
		  masks_are(pid, (1ULL << 13) | (1ULL << 10), false),
	      "and the unit runs as that user with exactly the declared sets");
	check(!call("Stop","test-capability-user")&&
		reaches("test-capability-user","stopped",3000),
		"it stops when asked");
	unlink("/run/esysmgr/units/test-capability-user.yaml");
	check(!call("DaemonReload",NULL),"drop the capability user unit");
	write_file("/run/esysmgr/units/test-capability-root.yaml",
		"name: test-capability-root\ntype: service\nservice:\n"
		"  mode: once\n  capabilities: [net_raw]\n  actions:\n"
		"    start:\n      command: /bin/true\n");
	check(call("DaemonReload",NULL)<0,"capabilities without a user are refused");
	check(call("Start","test-capability-root")<0,
		"and the refused unit cannot start");
	unlink("/run/esysmgr/units/test-capability-root.yaml");
	check(!call("DaemonReload",NULL),"drop the refused capability unit");
	write_file("/run/esysmgr/units/test-prefix-untrusted.yaml",
		"name: test-prefix-untrusted\ntype: service\nservice:\n"
		"  mode: once\n  bus-prefix: [/ktest/claimed]\n  actions:\n"
		"    start:\n      command: /bin/true\n      user: \"1000\"\n");
	check(call("DaemonReload",NULL)<0,"a unit without the trusted role declares no bus prefix");
	unlink("/run/esysmgr/units/test-prefix-untrusted.yaml");
	check(!call("DaemonReload",NULL),"drop the refused prefix unit");
}

static void test_service_parse_identity(void){
	static const char unit[] =
	    "name: test-parse-nnp\ntype: service\nservice:\n"
	    "  mode: once\n  no-new-privileges: false\n  actions:\n"
	    "    start:\n      command: /bin/true\n      user: \"1000\"\n"
	    "      group: \"1000\"\n";
	static const char alias[] =
	    "name: test-parse-alias-root\ntype: service\nservice:\n"
	    "  mode: once\n  capabilities: [net_raw]\n  actions:\n"
	    "    start:\n      command: /bin/true\n      user: \"root-alias\"\n";
	mkdir("/run/esysmgr", 0755);
	mkdir("/run/esysmgr/units", 0755);
	write_file("/run/esysmgr/units/test-parse-nnp.yaml", unit);
	check(call("DaemonReload", NULL) < 0,
	      "a non-root unit cannot disable no-new-privileges");
	unlink("/run/esysmgr/units/test-parse-nnp.yaml");
	check(!call("DaemonReload", NULL), "drop the invalid non-root unit");

	check(write_file("/run/esysmgr/units/test-parse-alias-root.yaml",
		alias)==0, "write the uid-0 alias unit");
	check(call("DaemonReload", NULL) < 0,
	      "capabilities follow the resolved uid, not a literal name");
	unlink("/run/esysmgr/units/test-parse-alias-root.yaml");
	check(!call("DaemonReload", NULL), "drop the alias-root unit");
	check(!call("DaemonReload", NULL), "restore the unit files after identity checks");
}

static void write_failure_unit(const char *name, const char *setting)
{
	char path[160], text[640];
	const char *dir = strstr(name, "-identity") ? "/tmp" : "/run";

	snprintf(path, sizeof(path), "/run/esysmgr/units/%s.yaml", name);
	snprintf(text, sizeof(text),
		 "name: %s\ntype: service\nservice:\n  mode: once\n  %s\n"
		 "  actions:\n    start:\n"
		 "      execute: [/bin/sh, -c, \"touch %s/%s-ran\"]\n"
		 "      user: \"1000\"\n      group: \"1000\"\n"
		 "      success-status: [127]\n      error-ok: true\n",
		 name, setting, dir, name);
	write_file(path, text);
}

static void expect_start_failure(const char *name)
{
	char path[96];

	snprintf(path, sizeof(path), "%s/%s-ran",
		 strstr(name, "-identity") ? "/tmp" : "/run", name);
	unlink(path);
	check(call("Start", name) == -EPERM && reaches(name, "stopped", 3000) &&
		  field_is(name, "result", "failed") &&
		  field_has(name, "reason", "Operation not permitted") &&
		  access(path, F_OK) != 0,
	      !strcmp(name,"test-fail-uid-identity")?
	      "L4: mismatched user IDs prevent exec":
	      !strcmp(name,"test-fail-gid-identity")?
	      "L4: mismatched group IDs prevent exec":
	      "a unit whose privilege setup is refused never runs");
}

/*
 * A test boot may narrow the manager's own bounding set and ask for a
 * step to fail, so every capability-related failure path is shown to
 * stop the child before exec rather than running it with less.
 */
static void test_privilege_failures(void)
{
	static const char *const names[] = {
	    "test-cap-outside",
	    "test-fail-caps",
	    "test-fail-securebits",
	    "test-fail-nnp",
	    "test-fail-uid-identity",
	    "test-fail-gid-identity",
	    "test-fail-cgroup",
	    "test-fail-cgroup-create",
	};

	mkdir("/run/esysmgr", 0755);
	mkdir("/run/esysmgr/units", 0755);
	write_failure_unit(names[0], "capabilities: [sys_time]");
	write_failure_unit(names[1], "test-fail: capabilities");
	write_failure_unit(names[2], "test-fail: securebits");
	write_failure_unit(names[3], "test-fail: no-new-privileges");
	write_failure_unit(names[4], "test-fail: uid-identity");
	write_failure_unit(names[5], "test-fail: gid-identity");
	write_failure_unit(names[6], "test-fail: cgroup");
	write_failure_unit(names[7], "test-fail: cgroup-create");
	check(!call("DaemonReload", NULL), "the privilege failure units load");
	check(drop_bounding(25) == 0,
	      "the manager can narrow its bounding set for a test");
	for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
		expect_start_failure(names[i]);
	for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
		char path[160];

		snprintf(path, sizeof(path), "/run/esysmgr/units/%s.yaml",
			 names[i]);
		unlink(path);
	}
	check(!call("DaemonReload", NULL), "drop the privilege failure units");
}

static bool property_readable(const char*path,const char*name){
	ipcbus_result res={0};
	int rc=ipcbus_read_property(bus,path,name,&res);
	bool ok=rc==0&&res.status>=0;
	ipcbus_result_release(bus,&res);
	return ok;
}

static bool thermal_service_readable(void){
	ipcbus_result result={0};
	bool readable=property_readable("/system/power","Battery")&&
		property_readable("/system/power/thermal","NotificationState")&&
		!ipcbus_read_property(bus,"/system/power/thermal","Status",&result)&&
		result.status>=0;
	if(readable){
		ipcbus_view zones=ipcbus_view_get(result.value,"zones");
		readable=ipcbus_view_type(zones)==IPCBUS_TYPE_ARRAY&&
			ipcbus_view_count(zones)>0;
		for(size_t index=0;readable&&index<ipcbus_view_count(zones);index++){
			ipcbus_view zone=ipcbus_view_at(zones,index);
			bool available=false;
			int64_t temperature,trip_index;
			readable=ipcbus_view_bool(ipcbus_view_get(zone,"available"),&available)&&
				available&&ipcbus_view_int(ipcbus_view_get(zone,"temperature_mc"),&temperature)&&
				ipcbus_view_int(ipcbus_view_get(zone,"trip_index"),&trip_index)&&trip_index>=0;
		}
	}
	ipcbus_result_release(bus,&result);
	return readable;
}

static void test_thermal_status(void){
	pid_t before=0,after=0;
	int started,restarted;
	if(!field_is("powerd","status","running"))(void)call("Start","powerd");
	check(unit_reaches("powerd","running",3000),
		"the power service runs for thermal-status's parent bus");
	check(!call("Get","thermal-status"),
		"the shipped thermal-status unit is loaded");
	if(!unit_reaches("thermal-status","running",2000)){
		started=call("Start","thermal-status");
		if(started)
			printf("  thermal-status start=%d: %s\n",started,strerror(-started));
	}
	check(unit_reaches("thermal-status","running",5000),
		"the shipped thermal-status unit starts");
	before=main_pid("thermal-status");
	check(before>0&&thermal_service_readable(),
		"the power parent and thermal child are readable");
	restarted=call("Restart","thermal-status");
	check(!restarted&&unit_reaches("thermal-status","running",5000),
		"thermal-status restarts under the same reserved bus");
	for(int i=0;i<250;i++){
		after=main_pid("thermal-status");
		if(after>0&&after!=before)break;
		sleep_ms(20);
	}
	check(after>0&&after!=before&&thermal_service_readable(),
		"the power parent and thermal child stay readable after restart");
}

struct unit_dirent64{
	uint64_t ino;
	int64_t offset;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

static bool thermal_test_unit_name(const char*name){
	static const char*const fixtures[]={
		"role-probe","esysmgr-test","ktest","ktest-run","apphost-input-test",
		"desktop-app-e2e","desktop-session-test","desktop-shell-input-session",
		"handheld-shell-smoke-wm","handheld-shell-smoke-desktop",
		"handheld-shell-smoke-mobile","handheld-shell-smoke-handheld",
		"desktop-smoke-assistive","emulated-input-test",
	};
	if(!strncmp(name,"test-",5))return true;
	for(size_t i=0;i<sizeof(fixtures)/sizeof(*fixtures);i++)
		if(!strcmp(name,fixtures[i]))return true;
	return false;
}

static bool unit_file_stem(const char*file,char*out,size_t len){
	static const char*const suffixes[]={".yaml",".yml",".json",".jsn"};
	size_t n=strlen(file);
	for(size_t i=0;i<sizeof(suffixes)/sizeof(*suffixes);i++){
		size_t m=strlen(suffixes[i]);
		if(n>m&&!strcmp(file+n-m,suffixes[i])&&n-m<len){
			memcpy(out,file,n-m);out[n-m]=0;
			return true;
		}
	}
	return false;
}

static void test_production_units(void){
	char buffer[2048],name[128],type[32],status[32],result[32],reason[160];
	char unit_path[256];
	ssize_t got;
	size_t services=0,failures=0,waiting=0,gated=0;
	int fd=open("/kifs/etc/esysmgr/units",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	check(fd>=0,"the packaged production units are readable");
	if(fd<0)return;
	while((got=getdents64(fd,buffer,sizeof(buffer)))>0){
		for(ssize_t off=0;off<got;){
			struct unit_dirent64*entry=(void*)(buffer+off);
			off+=entry->reclen;
			if(!unit_file_stem(entry->name,name,sizeof(name))||
			   thermal_test_unit_name(name))continue;
			if(call("Get",name)<0){
				printf("  production unit %s is not loaded\n",name);
				failures++;
				continue;
			}
			get_field(name,"type",type,sizeof(type));
			if(strcmp(type,"service"))continue;
			services++;
			snprintf(unit_path,sizeof(unit_path),
				"/kifs/etc/esysmgr/units/%s",entry->name);
			char*text=read_file(unit_path);
			bool conditional=text&&(strstr(text,"conditions:")||
				strstr(text,"install:"));
			free(text);
			if(conditional){gated++;continue;}
			get_field(name,"status",status,sizeof(status));
			get_field(name,"result",result,sizeof(result));
			if(strcmp(status,"running")&&strcmp(status,"started")&&
			   strcmp(status,"starting")&&strcmp(status,"waiting")&&
			   strcmp(status,"start-waiting")&&
			   !(!strcmp(status,"stopped")&&!strcmp(result,"success"))){
				int rc=call("Start",name);
				if(rc){
					printf("  production unit %s did not start: %s\n",
						name,strerror(-rc));
					failures++;
					continue;
				}
			}
			bool ok=false;
			for(int i=0;i<250;i++){
				get_field(name,"status",status,sizeof(status));
				get_field(name,"result",result,sizeof(result));
				if(!strcmp(status,"running")||!strcmp(status,"started")||
				   !strcmp(status,"waiting")||
				   !strcmp(status,"start-waiting")||
				   (!strcmp(status,"stopped")&&!strcmp(result,"success"))){
					ok=true;
					break;
				}
				if(!strcmp(status,"stopped")&&strcmp(result,"success"))break;
				sleep_ms(20);
			}
			if(!ok){
				get_field(name,"reason",reason,sizeof(reason));
				printf("  production unit %s stayed %s %s%s%s\n",name,
					status,result,reason[0]?": ":"",reason);
				failures++;
			}else if(!strcmp(status,"waiting")||
				!strcmp(status,"start-waiting")){
				waiting++;
			}
		}
	}
	close(fd);
	check(got>=0&&services>0&&failures==0,
		"every production service unit is loaded and starts");
	printf("production units: %zu services, %zu gated, %zu waiting, %zu failures\n",
		services,gated,waiting,failures);
}

/* Production clients exercise the public service. The kernel ABI also has
 * a dedicated immutable fixture with just the capabilities used by its tests. */
void test_links(void){
	int saved=bus;
	bus=ipcbus_create();
	bool ok=bus>=0&&!call("Start","test-link-abi")&&
		reaches("test-link-abi","started",30000)&&field_is("test-link-abi","result","success");
	check(ok,"the privileged link backend passes its ABI checks");
	if(bus>=0){
		call("Stop","test-link-abi");
		ipcbus_destroy(bus);
	}
	bus=saved;
}

/*
 * Kills a service each time it is up: it comes back five times, and not after
 * the sixth. A call can start one the bus activates again, but it alone, so
 * for that one the unit that requires it tells whether it was given up on.
 */
static void test_given_up(const char*name,const char*requirer){
	char text[96];
	unsigned killed=0;
	bool kept=false,given_up;
	while(killed<6&&unit_reaches(name,"running",10000)){
		pid_t pid=main_pid(name);
		kept=!requirer||field_is(requirer,"status","started");
		if(!kept||pid<=1||kill(pid,SIGKILL))break;
		killed++;
		(void)gone(pid);
	}
	if(requirer)given_up=unit_reaches(requirer,"stopped",10000);
	else given_up=unit_reaches(name,"stopped",5000)&&
		field_is(name,"restarting","false")&&field_has(name,"reason","given up");
	printf("  %s was killed %u times\n",name,killed);
	snprintf(text,sizeof(text),"%s is given up on after five restarts in a minute",name);
	check(killed==6&&kept&&given_up,text);
	snprintf(text,sizeof(text),"%s runs again when it is asked for",name);
	check(!call("Start",name)&&unit_reaches(name,"running",10000),text);
}

void test_esysmgr(void){
	const char*missing_user="/etc/esysmgr/units/test-role-missing-user.yaml";
	printf("ktest: esysmgr\n");
	check((bus=ipcbus_create())>=0,"a bus to talk to the manager");
	if(bus>=0)ipcbus_set_timeout(bus,TEST_WAIT_MS);
	check(reaches("default","started",10000),"the system has started");
	if(!field_is("netd","status","running"))(void)call("Start","netd");
	check(unit_reaches("netd","running",10000),
		"netd starts for the production credential checks");
	check(ktest_service_creds()==0,
		"production service credentials match their unit declarations");
	test_roles();
	test_delegated_broker();
	test_delegated_arguments();
	test_delegated_pause();
	test_device_service();
	test_firmware_summary();
	bool started = !call("Start", "test-firmware-access");
	if (started) {
		test_wait_loop_state("firmware fixture completes", "unit=test-firmware-access") {
			char state[32];
			get_field("test-firmware-access", "status", state, sizeof(state));
			if (!strcmp(state, "started") || !strcmp(state, "stopped"))
				break;
			sleep_ms(20);
		}
	}
	check(started && field_is("test-firmware-access", "status", "started") &&
	      field_is("test-firmware-access", "result", "success"),
	      "only admin receives serials and raw firmware or journal access");
	test_usb_service();
	test_power_service();
	test_battery_watch();
	test_links();
	test_gate();
	test_dropbox_startup();
	test_foreground();
	test_restart_limit();
	test_once();
	test_ready();
	test_ready_watch_failure();
	test_requires();
	test_timer();
	test_socket();
	test_listeners();
	test_trigger_limit();
	test_escape();
	test_daemon();
	test_conflicts();
	test_conditions();
	test_bus_object_wait();
	test_whoami();
	test_activation();
	test_restart_and_reload();
	test_watchdog();
	test_watchdog_daemon();
	test_read_file();
	test_unit_directory_loading();
	test_stopping();
	test_restart_takes_reload();
	test_cycle();
	test_second_review();
	test_third_review();
	test_service_parse_identity();
	test_capability_user();
	test_privilege_failures();
	test_mounts();
	test_mount_write_gate();
	test_timer_times();
	test_netd_ownership();
	test_modem_events();
	test_service_accounts();
	test_usbd_service_fence();
	test_thermal_status();
	test_live_wallpaper_service();
	test_reload_leak();
	test_scale();
	test_fd_budget();
	test_esysctl();
	test_sessions();
	test_production_units();
	check(!access("/kifs/etc/esysmgr/units/test-role-missing-user.yaml",R_OK),
		"the trusted missing-user role fixture is present");
	unlink(missing_user);
	check(call("DaemonReload",NULL)<0,
		"a trusted role service without an explicit user is refused");
	test_given_up("logd",NULL);
	/* The core requires confd and goes down with it, so nothing comes after. */
	test_given_up("confd","core");
	ipcbus_destroy(bus);
}

// test-ready: ready a moment after it starts, through its startup pipe
int esysmgr_ready(void){
	const char*fd=getenv("ESYSMGR_STARTUP_FD");
	sleep_ms(300);
	if(!fd||write(atoi(fd),"OK\n",3)!=3)return 1;
	close(atoi(fd));
	for(;;)pause();
}

// test-echo: answers the connection test-socket accepted, which it is given alone at 3
int esysmgr_echo(void){
	const char*n=getenv("ESYSMGR_LISTEN_FDS");
	static const char hello[]="hello from test-echo\n";
	int fd=n?2+atoi(n):-1;
	if(fd!=3||write(fd,hello,sizeof(hello)-1)!=sizeof(hello)-1)return 1;
	close(fd);
	return 0;
}

// test-listeners: 33 sockets at 3 and on, kept across exec, and nothing of the manager's after them
int esysmgr_listeners(void){
	const char*n=getenv("ESYSMGR_LISTEN_FDS"),*start=getenv("ESYSMGR_LISTEN_FD_START");
	struct stat st;
	if(!n||atoi(n)!=33||!start||atoi(start)!=3)return 1;
	for(int fd=3;fd<3+33;fd++){
		if(fstat(fd,&st)<0||!S_ISSOCK(st.st_mode))return 2;
		if(fcntl(fd,F_GETFD)!=0)return 3;
	}
	for(int fd=3+33;fd<512;fd++)if(fcntl(fd,F_GETFD)>=0)return 4;
	return 0;
}

// test-whoami: whether it runs as its unit says, as its exit status
static int esysmgr_whoami_caps(bool service_role){
	struct rlimit l;
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,.pid=0,
	};
	struct __user_cap_data_struct caps[2]={{0}};
	const char *unit=service_role?"test-whoami-service":"test-whoami";
	uint32_t inheritable=service_role?0:(1U<<CAP_NET_RAW);
	int ambient=service_role?0:1;
	char cwd[64];
	mode_t mask=umask(0);
	if(getuid()!=1000||geteuid()!=1000||getgid()!=1000||getegid()!=1000)return 1;
	if(!getcwd(cwd,sizeof(cwd))||strcmp(cwd,"/tmp"))return 2;
	if(mask!=077)return 3;
	if(prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1)return 4;
	if(getrlimit(RLIMIT_NOFILE,&l)||l.rlim_cur!=64)return 5;
	if(!getenv("TEST_GREETING")||strcmp(getenv("TEST_GREETING"),"hello"))return 6;
	if(!getenv("ESYSMGR_UNIT")||strcmp(getenv("ESYSMGR_UNIT"),unit))return 7;
	if (role_probe() != (service_role?1:0))
		return 8;
	if(capget(&header,caps)<0)return 9;
	if(caps[0].permitted!=(1U<<CAP_NET_RAW)||
	   caps[0].effective!=(1U<<CAP_NET_RAW)||
	   caps[0].inheritable!=inheritable||
	   caps[1].permitted||caps[1].effective||caps[1].inheritable)return 10;
	if (prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) !=
	    (SECBIT_NOROOT | SECBIT_NOROOT_LOCKED | SECBIT_NO_SETUID_FIXUP |
	     SECBIT_NO_SETUID_FIXUP_LOCKED))
		return 11;
	if (prctl(PR_CAPBSET_READ, CAP_NET_RAW, 0, 0, 0) != 1)
		return 12;
	if (prctl(PR_CAPBSET_READ, CAP_NET_ADMIN, 0, 0, 0) != 0)
		return 13;
	if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, CAP_NET_RAW, 0, 0) != ambient)
		return 14;
	if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, CAP_NET_ADMIN, 0, 0) != 0)
		return 15;
	{
		pid_t child=fork();
		int status;
		if(child<0)return 16;
		if(!child){
			char*argv[]={"ktest","--esysmgr-whoami-child",
				service_role?"service":"ordinary",NULL};
			if(service_role){
				struct __user_cap_header_struct zero_header={
					.version=_LINUX_CAPABILITY_VERSION_3};
				struct __user_cap_data_struct zero_caps[2]={{0}};
				if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0||
					capset(&zero_header,zero_caps)<0||
					prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_CLEAR_ALL,0,0,0)<0)
					_exit(126);
			}
			execv(service_role?"/kifs/bin/ktests":"/bin/ktests",argv);
			_exit(127);
		}
		if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||
			WEXITSTATUS(status))return 16;
		write_file(service_role?"/tmp/esysmgr-whoami-service-child":
			"/tmp/esysmgr-whoami-ordinary-child","ok");
	}
	return 0;
}

int esysmgr_whoami_child(int argc,char**argv){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct caps[2]={{0}};
	bool service_role;
	if(argc!=3||(strcmp(argv[2],"service")&&strcmp(argv[2],"ordinary")))return 1;
	service_role=!strcmp(argv[2],"service");
	if(capget(&header,caps)<0)return 2;
	if(service_role){
		if(caps[0].permitted||caps[0].effective||caps[0].inheritable||
			caps[1].permitted||caps[1].effective||caps[1].inheritable||
			prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_IS_SET,CAP_NET_RAW,0,0)!=0)
			return 3;
	}else if(caps[0].permitted!=(1U<<CAP_NET_RAW)||
		prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_IS_SET,CAP_NET_RAW,0,0)!=1)
		return 4;
	return 0;
}

int esysmgr_whoami(void){
	return esysmgr_whoami_caps(false);
}

int esysmgr_service_whoami(void){
	return esysmgr_whoami_caps(true);
}

static int32_t pong(int b,ipcbus_call*c,const ipcbus_message*msg,void*ud){
	ipcbus_value*v=ipcbus_value_string("pong");
	(void)b;(void)msg;(void)ud;
	ipcbus_reply(c,0,v);
	ipcbus_value_free(v);
	return 0;
}

// test-activated: serves what activates it
int esysmgr_serve(void){
	int b=ipcbus_create();
	if(b<0||ipcbus_create_method(b,"/test/esysmgr","Ping",pong,NULL)<0)return 1;
	for(;;)ipcbus_poll(b,-1);
}

static int watchdog_fd(void){
	const char*n=getenv("ESYSMGR_WATCHDOG_FD");
	int fd=n?atoi(n):-1;
	return fd>=3?fd:-1;
}

int esysmgr_watchdog(void){
	int fd=watchdog_fd();
	if(fd<3)return 1;
	if(write(fd,"x",1)!=1)return 2;
	sleep_ms(100);
	if(write(fd,"x",1)!=1)return 3;
	for(;;)pause();
}

int esysmgr_watchdog_ping(void){
	int fd=watchdog_fd();
	if(fd<0)return 1;
	for(;;){
		if(write(fd,"x",1)!=1)return 2;
		sleep_ms(50);
	}
}

int esysmgr_watchdog_close(void){
	int fd=watchdog_fd();
	if(fd<0)return 1;
	if(write(fd,"x",1)!=1)return 2;
	close(fd);
	for(;;)pause();
}

int esysmgr_watchdog_exit(void){
	int fd=watchdog_fd();
	if(fd<0)return 1;
	/* Runs past the first period, so only the late heartbeat keeps it alive. */
	sleep_ms(1200);
	if(write(fd,"x",1)!=1)return 2;
	if(close(fd))return 3;
	sleep_ms(1200);
	return 0;
}
