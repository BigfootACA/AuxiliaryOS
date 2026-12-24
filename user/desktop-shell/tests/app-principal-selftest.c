/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../app-principal.h"
#include"../launcher-apps.h"
#include"app-identity-selftest.h"
#include<aux/efi.h>
#include<aux/permissions.h>
#include<aux-log.h>
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/syscall.h>
#include<sys/stat.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<sys/window.h>
#include<unistd.h>
#include<reference/arm64-image.h>

#define NET_ADMIN (UINT64_C(1)<<CAP_NET_ADMIN)
#define SYS_BOOT (UINT64_C(1)<<CAP_SYS_BOOT)
#define BOOT_GROUP UINT32_C(1)
#define ACPI_GROUP (UINT32_C(1)<<3)
#define MOUNT_GROUP (UINT32_C(1)<<4)
#define INPUT_GROUP (UINT32_C(1)<<5)
#define SETTINGS_GROUP (UINT32_C(1)<<6)
#define SYSLOG_GROUP (UINT32_C(1)<<7)
#define EFI_EXEC_GROUP (UINT32_C(1)<<9)
#define CONFIG_READ_GROUP (UINT32_C(1)<<10)
#define BUS_CONTROL_GROUP (UINT32_C(1)<<11)
#define CLIPBOARD_CONFIG_GROUP (UINT32_C(1)<<12)
#define LOG_VIEWER_CONFIG_GROUP (UINT32_C(1)<<13)
#define TERMINAL_CONFIG_GROUP (UINT32_C(1)<<14)
#define KEXEC_GROUP (UINT32_C(1)<<15)
#define HAPTICS_GROUP (UINT32_C(1)<<16)
#define BLUETOOTH_GROUP (UINT32_C(1)<<17)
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

static int write_bytes(const char*path,const void*data,size_t length){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0)return -1;
	for(size_t done=0;done<length;){
		ssize_t count=write(fd,(const char*)data+done,length-done);
		if(count<0){if(errno==EINTR)continue;close(fd);return -1;}
		if(!count){close(fd);errno=EIO;return -1;}
		done+=(size_t)count;
	}
	return close(fd);
}

#define APP_E2E_BACKLIGHT "/tmp/app-e2e-backlight"
#define APP_E2E_DVFS_ROOT "/test/app-e2e/cpufreq"
#define APP_E2E_BOOT_KERNEL "/tmp/app-e2e-boot-kernel"
#define APP_E2E_BOOT_ROOT "/tmp/app-e2e-boot-root"
#define APP_E2E_BOOT_DTB_KERNEL "/tmp/app-e2e-boot-dtb-kernel"
#define APP_E2E_BOOT_DTB "/tmp/app-e2e-boot-dtb"
#define PKGD_PATH "/system/pkgd"
/* What a test build of apphost runs after the package's own script. */
#define APP_E2E_SCRIPTS "/run/app-e2e"
#define APP_E2E_REPORT "/test/app-e2e/report"
#define APP_E2E_COMMAND "/tmp/te"
#define APP_E2E_TERMINAL "/tmp/terminal-e2e-mounted"

