/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../app-principal.h"
#include"../launcher-apps.h"
#include<aux/efi.h>
#include<aux/permissions.h>
#include<aux-log.h>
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
#define BOOT_GROUP UINT32_C(1)
#define ACPI_GROUP (UINT32_C(1)<<3)
#define MOUNT_GROUP (UINT32_C(1)<<4)
#define INPUT_GROUP (UINT32_C(1)<<5)
#define SETTINGS_GROUP (UINT32_C(1)<<6)
#define PROBE_PATH "/test/desktop-shell-principal"
#define APP_E2E_BACKLIGHT "/tmp/app-e2e-backlight"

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
static int probe(uint64_t want,uint32_t groups){
	uint32_t expected[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	gid_t held[GUI_DESKTOP_ENTRY_GROUPS_MAX+1U];
	size_t count=gui_desktop_entry_group_ids(groups,expected,GUI_DESKTOP_ENTRY_GROUPS_MAX);
	int got=getgroups(GUI_DESKTOP_ENTRY_GROUPS_MAX+1U,held);
	if(getuid()!=WINDOW_SESSION_APP_UID||effective_caps()!=want||
		prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1||got<0||(size_t)got!=count)
		return 1;
	for(unsigned cap=0;cap<64;cap++)
		if(prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_IS_SET,cap,0,0)>0)return 1;
	for(size_t index=0;index<count;index++)
		if(held[index]!=(gid_t)expected[index])return 1;
	return 0;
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
	char held[16];
	int status=0;
	pid_t child;
	snprintf(held,sizeof(held),"%u",groups);
	fflush(stdout);
	if((child=fork())==0){
		if(desktop_shell_app_principal(granted,groups)<0||
			getuid()!=WINDOW_SESSION_APP_UID||effective_caps()!=granted||
			prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1)_exit(2);
		for(unsigned cap=0;cap<64;cap++)
			if(prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_IS_SET,cap,0,0)>0)_exit(2);
		/* Non-ambient grants are intentionally gone after this exec. */
		char*argv[]={(char*)self,"--probe","0",held,NULL};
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
	errno=0;
	check(gui_desktop_entry_parse(&entry,wheel,sizeof(wheel)-1U,"booter")<0&&errno==EINVAL,
		"a desktop entry asking for any other group is rejected");
	check(gui_desktop_entry_parse(&entry,twice,sizeof(twice)-1U,"booter")<0,
		"a desktop entry declares its groups once");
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

static void test_shipped_entries(void){
	const struct{
		const char*id;
		uint64_t capabilities;
		uint32_t groups;
	} expected[]={
		{"settings",NET_ADMIN|(UINT64_C(1)<<CAP_SYSLOG),
			(UINT32_C(1)<<1)|(UINT32_C(1)<<2)|SETTINGS_GROUP},
		{"log-viewer",UINT64_C(1)<<CAP_SYSLOG,0},
		{"bootmenu",0,UINT32_C(1)},
		{"uefi-dxe-load",0,UINT32_C(1)},
		{"mount-manager",0,UINT32_C(1)<<4},
		{"busmgr",0,0},
		{"acpi",0,UINT32_C(1)<<3},
		{"emulated-input",0,INPUT_GROUP},
		{"file-manager",0,MOUNT_GROUP},
		{"terminal",UINT64_C(1)<<CAP_SYS_ADMIN,0},
	};
	desktop_shell_launcher_apps apps={0};
	char path[GUI_DESKTOP_ENTRY_PATH_MAX];
	for(size_t i=0;i<sizeof(expected)/sizeof(*expected);i++){
		desktop_shell_launcher_app*found=NULL;
		snprintf(path,sizeof(path),"%s/%s.desktop",
			DESKTOP_SHELL_APPLICATIONS_DIR,expected[i].id);
		check(!desktop_shell_launcher_apps_load(&apps,path),
			"every privileged shipped entry parses");
		for(size_t j=0;j<apps.count;j++)
			if(!strcmp(apps.items[j].id,expected[i].id)){found=&apps.items[j];break;}
		check(found&&found->system&&found->capabilities==expected[i].capabilities&&
			found->groups==expected[i].groups,
			"shipped entries keep only their declared grants");
	}
	for(size_t i=0;i<apps.count;i++)
		if(!apps.items[i].system)
			check(!apps.items[i].capabilities&&!apps.items[i].groups,
				"non-system entries receive no privileged grants");
	desktop_shell_launcher_apps_clear(&apps);
}

typedef struct app_e2e_property_policy{
	uint32_t capability;
	gid_t group;
}app_e2e_property_policy;

static app_e2e_property_policy app_e2e_policies[12];
static size_t app_e2e_policy_count;

static int32_t app_e2e_property_set(
	int bus,int property,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	app_e2e_property_policy*policy=opaque;
	(void)bus;(void)property;
	if(!call)return 0;
	if((policy->capability&&!ipcbus_peer_capable(message,policy->capability))||
		(policy->group&&!ipcbus_peer_in_group(message,policy->group)))return -EACCES;
	return 0;
}

static int app_e2e_property(
	int bus,const char*path,const char*name,const ipcbus_value*value,
	uint32_t flags,gid_t group,uint32_t mode,uint32_t capability
){
	app_e2e_property_policy*policy=NULL;
	int property;
	if(flags&IPCBUS_PROP_REVIEW){
		if(app_e2e_policy_count==sizeof(app_e2e_policies)/sizeof(*app_e2e_policies)){
			errno=ENOSPC;return -1;
		}
		policy=&app_e2e_policies[app_e2e_policy_count++];
		*policy=(app_e2e_property_policy){.capability=capability,.group=group};
	}
	property=ipcbus_create_property(bus,path,name,flags,value,
		policy?app_e2e_property_set:NULL,policy);
	if(property<0)return -1;
	if((group&&ipcbus_chown(property,(uid_t)-1,group)<0)||
		ipcbus_chmod(property,mode)<0){
		int saved=errno;
		ipcbus_close(property);
		errno=saved;
		return -1;
	}
	return property;
}

static int32_t app_e2e_boot(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque
){
	(void)bus;(void)call;(void)message;(void)opaque;
	return -ENOENT;
}

static int32_t app_e2e_unmount(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque
){
	(void)bus;(void)call;(void)message;(void)opaque;
	return -ENOENT;
}

static void app_e2e_log_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static void app_e2e_log_string(ipcbus_writer*writer,const char*key,const char*value){
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

static int32_t app_e2e_log_read(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque
){
	ipcbus_writer writer;
	int64_t cursor=0;
	(void)bus;(void)opaque;
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"cursor"),&cursor);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	app_e2e_log_int(&writer,"cursor",1);
	app_e2e_log_int(&writer,"epoch",1);
	app_e2e_log_int(&writer,"lost",0);
	ipcbus_write_key(&writer,"records");
	ipcbus_write_array_begin(&writer);
	if(cursor<1){
		ipcbus_write_map_begin(&writer);
		app_e2e_log_int(&writer,"seq",1);
		app_e2e_log_int(&writer,"time",1000000);
		app_e2e_log_int(&writer,"level",AUX_LOG_INFO);
		app_e2e_log_string(&writer,"tag","app-e2e");
		app_e2e_log_string(&writer,"message","credentialed log read");
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int result=writer.error?-writer.error:ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int32_t app_e2e_config(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	const char*name=opaque;
	const char*path=ipcbus_view_string(ipcbus_view_get(message->value,"path"),NULL);
	ipcbus_value*value;
	int result;
	(void)bus;
	if(!strcmp(name,"Get")){
		if(!path||strcmp(path,"/desktop/shell"))return -ENOENT;
		value=ipcbus_value_map();
		if(!value||ipcbus_value_set(value,"mode",ipcbus_value_string("auto"))<0||
			ipcbus_value_set(value,"theme",ipcbus_value_string("dark"))<0||
			ipcbus_value_set(value,"theme_pack",ipcbus_value_string("material3-dark"))<0||
			ipcbus_value_set(value,"nav",ipcbus_value_string("buttons"))<0||
			ipcbus_value_set(value,"gesture_sensitivity",ipcbus_value_int(1))<0||
			ipcbus_value_set(value,"gesture_edge_width_dp",ipcbus_value_int(24))<0||
			ipcbus_value_set(value,"gesture_handle_visible",ipcbus_value_bool(true))<0||
			ipcbus_value_set(value,"gesture_immersive",ipcbus_value_bool(false))<0||
			ipcbus_value_set(value,"wallpaper",ipcbus_value_string("auto"))<0||
			ipcbus_value_set(value,"dpi",ipcbus_value_int(0))<0||
			ipcbus_value_set(value,"cutout_x",ipcbus_value_int(0))<0||
			ipcbus_value_set(value,"cutout_y",ipcbus_value_int(0))<0||
			ipcbus_value_set(value,"cutout_w",ipcbus_value_int(0))<0||
			ipcbus_value_set(value,"cutout_h",ipcbus_value_int(0))<0||
			ipcbus_value_set(value,"rotation_locked",ipcbus_value_bool(false))<0||
			ipcbus_value_set(value,"lock_enabled",ipcbus_value_bool(false))<0||
			ipcbus_value_set(value,"lock_pin_hash",ipcbus_value_string(""))<0||
			ipcbus_value_set(value,"idle_lock_sec",ipcbus_value_int(60))<0||
			ipcbus_value_set(value,"language",ipcbus_value_string("en"))<0||
			ipcbus_value_set(value,"brightness",ipcbus_value_int(100))<0||
			ipcbus_value_set(value,"pointer_speed",ipcbus_value_int(100))<0){
			ipcbus_value_free(value);return -ENOMEM;
		}
		result=ipcbus_reply(call,0,value);
		ipcbus_value_free(value);
		return result<0?-errno:0;
	}
	if(!strcmp(name,"MigrationPending")){
		value=ipcbus_value_bool(false);
		if(!value)return -ENOMEM;
		result=ipcbus_reply(call,0,value);
		ipcbus_value_free(value);
		return result<0?-errno:0;
	}
	return ipcbus_reply(call,0,NULL)<0?-errno:0;
}

static int app_e2e_mock_services(void){
	int bus=ipcbus_create(),method,property,result=-1;
	ipcbus_value*value=NULL,*entries=NULL;
	static const char*const log_names[]={"Level","ConsoleLevel","Capacity","Size"};
	static const int64_t log_values[]={6,4,128,1};
	if(bus<0)return -1;
	app_e2e_policy_count=0;
	for(size_t i=0;i<sizeof(log_names)/sizeof(*log_names);i++){
		value=ipcbus_value_int(log_values[i]);
		if(!value)goto done;
		property=app_e2e_property(bus,"/system/log",log_names[i],value,
			i<2?IPCBUS_PROP_REVIEW:IPCBUS_PROP_READONLY,0,
			i<2?0666:0444,i<2?CAP_SYSLOG:0);
		ipcbus_value_free(value);value=NULL;
		if(property<0)goto done;
	}
	if(ipcbus_create_method(bus,"/system/log","Read",app_e2e_log_read,NULL)<0)
		goto done;
	for(size_t i=0;i<3;i++){
		static const char*const names[]={"Get","Set","MigrationPending"};
		const char*path=i==2?"/system/secrets":"/system/config";
		method=ipcbus_create_method(bus,path,names[i],app_e2e_config,(void*)names[i]);
		if(method<0||ipcbus_chown(method,(uid_t)-1,AUX_SETTINGS_GID)<0||
			ipcbus_chmod(method,0660)<0)goto done;
	}
	value=ipcbus_value_string("performance");
	if(!value)goto done;
	property=app_e2e_property(bus,"/system/cpufreq/policy0","Governor",value,
		IPCBUS_PROP_REVIEW,AUX_DVFS_GID,0660,0);
	ipcbus_value_free(value);value=NULL;
	if(property<0)goto done;
	value=ipcbus_value_string("performance schedutil");
	if(!value)goto done;
	property=app_e2e_property(bus,"/system/cpufreq/policy0","AvailableGovernors",
		value,IPCBUS_PROP_READONLY,0,0444,0);
	ipcbus_value_free(value);value=NULL;
	if(property<0)goto done;
	for(size_t i=0;i<3;i++){
		static const char*const names[]={"MinFreq","MaxFreq","CurFreq"};
		static const int64_t values[]={300000,2000000,1000000};
		value=ipcbus_value_int(values[i]);
		if(!value)goto done;
		property=app_e2e_property(bus,"/system/cpufreq/policy0",names[i],value,
			IPCBUS_PROP_READONLY,0,0444,0);
		ipcbus_value_free(value);value=NULL;
		if(property<0)goto done;
	}
	entries=ipcbus_value_array();
	value=ipcbus_value_map();
	if(!entries||!value||ipcbus_value_set(value,"generation",ipcbus_value_int(1))<0||
		ipcbus_value_set(value,"entries",entries)<0)goto done;
	entries=NULL;
	property=app_e2e_property(bus,"/system/bootmgr","Entries",value,
		IPCBUS_PROP_READONLY,0,0444,0);
	ipcbus_value_free(value);value=NULL;
	if(property<0)goto done;
	method=ipcbus_create_method(bus,"/system/bootmgr","Boot",app_e2e_boot,NULL);
	if(method<0||ipcbus_chown(method,(uid_t)-1,AUX_EFI_BOOT_GID)<0||
		ipcbus_chmod(method,0710)<0)goto done;
	method=ipcbus_create_method(bus,"/system/mount","Unmount",app_e2e_unmount,NULL);
	if(method<0||ipcbus_chown(method,(uid_t)-1,AUX_MOUNT_GID)<0||
		ipcbus_chmod(method,0610)<0)goto done;
	result=bus;
done:
	ipcbus_value_free(entries);
	ipcbus_value_free(value);
	if(result<0){int saved=errno;ipcbus_destroy(bus);errno=saved;return -1;}
	return bus;
}

static pid_t app_e2e_service_start(void){
	int ready[2];
	pid_t child;
	char byte=0;
	if(pipe(ready)<0)return -1;
	if((child=fork())==0){
		int bus;
		close(ready[0]);
		if((bus=app_e2e_mock_services())<0||write(ready[1],"1",1)!=1)_exit(1);
		for(;;)if(ipcbus_poll(bus,1000)<0&&errno!=EINTR)_exit(0);
	}
	close(ready[1]);
	if(child<0||read(ready[0],&byte,1)!=1){
		if(child>0){(void)kill(child,SIGTERM);(void)waitpid(child,NULL,0);}
		close(ready[0]);errno=EIO;return -1;
	}
	/* The fixture bus owns only the service objects; keep it alive until all apps finish. */
	close(ready[0]);
	return child;
}

static int app_e2e_service_probe(void){
	int bus=ipcbus_create();
	ipcbus_result result={0};
	ipcbus_value*args=ipcbus_value_map();
	int ready;
	if(bus<0||!args)return -1;
	ready=ipcbus_call_method(bus,"/system/log","Read",args,&result)==0&&result.status==0;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	ipcbus_destroy(bus);
	return ready?0:-1;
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
	if(chown(brightness,0,AUX_BACKLIGHT_GID)<0||chmod(brightness,0664)<0)return -1;
	return 0;
}

static void test_real_apps(void){
	static const struct{const char*id,*path;}apps[]={
		{"settings","/kifs/bin/settings"},
		{"acpi","/kifs/bin/acpi"},
		{"bootmenu","/kifs/bin/bootmenu"},
		{"log-viewer","/kifs/bin/log-viewer"},
		{"busmgr","/kifs/bin/busmgr"},
		{"mount-manager","/kifs/bin/mount-manager"},
		{"file-manager","/kifs/bin/file-manager"},
		{"emulated-input","/kifs/bin/emulated-input"},
		{"uefi-dxe-load","/kifs/bin/uefi-dxe-load"},
		{"terminal","/kifs/bin/terminal"},
	};
	pid_t services=-1;
	services=app_e2e_service_start();
	check(services>0&&app_e2e_service_probe()==0&&app_e2e_backlight_setup()==0,
		"publish log, governor, boot and mount service fixtures plus a group-owned brightness attribute");
	if(services<=0||setenv("AUXILIARYOS_APP_E2E_BACKLIGHT_DIR",
		APP_E2E_BACKLIGHT,1)<0){
		if(services>0){(void)kill(services,SIGTERM);(void)waitpid(services,NULL,0);}
		return;
	}
	for(size_t i=0;i<sizeof(apps)/sizeof(*apps);i++){
		int status=0;
		pid_t child=fork();
		if(child==0){
			char*const args[]={"desktop-shell","--test-launch",
				(char*)apps[i].path,NULL};
			execv("/kifs/bin/desktop-shell",args);_exit(126);
		}
		check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0,
			"a shipped app completes its privileged operation through desktop-shell");
		if(child<=0||!WIFEXITED(status)||WEXITSTATUS(status))
			printf("desktop app e2e failed: %s\n",apps[i].id);
	}
	(void)unsetenv("AUXILIARYOS_APP_E2E_BACKLIGHT_DIR");
	(void)kill(services,SIGTERM);(void)waitpid(services,NULL,0);
	(void)unlink(APP_E2E_BACKLIGHT "/panel0/brightness");
	(void)unlink(APP_E2E_BACKLIGHT "/panel0/max_brightness");
	(void)rmdir(APP_E2E_BACKLIGHT "/panel0");
	(void)rmdir(APP_E2E_BACKLIGHT);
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
	self=argv[0];
	test_program_names();
	test_entries();
	test_shipped_entries();
	if(desktop_app_e2e_requested())test_real_apps();
	check(run_app(NET_ADMIN,0)==0,
		"a granted app keeps only CAP_NET_ADMIN, as uid 989 under NO_NEW_PRIVS, across exec");
	check(run_app(0,0)==0,"an ordinary app keeps no capability and no group across exec");
	check(run_app(0,BOOT_GROUP)==0,"an app granted the boot group keeps only that group across exec");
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