static int app_e2e_dvfs_setup(int bus){
	ipcbus_value*value;
	int property;
	value=ipcbus_value_string("performance");
	property=ipcbus_create_property(bus,APP_E2E_DVFS_ROOT "/policy0",
		"Governor",0,value,NULL,NULL);
	ipcbus_value_free(value);
	if(property<0||ipcbus_chown(property,(uid_t)-1,AUX_DVFS_GID)<0||
		ipcbus_chmod(property,0664)<0)return -1;
	value=ipcbus_value_string("performance powersave schedutil");
	property=ipcbus_create_property(bus,APP_E2E_DVFS_ROOT "/policy0",
		"AvailableGovernors",IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(property<0)return -1;
	value=ipcbus_value_int(300000);
	property=ipcbus_create_property(bus,APP_E2E_DVFS_ROOT "/policy0",
		"MinFreq",IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(property<0)return -1;
	value=ipcbus_value_int(2400000);
	property=ipcbus_create_property(bus,APP_E2E_DVFS_ROOT "/policy0",
		"MaxFreq",IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(property<0)return -1;
	value=ipcbus_value_int(1200000);
	property=ipcbus_create_property(bus,APP_E2E_DVFS_ROOT "/policy0",
		"CurFreq",IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(property<0)return -1;
	return 0;
}

static int app_e2e_backlight_setup(void){
	char panel[128],maximum[160],brightness[160];
	if((mkdir(APP_E2E_BACKLIGHT,0755)<0&&errno!=EEXIST)||
		chmod(APP_E2E_BACKLIGHT,0755)<0)return -1;
	if(snprintf(panel,sizeof(panel),"%s/panel0",APP_E2E_BACKLIGHT)<0||
		(mkdir(panel,0755)<0&&errno!=EEXIST)||chmod(panel,0755)<0)return -1;
	if(snprintf(maximum,sizeof(maximum),"%s/max_brightness",panel)<0||
		snprintf(brightness,sizeof(brightness),"%s/brightness",panel)<0||
		write_file(maximum,"200\n")<0||write_file(brightness,"100\n")<0)return -1;
	return chown(brightness,0,AUX_BACKLIGHT_GID)<0||chmod(brightness,0664)<0?-1:0;
}

static void app_e2e_backlight_cleanup(void){
	(void)unlink(APP_E2E_BACKLIGHT "/panel0/brightness");
	(void)unlink(APP_E2E_BACKLIGHT "/panel0/max_brightness");
	(void)rmdir(APP_E2E_BACKLIGHT "/panel0");
	(void)rmdir(APP_E2E_BACKLIGHT);
}

static bool app_e2e_network_metadata(
	int bus,const char*method,const char*path,int64_t wanted
){
	ipcbus_value*args=ipcbus_value_map(),*value=NULL;
	int64_t actual;
	bool ok;
	if(!args||ipcbus_value_set(args,"path",ipcbus_value_string(path))<0||
		conf_request(bus,method,args,CONF_NAMESPACE_SYSTEM,&value)<0){
		ipcbus_value_free(args);return false;
	}
	ok=ipcbus_value_as_int(value,&actual)&&actual==(int64_t)wanted;
	ipcbus_value_free(value);ipcbus_value_free(args);return ok;
}

static int app_e2e_terminal_without_caps(void){
	pid_t child=fork();
	int status=0;
	if(child==0){
		char*const args[]={(char*)"terminal",(char*)"--e2e-cap-probe",NULL};
		if(setgid(992)<0||setuid(992)<0||setenv("AUXILIARYOS_APP_E2E","1",1)<0)
			_exit(126);
		execv("/kifs/bin/terminal",args);_exit(127);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)?
		WEXITSTATUS(status):1;
}

static uint64_t effective_caps(void){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct data[2]={0};
	if(capget(&header,data)<0)return ~UINT64_C(0);
	return data[0].effective|(uint64_t)data[1].effective<<32;
}

/* What an app sees of itself after exec: exit 0 when it holds exactly want. */
static int probe(uint64_t want,uint32_t groups){
	uint32_t expected[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	gid_t held[GUI_DESKTOP_ENTRY_GROUPS_MAX+1U];
	size_t count=gui_desktop_entry_group_ids(groups,expected,GUI_DESKTOP_ENTRY_GROUPS_MAX);
	int got=getgroups(GUI_DESKTOP_ENTRY_GROUPS_MAX+1U,held);
	if(getuid()!=WINDOW_SESSION_APP_UID||effective_caps()!=want||
		prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1||got<0||(size_t)got!=count)
		return 1;
	if(prctl(PR_GET_DUMPABLE,0,0,0,0)!=1)return 1;
	for(unsigned cap=0;cap<64;cap++)
		if(prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_IS_SET,cap,0,0)>0)return 1;
	for(size_t index=0;index<count;index++)
		if(held[index]!=(gid_t)expected[index])return 1;
	return 0;
}

static bool test_app_ptrace_isolation(void){
	typedef struct app_target_info{pid_t pid;uintptr_t address;}app_target_info;
	int ready[2],status=0;
	pid_t target,attacker;
	app_target_info info;
	volatile int target_value=0x1234;
	struct iovec local={0},remote={0};
	long result;
	char ready_byte;
	if(pipe(ready)<0){
		fprintf(stderr,"ptrace isolation: pipe errno=%d\n",errno);
		return false;
	}
	target=fork();
	if(target<0){
		fprintf(stderr,"ptrace isolation: target fork errno=%d\n",errno);
		close(ready[0]);close(ready[1]);
		return false;
	}
	if(target==0){
		app_target_info sent={.pid=getpid(),.address=(uintptr_t)&target_value};
		close(ready[0]);
		if(dup2(ready[1],STDOUT_FILENO)<0||close(ready[1])<0||
			write(STDOUT_FILENO,&sent,sizeof(sent))!=(ssize_t)sizeof(sent)){
			fprintf(stderr,"ptrace isolation: target pipe setup errno=%d\n",errno);
			_exit(2);
		}
		if(desktop_shell_app_principal(0,MOUNT_GROUP)<0){
			fprintf(stderr,"ptrace isolation: target principal errno=%d\n",errno);
			_exit(2);
		}
		if(prctl(PR_SET_DUMPABLE,1,0,0,0)<0){
			fprintf(stderr,"ptrace isolation: target dumpable errno=%d\n",errno);
			_exit(2);
		}
		if(write(STDOUT_FILENO,"r",1)!=1){
			fprintf(stderr,"ptrace isolation: target ready pipe errno=%d\n",errno);
			_exit(2);
		}
		close(ready[1]);
		sleep(1);
		_exit(target_value==0x1234?0:3);
	}
	close(ready[1]);
	if(target<=0||read(ready[0],&info,sizeof(info))!=(ssize_t)sizeof(info)||
		read(ready[0],&ready_byte,1)!=1){
		fprintf(stderr,"ptrace isolation: parent pipe target=%d errno=%d\n",
			(int)target,errno);
		if(target>0)kill(target,SIGKILL);
		close(ready[0]);
		if(target>0)waitpid(target,NULL,0);
		return false;
	}
	close(ready[0]);
	attacker=fork();
	if(attacker==0){
		int value=0x5678;
		if(desktop_shell_app_principal(0,0)<0){
			fprintf(stderr,"ptrace isolation: attacker principal errno=%d\n",errno);
			_exit(2);
		}
		local=(struct iovec){.iov_base=&value,.iov_len=sizeof(value)};
		remote=(struct iovec){.iov_base=(void*)info.address,.iov_len=sizeof(value)};
		result=syscall(SYS_process_vm_writev,info.pid,&local,1,&remote,1,0);
		if(result!=-EPERM)fprintf(stderr,
			"ptrace isolation: process_vm_writev returned %ld errno=%d\n",
			result,errno);
		_exit(result==-EPERM?0:1);
	}
	if(attacker<=0){
		fprintf(stderr,"ptrace isolation: attacker fork errno=%d\n",errno);
		status=1;
	}else if(waitpid(attacker,&status,0)!=attacker||!WIFEXITED(status)||WEXITSTATUS(status)){
		fprintf(stderr,"ptrace isolation: attacker status=%#x errno=%d\n",status,errno);
		status=1;
	}
	if(waitpid(target,&status,0)!=target||!WIFEXITED(status)||WEXITSTATUS(status)){
		fprintf(stderr,"ptrace isolation: target status=%#x errno=%d\n",status,errno);
		status=1;
	}
	fprintf(stderr,"ptrace isolation: final status=%#x\n",status);
	return status==0;
}

static int32_t group_probe(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;(void)msg;(void)data;
	return ipcbus_reply(call,1,NULL)<0?-errno:0;
}

static int32_t peer_caps(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;(void)data;
	return ipcbus_reply(call,ipcbus_peer_capable(msg,CAP_NET_ADMIN)?1:0,NULL)<0?-errno:0;
}

/* Runs an app principal with granted, then execs the probe; its exit status. */
static int run_app(uint64_t granted,uint32_t groups){
	char want[24];
	char held[16];
	int status=0;
	pid_t child;
	snprintf(want,sizeof(want),"%llu",(unsigned long long)granted);
	snprintf(held,sizeof(held),"%u",groups);
	fflush(stdout);
	if((child=fork())==0){
		if(desktop_shell_app_principal(granted,groups)<0||
			getuid()!=WINDOW_SESSION_APP_UID||effective_caps()!=granted||
			prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1)_exit(2);
		if(setenv("AUXILIARYOS_APPLICATION_ID","probe",1)<0)_exit(2);
		char*argv[]={(char*)self,"--probe",want,held,NULL};
		execv(self,argv);
		_exit(3);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

/* Asks the probe method, as an app principal with granted, whether the bus saw CAP_NET_ADMIN. */
static int call_as_app(uint64_t granted,uint32_t groups,const char*method){
	int status=0;
	pid_t child;
	fflush(stdout);
	if((child=fork())==0){
		ipcbus_result result={0};
		int bus,answer;
		if(desktop_shell_app_principal(granted,groups)<0||(bus=ipcbus_create())<0)_exit(2);
		if(ipcbus_call_method(bus,PROBE_PATH,method,NULL,&result)<0)_exit(errno==EACCES?4:3);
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
	desktop_shell_launcher_apps*apps=calloc(1,sizeof(*apps));
	static gui_desktop_entry entry;
	static const char settings[]="[Desktop Entry]\nType=Application\nName=Probe\n"
		"Exec=/bin/probe-app\nX-AuxiliaryOS-Capabilities=net_admin\n";
	static const char unknown[]="[Desktop Entry]\nType=Application\nName=Probe\n"
		"Exec=/bin/probe-app\nX-AuxiliaryOS-Capabilities=not_a_capability\n";
	static const char boot[]="[Desktop Entry]\nType=Application\nName=Booter\n"
		"Exec=/bin/booter-app\nX-AuxiliaryOS-Groups=boot\n";
	static const char wheel[]="[Desktop Entry]\nType=Application\nName=Booter\n"
		"Exec=/bin/booter-app\nX-AuxiliaryOS-Groups=boot;wheel\n";
	static const char twice[]="[Desktop Entry]\nType=Application\nName=Booter\n"
		"Exec=/bin/booter-app\nX-AuxiliaryOS-Groups=boot\nX-AuxiliaryOS-Groups=boot\n";
	static const char grants[]="[Desktop Entry]\nType=Application\nName=Settings\n"
		"Exec=/bin/settings\nX-AuxiliaryOS-Capabilities=net_admin;syslog\n"
		"X-AuxiliaryOS-Groups=dvfs;backlight;settings\n";
	static const char identity[]="[Desktop Entry]\nType=Application\nName=Files\n"
		"Exec=/bin/files\nX-AuxiliaryOS-Identity=session\n";
	static const char identity_root[]="[Desktop Entry]\nType=Application\nName=Files\n"
		"Exec=/bin/files\nX-AuxiliaryOS-Identity=root\n";
	static const char identity_twice[]="[Desktop Entry]\nType=Application\nName=Files\n"
		"Exec=/bin/files\nX-AuxiliaryOS-Identity=session\nX-AuxiliaryOS-Identity=session\n";
	static const char bootmenu[]="[Desktop Entry]\nType=Application\nName=Boot\n"
		"Exec=/bin/bootmenu\nX-AuxiliaryOS-Capabilities=sys_boot\n";
	char path[256];
	uint32_t ids[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	check(apps&& !gui_desktop_entry_parse(&entry,settings,sizeof(settings)-1U,"probe")&&
		entry.capabilities==NET_ADMIN&&!entry.groups,"a desktop entry declares the network capability");
	check(gui_desktop_entry_parse(&entry,unknown,sizeof(unknown)-1U,"probe")<0&&errno==EINVAL,
		"a desktop entry asking for any other capability is rejected");
	check(!gui_desktop_entry_parse(&entry,boot,sizeof(boot)-1U,"booter")&&entry.groups==BOOT_GROUP&&
		!entry.capabilities&&gui_desktop_entry_group_ids(entry.groups,ids,GUI_DESKTOP_ENTRY_GROUPS_MAX)==1U&&
		ids[0]==AUX_EFI_BOOT_GID,"a desktop entry declares the boot group");
	check(!gui_desktop_entry_parse(&entry,grants,sizeof(grants)-1U,"settings")&&
		entry.capabilities==(NET_ADMIN|(UINT64_C(1)<<CAP_SYSLOG))&&
		gui_desktop_entry_group_ids(entry.groups,ids,GUI_DESKTOP_ENTRY_GROUPS_MAX)==3U&&
		ids[0]==AUX_DVFS_GID&&ids[1]==AUX_BACKLIGHT_GID&&
		ids[2]==AUX_SETTINGS_GID,
		"a desktop entry declares the least-privilege settings grants");
	bool session=false;
	size_t grantable=gui_desktop_entry_group_ids(UINT32_MAX,ids,GUI_DESKTOP_ENTRY_GROUPS_MAX);
	for(size_t index=0;index<grantable&&index<GUI_DESKTOP_ENTRY_GROUPS_MAX;index++)
		if(ids[index]==WINDOW_SESSION_GID)session=true;
	check(grantable&&!session&&WINDOW_GUI_CLIENT_GID!=WINDOW_SESSION_GID,
		"no desktop entry can grant the session components' group");
	errno=0;
	check(gui_desktop_entry_parse(&entry,wheel,sizeof(wheel)-1U,"booter")<0&&errno==EINVAL,
		"a desktop entry asking for any other group is rejected");
	check(gui_desktop_entry_parse(&entry,twice,sizeof(twice)-1U,"booter")<0,
		"a desktop entry declares its groups once");
	check(!entry.session_identity&&
		!gui_desktop_entry_parse(&entry,identity,sizeof(identity)-1U,"files")&&entry.session_identity,
		"a desktop entry declares the session identity");
	errno=0;
	check(gui_desktop_entry_parse(&entry,identity_root,sizeof(identity_root)-1U,"files")<0&&errno==EINVAL,
		"a desktop entry asking for any other identity is rejected");
	errno=0;
	check(gui_desktop_entry_parse(&entry,identity_twice,sizeof(identity_twice)-1U,"files")<0&&errno==EEXIST,
		"a desktop entry declares its identity once");
	snprintf(path,sizeof(path),"%s/principal-booter.desktop",DESKTOP_SHELL_APPLICATIONS_DIR);
	check((mkdir(DESKTOP_SHELL_APPLICATIONS_DIR,0755)==0||errno==EEXIST)&&!write_file(path,boot)&&
		!desktop_shell_launcher_apps_load(apps,path)&&apps->count==1&&
		apps->items[0].groups==BOOT_GROUP&&apps->items[0].system,
		"a system entry keeps the group it declares");
	(void)unlink(path);
	desktop_shell_launcher_apps_clear(apps);
	check(!write_file("/tmp/principal-booter.desktop",boot)&&
		!desktop_shell_launcher_apps_load(apps,"/tmp/principal-booter.desktop")&&apps->count==1&&
		!apps->items[0].groups,
		"an entry outside the system image gets no group for its declaration");
	(void)unlink("/tmp/principal-booter.desktop");
	desktop_shell_launcher_apps_clear(apps);
	check(!desktop_shell_launcher_apps_add_spec(apps,"Booter=/bin/booter-app")&&apps->count==1&&
		!apps->items[0].groups,"an app named on the command line gets no group");
	desktop_shell_launcher_apps_clear(apps);
	check(!gui_desktop_entry_parse(&entry,bootmenu,sizeof(bootmenu)-1U,"bootmenu")&&
		entry.capabilities==SYS_BOOT,"the boot menu entry requests only system boot");
	snprintf(path,sizeof(path),"%s/principal-probe.desktop",DESKTOP_SHELL_APPLICATIONS_DIR);
	check((mkdir(DESKTOP_SHELL_APPLICATIONS_DIR,0755)==0||errno==EEXIST)&&!write_file(path,settings)&&
		!desktop_shell_launcher_apps_load(apps,path)&&apps->count==1&&
		apps->items[0].capabilities==NET_ADMIN,
		"a system entry keeps the capability it declares");
	check(!desktop_shell_launcher_apps_add_entry(apps,&(desktop_shell_launcher_app){
			.name="Fake",.program="/bin/probe-app",
		})&&apps->count==1&&!strcmp(apps->items[0].name,"Probe")&&
		apps->items[0].capabilities==NET_ADMIN,
		"a non-system entry for the same program cannot replace the system one");
	errno=0;
	check(desktop_shell_launcher_apps_add_spec(apps,"Probe=/bin/other-app")<0&&errno==EPERM&&
		apps->count==1&&!strcmp(apps->items[0].program,"/bin/probe-app")&&
		apps->items[0].capabilities==NET_ADMIN,
		"-a cannot repoint a system entry by its name");
	{
		desktop_shell_launcher_apps cli={0};
		check(!desktop_shell_launcher_apps_add_spec(&cli,"Probe=/bin/probe-app")&&
			!cli.items[0].capabilities&&
			!desktop_shell_launcher_apps_add_entry(&cli,&apps->items[0])&&cli.count==1&&
			cli.items[0].system&&cli.items[0].capabilities==NET_ADMIN,
			"a system entry takes its program back from an earlier -a application");
		desktop_shell_launcher_apps_clear(&cli);
	}
	(void)unlink(path);
	desktop_shell_launcher_apps_clear(apps);
	check(!write_file("/tmp/principal-probe.desktop",settings)&&
		!desktop_shell_launcher_apps_load(apps,"/tmp/principal-probe.desktop")&&apps->count==1&&
		!apps->items[0].capabilities,
		"an entry outside the system image gets no capability for its declaration");
	(void)unlink("/tmp/principal-probe.desktop");
	desktop_shell_launcher_apps_clear(apps);
	check(!desktop_shell_launcher_apps_add_spec(apps,"Probe=/bin/probe-app")&&apps->count==1&&
		!apps->items[0].capabilities,"an app named on the command line gets no capability");
	desktop_shell_launcher_apps_clear(apps);
	free(apps);
}

/* An image with the XML version has the grants in the package, and the shell launches it through pkgd. */
static bool shipped_as_package(const char*id){
	char path[GUI_DESKTOP_ENTRY_PATH_MAX];
	snprintf(path,sizeof(path),"%s/%s.desktop",DESKTOP_SHELL_APPLICATIONS_DIR,id);
	if(!access(path,F_OK)||errno!=ENOENT)return false;
	snprintf(path,sizeof(path),"/kifs/share/auxiliaryos/packages/%s.zip",id);
	check(!access(path,R_OK),"an application without an entry is a system package");
	return true;
}

static const struct{
	const char*id;
	uint64_t capabilities;
	uint32_t groups;
	/* As a package: whether it runs as the session's user instead of its own. */
	bool session;
} expected[]={
	{"settings",NET_ADMIN,
		(UINT32_C(1)<<1)|(UINT32_C(1)<<2)|SETTINGS_GROUP|SYSLOG_GROUP|HAPTICS_GROUP|BLUETOOTH_GROUP,false},
	{"log-viewer",0,SYSLOG_GROUP|LOG_VIEWER_CONFIG_GROUP,true},
	{"clipboard",0,CLIPBOARD_CONFIG_GROUP,false},
	{"bootmenu",0,UINT32_C(1),false},
	{"boot-linux",0,KEXEC_GROUP,true},
	{"uefi-dxe-load",0,EFI_EXEC_GROUP,false},
	{"mount-manager",0,UINT32_C(1)<<4,false},
	{"busmgr",0,BUS_CONTROL_GROUP,false},
	{"confmgr",0,CONFIG_READ_GROUP,true},
	{"acpi",0,UINT32_C(1)<<3,false},
	{"emulated-input",0,INPUT_GROUP,false},
	{"file-manager",0,MOUNT_GROUP,true},
	{"terminal",UINT64_C(1)<<CAP_SYS_ADMIN,TERMINAL_CONFIG_GROUP,true},
};

/*
 * What each packaged application does with its grant, through its own calls where they
 * answer at once. The script runs in the shipped application, after its own; command is
 * what the terminal's shell reads from APP_E2E_COMMAND.
 */
static const struct{
	const char*id,*script,*command;
}package_operations[]={
	{"settings",
		"sys.call('e2e.env','AUXILIARYOS_APP_E2E_DVFS_ROOT','" APP_E2E_DVFS_ROOT "');\n"
		"check(sys.call('settings.get','dvfs').items.some(p=>p.device==='policy0'),'the DVFS fixture is read');\n"
		/* powerd serves native policies only: it answers ENOENT once it admitted the caller. */
		"sys.call('settings.do','governor',{device:'policy0',name:'performance',value:0});\n"
		"check(/No such file/.test(sys.call('settings.get','dvfs').status),'powerd admits the governor change');\n"
		"const level=sys.call('settings.get','log').level,other=level===5?4:5;\n"
		"sys.call('settings.do','log_level',{value:other});\n"
		"check(sys.call('settings.get','log').level===other,'the log level is changed');\n"
		"sys.call('settings.do','log_level',{value:level});\n",NULL},
	{"acpi",
		"let error=0;\n"
		"try{sys.call('acpi.snapshot');}catch(e){error=e.errno;}\n"
		"check(!error||error===2,'the ACPI tables are read, where there are any: '+error);\n",NULL},
	{"bootmenu",
		"let error=0;\n"
		"try{sys.call('bootm.next','missing-e2e-entry');}catch(e){error=e.errno;}\n"
		"check(error===2,'the boot manager admits the choice of an entry: '+error);\n",NULL},
	{"boot-linux",
		"const boot=kernel=>sys.call('e2e.call','/system/bootmgr','BootLinux',{kernel:kernel,initrd:'',dtb:'',\n"
		"  commandline:'',use_initrd:false,use_dtb:false});\n"
		"check(boot('/nonexistent/boot-linux')===-2,'a missing kernel');\n"
		"check(boot('" APP_E2E_BOOT_KERNEL "')===-8,'its own file is read and is no kernel');\n"
		"check(boot('" APP_E2E_BOOT_ROOT "')===-13,'a file of root stays closed');\n",NULL},
	{"log-viewer",
		"sys.call('logv.set_per_page',256);\n"
		"check(sys.call('logv.per_page')===256,'the page size is saved');\n"
		"for(let i=0;i<200&&!sys.call('logv.read_done');i++)await turn(50);\n"
		"await turn(50);\n"
		"check(/^[1-9]/.test(ui.text(ui.find('summary_lbl'))),'the system log is read');\n",NULL},
	{"clipboard",
		"const id=sys.call('clip.put',0,'clipboard-e2e');\n"
		"sys.call('clip.reload');\n"
		"check(sys.call('clip.text',id)==='clipboard-e2e','the history is saved');\n",NULL},
	{"busmgr",
		"const search=dir=>{for(const row of sys.call('busm.rows','Reprobe',dir).rows){\n"
		"  const found=row.type==='folder'?search(row.path):row.name==='Reprobe'||row.member==='Reprobe'?row:null;\n"
		"  if(found)return found;}return null;};\n"
		"const method=search('/');\n"
		"check(method,'the bus is listed');\n"
		/*
		 * The group opens the method and nothing more: the kernel leaves the devices to
		 * CAP_SYS_ADMIN. Only a caller the method admits hears what is wrong with an argument.
		 */
		"check(sys.call('busm.call',method.path,'Reprobe','integer','1').accepted,'the call is sent');\n"
		"let state={callPending:true};\n"
		"for(let i=0;i<200&&state.callPending;i++){await turn(50);state=sys.call('busm.sync');}\n"
		"check(!state.callPending&&Math.abs(state.callStatus)===22,'a control method is admitted: '+state.callStatus);\n"
		"openCall(method.path,'Reprobe');\n"
		"setArgumentType('none');\n"
		"doCall();\n"
		"for(let i=0;i<200&&ui.text(callResult)===T('Calling...');i++)await turn(50);\n"
		"check(Math.abs(sys.call('busm.sync').callStatus)===13&&ui.text(callResult)==='Method failed: Permission denied',\n"
		"  'the refusal of the kernel is shown: '+ui.text(callResult));\n",
		NULL},
	{"mount-manager",
		"const target='/mnt/mount-manager-e2e-real',shown=()=>JSON.stringify(sys.call('mnt.list',true)).includes(target);\n"
		"let error=0;\n"
		"try{sys.call('mnt.umount','/mnt/mount-manager-e2e-missing');}catch(e){error=e.errno;}\n"
		"check(error===2,'nothing is mounted there: '+error);\n"
		"sys.call('mnt.ramdisk',target,'1M');\n"
		"check(shown(),'a RAM disk is mounted');\n"
		"sys.call('mnt.umount',target);\n"
		"check(!shown(),'and unmounted');\n",NULL},
	{"file-manager",
		"check(sys.call('e2e.call','/system/mount','Unmount',{target:'/mnt/file-manager-e2e-missing'})===-2,\n"
		"  'the mount broker admits the file manager');\n",NULL},
	{"emulated-input",
		"const state=sys.call('emu.status');\n"
		"check(state.ready||state.error_text==='No such device','the keyboard opens, where there is one: '+state.error_text);\n"
		"if(state.ready)sys.call('emu.press_key',30);\n",NULL},
	{"uefi-dxe-load",
		"check(Array.isArray(sys.call('dxe.runtimes')),'the UEFI runtimes are listed');\n",NULL},
	{"terminal",
		/* Typed at the shell: ". /tmp/te" and Enter. */
		"check(sys.call('term.startup',[]).running===true,'the shell is started');\n"
		"for(const code of [52,57,53,20,50,25,53,20,18,28])sys.call('e2e.press',code);\n",
		"mkdir -p /tmp/terminal-e2e-mount && mount -t tmpfs tmpfs /tmp/terminal-e2e-mount && "
		"umount /tmp/terminal-e2e-mount && echo mounted >" APP_E2E_TERMINAL "\n"},
	{"confmgr",
		"check(sys.call('cfg.rows','/network','','').rows.some(row=>row.path==='/network/config'),\n"
		"  'the network settings are listed');\n"
		"check(typeof sys.call('cfg.get','/desktop/shell/theme')==='string','a setting is read');\n",NULL},
};

typedef struct package_report{
	bool done,groups_exact;
	uid_t uid;
	gid_t gid;
	uint64_t caps;
	uint32_t wanted;
	char error[256];
}package_report;

/* The kernel says who called: its user, groups and capabilities are not the application's word. */
static int32_t package_done(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	package_report*report=opaque;
	uint32_t ids[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	size_t count=gui_desktop_entry_group_ids(report->wanted,ids,GUI_DESKTOP_ENTRY_GROUPS_MAX);
	const char*error=ipcbus_view_string(msg->value,NULL);
	(void)bus;(void)call;
	report->uid=msg->uid;
	report->gid=msg->gid;
	report->caps=msg->caps;
	report->groups_exact=ipcbus_peer_in_group(msg,WINDOW_GUI_CLIENT_GID);
	for(size_t i=0;i<count;i++)if(!ipcbus_peer_in_group(msg,(gid_t)ids[i]))report->groups_exact=false;
	for(uint32_t i=0;i<msg->ngroups;i++){
		bool wanted=msg->groups[i]==WINDOW_GUI_CLIENT_GID||msg->groups[i]==msg->gid;
		for(size_t at=0;at<count;at++)if(msg->groups[i]==(gid_t)ids[at])wanted=true;
		if(!wanted)report->groups_exact=false;
	}
	(void)snprintf(report->error,sizeof(report->error),"%s",error?error:"no answer");
	report->done=true;
	return 0;
}

static int package_run(char*const args[]){
	int status;
	pid_t child=fork();
	if(!child){
		execv(args[0],args);
		_exit(127);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)?WEXITSTATUS(status):-1;
}

/*
 * Only an application of the desktop session may open a window, so the packages need
 * the session, past its boot menu.
 */
static bool package_desktop_start(void){
	return !package_run((char*const[]){"/bin/sh","-c",
		"esysctl start desktop-session && "
		"busctl --timeout 30000 wait /desktop/session Continue && "
		"busctl call /desktop/session Continue >/dev/null && "
		"busctl --timeout 30000 wait /desktop/wm/0 AttachShell && "
		"busctl --timeout 30000 wait /system/portal List",NULL});
}

static void package_stop(const char*id){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	int bus=ipcbus_create();
	if(bus>=0&&args&&ipcbus_value_set(args,"id",ipcbus_value_string(id))==0&&
		ipcbus_value_set(args,"force",ipcbus_value_bool(true))==0)
		(void)ipcbus_call_method(bus,PKGD_PATH,"Stop",args,&reply);
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	if(bus>=0)ipcbus_destroy(bus);
}

/* pkgd knows a user of its own by the package that runs as it. */
static bool package_owns(uid_t uid,const char*id){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	const char*owner;
	int bus=ipcbus_create();
	bool owns=false;
	if(bus>=0&&args&&ipcbus_value_set(args,"uid",ipcbus_value_int(uid))==0&&
		ipcbus_call_method(bus,PKGD_PATH,"QueryIdentity",args,&reply)==0&&!reply.status){
		owner=ipcbus_view_string(ipcbus_view_get(reply.value,"id"),NULL);
		owns=owner&&!strcmp(owner,id);
	}
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	if(bus>=0)ipcbus_destroy(bus);
	return owns;
}

static bool terminal_mounted(int bus){
	struct stat st;
	for(unsigned i=0;i<100;i++){
		if(!stat(APP_E2E_TERMINAL,&st))return st.st_uid==WINDOW_SESSION_APP_UID;
		(void)ipcbus_poll(bus,100);
	}
	return false;
}

/* Launches a shipped package through the session and judges who it was and what it could do. */
static bool test_package(int bus,const char*name){
	static package_report report;
	static int method=-1;
	static int desktop=-1;
	char id[128],path[192],script[4096];
	size_t at=0,operation=0;
	uint64_t caps;
	bool identity,ok=false;
	while(at<sizeof(expected)/sizeof(*expected)&&strcmp(expected[at].id,name))at++;
	while(operation<sizeof(package_operations)/sizeof(*package_operations)&&
		strcmp(package_operations[operation].id,name))operation++;
	if(at==sizeof(expected)/sizeof(*expected)||
		operation==sizeof(package_operations)/sizeof(*package_operations))return false;
	if(desktop<0&&!(desktop=package_desktop_start()))printf("the desktop session does not start\n");
	if(!desktop)return false;
	report=(package_report){.wanted=expected[at].groups};
	snprintf(id,sizeof(id),"org.auxiliaryos.%s",name);
	snprintf(path,sizeof(path),APP_E2E_SCRIPTS "/%s.js",id);
	if(snprintf(script,sizeof(script),"(async function(check,turn){\n%s})("
		"(ok,text)=>{if(!ok)throw new Error(text);},"
		"ms=>new Promise(next=>sys.call('timer.after',ms||20,()=>next())))"
		".then(()=>'',error=>String(error&&error.message||error)||'failed')"
		".then(text=>sys.call('e2e.call','" APP_E2E_REPORT "','Done',text));\n",
		package_operations[operation].script)>=(int)sizeof(script)||
		(mkdir(APP_E2E_SCRIPTS,0755)<0&&errno!=EEXIST)||chmod(APP_E2E_SCRIPTS,0755)<0||
		write_file(path,script)<0||chmod(path,0644)<0||
		(package_operations[operation].command&&
			write_file(APP_E2E_COMMAND,package_operations[operation].command)<0)||
		(method<0&&(method=ipcbus_create_method_mode(bus,APP_E2E_REPORT,"Done",0555,package_done,&report))<0)){
		printf("%s: prepare: %s\n",id,strerror(errno));
		return false;
	}
	/* It says why it could not. */
	if(package_run((char*const[]){"/kifs/bin/desktop-test-shell","--launch",id,NULL}))goto done;
	for(unsigned i=0;i<300&&!report.done;i++)if(ipcbus_poll(bus,100)<0&&errno!=EINTR)break;
	if(!report.done){printf("%s: no report\n",id);goto done;}
	caps=expected[at].capabilities;
	identity=expected[at].session?
		report.uid==WINDOW_SESSION_APP_UID&&report.gid==WINDOW_GUI_CLIENT_GID:
		report.uid!=WINDOW_SESSION_APP_UID&&report.gid==(gid_t)report.uid&&package_owns(report.uid,id);
	ok=identity&&report.groups_exact&&report.caps==caps&&!report.error[0]&&
		(!package_operations[operation].command||terminal_mounted(bus));
	printf("app package e2e: %s uid=%u gid=%u caps=%llx identity=%d groups=%d operation=%s\n",id,
		(unsigned)report.uid,(unsigned)report.gid,(unsigned long long)report.caps,identity,
		report.groups_exact,ok?"done":report.error[0]?report.error:"unconfirmed");
done:
	package_stop(id);
	(void)unlink(path);
	return ok;
}

static void test_shipped_entries(void){
	desktop_shell_launcher_apps apps={0};
	char path[GUI_DESKTOP_ENTRY_PATH_MAX];
	for(size_t i=0;i<sizeof(expected)/sizeof(*expected);i++){
		desktop_shell_launcher_app*found=NULL;
		if(shipped_as_package(expected[i].id))continue;
		snprintf(path,sizeof(path),"%s/%s.desktop",
			DESKTOP_SHELL_APPLICATIONS_DIR,expected[i].id);
		check(!desktop_shell_launcher_apps_load(&apps,path),
			"every privileged shipped entry parses");
		for(size_t j=0;j<apps.count;j++)
			if(!strcmp(apps.items[j].id,expected[i].id)){found=&apps.items[j];break;}
		if(!found||!found->system||found->capabilities!=expected[i].capabilities||
			found->groups!=expected[i].groups){
			printf("FAIL: grant mismatch %s caps=%llx/%llx groups=%x/%x\n",
				expected[i].id,(unsigned long long)(found?found->capabilities:0),
				(unsigned long long)expected[i].capabilities,found?found->groups:0,
				expected[i].groups);
			failures++;
		}
	}
	for(size_t i=0;i<apps.count;i++)
		if(!apps.items[i].system)
			check(!apps.items[i].capabilities&&!apps.items[i].groups,
				"non-system entries receive no privileged grants");
	desktop_shell_launcher_apps_clear(&apps);
}

static int app_e2e_boot_group_denied(void){
	pid_t child=fork();
	int status=0;
	if(child==0){
		ipcbus_value*args=ipcbus_value_map();
		ipcbus_result reply={0};
		int bus,result=-1;
		if(desktop_shell_app_principal(0,BOOT_GROUP)<0||!args||
			ipcbus_value_set(args,"kernel",ipcbus_value_string(
				"/tmp/boot-linux-e2e-kernel"))<0||
			ipcbus_value_set(args,"initrd",ipcbus_value_string(
				"/tmp/boot-linux-e2e-initrd"))<0||
			ipcbus_value_set(args,"dtb",ipcbus_value_string(
				"/tmp/boot-linux-e2e.dtb"))<0||
			ipcbus_value_set(args,"commandline",ipcbus_value_string(
				"init=/bin/sh"))<0||
			ipcbus_value_set(args,"use_initrd",ipcbus_value_bool(true))<0||
			ipcbus_value_set(args,"use_dtb",ipcbus_value_bool(true))<0||
			(bus=ipcbus_create())<0)goto done;
		if(ipcbus_call_method(bus,"/system/bootmgr","BootLinux",args,&reply)<0)
			result=-errno;
		else result=reply.status;
		ipcbus_result_release(bus,&reply);
		ipcbus_destroy(bus);
	done:
		ipcbus_value_free(args);
		_exit(result==-EACCES?0:1);
	}
	if(child<=0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return 1;
	return WEXITSTATUS(status);
}

static void test_real_apps(void){
	static const struct{const char*id,*path;}apps[]={
		{"settings","/kifs/bin/settings"},
		{"acpi","/kifs/bin/acpi"},
		{"bootmenu","/kifs/bin/bootmenu"},
		{"boot-linux","/kifs/bin/boot-linux"},
		{"log-viewer","/kifs/bin/log-viewer"},
		{"clipboard","/kifs/bin/clipboard"},
		{"busmgr","/kifs/bin/busmgr"},
		{"mount-manager","/kifs/bin/mount-manager"},
		{"file-manager","/kifs/bin/file-manager"},
		{"emulated-input","/kifs/bin/emulated-input"},
		{"uefi-dxe-load","/kifs/bin/uefi-dxe-load"},
		{"terminal","/kifs/bin/terminal"},
		{"confmgr","/kifs/bin/confmgr"},
	};
	check(!app_e2e_backlight_setup(),
		"create a group-owned brightness attribute for the Settings operation");
	if(failures){app_e2e_backlight_cleanup();return;}
	check(!setenv("AUXILIARYOS_APP_E2E_BACKLIGHT_DIR",APP_E2E_BACKLIGHT,1),
		"pass the brightness fixture through the shell launch");
	if(failures){app_e2e_backlight_cleanup();return;}
	{
		int bus=ipcbus_create();
		check(bus>=0&&
			app_e2e_network_metadata(bus,"GetGroup","/network",
				AUX_CONFIG_READ_GID)&&
			app_e2e_network_metadata(bus,"GetMode","/network",0750)&&
			app_e2e_network_metadata(bus,"GetGroup","/network/config",
				AUX_CONFIG_READ_GID)&&
			app_e2e_network_metadata(bus,"GetMode","/network/config",0750),
			"netd leaves config-read metadata on the network tree");
		if(bus>=0)ipcbus_destroy(bus);
	}
	{
		int bus=ipcbus_create();
		check(bus>=0&&app_e2e_dvfs_setup(bus)==0&&
			!setenv("AUXILIARYOS_APP_E2E_DVFS_ROOT",APP_E2E_DVFS_ROOT,1),
			"publish a writable DVFS fixture for the Settings operation");
		if(bus<0||failures){if(bus>=0)ipcbus_destroy(bus);return;}
		arm64_image_header dtb_kernel={
			.image_size=sizeof(dtb_kernel),.flags=UINT64_C(1)<<63,
			.magic=ARM64_IMAGE_MAGIC,
		};
		check(!write_file(APP_E2E_BOOT_KERNEL,"not a Linux image\n")&&
			!write_file(APP_E2E_BOOT_ROOT,"root-only image\n")&&
			!write_bytes(APP_E2E_BOOT_DTB_KERNEL,&dtb_kernel,sizeof(dtb_kernel))&&
			!chown(APP_E2E_BOOT_KERNEL,WINDOW_SESSION_APP_UID,WINDOW_GUI_CLIENT_GID)&&
			!chown(APP_E2E_BOOT_DTB_KERNEL,WINDOW_SESSION_APP_UID,WINDOW_GUI_CLIENT_GID)&&
			!chmod(APP_E2E_BOOT_KERNEL,0600)&&
			!chmod(APP_E2E_BOOT_ROOT,0600)&&
			!chmod(APP_E2E_BOOT_DTB_KERNEL,0600)&&
			!setenv("AUXILIARYOS_APP_E2E_BOOT_KERNEL",APP_E2E_BOOT_KERNEL,1)&&
			!setenv("AUXILIARYOS_APP_E2E_BOOT_ROOT",APP_E2E_BOOT_ROOT,1)&&
			!setenv("AUXILIARYOS_APP_E2E_BOOT_DTB_KERNEL",APP_E2E_BOOT_DTB_KERNEL,1)&&
			!setenv("AUXILIARYOS_APP_E2E_BOOT_DTB","/smbios-test.dtb",1),
			"publish credential-sensitive BootLinux fixtures");
		if(failures){ipcbus_destroy(bus);return;}
		check(app_e2e_terminal_without_caps()==0,
			"a non-shell uid cannot gain terminal capabilities by exec");
		check(app_e2e_boot_group_denied()==0,
			"the boot group cannot invoke arbitrary BootLinux paths");
		for(size_t i=0;i<sizeof(apps)/sizeof(*apps);i++){
			int status=0;
			if(shipped_as_package(apps[i].id)){
				check(test_package(bus,apps[i].id),
					"a shipped package completes its privileged operation through pkgd");
				continue;
			}
			pid_t child=fork();
			if(child==0){
				char*const args[]={"desktop-shell","--test-launch",
					(char*)apps[i].path,NULL};
				if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,"desktop-app-e2e",0,0)<0)_exit(125);
				execv("/kifs/bin/desktop-shell",args);_exit(126);
			}
			check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
				WEXITSTATUS(status)==0,
				"a shipped app completes its privileged operation through desktop-shell");
			if(child<=0||!WIFEXITED(status)||WEXITSTATUS(status))
				printf("desktop app e2e failed: %s\n",apps[i].id);
		}
		(void)unsetenv("AUXILIARYOS_APP_E2E_DVFS_ROOT");
		(void)unsetenv("AUXILIARYOS_APP_E2E_BOOT_KERNEL");
		(void)unsetenv("AUXILIARYOS_APP_E2E_BOOT_ROOT");
		(void)unsetenv("AUXILIARYOS_APP_E2E_BOOT_DTB_KERNEL");
		(void)unsetenv("AUXILIARYOS_APP_E2E_BOOT_DTB");
		(void)unlink(APP_E2E_BOOT_KERNEL);
		(void)unlink(APP_E2E_BOOT_ROOT);
		(void)unlink(APP_E2E_BOOT_DTB_KERNEL);
		(void)unlink(APP_E2E_BOOT_DTB);
		(void)unlink(APP_E2E_COMMAND);
		(void)unlink(APP_E2E_TERMINAL);
		(void)rmdir(APP_E2E_SCRIPTS);
		ipcbus_destroy(bus);
	}
	(void)unsetenv("AUXILIARYOS_APP_E2E_BACKLIGHT_DIR");
	app_e2e_backlight_cleanup();
}

/*
 * The mount manager takes the Android PIN: started dumpable with room for a
 * core file, it must drop both itself, whoever launches it.
 */
static void test_mount_manager_secret(void){
	int status=0;
	pid_t child=fork();
	if(child==0){
		struct rlimit core={0,0};
		char*const args[]={"mount-manager",NULL};
		/* An exec with unchanged credentials leaves it dumpable anyway; this only makes sure of it. */
		(void)prctl(PR_SET_DUMPABLE,1UL,0UL,0UL,0UL);
		/* Room for a core file where the hard limit allows one; a zero hard limit cannot be raised. */
		if(!getrlimit(RLIMIT_CORE,&core)&&core.rlim_max){
			core.rlim_cur=core.rlim_max;
			if(setrlimit(RLIMIT_CORE,&core)<0)_exit(125);
		}
		if(setenv("AUXILIARYOS_MOUNT_MANAGER_PROBE","1",1)<0)_exit(123);
		execv("/kifs/bin/mount-manager",args);
		_exit(126);
	}
	bool ok=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
	if(!ok)printf("mount-manager probe: status 0x%x\n",status);
	check(ok,"the mount manager is not dumpable and has no core limit before it takes a PIN");
}

static bool desktop_app_e2e_requested(void){
	static char text[4096];
	int fd=open("/proc/cmdline",O_RDONLY|O_CLOEXEC);
	ssize_t length;
	if(fd<0)return false;
	length=read(fd,text,sizeof(text)-1U);close(fd);
	if(length<=0)return false;
	text[length]=0;
	return strstr(text,"desktop_app_e2e=1")!=NULL;
}

int main(int argc,char**argv){
	int ready[2],status=0;
	char byte=0;
	pid_t server=-1;
	if(argc==4&&!strcmp(argv[1],"--probe"))
		return probe(strtoull(argv[2],NULL,10),(uint32_t)strtoul(argv[3],NULL,10));
	if(argc==4&&!strcmp(argv[1],"--hold"))
		return app_identity_hold(atoi(argv[2]),atoi(argv[3]));
	self=argv[0];
	test_program_names();
	test_entries();
	test_shipped_entries();
	if((argc==2&&!strcmp(argv[1],"--service-e2e"))||desktop_app_e2e_requested()){
		test_real_apps();
		test_mount_manager_secret();
	}
	check(run_app(NET_ADMIN,0)==0,
		"a granted app keeps only CAP_NET_ADMIN, as uid 989 under NO_NEW_PRIVS, across exec");
	check(run_app(0,0)==0,"an ordinary app keeps no capability and no group across exec");
	check(run_app(0,BOOT_GROUP)==0,"an app granted the boot group keeps only that group across exec");
	check(test_app_ptrace_isolation(),
		"an installed app cannot write a granted app through process_vm_writev");
	failures+=app_identity_selftest(self);
	check(run_app(SYS_BOOT,0)==0,
		"the boot menu app principal keeps only CAP_SYS_BOOT across exec");
	fflush(stdout);
	/* A service that answers whether the kernel stamped CAP_NET_ADMIN on the call. */
	if(pipe(ready)==0&&(server=fork())==0){
		int bus=ipcbus_create(),method=-1,group=-1;
		(void)close(ready[0]);
		if(bus>=0)method=ipcbus_create_method(bus,PROBE_PATH,"Probe",peer_caps,NULL);
		if(bus>=0)group=ipcbus_create_method(bus,PROBE_PATH,"Group",group_probe,NULL);
		if(method<0||ipcbus_chmod(method,0555)<0||group<0||
			ipcbus_chown(group,(uid_t)-1,AUX_EFI_BOOT_GID)<0||ipcbus_chmod(group,0710)<0||
			write(ready[1],"1",1)!=1)_exit(1);
		for(;;)if(ipcbus_poll(bus,1000)<0)_exit(0);
	}
	if(server>0)(void)close(ready[1]);
	check(server>0&&read(ready[0],&byte,1)==1,"publish a probe method");
	if(server>0){
		check(call_as_app(NET_ADMIN,0,"Probe")==0,"the bus sees CAP_NET_ADMIN on a granted app's call");
		check(call_as_app(0,0,"Probe")==1,"the bus sees no CAP_NET_ADMIN on an ordinary app's call");
		check(call_as_app(0,BOOT_GROUP,"Group")==0,"an app granted the boot group may call a boot group method");
		check(call_as_app(0,0,"Group")==4,"an ordinary app may not call a boot group method");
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
