/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<pkgd/builtin.h>
#include<pkgd/manifest.h>
#include<gui/app-principal.h>
#include<gui/task-context.h>
#include<gui/window-client.h>
#include"../pkgd.h"
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<http.h>
#include<ipcbus.h>
#include<pthread.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/window.h>
#include<poll.h>
#include<syscall.h>
#include<sys/syscall.h>
#include<task-role.h>
#include<time.h>
#include<tzdata.h>
#include<unistd.h>
#include<zip.h>

#define TEST_UID 1001U
#define TEST_GID 1001U
#define TEST_MOUNT "/var/lib/auxiliaryos/pkgd-mount-test"
static void broadcast_tests(void);
static void damaged_store_tests(void);
static void index_readback_tests(void);
static void session_application_store_tests(void);
#define BASE_MANIFEST \
	"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"name\":\"1\",\"code\":1}," \
	"\"minimumFramework\":1,\"desktopEntry\":\"/hello-world.desktop\"," \
	"\"label\":{\"default\":\"Hello\",\"localized\":{\"zh_CN\":\"你好\"}}," \
	"\"icon\":\"/assets/icon.svg\",\"runtime\":{\"kind\":\"script\",\"engine\":\"lua\"}," \
	"\"instances\":{\"supportsMultiple\":true}," \
	"\"shellPolicy\":{\"car\":{\"supported\":false,\"activities\":[]}}," \
	"\"permissions\":{\"uses\":[\"aux.permission.portal.files\"],\"declares\":[],\"bus\":[]}," \
	"\"activities\":[{\"id\":\"hello-world.main\",\"exported\":true,\"permission\":null," \
	"\"entry\":{\"view\":\"/apps/main.xml\",\"css\":\"/layouts/main.css\",\"script\":\"/src/main.lua\"}," \
	"\"launchMode\":\"standard\",\"stateSchema\":1," \
	"\"window\":{\"minimumDp\":{\"width\":240,\"height\":240}," \
	"\"preferredDp\":{\"width\":720,\"height\":600},\"resizable\":true," \
	"\"supportedTypes\":[\"Phone\",\"Tablet\",\"Desktop\"]," \
	"\"compatibility\":{\"policy\":\"letterbox\",\"sizeDp\":{\"width\":360,\"height\":640}}}," \
	"\"filters\":[{\"actions\":[\"org.auxiliaryos.intent.action.MAIN\"]," \
	"\"categories\":[\"org.auxiliaryos.intent.category.LAUNCHER\"],\"data\":[]}]}]," \
	"\"services\":[],\"receivers\":[]}"

typedef struct selftest_dirent{
	uint64_t inode,offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}selftest_dirent;

static unsigned checks,failures;
static void check(int ok,const char*message){checks++;if(!ok){failures++;printf("FAIL: %s\n",message);}}
static int child_exit(pid_t child);
#include "grants-page-cases.h"

static int security_set(const char*path,const ipcbus_value*value){
	int bus=ipcbus_create(),result=bus<0?-1:conf_set(bus,PKGD_SECURITY_NS,path,value);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static int authenticate_fixture(const char*name);

static void http_blocklist_tests(void){
	static const char*const urls[]={
		"http://100.64.0.1/",
		"http://198.18.0.1/",
		"http://192.0.0.1/",
		"http://[64:ff9b::0808:0808]/",
		"http://[64:ff9b::c0a8:101]/",
		"http://[64:ff9b:1::1]/",
		"http://[::ffff:0808:0808]/",
		"http://[2002:c0a8:0101::]/",
	};
	for(size_t i=0;i<sizeof(urls)/sizeof(*urls);i++){
		/* The address is read in a child, which a busy machine may run late. */
		http_request request={.url=urls[i],.timeout_ms=5000};
		http_response response={0};
		char message[160];
		errno=0;
		int result=http_perform(&request,&response);
		snprintf(message,sizeof(message),
			"HTTP rejects a private or special destination before connect: %s: %s",
			urls[i],result<0?strerror(errno):"answered");
		check(result<0&&errno==EACCES,message);
		http_response_free(&response);
	}
	{
		http_request request={.url="http://[2001:4860:4860::8888]/",.timeout_ms=100};
		http_response response={0};
		errno=0;
		int result=http_perform(&request,&response);
		check(result>=0||errno!=EACCES,
			"HTTP does not classify a legitimate IPv6 destination as private");
		http_response_free(&response);
	}
}

static bool security_setup(void){
	char signer[2048],apphost[2048],tzdata_pem[2048];
	ssize_t signer_length,apphost_length,tzdata_length;
	int fd=open("/tests/extpkg/fixtures/signer.pem",O_RDONLY|O_CLOEXEC);
	signer_length=fd<0?-1:read(fd,signer,sizeof(signer)-1);
	if(fd>=0)close(fd);
	fd=open("/tests/extpkg/fixtures/apphost.pem",O_RDONLY|O_CLOEXEC);
	apphost_length=fd<0?-1:read(fd,apphost,sizeof(apphost)-1);
	if(fd>=0)close(fd);
	fd=open("/tests/extpkg/fixtures/tzdata.pem",O_RDONLY|O_CLOEXEC);
	tzdata_length=fd<0?-1:read(fd,tzdata_pem,sizeof(tzdata_pem)-1);
	if(fd>=0)close(fd);
	if(signer_length<=0||tzdata_length<=0)return false;
	signer[signer_length]=0;
	if(apphost_length>0)apphost[apphost_length]=0;
	tzdata_pem[tzdata_length]=0;
	ipcbus_value*key=ipcbus_value_string(signer),*apphost_key=
		apphost_length>0?ipcbus_value_string(apphost):NULL;
	ipcbus_value*tzdata_key=ipcbus_value_string(tzdata_pem);
	ipcbus_value*allowed=ipcbus_value_bool(true);int bus=ipcbus_create();
	bool result=bus>=0&&pkgd_security_init(bus)==0&&key&&
		tzdata_key&&allowed&&
		conf_set(bus,PKGD_SECURITY_NS,"/keys/selftest",key)==0&&
		(!apphost_key||conf_set(bus,PKGD_SECURITY_NS,"/keys/apphost",apphost_key)==0)&&
		conf_set(bus,PKGD_SECURITY_NS,"/keys/tzdata",tzdata_key)==0&&
		conf_set(bus,PKGD_SECURITY_NS,"/installers/1001",allowed)==0;
	ipcbus_value_free(key);ipcbus_value_free(apphost_key);
	ipcbus_value_free(tzdata_key);ipcbus_value_free(allowed);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static bool confd_available(void){
	int bus=ipcbus_create();ipcbus_value*info=NULL;
	bool available=bus>=0&&conf_namespace_current(bus,&info)==0;
	ipcbus_value_free(info);if(bus>=0)ipcbus_destroy(bus);return available;
}

static bool namespace_exists(const char*name){
	int bus=ipcbus_create();ipcbus_value*info=NULL;
	bool exists=bus>=0&&conf_namespace_info(bus,name,&info)==0;
	ipcbus_value_free(info);if(bus>=0)ipcbus_destroy(bus);return exists;
}

static int namespace_owner(const char*name){
	int bus=ipcbus_create(),result=-1;ipcbus_value*info=NULL;int64_t owner;
	if(bus<0||conf_namespace_info(bus,name,&info)<0||
	   !ipcbus_value_as_int(ipcbus_value_get(info,"owner"),&owner))goto done;
	result=(int)owner;
done:
	ipcbus_value_free(info);if(bus>=0)ipcbus_destroy(bus);return result;
}

static int namespace_delete(const char*name){
	int bus=ipcbus_create(),result=bus<0?-1:conf_namespace_delete(bus,name);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static int namespace_create(const char*name,uid_t owner,gid_t gid){
	const char*parents[]={"system"};
	int bus=ipcbus_create(),result=bus<0?-1:conf_namespace_create(bus,name,owner,gid,0700,
		CONF_NAMESPACE_DEFAULT_QUOTA,parents,1,false);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static int namespace_settle(void){
	int bus=ipcbus_create(),result=bus<0?-1:pkgd_test_namespaces_settle(bus);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static int load(const char*path,pkgd_manifest*out){
	char hash[65];return pkgd_read_archive(path,out,hash);
}

static const char*fixture(const char*name){
	static char paths[4][512];
	static unsigned next;
	char*path=paths[next++%4];
	if(!access(name,R_OK))return name;
	snprintf(path,sizeof(paths[0]),"/tests/extpkg/fixtures/%s",name);
	return path;
}

static int authenticate_fixture(const char*name){
	struct stat st;void*data=NULL;int fd=open(fixture(name),O_RDONLY|O_CLOEXEC),bus=-1,result=-1;
	if(fd<0||fstat(fd,&st)<0||st.st_size<=0||st.st_size>PKGD_ARCHIVE_MAX)goto done;
	if(!(data=malloc((size_t)st.st_size))||read(fd,data,(size_t)st.st_size)!=st.st_size)goto done;
	if((bus=ipcbus_create())>=0)result=pkgd_archive_authenticate(bus,data,(size_t)st.st_size,NULL);
done:
	free(data);if(fd>=0)close(fd);if(bus>=0)ipcbus_destroy(bus);return result;
}

static void authenticity_tests(void){
	check(authenticate_fixture("hello-world.zip")==0,"trusted signature authenticates manifest and content");
	check(authenticate_fixture("unsigned.zip")<0,"unsigned package is rejected by default");
	check(authenticate_fixture("tampered-manifest.zip")<0,"changed manifest with a valid ZIP CRC is rejected");
	check(authenticate_fixture("tampered-content.zip")<0,"changed executable content with a valid ZIP CRC is rejected");
	check(authenticate_fixture("wrong-key.zip")<0,"signature made by another valid P-256 key is rejected");
	ipcbus_value*invalid=ipcbus_value_string("untrusted"),*allowed=ipcbus_value_bool(true),*denied=ipcbus_value_bool(false);
	check(invalid&&security_set("/keys/selftest",invalid)==0&&authenticate_fixture("hello-world.zip")<0,
		"untrusted public key fails closed");
	check(security_setup(),"restore the trusted public key");
	check(allowed&&security_set("/developer",allowed)==0&&authenticate_fixture("unsigned.zip")==0,
		"explicit root developer policy permits unsigned packages");
	check(authenticate_fixture("tampered-content.zip")<0,"developer policy still rejects invalid signatures");
	check(denied&&security_set("/developer",denied)==0&&authenticate_fixture("unsigned.zip")<0,
		"disabling developer policy rejects unsigned packages immediately");
	ipcbus_value_free(invalid);ipcbus_value_free(allowed);ipcbus_value_free(denied);
}

static void rejects_manifest(const char*message,const char*json){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	check(manifest&&pkgd_manifest_parse(manifest,json,strlen(json))<0,message);
	free(manifest);
}

static void rejects_manifest_errno(const char*message,const char*json,int expected){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));int result;
	errno=0;result=manifest?pkgd_manifest_parse(manifest,json,strlen(json)):-1;
	check(result<0&&errno==expected,message);
	free(manifest);
}

static void rejects_manifest_context_errno_path(const char*message,const char*json,
	const pkgd_manifest_context*context,int expected){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));int result;
	errno=0;result=manifest?pkgd_manifest_parse_context(manifest,json,strlen(json),context):-1;
	check(result<0&&errno==expected,message);free(manifest);
}

static void rejects_manifest_context_errno(const char*message,const char*json,
	const pkgd_manifest_context*context,int expected){
	rejects_manifest_context_errno_path(message,json,context,expected);
}

static int write_test_file(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	size_t length=strlen(text);ssize_t written;
	if(fd<0)return -1;
	written=write(fd,text,length);
	if(close(fd)<0||written!=(ssize_t)length)return -1;
	return 0;
}

static int write_oversized_policy(const char*path){
	char line[700];int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0)return -1;
	memset(line,'x',sizeof(line)-1);line[sizeof(line)-1]='\n';
	if(write(fd,line,sizeof(line))!=(ssize_t)sizeof(line)){close(fd);return -1;}
	return close(fd);
}

static int parse_window(pkgd_manifest*manifest,const char*window){
	char json[2048];int length=snprintf(json,sizeof(json),
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"activities\":[{\"id\":\"hello-world.main\","
		"\"exported\":true,\"entry\":{\"view\":\"/apps/main.xml\"},\"window\":%s}]}",window);
	if(length<0||(size_t)length>=sizeof(json)){errno=E2BIG;return -1;}
	return pkgd_manifest_parse(manifest,json,(size_t)length);
}

static void rejects_window(const char*message,const char*window){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	check(manifest&&parse_window(manifest,window)<0,message);free(manifest);
}

static void window_flag_tests(pkgd_manifest*manifest){
	pkgd_activity*activity=manifest?manifest->activities:NULL;
	char text[512];
	if(!activity)return;
	check(!parse_window(manifest,"{\"resizable\":true}")&&
		!activity->no_keyboard_focus&&!activity->fullscreen&&!pkgd_test_window_policy(false,activity),
		"a window takes the keyboard and has a frame unless it says otherwise");
	check(!parse_window(manifest,"{\"resizable\":true,\"noKeyboardFocus\":true}")&&
		activity->no_keyboard_focus&&!activity->fullscreen&&!pkgd_test_window_policy(false,activity),
		"any package may leave the keyboard to other windows");
	check(!pkgd_test_window_record(activity,text,sizeof(text))&&!parse_window(manifest,text)&&
		activity->no_keyboard_focus&&!activity->fullscreen,"the index keeps noKeyboardFocus");
	check(!parse_window(manifest,"{\"resizable\":true,\"fullscreen\":true}")&&
		!activity->no_keyboard_focus&&activity->fullscreen&&
		pkgd_test_window_policy(false,activity)==EPERM&&!pkgd_test_window_policy(true,activity),
		"only a system package may cover the whole output");
	check(!pkgd_test_window_record(activity,text,sizeof(text))&&!parse_window(manifest,text)&&
		activity->fullscreen,"the index keeps fullscreen");
	rejects_window("noKeyboardFocus is a boolean","{\"resizable\":true,\"noKeyboardFocus\":1}");
	rejects_window("fullscreen is a boolean","{\"resizable\":true,\"fullscreen\":\"true\"}");
}

static int parse_launch(pkgd_manifest*manifest,const char*arguments){
	char json[1024];int length=snprintf(json,sizeof(json),
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"activities\":[{\"id\":\"hello-world.main\","
		"\"exported\":true,\"entry\":{\"view\":\"/apps/main.xml\"},\"launchArguments\":%s,"
		"\"filters\":[{\"actions\":[\"org.auxiliaryos.intent.action.MAIN\"],"
		"\"categories\":[\"org.auxiliaryos.intent.category.LAUNCHER\"]}]}]}",arguments);
	if(length<0||(size_t)length>=sizeof(json)){errno=E2BIG;return -1;}
	return pkgd_manifest_parse(manifest,json,(size_t)length);
}

static void launch_argument_tests(pkgd_manifest*manifest){
	static const char*const bad[]={
		"[]","{\"mount\":\"path\"}","{\"--\":\"none\"}","{\"--Mount\":\"path\"}",
		"{\"--mount\":\"file\"}","{\"--mount\":true}","{\"--a=b\":\"text\"}",
		"{\"-\":\"none\"}","{\"-D\":\"display\"}","{\"-dd\":\"display\"}",
	};
	const char*const both[]={"--ramdisk","--mount","/mnt/usb.img"};
	const char*const twice[]={"--ramdisk","--ramdisk"};
	const char*const unknown[]={"--delete"},*const bare[]={"/mnt/usb.img"},*const missing[]={"--mount"};
	const char*const relative[]={"--mount","usb.img"},*const above[]={"--mount","/mnt/../etc"};
	const char*const option[]={"--name","--ramdisk"},*const control[]={"--name","a\nb"};
	pkgd_activity*activity=manifest?manifest->activities:NULL;
	char text[256];
	if(!activity)return;
	for(size_t i=0;i<ARRAY_SIZE(bad);i++)
		check(parse_launch(manifest,bad[i])<0,"a malformed launch argument is refused");
	if(parse_launch(manifest,"{\"--mount\":\"path\",\"--ramdisk\":\"none\",\"--name\":\"text\"}")<0){
		check(0,"declare launch arguments");
		return;
	}
	check(activity->launch_argument_count==3&&
		!pkgd_test_launch_record(activity,text,sizeof(text))&&!parse_launch(manifest,text)&&
		activity->launch_argument_count==3&&!strcmp(activity->launch_arguments[0].type,"path"),
		"the index keeps the launch arguments");
	check(!pkgd_test_launch_target(activity,true,NULL,0)&&!pkgd_test_launch_target(activity,true,both,3),
		"a package opens another with the arguments it declares");
	check(pkgd_test_launch_target(activity,true,twice,2)==EINVAL&&
		pkgd_test_launch_target(activity,true,unknown,1)==EINVAL&&
		pkgd_test_launch_target(activity,true,bare,1)==EINVAL&&
		pkgd_test_launch_target(activity,true,missing,1)==EINVAL,"and with no others");
	check(pkgd_test_launch_target(activity,true,relative,2)==EINVAL&&
		pkgd_test_launch_target(activity,true,above,2)==EINVAL&&
		pkgd_test_launch_target(activity,true,option,2)==EINVAL&&
		pkgd_test_launch_target(activity,true,control,2)==EINVAL,"their values fit the type");
	check(pkgd_test_launch_target(activity,false,NULL,0)==EACCES,"only a system package is opened so");
	activity->exported=false;
	check(pkgd_test_launch_target(activity,true,NULL,0)==EACCES,"an activity that is not exported is not");
	activity->exported=true;activity->launcher=false;
	check(pkgd_test_launch_target(activity,true,NULL,0)==EACCES,"nor one the user cannot open");
}

static int64_t launch_asked(const pkgd_activity*activity,int64_t wanted,const char*a,const char*b,const char*c,const char*d){
	const char*const args[]={a,b,c,d};
	size_t count=0;
	while(count<ARRAY_SIZE(args)&&args[count])count++;
	return pkgd_test_launch_asked(activity,wanted,args,count);
}

static void launch_argument_display_tests(pkgd_manifest*manifest){
	const char*const split[]={"-d","1"},*const joined[]={"-d1"},*const word[]={"-d","first"};
	pkgd_activity*activity=manifest?manifest->activities:NULL;
	if(!activity)return;
	if(parse_launch(manifest,"{\"-d\":\"display\",\"--display\":\"display\",\"-g\":\"text\",\"-v\":\"none\"}")<0){
		check(0,"declare the display as a launch argument");
		return;
	}
	check(launch_asked(activity,-1,"-d","1",NULL,NULL)==1&&launch_asked(activity,-1,"-d2",NULL,NULL,NULL)==2&&
		launch_asked(activity,-1,"--display","3",NULL,NULL)==3&&launch_asked(activity,-1,"--display=0",NULL,NULL,NULL)==0,
		"an argument names the display in each way that getopt_long() reads");
	check(launch_asked(activity,-1,"file","-vd","1",NULL)==1&&launch_asked(activity,-1,"-g","-d","-d","1")==1&&
		launch_asked(activity,-1,"--other","value","-d","1")==1,"also after other arguments");
	check(launch_asked(activity,-1,NULL,NULL,NULL,NULL)==-1&&launch_asked(activity,2,"file",NULL,NULL,NULL)==2&&
		launch_asked(activity,-1,"--","-d","1",NULL)==-1&&launch_asked(activity,-1,"-g","-d1",NULL,NULL)==-1,
		"what is no such option leaves the display alone");
	check(launch_asked(activity,-1,"-d",NULL,NULL,NULL)==-EINVAL&&launch_asked(activity,-1,"-d","",NULL,NULL)==-EINVAL&&
		launch_asked(activity,-1,"-d","-1",NULL,NULL)==-EINVAL&&launch_asked(activity,-1,"-d","01",NULL,NULL)==-EINVAL&&
		launch_asked(activity,-1,"-d","1x",NULL,NULL)==-EINVAL&&launch_asked(activity,-1,"--display=",NULL,NULL,NULL)==-EINVAL&&
		launch_asked(activity,-1,"-d","4294967295",NULL,NULL)==-EINVAL,"a wrong display is an error, not another display");
	check(launch_asked(activity,-1,"--disp","1",NULL,NULL)==-EINVAL&&
		launch_asked(activity,-1,"--disp=1",NULL,NULL,NULL)==-EINVAL&&
		launch_asked(activity,-1,"--","--disp","1",NULL)==-1&&launch_asked(activity,-1,"-g","--disp",NULL,NULL)==-1,
		"nor is an abbreviated option ignored");
	check(launch_asked(activity,-1,"-d","1","-d","2")==-EINVAL&&launch_asked(activity,2,"-d","1",NULL,NULL)==-EINVAL&&
		launch_asked(activity,1,"-d","1","--display=1",NULL)==1,"nor may a launch name two");
	check(!pkgd_test_launch_target(activity,true,split,2)&&pkgd_test_launch_target(activity,true,joined,1)==EINVAL&&
		pkgd_test_launch_target(activity,true,word,2)==EINVAL,"another package passes it as a value of its own");
	check(pkgd_test_display_present(4000000000)==-ENODEV,"a display that is not there is an error");
	if(parse_launch(manifest,"{\"--name\":\"text\"}")<0)check(0,"declare no display");
	else check(launch_asked(activity,-1,"-d","1",NULL,NULL)==-1,"-d is an argument as any other where it is not declared");
}

/* The package at PKGD_APP_UID_BASE has the launch permission. */
static void launch_other_display_tests(void){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	if(!manifest||parse_launch(manifest,"{\"-d\":\"display\"}")<0){
		check(0,"declare the display for a launch");
		free(manifest);
		return;
	}
	check(pkgd_test_launch_on(manifest,TEST_UID,TEST_UID,NULL)==ENOENT&&
		pkgd_test_launch_on(manifest,TEST_UID,PKGD_APP_UID_BASE,NULL)==ENOENT&&
		pkgd_test_launch_on(manifest,TEST_UID,0,NULL)==ENOENT,
		"the owner, a granted package and root may launch on their display");
	check(pkgd_test_launch_on(manifest,TEST_UID,TEST_UID,"1")==EACCES,
		"the owner of a package cannot open it on another display by an argument");
	check(pkgd_test_launch_on(manifest,TEST_UID,PKGD_APP_UID_BASE,"1")==EACCES,
		"nor can a package with the launch permission");
	check(pkgd_test_launch_on(manifest,TEST_UID,0,"4000000000")==ENODEV,
		"root may, but nothing starts for a display that is not there");
	free(manifest);
}

/* The options of the C terminal that take a value, as the XML one declares them. */
static void terminal_launch_argument_tests(pkgd_manifest*manifest){
	pkgd_activity*activity=manifest?manifest->activities:NULL;
	if(!activity)return;
	if(parse_launch(manifest,"{\"-d\":\"display\",\"--display\":\"display\",\"-g\":\"text\",\"--geometry\":\"text\","
		"\"-s\":\"text\",\"--scrollback\":\"text\",\"--serial\":\"text\",\"--baud\":\"text\"}")<0){
		check(0,"declare all of the terminal's options");
		return;
	}
	check(launch_asked(activity,-1,"--serial","/dev/ttyS0","-d","1")==1&&
		launch_asked(activity,-1,"--geometry","80x24","--display=1",NULL)==1&&
		launch_asked(activity,-1,"-s","-d1",NULL,NULL)==-1,
		"the terminal's display is found past its other values, not inside one");
	check(launch_asked(activity,-1,"--baud","115200","-d","first")==-EINVAL,"and a wrong one is an error");
	const int64_t asked=launch_asked(activity,-1,"-d","1",NULL,NULL);
	check(pkgd_test_launch_display(0,asked,TEST_UID,"")==-EACCES&&pkgd_test_launch_display(0,asked,0,"")==1,
		"another display is refused to all but root");
}

static void launch_caller_tests(void){
	static const char path[]="/grants/hello-world/aux.permission.launch",launch[]=PKGD_PERMISSION_LAUNCH;
	ipcbus_value*yes=ipcbus_value_bool(true),*no=ipcbus_value_bool(false);
	const pid_t self=getpid();
	uid_t session;
	gid_t group;
	gui_session_app_ids(&session,&group);
	check(!pkgd_test_system_granted(PKGD_APP_UID_BASE,true,launch,launch),
		"asking for the launch permission does not grant it");
	check(yes&&security_set(path,yes)==0,"grant the launch permission");
	check(pkgd_test_system_granted(PKGD_APP_UID_BASE,true,launch,launch),"a granted system package may launch others");
	check(!pkgd_test_system_granted(PKGD_APP_UID_BASE,false,launch,launch)&&
		!pkgd_test_system_granted(PKGD_APP_UID_BASE,true,PKGD_PERMISSION_SYSTEM,launch)&&
		!pkgd_test_system_granted(PKGD_APP_UID_BASE+1U,true,launch,launch)&&
		!pkgd_test_system_granted(TEST_UID,true,launch,launch),
		"no other package and no user may, whatever was granted");
	check(pkgd_test_system_granted(pkgd_test_caller(self,PKGD_APP_UID_BASE,self,session),true,launch,launch),
		"a granted package that runs as the session's user may as well");
	check(!pkgd_test_system_granted(pkgd_test_caller(self,PKGD_APP_UID_BASE,self+1,session),true,launch,launch)&&
		!pkgd_test_system_granted(session,true,launch,launch)&&
		!pkgd_test_system_granted((uid_t)-1,true,launch,launch),
		"a child of it, another program of that user or an unknown package may not");
	check(!pkgd_test_system_granted(PKGD_APP_UID_BASE,true,launch,PKGD_PERMISSION_FILES_WRITE)&&
		!pkgd_test_system_granted(PKGD_APP_UID_BASE,true,PKGD_PERMISSION_FILES_WRITE,PKGD_PERMISSION_FILES_WRITE),
		"and it does not let a package change files");
	launch_other_display_tests();
	check(no&&security_set(path,no)==0,"revoke the launch permission");
	ipcbus_value_free(yes);ipcbus_value_free(no);
}

static void launch_display_tests(void){
	check(pkgd_test_launch_display(0,-1,TEST_UID,"1")==1&&pkgd_test_launch_display(0,-1,TEST_UID,"")==0,
		"an application opens on the display of whoever launches it, else on the first");
	check(pkgd_test_launch_display(0,1,TEST_UID,"1")==1&&pkgd_test_launch_display(0,0,TEST_UID,"")==0,
		"the caller may name the display it is on");
	check(pkgd_test_launch_display(0,0,TEST_UID,"1")==-EACCES&&pkgd_test_launch_display(0,2,TEST_UID,"1")==-EACCES&&
		pkgd_test_launch_display(0,1,TEST_UID,"")==-EACCES&&
		pkgd_test_launch_display(getpid(),1,PKGD_APP_UID_BASE,"")==-EACCES,"but no other one");
	check(pkgd_test_launch_display(0,2,0,"1")==2&&pkgd_test_launch_display(getpid(),2,0,"")==2,
		"root may name any");
	check(pkgd_test_launch_display(0,-1,TEST_UID,"99999999999999999999")==0&&
		pkgd_test_launch_display(0,-1,TEST_UID,"1x")==0,"a session with another name is on the first");
	check(pkgd_test_launch_reuse("singleTop",1,1)==1&&pkgd_test_launch_reuse("singleTask",1,1)==1,
		"a running activity takes a launch on its display");
	check(!pkgd_test_launch_reuse("singleTop",0,1)&&!pkgd_test_launch_reuse("standard",1,1),
		"a singleTop activity starts once more on another display");
	check(pkgd_test_launch_reuse("singleTask",0,1)==-EBUSY,"a singleTask one runs on one display only");
	check(!pkgd_test_delegated_display("0",1)&&pkgd_test_delegated_display("12",2)==12,
		"a delegated launch names its display");
	check(pkgd_test_delegated_display("",0)<0&&pkgd_test_delegated_display("1x",2)<0&&
		pkgd_test_delegated_display("01",2)<0&&pkgd_test_delegated_display("1\0002",3)<0&&
		pkgd_test_delegated_display("99999999999999999999",20)<0,"and gets no other one for a name that is wrong");
}

static bool text_file_contains(const char*path,const char*text){
	char buffer[4096];ssize_t length;int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	length=read(fd,buffer,sizeof(buffer)-1);close(fd);
	if(length<=0)return false;
	buffer[length]=0;
	return strstr(buffer,text)!=NULL;
}

static void manifest_tests(void){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	check(manifest&&pkgd_manifest_parse(manifest,BASE_MANIFEST,strlen(BASE_MANIFEST))==0,
		"canonical manifest parses");
	check(manifest&&manifest->version==1&&manifest->code==1&&manifest->minimum_framework==1&&
		manifest->activity_count==1&&manifest->config_count==1&&manifest->supports_multiple&&
		!strcmp(manifest->runtime_kind,"script")&&!strcmp(manifest->runtime_engine,"lua")&&
		!strcmp(manifest->configs[0].launcher,"hello-world.main")&&
		!strcmp(manifest->configs[0].entry,"/apps/main.xml"),
		"canonical fields and the compatibility config are normalized");
	check(manifest&&manifest->activities[0].minimum_width==240&&
		manifest->activities[0].minimum_height==240&&
		manifest->activities[0].preferred_width==720&&
		manifest->activities[0].preferred_height==600&&manifest->activities[0].resizable&&
		manifest->activities[0].supported_type_count==3&&
		!strcmp(manifest->activities[0].supported_types[1],"Tablet")&&
		manifest->activities[0].has_compatibility&&
		!strcmp(manifest->activities[0].compatibility_policy,"letterbox"),
		"window declarations and the compatibility fallback are normalized");
	check(manifest&&parse_window(manifest,
		"{\"minimumDp\":{\"width\":240,\"height\":240},"
		"\"preferredDp\":{\"width\":720,\"height\":600},\"resizable\":true,"
		"\"supportedTypes\":[\"Watch\",\"Phone\",\"Tablet\",\"Desktop\",\"TV\","
		"\"Handheld\",\"Car\",\"Kiosk\",\"E-ink\"]}")==0,
		"all declared desktop types fit without a compatibility fallback");
	window_flag_tests(manifest);
	launch_argument_tests(manifest);
	launch_argument_display_tests(manifest);
	terminal_launch_argument_tests(manifest);
	rejects_window("an empty supportedTypes declaration is rejected",
		"{\"resizable\":true,\"supportedTypes\":[]}");
	rejects_window("a desktop type subset requires a compatibility surface",
		"{\"minimumDp\":{\"width\":240,\"height\":240},\"resizable\":true,"
		"\"supportedTypes\":[\"Phone\"]}");
	rejects_window("a nonresizable window requires a compatibility surface",
		"{\"minimumDp\":{\"width\":240,\"height\":240},\"resizable\":false}");
	rejects_window("a compatibility policy of none cannot cover missing types",
		"{\"resizable\":true,\"supportedTypes\":[\"Phone\"],"
		"\"compatibility\":{\"policy\":\"none\"}}");
	rejects_window("the minimum window cannot exceed the preferred window",
		"{\"minimumDp\":{\"width\":800,\"height\":240},"
		"\"preferredDp\":{\"width\":720,\"height\":600},\"resizable\":true}");
	rejects_manifest_errno("an undeclared permission fails installation",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
		"[\"aux.permission.missing\"],\"declares\":[],\"bus\":[]}}",ENOENT);
	rejects_manifest_errno("a package cannot shadow a system permission",
		"{\"schema\":1,\"id\":\"aux\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
		"\"declares\":[\"aux.permission.camera\"],\"bus\":[]}}",EEXIST);
	rejects_manifest_errno("a declared permission must belong to the package",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
		"\"declares\":[\"other.permission.SYNC\"],\"bus\":[]}}",EINVAL);
	check(manifest&&pkgd_manifest_parse(manifest,
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
		"[\"hello-world.permission.SYNC\"],\"declares\":"
		"[\"hello-world.permission.SYNC\"],\"bus\":[]}}",strlen(
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
		"[\"hello-world.permission.SYNC\"],\"declares\":"
		"[\"hello-world.permission.SYNC\"],\"bus\":[]}}"))==0&&
		manifest->permission_use_count==1&&manifest->permission_declare_count==1,
		"a package may use a permission it declares itself");
	check(!text_file_contains(PKGD_PERMISSION_TABLE,"/kernel")&&
		!text_file_contains(PKGD_PERMISSION_TABLE,"*"),
		"the shipped permission table has no kernel or wildcard bindings");
	rejects_manifest_errno("an ordinary package cannot use a system permission",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
		"[\"aux.permission.install\"],\"declares\":[],\"bus\":[]}}",EACCES);
	rejects_manifest_errno("manifest buses cannot bind kernel names",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
		"\"declares\":[],\"bus\":[\"/kernel/camera/Preview:x\"]}}",EINVAL);
	check(manifest&&pkgd_manifest_parse(manifest,
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
		"\"declares\":[],\"bus\":[\"/system/camera/Preview:x\"]}}",strlen(
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
		"\"declares\":[],\"bus\":[\"/system/camera/Preview:x\"]}}"))==0,
		"manifest buses accept exact system bindings");
	{
		static const char table_path[]="/tmp/pkgd-permissions-test";
		static const char privapp_path[]="/tmp/pkgd-privapp-permissions-test";
		static const char group_path[]="/tmp/pkgd-permission-groups-test";
		static const char signature_manifest[]=
			"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
			"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
			"[\"hello-world.permission.SECURE\"],\"declares\":[],\"bus\":[]}}";
		static const char system_manifest[]=
			"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
			"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
			"[\"aux.permission.install\"],\"declares\":[],\"bus\":[]}}";
		static const char camera_manifest[]=
			"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
			"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
			"[\"aux.permission.camera\"],\"declares\":[],\"bus\":[]}}";
		pkgd_manifest_context context={0};
		check(write_test_file(privapp_path,"")==0,"initialize system whitelist fixture");
		context.permission_table=table_path;
		context.signer="publisher";
		{
			static const char group_manifest[]=
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
				"\"declares\":[],\"bus\":[],\"groups\":[\"camera-group\"]}}";
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher\n"
				"aux.permission.camera dangerous\n")==0,
				"write grant permission table");
			context.permission_groups=group_path;
			context.privapp_permissions=privapp_path;
			unlink(group_path);
			rejects_manifest_context_errno_path("permission policy groups are required",
				group_manifest,&context,ENOENT);
			check(write_test_file(group_path,"")==0,
				"restore empty group policy");
			unlink(table_path);
			rejects_manifest_context_errno_path("permission policy table is required",
				signature_manifest,&context,ENOENT);
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher\n"
				"aux.permission.camera dangerous\n")==0,
				"restore permission policy table");
			pkgd_permission_grant grants[PKGD_PERMISSION_MAX];size_t grant_count=0;
			context.signer="publisher";
			check(pkgd_manifest_parse_context(manifest,signature_manifest,
				strlen(signature_manifest),&context)==0&&
				pkgd_permission_grants(manifest,&context,grants,&grant_count,NULL)==0&&
				grant_count==1&&!strcmp(grants[0].name,"hello-world.permission.SECURE"),
				"effective grants contain the authorized signature permission");
			context.signer="other";
			check(pkgd_permission_grants(manifest,&context,grants,&grant_count,NULL)==0&&
				grant_count==0,"effective grants fail closed for a wrong signer");
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=\n")==0,
				"write malformed signer policy");
			rejects_manifest_context_errno("permission tables reject empty signers",
				signature_manifest,&context,EINVAL);
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher extra\n")==0,
				"write trailing policy attribute");
			rejects_manifest_context_errno("permission tables reject unknown trailing attributes",
				signature_manifest,&context,EINVAL);
			static const char group_level_manifest[]=
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"groups\":[\"camera-group\"]}}";
			check(write_test_file(table_path,
				"aux.permission.camera normal gid=camera\n")==0,
				"restore table before group level validation");
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera\n")==0,
				"write stricter group level fixture");
			{
				pkgd_manifest_context group_context={.permission_table=table_path,
					.permission_groups=group_path,.privapp_permissions=privapp_path,
					.signer="publisher"};
				check(pkgd_manifest_parse_context(manifest,group_level_manifest,
					strlen(group_level_manifest),&group_context)==0,
					"a group level stricter than a member is accepted");
				group_context.dangerous_approved=true;
				check(pkgd_permission_grants(manifest,&group_context,grants,&grant_count,NULL)==0&&
					grant_count==1&&!strcmp(grants[0].name,"aux.permission.camera")&&
					!strcmp(grants[0].level,"dangerous"),
					"effective grants publish the stricter group level");
			}
			check(write_test_file(table_path,
				"aux.permission.camera dangerous gid=camera\n")==0,
				"restore dangerous member before laxer group test");
			check(write_test_file(group_path,
				"camera-group normal aux.permission.camera\n")==0,
				"write permissive group level fixture");
			{
				pkgd_manifest_context group_context={.permission_table=table_path,
					.permission_groups=group_path,.privapp_permissions=privapp_path,
					.signer="publisher"};
				check(pkgd_manifest_parse_context(manifest,group_level_manifest,
					strlen(group_level_manifest),&group_context)<0&&errno==EACCES,
					"a group level laxer than a member is rejected");
			}
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera\n")==0,
				"restore matching group level");
			check(write_test_file(table_path,
				"aux.permission.camera dangerous gid=camera\n")==0,
				"restore table for malformed policy checks");
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera aux.permission.missing\n")==0,
				"write unknown group member");
			rejects_manifest_context_errno("permission groups reject unknown members",
				group_level_manifest,&context,EINVAL);
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera\n")==0,
				"restore valid group policy");
			check(write_oversized_policy(table_path)==0,"write oversized policy fixture");
			rejects_manifest_context_errno("permission tables reject overlong lines",
				group_level_manifest,&context,EINVAL);
			static const char no_declarations[]=
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\"}";
			check(pkgd_manifest_parse_context(manifest,no_declarations,
				strlen(no_declarations),&context)==0,
				"missing policy does not reject manifests without declarations");
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher\n"
				"hello-world.permission.SECURE signature signer=publisher\n")==0,
				"write duplicate permission policy");
			rejects_manifest_context_errno("permission tables reject duplicate permissions",
				signature_manifest,&context,EEXIST);
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher\n")==0,
				"restore permission table after duplicate policy test");
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher bus=/system/test:x\n")==0,
				"write signer policy with bus attribute");
			rejects_manifest_context_errno("signature policy rejects extra attributes",
				signature_manifest,&context,EINVAL);
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher\n")==0,
				"restore permission table before group policy tests");
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera\n"
				"camera-group dangerous aux.permission.camera\n")==0,
				"write duplicate group policy");
			rejects_manifest_context_errno("permission groups reject duplicate groups",
				group_manifest,&context,EEXIST);
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera\n")==0,
				"restore group policy before duplicate members");
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera aux.permission.camera\n")==0,
				"write duplicate group member policy");
			rejects_manifest_context_errno("permission groups reject duplicate members",
				group_manifest,&context,EEXIST);
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera\n"
				"install-group system aux.permission.install\n"
				"secure-group signature hello-world.permission.SECURE\n")==0,
				"restore group policy after duplicate member test");
			rejects_manifest_context_errno("manifest groups reject duplicate groups",
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
				"\"declares\":[],\"bus\":[],\"groups\":[\"camera-group\","
				"\"camera-group\"]}}",&context,EEXIST);
			rejects_manifest_context_errno("manifest permissions reject duplicate uses",
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":"
				"[\"hello-world.permission.SECURE\",\"hello-world.permission.SECURE\"],"
				"\"declares\":[],\"bus\":[],\"groups\":[]}}",&context,EEXIST);
			context.signer=NULL;
			check(write_test_file(group_path,
				"camera-group dangerous aux.permission.camera\n")==0,
				"restore camera group before effective grants");
			check(write_test_file(table_path,
				"hello-world.permission.SECURE signature signer=publisher\n"
				"aux.permission.camera dangerous\n")==0,
				"restore camera table before effective grants");
			check(pkgd_manifest_parse_context(manifest,group_manifest,
				strlen(group_manifest),&context)==0&&
				pkgd_permission_grants(manifest,&context,grants,&grant_count,NULL)==0&&
				grant_count==0,
				"dangerous group permissions wait for explicit approval");
			context.dangerous_approved=true;
			check(pkgd_permission_grants(manifest,&context,grants,&grant_count,NULL)==0&&
				grant_count==1&&!strcmp(grants[0].name,"aux.permission.camera"),
				"approved dangerous group permissions appear in effective grants");
		}
		{
			static const char group_only[]=
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"groups\":"
				"[\"camera-group\"]}}";
			check(pkgd_manifest_parse_context(manifest,group_only,
				strlen(group_only),&context)==0,
				"a group-only permission declaration is validated");
		}
		context.permission_table=table_path;
		context.privapp_permissions=privapp_path;
		context.permission_groups=group_path;
		context.signer="publisher";
		context.system_package=true;
		check(write_test_file(privapp_path,
			"aux.permission.install hello-world\n")==0,
			"restore system whitelist before system permission test");
		check(write_test_file(table_path,
			"aux.permission.install system bus=/system/pkgd/Install:x\n")==0,
			"restore system permission table");
			check(write_test_file(group_path,"")==0,
				"isolated system test does not require unrelated groups");
		check(write_test_file(table_path,
			"aux.permission.install system bus=/system/pkgd/Install:x\n")==0&&
			pkgd_manifest_parse_context(manifest,system_manifest,
			strlen(system_manifest),&context)==0,
			"a whitelisted system package receives a system permission");
		check(write_test_file(privapp_path,
			"aux.permission.install hello-world\n"
			"aux.permission.install other.package garbage\n")==0,
			"write whitelist with garbage after a matching entry");
		check(pkgd_manifest_parse_context(manifest,system_manifest,
			strlen(system_manifest),&context)<0,
			"system whitelist rejects garbage after a matching entry");
		{
			static const char declared_manifest[]=
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"declares\":"
				"[\"hello-world.permission.EXTRA\"]}}";
			static const char plain_manifest[]=
				"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
				"\"desktopEntry\":\"/a.desktop\"}";
			pkgd_permission_grant grants[PKGD_PERMISSION_MAX];size_t grant_count=0;
			int policy_error=0;
			check(pkgd_manifest_parse_context(manifest,declared_manifest,
				strlen(declared_manifest),&context)<0,
				"a corrupt whitelist rejects other declared permissions");
			check(pkgd_manifest_parse_context(manifest,plain_manifest,
				strlen(plain_manifest),&context)==0&&
				pkgd_permission_grants(manifest,&context,grants,&grant_count,&policy_error)==0&&
				grant_count==0&&policy_error,
				"a corrupt whitelist leaves undeclared packages usable with no grants");
		}
		check(write_test_file(privapp_path,
			"aux.permission.install hello-world\n"
			"aux.permission.install other.package")==0,
			"write whitelist with a truncated final entry");
		check(pkgd_manifest_parse_context(manifest,system_manifest,
			strlen(system_manifest),&context)<0,
			"system whitelist rejects a truncated entry after a match");
		check(write_test_file(privapp_path,
			"aux.permission.install hello-world\n")==0&&
			pkgd_manifest_parse_context(manifest,system_manifest,
			strlen(system_manifest),&context)==0,
			"restore whitelisted system manifest");
		context.system_package=false;
		{
			pkgd_permission_grant grants[PKGD_PERMISSION_MAX];size_t grant_count=0;
			check(pkgd_permission_grants(manifest,&context,grants,&grant_count,NULL)==0&&
				grant_count==0,"effective grants exclude system permissions outside privapp");
		}
		context.system_package=true;
		check(write_test_file(privapp_path,"aux.permission.install other.package\n")==0,"write negative whitelist");
		{
			pkgd_permission_grant grants[PKGD_PERMISSION_MAX];size_t grant_count=0;
			check(pkgd_permission_grants(manifest,&context,grants,&grant_count,NULL)==0&&
				grant_count==0,"effective grants exclude unwhitelisted system permissions");
		}
		context.signer=NULL;
		context.system_package=false;
		context.permission_groups=group_path;
		check(write_test_file(group_path,
			"camera-group dangerous aux.permission.camera\n"
			"install-group system aux.permission.install\n"
			"secure-group signature hello-world.permission.SECURE\n")==0,
			"restore enforcement groups");
			check(write_test_file(group_path,
				"install-group system aux.permission.install\n"
				"secure-group signature hello-world.permission.SECURE\n")==0,
				"limit enforcement groups to tested permissions");
		check(write_test_file(table_path,
			"hello-world.permission.SECURE signature signer=publisher\n"
			"aux.permission.install system bus=/system/pkgd/Install:x\n")==0,
			"write level enforcement group table");
		rejects_manifest_context_errno_path("permission groups cannot bypass a signature level",
			"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
			"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
				"\"declares\":[],\"bus\":[],\"groups\":[\"secure-group\"]}}",&context,EACCES);
		rejects_manifest_context_errno_path("permission groups cannot bypass a system level",
			"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
			"\"desktopEntry\":\"/a.desktop\",\"permissions\":{\"uses\":[],"
			"\"declares\":[],\"bus\":[],\"groups\":[\"install-group\"]}}",&context,EACCES);
		check(write_test_file(table_path,
			"aux.permission.camera dangerous bus=/kernel/camera/Preview:x\n")==0,
			"write kernel table fixture");
			check(write_test_file(group_path,"")==0,
				"isolated table tests do not validate unrelated groups");
		rejects_manifest_context_errno("permission tables cannot bind kernel names",
			camera_manifest,&context,EINVAL);
		check(write_test_file(table_path,
			"aux.permission.camera dangerous bus=/system/camera/*:x\n")==0,
			"write wildcard table fixture");
		rejects_manifest_context_errno("permission tables cannot bind wildcard names",
			camera_manifest,&context,EINVAL);
		check(write_test_file(table_path,
			"aux.permission.camera dangerous gid=bad/gid\n")==0,
			"write malformed gid fixture");
		rejects_manifest_context_errno("permission tables reject malformed gid attributes",
			camera_manifest,&context,EINVAL);
		check(write_test_file(table_path,"aux.permission.camera dangerous gid=camera\n")==0&&
			pkgd_manifest_parse_context(manifest,camera_manifest,
			strlen(camera_manifest),&context)==0,
			"permission tables accept gid attributes");
		unlink(table_path);unlink(privapp_path);unlink(group_path);
	}
	{
		static const char desktop[]=
			"[Desktop Entry]\nType=Application\nName=Entry name\n"
			"Name[zh_CN]=桌面名称\nExec=/bin/true\n";
		check(manifest&&gui_desktop_entry_parse(&manifest->desktop,desktop,
			strlen(desktop),"hello-world.desktop")==0&&
			!strcmp(pkgd_manifest_title(manifest,"zh-CN"),"桌面名称")&&
			!strcmp(pkgd_manifest_title(manifest,"en"),"Entry name"),
			"a resolved desktop name beats the manifest label");
	}
	rejects_manifest("unknown root field is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"extra\":true}");
	rejects_manifest("unknown version field is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1,\"extra\":true},"
		"\"desktopEntry\":\"/a.desktop\"}");
	rejects_manifest("unknown activity field is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"activities\":[{\"id\":\"hello-world.main\","
		"\"exported\":true,\"entry\":{\"view\":\"/apps/main.xml\"},\"extra\":true}]}");
	rejects_manifest("manifest schema must be the integer 1",
		"{\"schema\":\"1\",\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\"}");
	rejects_manifest("package code must be an integer",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1.5},"
		"\"desktopEntry\":\"/a.desktop\"}");
	rejects_manifest("package code must be numeric",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":\"1\"},"
		"\"desktopEntry\":\"/a.desktop\"}");
	rejects_manifest("relative icon path is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"icon\":\"assets/icon.svg\"}");
	rejects_manifest("icon dot component is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"icon\":\"/assets/./icon.svg\"}");
	rejects_manifest("icon duplicate separator is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"icon\":\"/assets//icon.svg\"}");
	rejects_manifest("icon trailing separator is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"icon\":\"/assets/icon.svg/\"}");
	rejects_manifest("duplicate activity is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"activities\":["
		"{\"id\":\"hello-world.main\",\"exported\":true,\"entry\":{\"view\":\"/apps/main.xml\"}},"
		"{\"id\":\"hello-world.main\",\"exported\":true,\"entry\":{\"view\":\"/apps/main.xml\"}}]}");
	rejects_manifest("activity must belong to the package",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"activities\":[{\"id\":\"other.main\","
		"\"exported\":true,\"entry\":{\"view\":\"/apps/main.xml\"}}]}");
	rejects_manifest("activity path must be canonical",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"activities\":[{\"id\":\"hello-world.main\","
		"\"exported\":true,\"entry\":{\"view\":\"/apps/../main.xml\"}}]}");
	rejects_manifest("explicit exported is required",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"activities\":[{\"id\":\"hello-world.main\","
		"\"entry\":{\"view\":\"/apps/main.xml\"}}]}");
	rejects_manifest("instances cannot carry an admission limit",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"instances\":{\"max\":2}}");
	rejects_manifest("script runtime requires an engine",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"runtime\":{\"kind\":\"script\"}}");
	rejects_manifest("native runtime rejects a script engine",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"runtime\":{\"kind\":\"native\",\"engine\":\"lua\"}}");
	rejects_manifest("invalid UTF-8 metadata is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"label\":{\"default\":\"\xff\"}}");
	rejects_manifest("escaped NUL metadata is rejected",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"label\":{\"default\":\"a\\u0000b\"}}");
	rejects_manifest_errno("unsupported framework versions fail installation",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"minimumFramework\":2}",ENOTSUP);
	rejects_manifest("package identifier characters are bounded",
		"{\"schema\":1,\"id\":\"hello/world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\"}");
	{
		static const char timezone[]=
			"{\"schema\":1,\"id\":\"tzdata-selftest\",\"version\":{\"code\":1},"
			"\"label\":{\"default\":\"Time zone data\"},"
			"\"tzdata\":{\"entry\":\"/zoneinfo\"}}";
		pkgd_manifest*parsed=calloc(1,sizeof(*parsed));
		check(parsed&&pkgd_manifest_parse(parsed,timezone,strlen(timezone))==0&&
			parsed->config_count==1&&!strcmp(parsed->configs[0].entry,"/zoneinfo")&&
			!strcmp(pkgd_config_type_name(parsed->configs[0].type),"tzdata"),
			"a time zone data package parses into its overlay entry");
		free(parsed);
	}
	rejects_manifest("time zone data requires an entry",
		"{\"schema\":1,\"id\":\"tzdata-selftest\",\"version\":{\"code\":1},"
		"\"tzdata\":{}}");
	rejects_manifest("Car candidates must be declared and exported",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"shellPolicy\":{\"car\":{\"supported\":true,"
		"\"activities\":[\"hello-world.other\"]}},\"activities\":[{\"id\":\"hello-world.main\","
		"\"exported\":true,\"entry\":{\"view\":\"/apps/main.xml\"}}]}");
	rejects_manifest("Kiosk entry must resolve to an exported activity",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"shellPolicy\":{\"kiosk\":{\"entry\":\"hello-world.other\","
		"\"recoveryComponent\":\"hello-world.recovery/hello-world.recovery.Main\"}}}");
	check(manifest&&pkgd_manifest_parse(manifest,
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"shellPolicy\":{\"kiosk\":{\"entry\":\"hello-world.main\","
		"\"recoveryComponent\":\"hello-world.recovery/hello-world.recovery.Main\"}},"
		"\"activities\":[{\"id\":\"hello-world.main\",\"exported\":true,"
		"\"entry\":{\"view\":\"/apps/main.xml\"}}]}",strlen(
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"shellPolicy\":{\"kiosk\":{\"entry\":\"hello-world.main\","
		"\"recoveryComponent\":\"hello-world.recovery/hello-world.recovery.Main\"}},"
		"\"activities\":[{\"id\":\"hello-world.main\",\"exported\":true,"
		"\"entry\":{\"view\":\"/apps/main.xml\"}}]}"))==0,
		"a complete Kiosk declaration validates");
	rejects_manifest("Kiosk entry must advertise Kiosk support when types are listed",
		"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
		"\"desktopEntry\":\"/a.desktop\",\"shellPolicy\":{\"kiosk\":{\"entry\":\"hello-world.main\","
		"\"recoveryComponent\":\"hello-world.recovery/hello-world.recovery.Main\"}},"
		"\"activities\":[{\"id\":\"hello-world.main\",\"exported\":true,"
		"\"entry\":{\"view\":\"/apps/main.xml\"},\"window\":{\"supportedTypes\":[\"Phone\"]}}]}");
	{
		char json[8192];size_t used=0;unsigned activities=33;
		used+=(size_t)snprintf(json+used,sizeof(json)-used,
			"{\"schema\":1,\"id\":\"hello-world\",\"version\":{\"code\":1},"
			"\"desktopEntry\":\"/a.desktop\",\"activities\":[");
		for(unsigned i=0;i<activities;i++)used+=(size_t)snprintf(json+used,sizeof(json)-used,
			"%s{\"id\":\"hello-world.a%u\",\"exported\":true,\"entry\":{\"view\":\"/apps/a%u.xml\"}}",
			i?",":"",i,i);
		snprintf(json+used,sizeof(json)-used,"]}");
		rejects_manifest_errno("manifest activity count limit is rejected",json,E2BIG);
	}
	{
		static const uint64_t memory[]={0,2ULL<<30,16ULL<<30};
		static const unsigned limits[]={1,2,4};
		for(size_t i=0;i<3;i++){
			pkgd_instance_policy policy;
			check(pkgd_instance_policy_init(&policy,memory[i],7)==0&&policy.revision==7&&
				policy.per_app_limit==limits[i]&&policy.per_app_limit>=PKGD_INSTANCE_LIMIT_MIN&&
				policy.per_app_limit<=PKGD_INSTANCE_LIMIT_MAX&&policy.system_task_limit>0,
				"effective instance policy stays within the system cap");
		}
	}
	manifest->icon[0]='.';manifest->icon[1]='.';manifest->icon[2]='/';manifest->icon[3]='x';manifest->icon[4]=0;
	check(pkgd_manifest_validate_paths(manifest)<0,"mutated manifest path traversal is rejected");
	if(manifest){
		pkgd_manifest*mut=calloc(1,sizeof(*mut));
		check(mut&&pkgd_manifest_parse_stored(mut,BASE_MANIFEST,strlen(BASE_MANIFEST))==0,
			"baseline manifest parses for permission mutation checks");
		if(mut){
			check(pkgd_manifest_validate_paths(mut)==0,
				"baseline manifest passes permission and path validation");
			mut->permission_use_count=1;
			strcpy(mut->permission_uses[0],"bad perm!");
			check(pkgd_manifest_validate_paths(mut)<0&&errno==EINVAL,
				"mutated invalid permission_uses identifier is rejected");
			strcpy(mut->permission_uses[0],"aux.permission.network");
			mut->permission_use_count=2;
			strcpy(mut->permission_uses[1],"aux.permission.network");
			check(pkgd_manifest_validate_paths(mut)<0&&errno==EEXIST,
				"mutated duplicate permission_uses entry is rejected");
			mut->permission_use_count=0;
			mut->permission_bus_count=1;
			strcpy(mut->permission_bus[0],"/kernel/secret:x");
			check(pkgd_manifest_validate_paths(mut)<0&&errno==EINVAL,
				"mutated reserved kernel bus permission is rejected");
			strcpy(mut->permission_bus[0],"/system/portal/FileChooser:x");
			check(pkgd_manifest_validate_paths(mut)==0,
				"valid permission_bus spec passes manifest validation");
			mut->permission_bus_count=2;
			strcpy(mut->permission_bus[1],"/system/portal/FileChooser:x");
			check(pkgd_manifest_validate_paths(mut)<0&&errno==EEXIST,
				"mutated duplicate permission_bus entry is rejected");
			mut->permission_bus_count=0;
			strcpy(mut->activities[0].permission,"bad activity!");
			check(pkgd_manifest_validate_paths(mut)<0&&errno==EINVAL,
				"mutated invalid activity permission identifier is rejected");
			mut->activities[0].permission[0]=0;
			free(mut);
		}
	}
	free(manifest);
}

/* Whether the caller holds exactly what the desktop gives a session app with these. */
static bool session_app_held(uint32_t declared,uint64_t granted){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct data[2]={0};
	uint32_t expected[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	gid_t held[GUI_DESKTOP_ENTRY_GROUPS_MAX+1U];
	uid_t uid[3],session;
	gid_t gid[3],group;
	size_t count=gui_desktop_entry_group_ids(declared,expected,GUI_DESKTOP_ENTRY_GROUPS_MAX);
	gui_session_app_ids(&session,&group);
	if(getresuid(uid,uid+1,uid+2)<0||getresgid(gid,gid+1,gid+2)<0||capget(&header,data)<0)return false;
	for(size_t i=0;i<3;i++)if(uid[i]!=session||gid[i]!=group)return false;
	if(getgroups(GUI_DESKTOP_ENTRY_GROUPS_MAX+1U,held)!=(int)count)return false;
	for(size_t i=0;i<count;i++)if(held[i]!=(gid_t)expected[i])return false;
	return (data[0].permitted|(uint64_t)data[1].permitted<<32)==granted&&
		(data[0].effective|(uint64_t)data[1].effective<<32)==granted&&
		prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)==1&&setuid(0)<0;
}

/* Run as a service: the principal of a launch, for itself and for one without the role. */
static int session_principal_child(void){
	const uint64_t net_admin=UINT64_C(1)<<CAP_NET_ADMIN;
	int result=0;
	for(int i=0;i<3;i++){
		pid_t child=fork();
		if(!child){
			if(i==2){
				if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)_exit(2);
				_exit(pkgd_test_drop_session(0,0)==EPERM&&!getuid()?0:1);
			}
			if(pkgd_test_drop_session(i,i?net_admin:0))_exit(2);
			_exit(session_app_held(i,i?net_admin:0)?0:1);
		}
		if(child<0||child_exit(child))result|=1<<i;
	}
	return result;
}

static void session_identity_tests(void){
	const uid_t runtime=PKGD_APP_UID_BASE+7U;
	uid_t uid=0,session;
	gid_t gid=0,group;
	int status;
	pid_t child;
	gui_session_app_ids(&session,&group);
	check(pkgd_test_session_policy(false)==EPERM,
		"a package outside the image cannot be installed with the session identity");
	check(pkgd_test_session_policy(true)==0,"a system package may declare the session identity");
	check(!pkgd_test_principal(true,false,runtime,&uid,&gid)&&uid==runtime&&gid==runtime,
		"a system package that declares nothing keeps its own user");
	check(!pkgd_test_principal(true,true,runtime,&uid,&gid)&&uid==session&&gid==group,
		"a system package that declares it runs as the session's apps do");
	errno=0;
	check(pkgd_test_principal(false,true,runtime,&uid,&gid)<0&&errno==EPERM,
		"a record without image provenance cannot be launched with the session identity");
	child=getpid();
	check(pkgd_test_caller(child,runtime,child,session)==runtime,
		"the process launched for a package calls as that package");
	check(pkgd_test_caller(child,runtime,child+1,session)==session,
		"another process of the session's user is not the package");
	check(pkgd_test_caller(child,runtime,child,TEST_UID)==TEST_UID&&!pkgd_test_caller(child,runtime,child,0),
		"no other user is taken for the package");
	child=fork();
	if(!child){
		char*const args[]={(char*)"pkgd-selftest",(char*)"--session-principal",NULL};
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,"pkgd",0,0)<0)_exit(errno==EPERM&&getppid()!=1?125:126);
		/* A service is a program of kifs, which the test's own copy is not. */
		execv("/kifs/bin/ktests",args);
		_exit(126);
	}
	status=child>0?child_exit(child):-1;
	if(status==125){
		puts("SKIP: only process 1 can run the session principal's service");
		return;
	}
	if(status>7)status=-1;
	check(status>=0&&!(status&1),"a session package holds the session's user, group and nothing else");
	check(status>=0&&!(status&2),"a session package keeps exactly its declared groups and capabilities");
	check(status>=0&&!(status&4),"without an identity of its own no process becomes a session package");
}

static void package_privilege_policy_tests(void){
	uint32_t groups=0;
	uint64_t capabilities=0;
	const uint64_t net_admin=UINT64_C(1)<<CAP_NET_ADMIN;
	check(pkgd_test_desktop_policy(false,1,net_admin)==EPERM,
		"a third-party desktop cannot declare privileged groups or capabilities");
	check(pkgd_test_desktop_policy(true,1,net_admin)==0,
		"a system desktop may declare its reviewed groups and capabilities");
	check(pkgd_test_effective_desktop(false,1,net_admin,&groups,&capabilities)==0&&
		!groups&&!capabilities,
		"a legacy third-party record launches with only the GUI group");
	check(pkgd_test_headless_effective_desktop(false,1,net_admin,&groups,&capabilities)==0&&
		!groups&&!capabilities,
		"a legacy third-party headless process launches with no declared privilege");
	check(pkgd_test_effective_desktop(true,1,net_admin,&groups,&capabilities)==0&&
		groups==1&&capabilities==net_admin,
		"a system package keeps the groups and capabilities from its desktop file");
	session_identity_tests();
	check(pkgd_test_component_policy(2000,1000,1001,true,true),
		"an exported activity without a permission opens to another package");
	check(!pkgd_test_component_policy(2000,1000,1001,true,false),
		"an exported activity with an ungranted permission is rejected");
	check(!pkgd_test_component_policy(2000,1000,1001,false,true),
		"a non-exported activity rejects a different UID");
}

static void store_package_modes(const char*root){
	char path[PKGD_PATH_MAX];struct stat st;
	check(!lstat(root,&st)&&S_ISDIR(st.st_mode)&&!st.st_uid&&(st.st_mode&07777)==0555,
		"installed package root is root-owned and read-only");
	if(snprintf(path,sizeof(path),"%s/archive.zip",root)<(int)sizeof(path)&&!lstat(path,&st))
		check(S_ISREG(st.st_mode)&&!st.st_uid&&(st.st_mode&07777)==0444,
			"installed archive has a fixed read-only mode");
	else check(0,"installed archive exists");
	if(snprintf(path,sizeof(path),"%s/record.json",root)<(int)sizeof(path)&&!lstat(path,&st))
		check(S_ISREG(st.st_mode)&&!st.st_uid&&(st.st_mode&07777)==0444,
			"installed record has a fixed read-only mode");
	else check(0,"installed record exists");
	if(snprintf(path,sizeof(path),"%s/application.desktop",root)<(int)sizeof(path)&&!lstat(path,&st))
		check(S_ISREG(st.st_mode)&&!st.st_uid&&(st.st_mode&07777)==0444,
			"installed application descriptor has a fixed read-only mode");
	else check(0,"installed application descriptor exists");
	if(snprintf(path,sizeof(path),"%s/zipfs",root)<(int)sizeof(path)&&!lstat(path,&st))
		check(S_ISDIR(st.st_mode)&&!st.st_uid&&(st.st_mode&07777)==0555,
			"installed package mount point is root-owned and read-only");
	else check(0,"installed package mount point exists");
}

static int store_check(unsigned expected,bool pending){
	char buffer[4096];unsigned packages=0;int result=-1;ssize_t length;bool journal=false;
	int directory=open(PKGD_STORE,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(directory<0)return errno==ENOENT&&!expected?0:-1;
	while((length=getdents64(directory,buffer,sizeof(buffer)))>0)
		for(size_t at=0;at<(size_t)length;){
			selftest_dirent*entry=(selftest_dirent*)(buffer+at);
			char path[PKGD_PATH_MAX];struct stat st;
			if(!entry->record_length||at+entry->record_length>(size_t)length)goto done;
			at+=entry->record_length;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			if(!strncmp(entry->name,".stage-",7)||!strncmp(entry->name,".trash-",7)||
			   strstr(entry->name,".tmp"))goto done;
			if(snprintf(path,sizeof(path),"%s/%s",PKGD_STORE,entry->name)>=(int)sizeof(path))goto done;
			if(lstat(path,&st)<0)goto done;
			if(!strcmp(entry->name,"index.json")){
				if(!S_ISREG(st.st_mode)||st.st_uid||(st.st_mode&07777)!=0444)goto done;
			}else if(pending&&(!strcmp(entry->name,"transaction.json")||
					 !strcmp(entry->name,"transaction.index"))){
				if(!S_ISREG(st.st_mode)||st.st_uid||(st.st_mode&07777)!=0444)goto done;
				journal|=!strcmp(entry->name,"transaction.json");
			}else if(!strncmp(entry->name,"pkg-",4)&&S_ISDIR(st.st_mode)){
				packages++;store_package_modes(path);
			}else goto done;
		}
	if(length<0)goto done;
	result=packages==expected&&(!pending||journal)?0:-1;
done:
	close(directory);return result;
}

static int store_state(unsigned expected){return store_check(expected,false);}

static int app_data_empty(int fd){
	char buffer[4096];ssize_t length;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0)
		for(size_t at=0;at<(size_t)length;){
			selftest_dirent*entry=(selftest_dirent*)(buffer+at);
			if(!entry->record_length||at+entry->record_length>(size_t)length)return -1;
			at+=entry->record_length;
			if(strcmp(entry->name,".")&&strcmp(entry->name,".."))return -1;
		}
	return length<0?-1:0;
}

static int app_data_root_clean(int fd){
	char buffer[4096];ssize_t length;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0)
		for(size_t at=0;at<(size_t)length;){
			selftest_dirent*entry=(selftest_dirent*)(buffer+at);
			if(!entry->record_length||at+entry->record_length>(size_t)length)return -1;
			at+=entry->record_length;
			if(strcmp(entry->name,".")&&strcmp(entry->name,"..")&&
			   strcmp(entry->name,"files")&&strcmp(entry->name,"cache"))return -1;
		}
	return length<0?-1:0;
}

static int app_data_state(const char*id,uid_t uid,bool present,bool empty){
	char path[PKGD_PATH_MAX],child[PKGD_PATH_MAX];struct stat st;int fd=-1,childfd=-1,result=-1;
	static const char*const children[]={"files","cache"};
	if(lstat(PKGD_DATA,&st)<0)return -1;
	if(!S_ISDIR(st.st_mode)||st.st_uid||st.st_gid||(st.st_mode&07777)!=0711){errno=EACCES;return -1;}
	if(snprintf(path,sizeof(path),"%s/%s",PKGD_DATA,id)>=(int)sizeof(path))return -1;
	if(!present){
		if(lstat(path,&st)==0){errno=EEXIST;return -1;}
		return errno==ENOENT?0:-1;
	}
	if(lstat(path,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=uid||st.st_gid!=uid||
	   (st.st_mode&07777)!=0700)return -1;
	if((fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
	for(size_t i=0;i<2;i++){
		if(snprintf(child,sizeof(child),"%s/%s",path,children[i])>=(int)sizeof(child))goto done;
		if(lstat(child,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=uid||st.st_gid!=uid||
		   (st.st_mode&07777)!=0700||(childfd=open(child,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)goto done;
		if(empty&&app_data_empty(childfd)<0)goto done;
		close(childfd);childfd=-1;
	}
	if(empty&&app_data_root_clean(fd)<0)goto done;
	result=0;
done:
	if(childfd>=0)close(childfd);
	close(fd);return result;
}

static int install_file(const char*path,unsigned fault){
	int fd=open(path,O_RDONLY|O_CLOEXEC),result,saved;
	if(fd<0)return -1;
	pkgd_test_fault(fault);result=pkgd_test_install(fd);
	saved=errno;
	pkgd_test_fault(0);close(fd);
	if(result<0)printf("install %s fault %u at %s: %s\n",path,fault,
		pkgd_test_stage(),strerror(saved));
	return result;
}

static int crashed_install(const char*path,unsigned fault){
	int fd=open(path,O_RDONLY|O_CLOEXEC);pid_t child;int status;
	if(fd<0)return -1;
	child=fork();
	if(child==0){pkgd_test_fault(fault);(void)pkgd_test_install(fd);_exit(1);}
	close(fd);if(child<0)return -1;
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL?0:-1;
}

static int crashed_remove(const char*id,unsigned fault){
	pid_t child=fork();int status;
	if(child==0){pkgd_test_fault(fault);(void)pkgd_test_remove(id);_exit(1);}
	if(child<0)return -1;
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL?0:-1;
}

static int installed(const char*id,int64_t code,const char*hash){
	char current[65];int64_t found;
	return pkgd_test_entry(id,&found,current)==0&&found==code&&!strcmp(current,hash);
}

static int package_readable(const char*hash){
	char path[PKGD_PATH_MAX];int fd;
	if(snprintf(path,sizeof(path),PKGD_STORE "/pkg-%.16s/zipfs/manifest.json",hash)>=(int)sizeof(path))return 0;
	fd=open(path,O_RDONLY|O_CLOEXEC);if(fd<0)return 0;close(fd);return 1;
}

static int stored_archive_matches(const char*hash){
	char path[PKGD_PATH_MAX],actual[65];
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));int result=0;
	if(snprintf(path,sizeof(path),PKGD_STORE "/pkg-%.16s/archive.zip",hash)>=(int)sizeof(path))return 0;
	if(manifest&&pkgd_read_archive(path,manifest,actual)==0&&
	   !strcmp(manifest->id,"hello-world")&&!strcmp(actual,hash))result=1;
	free(manifest);return result;
}

static bool local_offset(time_t value,long offset,const char*name){
	struct tm local;
	bool result;
	if(!localtime_r(&value,&local)){printf("local time failed\n");return false;}
	result=local.tm_gmtoff==offset&&local.tm_zone&&!strcmp(local.tm_zone,name);
	if(!result)printf("local time: offset %ld name %s\n",local.tm_gmtoff,
		local.tm_zone?local.tm_zone:"(null)");
	return result;
}

static bool overlay_link(char*target,size_t size){
	ssize_t length=readlink("/var/lib/auxiliaryos/tzdata/zoneinfo",target,size-1U);
	if(length<=0||(size_t)length>=size)return false;
	target[length]=0;
	return strstr(target,"/tzdata/pkg-")!=NULL;
}

static int copy_file(const char*source,const char*destination);
static bool fixture_key_setup(const char*file,const char*path);

static void tzdata_tests(void){
	char target[512],before[512],archive[PKGD_PATH_MAX],backup[]=TZDATA_DIR "/.archive-test";
	char hash[65];time_t zero=0;int fd,bus=-1,policy=-1;
	unlink("/var/lib/auxiliaryos/tzdata/zoneinfo");
	unsetenv("TZDIR");
	setenv("TZ",":Test/Zone",1);
	check(local_offset(zero,0,"UTC"),"a time zone package starts without an overlay");
	fd=open(fixture("tzdata-tampered.zip"),O_RDONLY|O_CLOEXEC);
	check(fd>=0&&pkgd_test_install(fd)<0&&errno==EKEYREJECTED,
		"a time zone package with a bad signature is rejected");
	if(fd>=0)close(fd);
	fd=open(fixture("tzdata-v1.zip"),O_RDONLY|O_CLOEXEC);
	int installed=fd<0?-1:pkgd_test_install(fd),install_error=errno;
	check(installed==0,"the first signed time zone package installs");
	if(installed<0)printf("time zone package install: %s at %s\n",
		strerror(install_error),pkgd_test_stage());
	if(fd>=0)close(fd);
	check(overlay_link(target,sizeof(target)),
		"installing the package publishes its zoneinfo overlay");
	fd=open("/var/lib/auxiliaryos/tzdata/zoneinfo/Test/Zone",O_RDONLY|O_CLOEXEC);
	check(fd>=0,"the overlay exposes time zone files");
	if(fd<0)printf("time zone overlay open: %s\n",strerror(errno));
	if(fd>=0){
		char copied[256],fixture_zone[256];
		ssize_t copied_length=read(fd,copied,sizeof(copied));
		int fixture_fd=open("/tests/tzdata/Test/Zone",O_RDONLY|O_CLOEXEC);
		ssize_t fixture_length=fixture_fd<0?-1:read(fixture_fd,fixture_zone,
			sizeof(fixture_zone));
		if(fixture_fd>=0)close(fixture_fd);
		check(copied_length>0&&copied_length==fixture_length&&
			!memcmp(copied,fixture_zone,(size_t)copied_length),
			"the overlay copy matches the package time zone file");
		close(fd);
	}
	check(!getenv("TZDIR")&&getenv("TZ")&&!strcmp(getenv("TZ"),":Test/Zone"),
		"the time zone test environment selects the overlay");
	check(local_offset(zero,3600,"TST"),
		"the overlay changes localtime in the installing process");
	check(pkgd_test_entry("tzdata-selftest",NULL,hash)==0&&
		snprintf(archive,sizeof(archive),PKGD_STORE "/pkg-%.16s/archive.zip",hash)<
		(int)sizeof(archive),"locate the installed time zone archive");
	check(overlay_link(before,sizeof(before))&&copy_file(archive,backup)==0,
		"back up the installed time zone archive");
	check(copy_file(fixture("tzdata-v2.zip"),archive)==0,
		"replace the installed archive without updating the index");
	bus=ipcbus_create();
	check(bus>=0&&pkgd_test_tzdata_settle(bus)<0&&errno==EKEYREJECTED,
		"reconcile rejects an archive that differs from the index");
	check(local_offset(zero,3600,"TST")&&overlay_link(target,sizeof(target))&&
		!strcmp(before,target),"a rejected archive leaves the overlay unchanged");
	check(copy_file(backup,archive)==0&&pkgd_test_tzdata_settle(bus)==0,
		"the original archive restores the verified overlay");
	policy=ipcbus_create();
	pkgd_test_policy_invalid(policy,true);
	check(policy>=0&&policy!=bus&&pkgd_policy_valid(bus)&&
		!pkgd_policy_valid(policy),
		"the service policy lookup can fail while the caller policy and key remain valid");
	check(policy>=0&&pkgd_test_tzdata_settle_with_policy(bus,policy)<0&&
		errno==EKEYREJECTED&&
		local_offset(zero,3600,"TST")&&overlay_link(target,sizeof(target))&&
		!strcmp(before,target),
		"reconcile rejects an invalid policy and preserves the verified overlay");
	pkgd_test_policy_invalid(policy,false);
	check(policy>=0&&pkgd_policy_valid(policy)&&
		pkgd_test_tzdata_settle_with_policy(bus,policy)==0,
		"reconcile restores the overlay after the policy namespace returns");
	check(bus>=0&&conf_delete(bus,PKGD_SECURITY_NS,"/keys/tzdata")==0&&
		pkgd_test_tzdata_settle(bus)<0&&errno==EKEYREJECTED,
		"reconcile rejects an archive when its signing key lookup fails");
	check(fixture_key_setup("tzdata.pem","/keys/tzdata")&&
		pkgd_test_tzdata_settle(bus)==0,
		"reconcile restores the overlay after the signing key returns");
	unlink(backup);
	if(bus>=0){ipcbus_destroy(bus);bus=-1;}
	if(policy>=0){ipcbus_destroy(policy);policy=-1;}
	fd=open(fixture("tzdata-v2.zip"),O_RDONLY|O_CLOEXEC);
	installed=fd<0?-1:pkgd_test_install(fd),install_error=errno;
	check(installed==0,"a newer signed time zone package replaces it");
	if(installed<0)printf("time zone package update: %s at %s\n",
		strerror(install_error),pkgd_test_stage());
	if(fd>=0)close(fd);
	check(local_offset(zero,7200,"TST"),"updating the package changes localtime again");
	check(pkgd_test_remove("tzdata-selftest")==0&&
		readlink("/var/lib/auxiliaryos/tzdata/zoneinfo",target,sizeof(target))<0&&
		errno==ENOENT,
		"removing the package withdraws the overlay");
	check(local_offset(zero,0,"UTC"),"local time returns to UTC after package removal");
	unsetenv("TZ");
}

static int copy_file(const char*source,const char*destination){
	char buffer[4096];struct stat st;int in=-1,out=-1,result=-1;size_t used=0;
	if((in=open(source,O_RDONLY|O_CLOEXEC))<0||fstat(in,&st)<0||st.st_size<0||
	   (out=open(destination,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)goto done;
	while(used<(size_t)st.st_size){
		ssize_t got=read(in,buffer,sizeof(buffer)<(size_t)st.st_size-used?
			sizeof(buffer):(size_t)st.st_size-used);
		if(got<=0||write(out,buffer,(size_t)got)!=(ssize_t)got)goto done;
		used+=(size_t)got;
	}
	result=0;
done:
	if(out>=0)close(out);
	if(in>=0)close(in);
	return result;
}

static int write_text_file(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0444);
	size_t length=strlen(text),used=0;
	if(fd<0)return -1;
	while(used<length){
		ssize_t written=write(fd,text+used,length-used);
		if(written<=0){close(fd);return -1;}
		used+=(size_t)written;
	}
	if(fchmod(fd,0444)<0||close(fd)<0)return -1;
	return 0;
}

static int overwrite_fd(int fd,const char*path){
	char buffer[4096];struct stat st;int in=-1,result=-1;size_t used=0;
	if((in=open(path,O_RDONLY|O_CLOEXEC))<0||fstat(in,&st)<0||st.st_size<0||
	   ftruncate(fd,st.st_size)<0)goto done;
	while(used<(size_t)st.st_size){
		ssize_t got=read(in,buffer,sizeof(buffer)<(size_t)st.st_size-used?
			sizeof(buffer):(size_t)st.st_size-used);
		if(got<=0||pwrite(fd,buffer,(size_t)got,(off_t)used)!=(off_t)got)goto done;
		used+=(size_t)got;
	}
	result=0;
done:
	if(in>=0)close(in);
	return result;
}

static void fixture_tests(void){
	static const char*const hostile[]={
		"unsafe-symlink.zip","unsafe-hardlink.zip","unsafe-type.zip","unsafe-device.zip","unsafe-fifo.zip",
		"unsafe-traversal.zip","unsafe-absolute.zip","unsafe-duplicate.zip",
		"unsafe-case.zip","unsafe-bomb.zip","unsafe-total.zip","unsafe-count.zip",
		"unsafe-depth.zip","unsafe-missing-icon.zip","unsafe-icon-dir.zip",
		"unsafe-missing-activity.zip","unsafe-malformed-metadata.zip",
		"unsafe-manifest-limit.zip",
		"nonascii-utf8.zip","nonascii-cp437.zip",
	};
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	for(size_t i=0;i<sizeof(hostile)/sizeof(hostile[0]);i++){
		char message[160];
		snprintf(message,sizeof(message),"%s is rejected",hostile[i]);
		check(manifest&&load(fixture(hostile[i]),manifest)<0,message);
	}
	check(manifest&&load(fixture("hello-world.zip"),manifest)==0,"hello-world manifest parses");
	check(manifest&&!strcmp(manifest->id,"hello-world")&&manifest->code==1&&
	      manifest->config_count==1&&manifest->activity_count==1&&
	      !strcmp(pkgd_manifest_title(manifest,"zh-CN"),"你好世界")&&
	      !strcmp(pkgd_manifest_title(manifest,"en"),"Hello World"),
		"sample app metadata");
	check(manifest&&load(fixture("hello-world-fallback.zip"),manifest)==0&&
	      !strcmp(pkgd_manifest_title(manifest,"zh-CN"),"回退名称"),
	      "a missing desktop Name uses the localized manifest label");
	check(manifest&&load(fixture("sophon-theme.zip"),manifest)==0&&manifest->config_count==1&&
	      manifest->configs[0].type==PKGD_CONFIG_ICON_THEME&&!strcmp(manifest->id,"legacy-sophon-god")&&
	      !strcmp(manifest->name,"Sophon God Theme"),"legacy icon-theme archive is synthesized");
	check(manifest&&load(fixture("sweat-smile-theme.zip"),manifest)==0&&manifest->config_count==1&&
	      manifest->configs[0].type==PKGD_CONFIG_ICON_THEME&&!strcmp(manifest->id,"legacy-sweat-smile")&&
	      !strcmp(manifest->name,"Sweat Smile Theme"),"second legacy icon-theme archive is synthesized");
	{
		char hash[65];
		int result=manifest?pkgd_read_archive(fixture("tzdata-v1.zip"),manifest,hash):-1;
		if(result<0)printf("time zone archive validation: %s\n",strerror(errno));
		check(result==0&&
			manifest->config_count==1&&manifest->configs[0].type==PKGD_CONFIG_TZDATA&&
			!strcmp(manifest->configs[0].entry,"/zoneinfo"),
			"a signed time zone archive validates its overlay directory");
	}
	{
		const char*unknown=fixture("unknown-layout.zip");FILE*file=fopen(unknown,"wb");
		static const unsigned char empty_zip[]={0x50,0x4b,0x05,0x06,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
		check(file&&fwrite(empty_zip,1,sizeof(empty_zip),file)==sizeof(empty_zip)&&!fclose(file)&&
		      load(unknown,manifest)<0,"archive with no known layout is rejected");unlink(unknown);
	}
	free(manifest);
}

static void direct_zipfs_tests(void){
	static const char*const unsafe[]={
		"unsafe-symlink.zip","unsafe-hardlink.zip","unsafe-type.zip","unsafe-device.zip","unsafe-fifo.zip",
		"unsafe-traversal.zip","unsafe-absolute.zip","unsafe-duplicate.zip",
		"unsafe-case.zip","unsafe-bomb.zip","unsafe-total.zip","unsafe-count.zip",
		"unsafe-depth.zip",
	};
	char source[PKGD_PATH_MAX];struct stat st;
	check(!mkdir("/var/lib/auxiliaryos",0755)||errno==EEXIST,"create package state directory");
	check(!mkdir(TEST_MOUNT,0700)||errno==EEXIST,"create package mount point");
	for(size_t i=0;i<sizeof(unsafe)/sizeof(unsafe[0]);i++){
		char message[160];
		snprintf(source,sizeof(source),"pkgzip://[%s]",fixture(unsafe[i]));
		int mounted=mount(source,TEST_MOUNT,"pkgzip",MS_RDONLY|MS_NODEV|MS_NOSUID,NULL)==0;
		if(mounted)(void)umount(TEST_MOUNT);
		snprintf(message,sizeof(message),"pkgzip mount rejects %s",unsafe[i]);
		check(!mounted,message);
	}
	snprintf(source,sizeof(source),"pkgzip://[%s]",fixture("hello-world.zip"));
	check(mount(source,TEST_MOUNT,"pkgzip",MS_RDONLY|MS_NODEV|MS_NOSUID,NULL)==0,
		"pkgzip mount accepts a canonical package");
	{
		struct stat dir_status,file_status;
		char xml[64];
		ssize_t length=-1;
		int dirfd=open(TEST_MOUNT,O_RDONLY|O_DIRECTORY|O_CLOEXEC),filefd=-1;
		bool directory=dirfd>=0&&fstat(dirfd,&dir_status)==0&&S_ISDIR(dir_status.st_mode);
		check(directory,"pkgzip crossed mount root descriptor is a directory");
		if(directory)filefd=openat(dirfd,"apps/main.xml",O_RDONLY|O_CLOEXEC);
		if(filefd>=0&&fstat(filefd,&file_status)==0&&S_ISREG(file_status.st_mode))
			length=read(filefd,xml,sizeof(xml));
		check(filefd>=0&&length>0,"pkgzip reads main XML relative to its root descriptor");
		if(filefd>=0)close(filefd);
		if(dirfd>=0)close(dirfd);
	}
	check(!lstat(TEST_MOUNT "/assets/icon.svg",&st)&&S_ISREG(st.st_mode)&&
		(st.st_mode&07777)==0444,
		"pkgzip exposes regular package files read-only");
	check(lstat(TEST_MOUNT "/escape",&st)<0,"pkgzip hid the rejected special entry");
	(void)umount(TEST_MOUNT);(void)rmdir(TEST_MOUNT);
}

static int call_status(const char*path,const char*name,ipcbus_writer*writer){
	int bus=ipcbus_create(),status;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(bus<0)return -errno;
	int result=ipcbus_call_method_writer(bus,path,name,writer,&reply);
	status=result<0?-errno:reply.status;
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);return status;
}

static int unit_action_status(const char*action,const char*name){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,name);
	ipcbus_write_map_end(&writer);
	int status=call_status("/system/esysmgr",action,&writer);
	ipcbus_writer_fini(&writer);return status;
}

static pid_t unit_main_pid(const char*name){
	int bus=ipcbus_create();pid_t pid=-1;int64_t value;
	ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,name);
	ipcbus_write_map_end(&writer);
	if(bus>=0&&ipcbus_call_method_writer(bus,"/system/esysmgr","Get",&writer,&reply)>=0&&
	   reply.status>=0&&ipcbus_view_int(ipcbus_view_get(reply.value,"main-pid"),&value)&&value>0)
		pid=(pid_t)value;
	ipcbus_writer_fini(&writer);
	if(bus>=0){ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);}return pid;
}

static bool service_restart(const char*name){
	pid_t before=unit_main_pid(name),after;
	if(before<=0||unit_action_status("Restart",name)<0)return false;
	for(unsigned i=0;i<100;i++){
		usleep(50000);
		after=unit_main_pid(name);
		if(after>0&&after!=before)return true;
	}
	return false;
}

static int apps_status(const char*name,const char*id,const char*descriptor){
	ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,id);
	if(descriptor){ipcbus_write_key(&writer,"descriptor");ipcbus_write_string(&writer,descriptor);}
	ipcbus_write_map_end(&writer);
	int status=call_status(PKGD_APPS_PATH,name,&writer);
	ipcbus_writer_fini(&writer);return status;
}

static int launch_status(const char*id,const char*activity){
	ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,id);
	ipcbus_write_key(&writer,"activity");ipcbus_write_string(&writer,activity);
	ipcbus_write_map_end(&writer);
	int status=call_status(PKGD_PATH,"Launch",&writer);
	ipcbus_writer_fini(&writer);return status;
}

enum launch_args_shape{
	LAUNCH_ARGS_ARRAY,LAUNCH_ARGS_STRING,LAUNCH_ARGS_BLOB,LAUNCH_ARGS_LARGE,LAUNCH_ARGS_DEEP,
};

static int launch_args_status(const char*id,enum launch_args_shape shape){
	static char large[PKGD_LAUNCH_ARGS_MAX+1U];
	ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,id);
	ipcbus_write_key(&writer,"args");
	if(shape==LAUNCH_ARGS_STRING)ipcbus_write_string(&writer,"/file");
	else{
		unsigned depth=shape==LAUNCH_ARGS_DEEP?PKGD_LAUNCH_ARGS_DEPTH+1U:1U;
		for(unsigned i=0;i<depth;i++)ipcbus_write_array_begin(&writer);
		if(shape==LAUNCH_ARGS_BLOB)ipcbus_write_blob(&writer,"x",1);
		else if(shape==LAUNCH_ARGS_LARGE){
			memset(large,'a',sizeof(large));
			ipcbus_write_stringn(&writer,large,sizeof(large));
		}else ipcbus_write_string(&writer,"/file");
		for(unsigned i=0;i<depth;i++)ipcbus_write_array_end(&writer);
	}
	ipcbus_write_map_end(&writer);
	int status=call_status(PKGD_PATH,"Launch",&writer);
	ipcbus_writer_fini(&writer);return status;
}

static int identity_status(uid_t uid,char*id,size_t size,bool*empty){
	int bus=ipcbus_create(),status=-1;ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	const char*text;int64_t revision;
	if(bus<0)return -errno;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,(int64_t)uid);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"QueryIdentity",&writer,&reply)<0){status=-errno;goto done;}
	if(reply.status<0){status=reply.status;goto done;}
	text=ipcbus_view_string(ipcbus_view_get(reply.value,"id"),NULL);
	if(!text||!text[0]||strlen(text)>=size||
	   !ipcbus_view_int(ipcbus_view_get(reply.value,"permissionsRevision"),&revision)||revision!=0){
		status=-EINVAL;goto done;
	}
	if(id)strcpy(id,text);
	if(empty)*empty=ipcbus_view_count(ipcbus_view_get(reply.value,"permissions"))==0;
	status=0;
done:
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);return status;
}

static bool published_policy(void){
	int bus=ipcbus_create();ipcbus_result version={0},policy={0};
	int64_t value;const char*memory_class;bool result=false;
	if(bus<0)return false;
	if(ipcbus_read_property(bus,PKGD_PATH,"FrameworkVersion",&version)<0)goto done;
	if(!ipcbus_view_int(version.value,&value)||value!=PKGD_FRAMEWORK_VERSION||
	   ipcbus_read_property(bus,PKGD_PATH,"InstancePolicy",&policy)<0||
	   ipcbus_view_type(policy.value)!=IPCBUS_TYPE_MAP)goto done;
	if(!ipcbus_view_int(ipcbus_view_get(policy.value,"revision"),&value)||value<1||
	   !ipcbus_view_int(ipcbus_view_get(policy.value,"perAppLimit"),&value)||
	   value<PKGD_INSTANCE_LIMIT_MIN||value>PKGD_INSTANCE_LIMIT_MAX||
	   !ipcbus_view_int(ipcbus_view_get(policy.value,"systemTaskLimit"),&value)||value<1)goto done;
	memory_class=ipcbus_view_string(ipcbus_view_get(policy.value,"memoryClass"),NULL);
	result=memory_class&&(!strcmp(memory_class,"low")||!strcmp(memory_class,"normal")||
		!strcmp(memory_class,"high"));
done:
	ipcbus_result_release(bus,&version);ipcbus_result_release(bus,&policy);
	ipcbus_destroy(bus);return result;
}

static bool descriptor_contains(const char*path,const char*needle){
	char text[2048];ssize_t length;bool result=false;
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	length=read(fd,text,sizeof(text)-1U);
	if(length>0){text[length]=0;result=strstr(text,needle)!=NULL;}
	close(fd);return result;
}

static int list_status(const char*path,const char*id){
	int bus=ipcbus_create(),found=0;ipcbus_result reply={0};
	if(bus<0)return -1;
	if(ipcbus_call_method(bus,path,"List",NULL,&reply)<0||reply.status<0)goto done;
	for(size_t i=0;i<ipcbus_view_count(reply.value);i++){
		const char*value=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(reply.value,i),"id"),NULL);
		if(value&&!strcmp(value,id))found=1;
	}
done:
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);return found;
}

static int enumerate_status(const char*id){
	int bus=ipcbus_create(),found=0;ipcbus_result reply={0};
	if(bus<0)return -1;
	if(ipcbus_call_method(bus,PKGD_APPS_PATH,"Enumerate",NULL,&reply)<0||reply.status<0)goto done;
	for(size_t i=0;i<ipcbus_view_count(reply.value);i++){
		const char*value=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(reply.value,i),"id"),NULL);
		if(value&&!strcmp(value,id))found=1;
	}
done:
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);return found;
}

static int answer_prompt(int64_t id,int choice){
	ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,id);
	ipcbus_write_key(&writer,"choice");ipcbus_write_int(&writer,choice);
	ipcbus_write_map_end(&writer);
	int status=call_status("/system/portal","TestAnswer",&writer);
	ipcbus_writer_fini(&writer);return status;
}

static int child_exit(pid_t child);

static bool prompt_find(const char*title,const char*body,pid_t child,
	volatile int*finished,int64_t*out){
	const unsigned int timeout_ms = 620000, poll_ms = 50;
	unsigned int elapsed = 0;

	for (; elapsed < timeout_ms; elapsed += poll_ms) {
		if(finished&&__atomic_load_n(finished,__ATOMIC_ACQUIRE))return false;
		int bus=ipcbus_create();ipcbus_result reply={0};
		if(bus>=0){
			ipcbus_set_timeout(bus,TEST_WAIT_MS);
			if(ipcbus_call_method(bus,"/system/portal","TestInspect",NULL,&reply)>=0&&reply.status>=0){
				for(size_t i=0;i<ipcbus_view_count(reply.value);i++){
					ipcbus_view item=ipcbus_view_at(reply.value,i),request=ipcbus_view_get(item,"request");
					const char*candidate_title=ipcbus_view_string(ipcbus_view_get(request,"title"),NULL);
					const char*candidate_body=ipcbus_view_string(ipcbus_view_get(request,"body"),NULL);
					int64_t uid,id;bool active=false;
					ipcbus_view_int(ipcbus_view_get(item,"uid"),&uid);
					ipcbus_view_bool(ipcbus_view_get(item,"active"),&active);
					if(active&&!uid&&candidate_title&&candidate_body&&!strcmp(candidate_title,title)&&
					   strstr(candidate_body,body)&&ipcbus_view_int(ipcbus_view_get(item,"id"),&id)){
						*out=id;ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);return true;
					}
				}
			}
			ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);
		}
		usleep(poll_ms*1000U);
		if(child>0){
			int status,waited=waitpid(child,&status,WNOHANG);
			if(waited==child){
				child_exit(child);return false;
			}
			if(waited<0&&errno!=EINTR)return false;
		}
	}
	return false;
}

static bool prompt_wait(pid_t child,const char*title,const char*body,int64_t*out){
	return prompt_find(title,body,child,NULL,out);
}

typedef struct prompt_operation{
	int(*run)(void*);
	void*opaque;
	int result;
	volatile int finished;
}prompt_operation;

static void*run_prompt_operation(void*opaque){
	prompt_operation*operation=opaque;
	operation->result=operation->run(operation->opaque);
	__atomic_store_n(&operation->finished,1,__ATOMIC_RELEASE);
	return NULL;
}

static pid_t spawn(char*const argv[]){
	pid_t child=fork();
	if(child<0)return -1;
	if(!child){execv(argv[0],argv);_exit(127);}
	return child;
}

static int child_exit(pid_t child){
	int status;pid_t reaped;
	if(child<0)return -1;
	do reaped=waitpid(child,&status,0);while(reaped<0&&errno==EINTR);
	if(reaped<0)return -1;
	if(!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void apphost_identity_test(void){
	static const char root[]="/tmp/pkgd-apphost-identity";
	static const char manifest[]=
		"{\"schema\":1,\"id\":\"identity-test\","
		"\"version\":{\"name\":\"1\",\"code\":1},"
		"\"desktopEntry\":\"/identity-test.desktop\","
		"\"label\":{\"default\":\"Identity test\"},"
		"\"runtime\":{\"kind\":\"script\",\"engine\":\"lua\"},"
		"\"activities\":[{\"id\":\"identity.main\",\"exported\":true,"
		"\"entry\":{\"view\":\"/ui/main.xml\",\"css\":\"/ui/main.css\","
		"\"script\":\"/scripts/main.lua\"},\"filters\":[{\"actions\":"
		"[\"org.auxiliaryos.intent.action.MAIN\"],\"categories\":"
		"[\"org.auxiliaryos.intent.category.LAUNCHER\"],\"data\":[]}]}],"
		"\"services\":[],\"receivers\":[]}";
	static const char xml[]=
		"<component><view name=\"root\"><lv_label name=\"status\" "
		"text=\"identity\"/></view></component>";
	static const char css[]=".root{background-color:#101010;}";
	static const char script[]="local status = sys.call('ui.find', 'status')";
	static const char desktop[]="[Desktop Entry]\nType=Application\nName=Identity test\nExec=/bin/true\n";
	char ui[128]={0},scripts[128]={0},manifest_path[128]={0};
	char desktop_path[128]={0},xml_path[128]={0},css_path[128]={0},script_path[128]={0};
	char fd_text[24],output[1024]={0};
	int fd=-1,launchfd=-1,pipefd[2]={-1,-1};size_t used=0;
	pid_t child=-1;int status=-1;
	uid_t app_uid=PKGD_APP_UID_BASE;
	(void)rmdir(root);
	check(!mkdir(root,0755),"create a valid apphost identity bundle");
	if(snprintf(ui,sizeof(ui),"%s/ui",root)>=(int)sizeof(ui)||
	   snprintf(scripts,sizeof(scripts),"%s/scripts",root)>=(int)sizeof(scripts)||
	   snprintf(manifest_path,sizeof(manifest_path),"%s/manifest.json",root)>=(int)sizeof(manifest_path)||
	   snprintf(desktop_path,sizeof(desktop_path),"%s/identity-test.desktop",root)>=(int)sizeof(desktop_path)||
	   snprintf(xml_path,sizeof(xml_path),"%s/ui/main.xml",root)>=(int)sizeof(xml_path)||
	   snprintf(css_path,sizeof(css_path),"%s/ui/main.css",root)>=(int)sizeof(css_path)||
	   snprintf(script_path,sizeof(script_path),"%s/scripts/main.lua",root)>=(int)sizeof(script_path))
		goto cleanup;
	check(!mkdir(ui,0755)&&!mkdir(scripts,0755)&&
		!write_text_file(manifest_path,manifest)&&!write_text_file(desktop_path,desktop)&&
		!write_text_file(xml_path,xml)&&
		!write_text_file(css_path,css)&&!write_text_file(script_path,script),
		"write a complete apphost identity bundle");
	fd=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	launchfd=fd>=0?fcntl(fd,F_DUPFD,32):-1;
	check(launchfd>=0&&fcntl(launchfd,F_SETFD,0)==0,
		"pass a valid non-CLOEXEC bundle fd to apphost");
	check(pipe2(pipefd,O_CLOEXEC)==0,"capture the apphost identity diagnostic");
	if(launchfd<0||pipefd[0]<0||pipefd[1]<0||
	   snprintf(fd_text,sizeof(fd_text),"%d",launchfd)>=(int)sizeof(fd_text))goto cleanup;
	child=fork();
	if(!child){
		char*const args[]={(char*)"/bin/apphost",fd_text,(char*)"identity.main",NULL};
		close(pipefd[0]);
		if(dup2(pipefd[1],STDOUT_FILENO)<0||dup2(pipefd[1],STDERR_FILENO)<0||
		   setgroups(0,NULL)<0||setgid(app_uid)<0||setuid(app_uid)<0)_exit(127);
		execv(args[0],args);_exit(127);
	}
	close(pipefd[1]);pipefd[1]=-1;
	status=child_exit(child);child=-1;
	while(pipefd[0]>=0&&used<sizeof(output)-1U){
		ssize_t got=read(pipefd[0],output+used,sizeof(output)-used-1U);
		if(got<=0)break;
		used+=(size_t)got;output[used]=0;
	}
	check(status==1&&strstr(output,"apphost: identity rejected")!=NULL,
		"direct apphost execution reports identity rejection before bundle load");
cleanup:
	if(child>0){kill(child,SIGKILL);child_exit(child);}
	if(pipefd[0]>=0)close(pipefd[0]);
	if(pipefd[1]>=0)close(pipefd[1]);
	if(fd>=0)close(fd);
	if(launchfd>=0)close(launchfd);
	(void)unlink(script_path);(void)unlink(css_path);(void)unlink(xml_path);
	(void)unlink(desktop_path);(void)unlink(manifest_path);(void)rmdir(scripts);(void)rmdir(ui);(void)rmdir(root);
}

static void apphost_launch_failure_test(void){
	static const char apphost[]="/bin/apphost";
	static const char hidden[]="/bin/apphost.exec-failure";
	int result,launch_errno,restored;
	if(rename(apphost,hidden)<0){
		check(0,"hide the shipped apphost for the launch failure path");
		return;
	}
	errno=0;result=pkgd_test_launch();launch_errno=errno;
	restored=rename(hidden,apphost);
	check(restored==0,"restore the shipped apphost after the launch failure path");
	check(result<0&&launch_errno==ENOENT,
		"the real package launch reports an apphost exec failure");
	check(!pkgd_test_running("hello-world"),
		"an apphost exec failure is not recorded as a running package");
	check(namespace_settle()==0,
		"an apphost exec failure settles namespace reconciliation");
}

static bool process_status_field(pid_t pid,const char*field,char*out,size_t len){
	char path[64],text[4096],*line,*end;
	ssize_t n;
	int fd;
	if(!out||!len)return false;
	out[0]=0;
	snprintf(path,sizeof(path),"/proc/%d/status",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return false;
	n=read(fd,text,sizeof(text)-1);
	close(fd);
	if(n<=0)return false;
	text[n]=0;
	for(line=text;line;line=end?end+1:NULL){
		end=strchr(line,'\n');
		if(!strncmp(line,field,strlen(field))&&line[strlen(field)]==':'){
			const char*value=line+strlen(field)+1;
			while(*value==' '||*value=='\t')value++;
			snprintf(out,len,"%.*s",(int)(end?end-value:strlen(value)),value);
			return true;
		}
	}
	return false;
}

static bool app_launch_hardened(pid_t pid){
	static const char*const empty[]={"CapInh","CapPrm","CapEff","CapAmb"};
	char value[64];
	for(size_t i=0;i<sizeof(empty)/sizeof(*empty);i++)
		if(!process_status_field(pid,empty[i],value,sizeof(value))||strtoull(value,NULL,16))return false;
	return process_status_field(pid,"NoNewPrivs",value,sizeof(value))&&strtoul(value,NULL,10)==1;
}

static int reject_prompt(pid_t child,const char*title,const char*body,bool accept,const char*message){
	int64_t id;
	if(!prompt_wait(child,title,body,&id)){
		kill(child,SIGKILL);child_exit(child);check(0,message);return -1;
	}
	check(answer_prompt(id,accept?1:0)==0,message);
	return child_exit(child);
}

static int child_apps_call(const char*name,const char*id,const char*descriptor){
	pid_t child=fork();
	if(child<0)return -1;
	if(!child){
		setgroups(0,NULL);setgid(TEST_GID);setuid(TEST_UID);
		int status=apps_status(name,id,descriptor);
		_exit(status==-EPERM?0:1);
	}
	return child_exit(child);
}

static int service_install_override(int fd,bool override){
	int bus=ipcbus_create(),result=-1,saved=0;ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(bus<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);
	ipcbus_write_key(&writer,"override");ipcbus_write_bool(&writer,override);ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Install",&writer,&reply)<0)saved=errno;
	else if(reply.status<0)saved=-reply.status;else result=0;
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);errno=saved;return result;
}

static int service_install_fd(int fd){return service_install_override(fd,false);}

static int install_as_test_owner(const char*source){
	int fd=open(source,O_RDONLY|O_CLOEXEC);int64_t prompt;pid_t child;int status;
	if(fd<0)return -1;
	child=fork();
	if(child<0){close(fd);return -1;}
	if(!child){
		if(setgroups(0,NULL)<0||setgid(TEST_GID)<0||setuid(TEST_UID)<0)_exit(1);
		_exit(service_install_fd(fd)==0?0:1);
	}
	close(fd);
	if(!prompt_wait(child,"Install package","hello-world\nsha256 ",&prompt)){
		if(waitpid(child,&status,WNOHANG)==0){kill(child,SIGKILL);(void)child_exit(child);}
		return -1;
	}
	if(answer_prompt(prompt,1)<0){
		if(waitpid(child,&status,WNOHANG)==0){kill(child,SIGKILL);(void)child_exit(child);}
		return -1;
	}
	return child_exit(child);
}

static int package_status(const char*method,const char*id){
	ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,id);
	ipcbus_write_map_end(&writer);int result=call_status(PKGD_PATH,method,&writer);
	ipcbus_writer_fini(&writer);return result;
}

static void launch_admission_tests(void){
	pid_t holders[GUI_TASKS_PER_UID]={0};
	uid_t uid=pkgd_test_runtime();
	size_t admitted=0;
	int gate[2];
	if(pipe(gate)<0){check(0,"create desktop task admission fixture");return;}
	for(size_t i=0;i<GUI_TASKS_PER_UID;i++){
		holders[i]=fork();
		if(!holders[i]){
			char byte;
			close(gate[1]);
			(void)read(gate[0],&byte,1);
			_exit(0);
		}
		if(holders[i]>0){
			ipcbus_writer writer;
			ipcbus_writer_init(&writer,NULL,0);
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,holders[i]);
			ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,uid);
			ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,"hello-world");
			ipcbus_write_map_end(&writer);
			int status=call_status(GUI_TASK_PATH,"Admit",&writer);
			ipcbus_writer_fini(&writer);
			if(!status)admitted++;
		}
	}
	close(gate[0]);
	check(admitted==GUI_TASKS_PER_UID,"fill the desktop task quota for the package UID");
	check(launch_status("hello-world","")==-ENOSPC,"Launch returns the desktop admission refusal");
	close(gate[1]);
	for(size_t i=0;i<GUI_TASKS_PER_UID;i++)if(holders[i]>0)child_exit(holders[i]);
	check(launch_status("hello-world","")==0&&package_status("Stop","hello-world")==0,
		"Launch succeeds after the desktop task quota is released");
	check(launch_args_status("hello-world",LAUNCH_ARGS_ARRAY)==0&&package_status("Stop","hello-world")==0,
		"an application is launched with arguments");
}

static void authorization_tests(const char*source,bool installed){
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)<0||setgid(1002)<0||setuid(1002)<0)_exit(1);
		ipcbus_value*value=ipcbus_value_bool(true);
		bool ok=value&&security_set("/developer",value)<0&&security_set("/installers/1002",value)<0;
		ipcbus_value_free(value);
		int fd=open(source,O_RDONLY|O_CLOEXEC);
		ok=ok&&fd>=0&&service_install_fd(fd)<0;
		if(fd>=0)close(fd);
		ok=ok&&package_status("Remove","hello-world")==-EACCES;
			ok=ok&&identity_status(PKGD_APP_UID_BASE,NULL,0,NULL)==-EACCES;
		if(installed)ok=ok&&launch_status("hello-world","hello-world.main")==-EACCES&&
			package_status("Stop","hello-world")==-EACCES&&
			package_status("Clear","hello-world")==-EACCES&&
			!list_status(PKGD_PATH,"hello-world")&&!enumerate_status("hello-world");
		_exit(ok?0:1);
	}
	check(child>0&&child_exit(child)==0,installed?
		"another user cannot launch, stop, clear, remove, enumerate or change policy":
		"unprivileged caller cannot grant itself trust or install without a role");
}

static void granted_owner_tests(const char*upgrade){
	ipcbus_value*allowed=ipcbus_value_bool(true),*denied=ipcbus_value_bool(false);
	check(allowed&&security_set("/installers/1002",allowed)==0,"grant a second installer for ownership tests");
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)<0||setgid(1002)<0||setuid(1002)<0)_exit(1);
		int fd=open(upgrade,O_RDONLY|O_CLOEXEC);
		bool ok=fd>=0&&service_install_fd(fd)<0&&errno==EACCES;
		if(fd>=0)close(fd);
		ok=ok&&package_status("Remove","hello-world")==-EACCES;
		_exit(ok?0:1);
	}
	check(child>0&&child_exit(child)==0,"granted installer cannot remove or upgrade another owner's package");
	check(denied&&security_set("/installers/1002",denied)==0,"revoke the second installer grant");
	ipcbus_value_free(allowed);ipcbus_value_free(denied);
}

static void launch_integrity_tests(const char*source,const char*hash){
	int bus=ipcbus_create();
	check(bus>=0&&conf_delete(bus,PKGD_SECURITY_NS,"/keys/selftest")==0,
		"remove the installed package signing key");
	if(bus>=0)ipcbus_destroy(bus);
	check(launch_status("hello-world","")==-EKEYREJECTED,"launch rejects a removed signing key");
	check(security_setup(),"restore trust after launch revocation test");
	char archive[PKGD_PATH_MAX];
	snprintf(archive,sizeof(archive),PKGD_STORE "/pkg-%.16s/archive.zip",hash);
	int fd=open(archive,O_WRONLY|O_TRUNC|O_CLOEXEC);
	check(fd>=0&&overwrite_fd(fd,fixture("hello-world-v2.zip"))==0,
		"replace the installed archive with a different valid signed package");
	if(fd>=0)close(fd);
	check(launch_status("hello-world","")==-EKEYREJECTED,"launch rejects an archive whose indexed hash differs");
	fd=open(archive,O_WRONLY|O_TRUNC|O_CLOEXEC);
	check(fd>=0&&overwrite_fd(fd,source)==0,"restore the installed archive");
	if(fd>=0)close(fd);
}

static void app_identity_tests(const char*source){
	launch_caller_tests();
	launch_display_tests();
	uid_t runtime=pkgd_test_runtime();char path[64];pid_t held;
	check(runtime>=PKGD_APP_UID_BASE&&runtime<PKGD_APP_UID_END&&runtime!=TEST_UID,
		"package runtime identity differs from root and the human owner");
	/* The callers install for different owners, and root may launch for each. */
	held=pkgd_test_launch_as(0,0);
	check(held>0,"root launches the hardened app fixture for its owner");
	check(held>0&&app_launch_hardened(held),
		"a delegated app starts with empty capabilities, bounding and no-new-privs");
	if(held>0)check(pkgd_test_stop_child(held)==0,"the hardened app fixture is stopped");
	snprintf(path,sizeof(path),"/installers/%u",(unsigned)runtime);
	ipcbus_value*allowed=ipcbus_value_bool(true);
	check(allowed&&security_set(path,allowed)==0,"even an accidental installer grant cannot promote an app UID");
	ipcbus_value_free(allowed);
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)<0||setgid(runtime)<0||setuid(runtime)<0)_exit(1);
		int fd=open(source,O_RDONLY|O_CLOEXEC);
		bool ok=fd>=0&&service_install_fd(fd)<0&&errno==EACCES;
		if(fd>=0)close(fd);
		ok=ok&&package_status("Remove","hello-world")==-EACCES&&
			package_status("Clear","hello-world")==-EACCES;
		_exit(ok?0:1);
	}
	check(child>0&&child_exit(child)==0,"an app cannot install, remove or clear as its human owner");
}

#define DELEGATED_CGROUP "pkgd-test-delegated"

static bool app_cgroup_in(pid_t pid,const char*prefix){
	char path[64],text[256];int fd;ssize_t length;
	if(snprintf(path,sizeof(path),"/proc/%d/cgroup",(int)pid)>=(int)sizeof(path)||
	   (fd=open(path,O_RDONLY|O_CLOEXEC))<0)return false;
	length=read(fd,text,sizeof(text)-1);close(fd);
	if(length<=0)return false;
	text[length]=0;
	return !strncmp(text,"0::/",4)&&!strncmp(text+4,prefix,strlen(prefix));
}

static pid_t uid_kill_test_target,uid_kill_test_replacement;
static uid_t uid_kill_test_uid;

static void uid_kill_test_reuse_pid(pid_t*pid,uid_t uid){
	if(*pid==uid_kill_test_target&&uid==uid_kill_test_uid)
		*pid=uid_kill_test_replacement;
}

static void app_uid_pidfd_test(void){
	uid_t uid=pkgd_test_runtime();
	int target_ready[2]={-1,-1},target_hold[2]={-1,-1};
	int other_ready[2]={-1,-1},other_hold[2]={-1,-1};
	pid_t target=-1,other=-1,reaped;
	char byte='x';
	int status=0;
	unsigned found=0;
	bool target_dead=false,other_alive=false,target_reaped=false,other_reaped=false;
	if(uid<PKGD_APP_UID_BASE||uid>=PKGD_APP_UID_END||pipe(target_ready)<0||
		pipe(target_hold)<0||pipe(other_ready)<0||pipe(other_hold)<0){
		check(false,"create the uid-kill pidfd reuse fixture");
		goto out;
	}
	target=fork();
	if(!target){
		close(target_ready[0]);close(target_hold[1]);
		close(other_ready[0]);close(other_ready[1]);close(other_hold[0]);close(other_hold[1]);
		if(setgroups(0,NULL)<0||setgid(uid)<0||setuid(uid)<0||
			write(target_ready[1],&byte,1)!=1||read(target_hold[0],&byte,1)<0)_exit(1);
		_exit(0);
	}
	if(target<0)goto out;
	other=fork();
	if(!other){
		close(other_ready[0]);close(other_hold[1]);
		close(target_ready[0]);close(target_ready[1]);close(target_hold[0]);close(target_hold[1]);
		if(write(other_ready[1],&byte,1)!=1||read(other_hold[0],&byte,1)<0)_exit(1);
		_exit(0);
	}
	if(other<0||read(target_ready[0],&byte,1)!=1||read(other_ready[0],&byte,1)!=1)goto out;
	uid_kill_test_target=target,uid_kill_test_replacement=other,uid_kill_test_uid=uid;
	pkgd_test_set_uid_kill_hook(uid_kill_test_reuse_pid);
	int result=pkgd_test_uid_kill_once(uid,&found);
	pkgd_test_set_uid_kill_hook(NULL);
	for(unsigned attempt=0;attempt<1000;attempt++){
		reaped=waitpid(target,&status,WNOHANG);
		if(reaped==target){
			target_reaped=true;target_dead=WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL;
			break;
		}
		if(reaped<0){
			target_reaped=errno==ECHILD;
			if(errno!=EINTR)break;
		}
		usleep(1000);
	}
	reaped=waitpid(other,&status,WNOHANG);
	other_reaped=reaped==other||(reaped<0&&errno==ECHILD);
	other_alive=reaped==0;
	check(!result&&found==1&&target_dead&&other_alive,
		"pidfd uid quiesce targets the process inspected before PID reuse");
out:
	pkgd_test_set_uid_kill_hook(NULL);
	if(target>0&&!target_reaped){(void)kill(target,SIGKILL);(void)waitpid(target,&status,0);}
	if(other>0&&!other_reaped){(void)kill(other,SIGKILL);(void)waitpid(other,&status,0);}
	for(size_t i=0;i<2;i++){
		if(target_ready[i]>=0)close(target_ready[i]);
		if(target_hold[i]>=0)close(target_hold[i]);
		if(other_ready[i]>=0)close(other_ready[i]);
		if(other_hold[i]>=0)close(other_hold[i]);
	}
}

static void clear_large_test(void){
	uid_t runtime=pkgd_test_runtime();
	bool ok=runtime>=PKGD_APP_UID_BASE&&app_data_state("hello-world",runtime,true,false)==0;
	int dir=open(PKGD_DATA "/hello-world",O_RDONLY|O_DIRECTORY|O_CLOEXEC),nested=-1,large=-1;
	for(size_t i=0;i<2&&ok;i++){
		const char*name=i?"cache":"files";int sub=openat(dir,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		int marker=sub<0?-1:openat(sub,"sentinel",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		if(marker<0||fchown(marker,runtime,runtime)<0)ok=false;
		if(marker>=0)close(marker);
		if(sub>=0)close(sub);
	}
	for(unsigned i=0;ok&&dir>=0&&i<PKGD_ENTRY_COUNT_MAX+100U;i++){
		char name[32];snprintf(name,sizeof(name),"item-%u",i);
		int fd=openat(dir,name,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		if(fd<0||fchown(fd,runtime,runtime)<0)ok=false;
		if(fd>=0)close(fd);
	}
	if(ok&&dir>=0){
		large=openat(dir,"large",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		ok=large>=0&&ftruncate(large,(off_t)PKGD_EXPANDED_MAX+1U)==0&&
			fchown(large,runtime,runtime)==0;
	}
	if(large>=0)close(large);
	if(ok&&dir>=0){
		int linked=(int)syscall(SYS_linkat,dir,"large",dir,"large-link",0);
		if(!linked){
			check(package_status("Clear","hello-world")<0,
				"Clear refuses a hard-linked data object");
			(void)unlinkat(dir,"large-link",0);
		}else check(linked==-ENOSYS,"kernel rejects unsupported hard-link fixtures");
	}
	if(dir>=0)nested=dup(dir);
	for(unsigned i=0;ok&&nested>=0&&i<PKGD_PATH_DEPTH_MAX+10U;i++){
		if(mkdirat(nested,"nested",0700)<0||fchownat(nested,"nested",runtime,runtime,0)<0){ok=false;break;}
		int next=openat(nested,"nested",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
		close(nested);nested=next;
		if(next<0)ok=false;
	}
	if(ok&&nested>=0){
		char component[128];
		memset(component,'n',sizeof(component)-1U);
		component[sizeof(component)-1U]=0;
		for(unsigned i=0;ok&&i<3U;i++){
			if(mkdirat(nested,component,0700)<0||
				fchownat(nested,component,runtime,runtime,0)<0){ok=false;break;}
			int next=openat(nested,component,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
			close(nested);nested=next;
			if(next<0)ok=false;
		}
	}
	if(nested>=0)close(nested);
	if(dir>=0){ok=ok&&symlinkat(PKGD_INDEX,dir,"outside")==0&&
		fchownat(dir,"outside",runtime,runtime,AT_SYMLINK_NOFOLLOW)==0;close(dir);}else ok=false;
	check(ok,"create app data exceeding archive count and depth limits");
	check(package_status("Clear","hello-world")==0&&app_data_state("hello-world",runtime,true,true)==0&&
		list_status(PKGD_PATH,"hello-world"),"Clear iterates through large data and never follows symlinks");
	{
		char component[128];
		int root=open(PKGD_DATA "/hello-world",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		int current=root<0?-1:dup(root);
		bool deep=root>=0&&current>=0;
		memset(component,'r',sizeof(component)-1U);
		component[sizeof(component)-1U]=0;
		for(unsigned i=0;deep&&i<3U;i++){
			if(mkdirat(current,component,0700)<0||
				fchownat(current,component,runtime,runtime,0)<0){deep=false;break;}
			int next=openat(current,component,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
			close(current);current=next;
			if(next<0)deep=false;
		}
		if(current>=0)close(current);
		if(root>=0)close(root);
		bool removed=deep&&package_status("Remove","hello-world")==0&&
			app_data_state("hello-world",runtime,false,false)==0;
		check(removed,"Remove clears application data with paths longer than 256 bytes");
		if(removed){
			check(install_as_test_owner(fixture("hello-world.zip"))==0,
				"reinstall the package as its owner after the long-path Remove test");
		}
	}
}

static void clear_depth_limit_test(void){
	uid_t runtime=pkgd_test_runtime();
	int root=open(PKGD_DATA "/hello-world/files",
		O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	int current=root<0?-1:dup(root);
	unsigned created=0;
	bool good=runtime>=PKGD_APP_UID_BASE&&root>=0&&current>=0;
	bool sentinel=false,removed=true;
	struct stat st;
	/* The names are short: a path over FILE_PATH_MAX cannot be removed again. */
	for(;good&&created<PKGD_CLEAR_DEPTH_MAX;){
		if(mkdirat(current,"d",0700)<0||
			fchownat(current,"d",runtime,runtime,0)<0){good=false;break;}
		created++;
		int next=openat(current,"d",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		close(current);
		current=next;
		if(next<0){good=false;break;}
	}
	if(good&&current>=0){
		int fd=openat(current,"sentinel",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		if(fd<0)good=false;
		else{
			sentinel=true;
			if(fchown(fd,runtime,runtime)<0)good=false;
			close(fd);
		}
	}
	check(good&&sentinel,"create a nested application data tree beyond the clear depth limit");
	if(good&&sentinel){
		check(package_status("Clear","hello-world")<0,
			"Clear fails closed when application data exceeds the traversal depth limit");
		check(!fstatat(current,"sentinel",&st,AT_SYMLINK_NOFOLLOW)&&S_ISREG(st.st_mode),
			"depth-limited Clear leaves the deepest application data intact");
	}
	if(current>=0){
		if(sentinel)(void)unlinkat(current,"sentinel",0);
		for(unsigned index=0;index<created;index++){
			int parent=openat(current,"..",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
			if(parent<0){removed=false;break;}
			if(unlinkat(parent,"d",AT_REMOVEDIR)<0)removed=false;
			close(current);
			current=parent;
		}
		close(current);
	}
	if(root>=0)close(root);
	check(removed,"remove the over-depth fixture");
	check(package_status("Clear","hello-world")==0,
		"Clear succeeds after removing the over-depth fixture");
}

static void clear_boundary_tests(void){
	static const char*const managed[]={"files","cache"};
	char path[PKGD_PATH_MAX],mountpoint[PKGD_PATH_MAX];
	uid_t runtime=pkgd_test_runtime();struct stat st;bool mounted=false;
	if(snprintf(path,sizeof(path),"%s/hello-world",PKGD_DATA)>=(int)sizeof(path)||
	   snprintf(mountpoint,sizeof(mountpoint),"%s/files/mountpoint",path)>=(int)sizeof(mountpoint)){
		check(0,"format managed data boundary paths");return;
	}
	for(size_t i=0;i<sizeof(managed)/sizeof(managed[0]);i++){
		char child[PKGD_PATH_MAX];
		if(snprintf(child,sizeof(child),"%s/%s",path,managed[i])>=(int)sizeof(child)){
			check(0,"format managed data directory");continue;
		}
		check(chmod(child,0755)==0&&package_status("Clear","hello-world")<0&&
			!lstat(child,&st)&&(st.st_mode&07777)==0755,
			"Clear refuses a managed directory with a non-private mode");
		check(chmod(child,0700)==0,"restore managed data directory mode");
	}
	check(mkdir(mountpoint,0700)==0&&chown(mountpoint,runtime,runtime)==0&&
		(mounted=mount("tmpfs",mountpoint,"tmpfs",0,NULL)==0),
		"create an application data mount boundary");
	if(mounted)check(chown(mountpoint,runtime,runtime)==0&&chmod(mountpoint,0700)==0&&
		package_status("Clear","hello-world")<0&&
		lstat(mountpoint,&st)==0&&S_ISDIR(st.st_mode),
		"Clear refuses to cross an application data mount");
	if(mounted)check(umount(mountpoint)==0,"unmount the application data boundary");
	check(!mounted||rmdir(mountpoint)==0,"remove the application data mount point");
}

static uint64_t state_app(const char*id){
	uint64_t hash=UINT64_C(1469598103934665603);
	for(const unsigned char*at=(const unsigned char*)id;*at;at++)hash=(hash^*at)*UINT64_C(1099511628211);
	return hash&INT64_MAX;
}

/* One step of a save as the desktop does it for an application. */
static bool state_step(int bus,const char*method,uid_t user,const char*id){
	static const char*const ones[]={"task","activity","runtimeEpoch","schema","generation","command"};
	ipcbus_writer writer;ipcbus_result reply={0};bool done;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"user");ipcbus_write_int(&writer,user);
	ipcbus_write_key(&writer,"app");ipcbus_write_int(&writer,(int64_t)state_app(id));
	for(size_t i=0;i<sizeof(ones)/sizeof(*ones);i++){ipcbus_write_key(&writer,ones[i]);ipcbus_write_int(&writer,1);}
	ipcbus_write_key(&writer,"expectedRevision");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"controller");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"payload");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"row");ipcbus_write_int(&writer,1);ipcbus_write_map_end(&writer);
	ipcbus_write_map_end(&writer);
	done=ipcbus_call_method_writer(bus,CONF_SAVED_STATE_PATH,method,&writer,&reply)>=0&&reply.status>=0;
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);return done;
}

static bool state_stored(int bus,uid_t user,const char*id){
	char path[PKGD_PATH_MAX];ipcbus_result state={0};bool stored;
	snprintf(path,sizeof(path),"%s/u%u/a%llu/t1/x1",CONF_SAVED_STATE_PATH,(unsigned)user,(unsigned long long)state_app(id));
	stored=ipcbus_read_property(bus,path,"State",&state)>=0&&ipcbus_view_type(state.value)==IPCBUS_TYPE_MAP;
	ipcbus_result_release(bus,&state);return stored;
}

static void clear_state_test(void){
	static const char*const ids[]={"hello-world","other-app"};
	uid_t runtime=pkgd_test_runtime();int bus=ipcbus_create();bool saved=bus>=0;
	for(size_t i=0;saved&&i<2;i++)
		saved=state_step(bus,"BindActivity",runtime,ids[i])&&state_step(bus,"ArmSave",runtime,ids[i])&&
			state_step(bus,"CommitSave",runtime,ids[i])&&state_stored(bus,runtime,ids[i]);
	check(saved,"save the state of an application and of another");
	check(saved&&package_status("Clear","hello-world")==0&&!state_stored(bus,runtime,"hello-world")&&
		state_stored(bus,runtime,"other-app"),"Clear drops the saved state of that application only");
	if(saved)(void)state_step(bus,"DropActivity",runtime,"other-app");
	if(bus>=0)ipcbus_destroy(bus);
}

static bool setting_is(int bus,const char*ns,const char*path,int64_t expected){
	ipcbus_value*value=NULL;int64_t number;
	bool same=conf_get(bus,ns,path,&value)==0&&ipcbus_value_as_int(value,&number)&&number==expected;
	ipcbus_value_free(value);return same;
}

/* Clears hello-world: 1 when its settings were kept, 0 when not, negative when it failed. */
static int clear_kept(int bus){
	ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};bool kept;int result=-1;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,"hello-world");ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Clear",&writer,&reply)>=0&&reply.status>=0&&
		ipcbus_view_bool(ipcbus_view_get(reply.value,"settingsKept"),&kept))result=kept;
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);return result;
}

static void clear_settings_test(void){
	static const char app[]="app/hello-world",other[]="app/other-app",kept[]="/grants/hello-world/clear-test";
	uid_t runtime=pkgd_test_runtime();int bus=ipcbus_create();ipcbus_value*one=ipcbus_value_int(1);bool ready;
	ready=bus>=0&&one&&namespace_create(other,runtime+1,runtime+1)==0&&conf_set(bus,app,"/view/zoom",one)==0&&
		conf_set(bus,other,"/view/zoom",one)==0&&conf_set(bus,PKGD_SECURITY_NS,kept,one)==0;
	check(ready,"store settings of an application, of another and of pkgd");
	if(ready){
		check(package_status("Clear","hello-world")==0&&!setting_is(bus,app,"/view/zoom",1)&&
			namespace_owner(app)==(int)runtime,"Clear leaves an application without settings of its own");
		check(setting_is(bus,other,"/view/zoom",1)&&setting_is(bus,PKGD_SECURITY_NS,kept,1),
			"Clear keeps the settings of others and what was decided about permissions");
		check(conf_set(bus,app,"/view/zoom",one)==0&&conf_namespace_set_readonly(bus,app,true)==0&&
			clear_kept(bus)==1&&setting_is(bus,app,"/view/zoom",1),
			"Clear keeps settings an administrator made read-only, and tells");
		check(conf_namespace_set_readonly(bus,app,false)==0&&clear_kept(bus)==0&&
			!setting_is(bus,app,"/view/zoom",1),"and drops them once they are not");
	}
	if(bus>=0){(void)conf_delete(bus,PKGD_SECURITY_NS,kept);(void)conf_namespace_delete(bus,other);ipcbus_destroy(bus);}
	ipcbus_value_free(one);
}

static void clear_writer_test(const char*managed,bool at_root,const char*message){
	uid_t runtime=pkgd_test_runtime();char path[PKGD_PATH_MAX];int wakeup[2],ready[2];
	pid_t child;int result,status;
	if(snprintf(path,sizeof(path),"%s/hello-world/%s/late",PKGD_DATA,managed)>=(int)sizeof(path)||
	   pipe(wakeup)<0||pipe(ready)<0){check(0,"prepare the deterministic clear writer");return;}
	child=fork();
	if(child==0){char byte=0;int fd;
		close(wakeup[1]);close(ready[0]);
		if(read(wakeup[0],&byte,1)!=1||byte!='x')_exit(2);
		if(setgroups(0,NULL)<0||setgid(runtime)<0||setuid(runtime)<0)_exit(1);
		fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		if(fd<0||write(fd,"late",4)!=4){if(fd>=0)close(fd);_exit(1);}
		close(fd);if(write(ready[1],&byte,1)!=1)_exit(1);_exit(0);
	}
	close(wakeup[0]);close(ready[1]);
	if(child<0){close(wakeup[1]);close(ready[0]);check(0,"start the deterministic clear writer");return;}
	result=pkgd_test_clear_writer("hello-world",at_root,wakeup[1],ready[0]);
	status=child_exit(child);
	check(result<0&&!status&&
		app_data_state("hello-world",runtime,true,true)<0,message);
	(void)unlink(path);
	check(package_status("Clear","hello-world")==0&&
		app_data_state("hello-world",runtime,true,true)==0,
		"Clear succeeds after the retained data writer is gone");
}

static void rollback_boundary_test(void){
	uid_t runtime=pkgd_test_runtime();char files[PKGD_PATH_MAX],mountpoint[PKGD_PATH_MAX];
	bool mounted=false;int result;
	if(snprintf(files,sizeof(files),"%s/hello-world/files",PKGD_DATA)>=(int)sizeof(files)||
	   snprintf(mountpoint,sizeof(mountpoint),"%s/rollback-mount",files)>=(int)sizeof(mountpoint)){
		check(0,"format rollback mount boundary paths");return;
	}
	check(mkdir(mountpoint,0700)==0&&chown(mountpoint,runtime,runtime)==0&&
		(mounted=mount(files,mountpoint,NULL,MS_BIND|MS_REC,NULL)==0),
		"create a same-device rollback mount boundary");
	if(mounted){
		result=pkgd_test_rollback_data("hello-world",runtime);
		check(result<0,"rollback refuses a managed files mount boundary");
		check(umount(mountpoint)==0,"unmount the rollback mount boundary");
	}
	check(!mounted||rmdir(mountpoint)==0,"remove the rollback mount boundary");
}

static void data_path_negative_tests(const char*source){
	char path[PKGD_PATH_MAX],sentinel[PKGD_PATH_MAX];struct stat before,after;int fd=-1,result,saved;
	if(snprintf(path,sizeof(path),"%s/hello-world",PKGD_DATA)>=(int)sizeof(path)){
		check(0,"format application data path");return;
	}
	check(mkdir(PKGD_DATA,0711)==0||errno==EEXIST,"prepare application data root for collision tests");
	check(mkdir(path,0700)==0&&chown(path,4242,4242)==0&&
		snprintf(sentinel,sizeof(sentinel),"%s/sentinel",path)<(int)sizeof(sentinel)&&
		(fd=open(sentinel,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600))>=0&&
		write(fd,"keep",4)==4&&fchown(fd,4242,4242)==0&&!close(fd),
		"create an application data directory owned by another uid");
	fd=open(source,O_RDONLY|O_CLOEXEC);errno=0;
	result=fd<0?-1:pkgd_test_install(fd);saved=errno;
	if(fd>=0)close(fd);
	check(result<0&&(saved==EEXIST||saved==EACCES)&&!lstat(path,&after)&&after.st_uid==4242&&after.st_gid==4242&&
		!lstat(sentinel,&after)&&after.st_uid==4242&&after.st_gid==4242,
		"installation rejects an application data directory and preserves its sentinel");
	check(unlink(sentinel)==0&&rmdir(path)==0,"remove the colliding application data directory");
	check(lstat("/etc",&before)==0&&symlink("/etc",path)==0,
		"create a symlink at the application data directory");
	fd=open(source,O_RDONLY|O_CLOEXEC);errno=0;
	result=fd<0?-1:pkgd_test_install(fd);saved=errno;
	if(fd>=0)close(fd);
	check(result<0&&(saved==EEXIST||saved==ELOOP||saved==EACCES)&&lstat(path,&after)==0&&S_ISLNK(after.st_mode)&&
		lstat("/etc",&after)==0&&after.st_uid==before.st_uid&&after.st_gid==before.st_gid&&
		(after.st_mode&07777)==(before.st_mode&07777),
		"installation rejects a symlink without changing its target");
	check(unlink(path)==0,"remove the colliding application data symlink");
	check(install_file(source,1U<<PKGD_FAULT_INDEX_WRITE)<0&&
		app_data_state("hello-world",0,false,false)==0,
		"an index write failure removes a newly created application data directory");
}

static void destructive_data_negative_tests(const char*source){
	char path[PKGD_PATH_MAX],backup[PKGD_PATH_MAX];struct stat before,after;uid_t runtime;
	bool moved;
	check(install_file(source,0)==0,"install a package for destructive data checks");
	runtime=pkgd_test_runtime();
	if(snprintf(path,sizeof(path),"%s/hello-world",PKGD_DATA)>=(int)sizeof(path)||
	   snprintf(backup,sizeof(backup),"%s/hello-world.saved",PKGD_DATA)>=(int)sizeof(backup)){
		check(0,"format destructive data paths");return;
	}
	check(chown(path,4242,4242)==0&&package_status("Clear","hello-world")<0&&
		!lstat(path,&after)&&after.st_uid==4242&&after.st_gid==4242,
		"Clear refuses an application data directory owned by another uid");
	check(chown(path,runtime,runtime)==0&&chmod(path,0700)==0,
		"restore the application data owner after the Clear collision");
	check(lstat("/etc",&before)==0&&(moved=rename(path,backup)==0)&&symlink("/etc",path)==0&&
		package_status("Clear","hello-world")<0&&lstat("/etc",&after)==0&&
		after.st_uid==before.st_uid&&after.st_gid==before.st_gid&&unlink(path)==0&&
		rename(backup,path)==0,
		"Clear rejects a top-level symlink without touching its target");
	check(chown(path,4242,4242)==0&&package_status("Remove","hello-world")<0&&
		!lstat(path,&after)&&after.st_uid==4242&&after.st_gid==4242&&
		pkgd_test_entry("hello-world",NULL,NULL)==0&&
		chown(path,runtime,runtime)==0&&chmod(path,0700)==0&&
		package_status("Remove","hello-world")==0,
		"Remove refuses wrong-owner data and succeeds after restoration");
	check(install_file(source,0)==0,"reinstall a package for Remove symlink checks");
	check(lstat("/etc",&before)==0&&rename(path,backup)==0&&symlink("/etc",path)==0&&
		package_status("Remove","hello-world")<0&&lstat("/etc",&after)==0&&
		after.st_uid==before.st_uid&&after.st_gid==before.st_gid&&
		pkgd_test_entry("hello-world",NULL,NULL)==0&&unlink(path)==0&&
		rename(backup,path)==0&&package_status("Remove","hello-world")==0,
		"Remove rejects a top-level symlink without touching its target");
	(void)moved;
}

static bool fixture_key_setup(const char*file,const char*path){
	char pem[2048];int fd=open(fixture(file),O_RDONLY|O_CLOEXEC);
	ssize_t length=fd<0?-1:read(fd,pem,sizeof(pem)-1);
	if(fd>=0)close(fd);
	if(length<=0)return false;
	pem[length]=0;ipcbus_value*key=ipcbus_value_string(pem);
	bool ok=key&&security_set(path,key)==0;ipcbus_value_free(key);return ok;
}

struct driving_sample{
	const char*driving;
	bool active,connected,revoked,restricted;
	int seat,output;
};

static int driving_sample_status(const char*activity,const char*hash,const struct driving_sample*state){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_string(&w,"car-test");
	ipcbus_write_key(&w,"activity");ipcbus_write_string(&w,activity);
	ipcbus_write_key(&w,"sha256");ipcbus_write_string(&w,hash);
	ipcbus_write_key(&w,"seat");ipcbus_write_int(&w,3);
	ipcbus_write_key(&w,"output");ipcbus_write_int(&w,7);
	if(state){
		ipcbus_write_key(&w,"state");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"driving");ipcbus_write_string(&w,state->driving);
		ipcbus_write_key(&w,"active");ipcbus_write_bool(&w,state->active);
		ipcbus_write_key(&w,"revoked");ipcbus_write_bool(&w,state->revoked);
		ipcbus_write_key(&w,"connected");ipcbus_write_bool(&w,state->connected);
		ipcbus_write_key(&w,"restricted");ipcbus_write_bool(&w,state->restricted);
		ipcbus_write_key(&w,"seat");ipcbus_write_int(&w,state->seat);
		ipcbus_write_key(&w,"outputs");ipcbus_write_array_begin(&w);
		ipcbus_write_int(&w,state->output);ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	int result=call_status(PKGD_PATH,"CheckDrivingActivity",&w);
	ipcbus_writer_fini(&w);return result;
}

static int driving_status(const char*activity,const char*hash){
	return driving_sample_status(activity,hash,NULL);
}

static void driving_approval_tests(void){
	unsigned start=checks,failed=failures;
	const char*name="car-test.main";char hash[65],old[65],path[CONF_PATH_MAX];
	int fd=open(fixture("car-test.zip"),O_RDONLY|O_CLOEXEC);
	bool installed=fixture_key_setup("car-test.pem","/keys/car-test")&&fd>=0&&
		service_install_fd(fd)==0;
	if(fd>=0)close(fd);
	check(installed,"install a signed package with a declared Car candidate");
	if(!installed)return;
	if(pkgd_test_entry("car-test",NULL,hash)<0){check(0,"load installed activity generation");goto remove;}
	memcpy(old,hash,sizeof(old));old[0]=hash[0]=='a'?'b':'a';
	struct driving_sample sample={.driving="parked",.active=true,.connected=true,.seat=3,.output=7};
	check(driving_status(name,hash)==-EACCES,"a declared candidate cannot self-approve without a driving signal");
	check(driving_sample_status("car-test.video",hash,&sample)==0,"parked output admits an exported activity");
	check(driving_sample_status("car-test.missing",hash,&sample)==-EACCES,"parked is not a grant for an absent activity");
	sample.driving="moving";
	check(driving_sample_status(name,hash,&sample)==-EACCES,"moving cannot be overridden by a false restricted flag");
	sample.driving="parked";sample.revoked=true;
	check(driving_sample_status(name,hash,&sample)==-EACCES,"revoked parked signal is restricted");
	sample.revoked=false;sample.connected=false;
	check(driving_sample_status(name,hash,&sample)==-EACCES,"disconnected parked signal is restricted");
	sample.connected=true;sample.output++;
	check(driving_sample_status(name,hash,&sample)==-EACCES,"parked state cannot cross outputs");
	sample.output--;sample.seat++;
	check(driving_sample_status(name,hash,&sample)==-EACCES,"parked state cannot cross seats");
	sample.seat--;sample.active=false;
	check(driving_sample_status(name,hash,&sample)==-EACCES,"inactive parked state is restricted");
	sample.active=true;
	ipcbus_value*yes=ipcbus_value_bool(true),*no=ipcbus_value_bool(false);
	snprintf(path,sizeof(path),"/car/allow/%s/%s",old,name);
	check(yes&&security_set(path,yes)==0&&driving_status(name,hash)==-EACCES,
		"approval of an older archive does not authorize the installed version");
	snprintf(path,sizeof(path),"/car/allow/%s/%s",hash,name);
	ipcbus_value*string=ipcbus_value_string("true");
	check(string&&security_set(path,string)==0&&driving_status(name,hash)==-EACCES,
		"an approval has to be a boolean");
	ipcbus_value_free(string);
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)<0||setgid(TEST_GID)<0||setuid(TEST_UID)<0)_exit(1);
		_exit(yes&&security_set(path,yes)<0&&driving_sample_status(name,hash,&sample)==-EACCES?0:1);
	}
	check(child>0&&child_exit(child)==0,"ordinary users cannot grant approval or attest a parked state");
	check(yes&&security_set(path,yes)==0&&driving_status(name,hash)==0,
		"system approval authorizes the exact installed candidate");
	check(driving_status(name,old)==-ESTALE,"approval cannot be applied to a different generation");
	check(service_restart("pkgd"),"restart pkgd with the exact approval in place");
	int restarted=-1;
	for(unsigned i=0;i<100&&restarted;i++){
		restarted=driving_status(name,hash);
		if(restarted)usleep(50000);
	}
	check(restarted==0,"system approval survives a pkgd restart");
	sample.driving="parked";sample.revoked=true;
	check(driving_sample_status(name,hash,&sample)==-EACCES,
		"approval cannot override a revoked parked signal");
	sample.revoked=false;sample.connected=false;
	check(driving_sample_status(name,hash,&sample)==-EACCES,
		"approval cannot override a disconnected parked signal");
	sample.connected=true;sample.active=false;
	check(driving_sample_status(name,hash,&sample)==-EACCES,
		"approval cannot override an inactive parked signal");
	sample.active=true;sample.restricted=true;
	check(driving_sample_status(name,hash,&sample)==-EACCES,
		"approval cannot override a restricted parked signal");
	sample.restricted=false;sample.output++;
	check(driving_sample_status(name,hash,&sample)==-EACCES,
		"approval cannot override a target output mismatch");
	sample.output--;sample.seat++;
	check(driving_sample_status(name,hash,&sample)==-EACCES,
		"approval cannot override a target seat mismatch");
	sample.seat--;
	sample.driving="moving";sample.restricted=true;
	check(driving_sample_status(name,hash,&sample)==0,"moving admits an approved manifest candidate");
	check(no&&security_set(path,no)==0&&driving_status(name,hash)==-EACCES,
		"revoked approval blocks the next request");
	snprintf(path,sizeof(path),"/car/allow/%s/car-test.video",hash);
	check(yes&&security_set(path,yes)==0&&driving_status("car-test.video",hash)==-EACCES,
		"an approval cannot add an undeclared driving activity");
	snprintf(path,sizeof(path),"/car/allow/%s/%s",hash,name);
	int bus=ipcbus_create();
	check(yes&&security_set(path,yes)==0&&bus>=0&&conf_delete(bus,PKGD_SECURITY_NS,"/keys/car-test")==0&&
		driving_status(name,hash)==-EKEYREJECTED,"approval does not survive withdrawal of signer trust");
	if(bus>=0)ipcbus_destroy(bus);
	ipcbus_value_free(yes);ipcbus_value_free(no);
remove:
	check(package_status("Remove","car-test")==0,"remove the driving fixture");
	printf("Car admission selftest: %u checks, %u failures\n",checks-start,failures-failed);
}

/* The service forks to read an archive, so a child may exit during any later step of it. */
static void interrupted_install_test(const char*source){
	pid_t service=unit_main_pid("pkgd"),children=-1;
	unsigned failed=0;
	int first=0;
	if(service>0)children=fork();
	if(!children)for(;;){
		if(kill(service,SIGCHLD)<0)_exit(1);
		usleep(200);
	}
	for(unsigned i=0;children>0&&i<8;i++){
		int fd=open(source,O_RDONLY|O_CLOEXEC),error=0;
		if(fd<0||service_install_fd(fd)<0)error=errno;
		if(fd>=0)close(fd);
		if(!error)error=-package_status("Remove","hello-world");
		if(!error)continue;
		if(!failed++)first=error;
	}
	if(children>0){kill(children,SIGKILL);child_exit(children);}
	if(failed)printf("%u of 8 package changes failed among child exits, first: %s\n",
		failed,strerror(first));
	check(children>0&&!failed,"child exits never interrupt a package installation or removal");
	(void)package_status("Remove","hello-world");
}

typedef struct install_as_request{
	uid_t uid;
	gid_t gid;
	int fd;
}install_as_request;

static int install_as(void*opaque){
	install_as_request*request=opaque;
	return pkgd_test_install_as(request->uid,request->gid,request->fd);
}

typedef struct remove_as_request{
	uid_t uid;
	const char*id;
}remove_as_request;

static int remove_as(void*opaque){
	remove_as_request*request=opaque;
	return pkgd_test_remove_as(request->uid,request->id);
}

static void session_query_tests(void){
	static const char group[]="/sys/fs/cgroup/system/desktop-session/1/apps/7";
	const uid_t runtime=PKGD_APP_UID_BASE+7U;
	const pid_t self=getpid();
	char session[24]="";
	uid_t user,found=0;
	gid_t gid;
	gui_session_app_ids(&user,&gid);
	check(!pkgd_test_session(self,runtime,runtime,group,self,runtime,session,sizeof(session),&found)&&
		!strcmp(session,"1")&&found==runtime,"an application a session launched belongs to that session");
	found=0;
	check(!pkgd_test_session(self,runtime,user,group,self,user,session,sizeof(session),&found)&&found==runtime,
		"one that runs as the session's user is still known by the package's own uid");
	check(pkgd_test_session(self,runtime,user,group,self+1,user,session,sizeof(session),&found)<0&&errno==ENOENT,
		"another process of that user is no package");
	check(pkgd_test_session(self,runtime,runtime,group,self+1,runtime,session,sizeof(session),&found)<0&&errno==ENOENT,
		"another process of the application has no session");
	check(pkgd_test_session(self,runtime,runtime,group,self,runtime+1U,session,sizeof(session),&found)<0&&errno==ENOENT,
		"another package has no session through the same pid");
	check(pkgd_test_session(self,runtime,runtime,"/sys/fs/cgroup/pkgd-app-hello-7",self,runtime,
		session,sizeof(session),&found)<0&&errno==ENOENT,"an application no session launched has none");
	check(pkgd_test_session(self,runtime,runtime,"/sys/fs/cgroup/system/desktop-session/1",self,runtime,
		session,sizeof(session),&found)<0&&errno==ENOENT,"the session's own group is not an application");
}

/* A pkgd that cannot read the launch of pid must not take pid for the user. */
static void adoption_unread_tests(pid_t pid){
	char path[64],record[8192];
	struct stat st;
	uid_t session;
	gid_t group;
	int fd=-1,status;
	ssize_t length=-1;
	pid_t restarted;
	gui_session_app_ids(&session,&group);
	if(!stat("/sys/fs/cgroup/" DELEGATED_CGROUP,&st)){
		snprintf(path,sizeof(path),"/run/pkgd/%llu",(unsigned long long)st.st_ino);
		if((fd=open(path,O_RDWR|O_CLOEXEC))>=0)length=read(fd,record,sizeof(record));
	}
	check(length>0&&length<(ssize_t)sizeof(record)&&!ftruncate(fd,1),"damage the launch record");
	if(length<=0){if(fd>=0)close(fd);return;}
	if(!(restarted=fork())){
		if(pkgd_test_adopt()<0||pkgd_test_running("hello-world"))_exit(1);
		if(pkgd_test_session_caller(pid)!=(uid_t)-1)_exit(2);
		if(pkgd_test_session_caller(getpid())!=session)_exit(3);
		_exit(0);
	}
	status=restarted>0?child_exit(restarted):-1;
	check(status==0,"the process of an unread launch is refused, and only that one");
	check(pwrite(fd,record,(size_t)length,0)==length,"the launch record is kept and repaired");
	close(fd);
}

/* Launches in the launcher's group, with a process of the same user beside it. */
static void adoption_tests(void){
	pid_t pid,other,restarted;
	int fd=open("/sys/fs/cgroup/" DELEGATED_CGROUP "/cgroup.procs",O_WRONLY|O_CLOEXEC),status;
	check(fd>=0,"open the launcher's group for the restart test");
	pid=pkgd_test_launch_in(0,0,fd);
	check(pid>0&&app_cgroup_in(pid,DELEGATED_CGROUP),"launch an application that outlives pkgd");
	if(pid<=0)return;
	adoption_unread_tests(pid);
	if(!(other=fork())){
		if(setresuid(pkgd_test_runtime(),pkgd_test_runtime(),pkgd_test_runtime())<0)_exit(1);
		for(;;)pause();
	}
	if(!(restarted=fork())){
		if(pkgd_test_adopt()<0||!pkgd_test_running("hello-world"))_exit(1);
		if(pkgd_test_stop("hello-world")<0||pkgd_test_running("hello-world"))_exit(2);
		/* The record went with it. */
		if(pkgd_test_adopt()<0||pkgd_test_running("hello-world"))_exit(3);
		_exit(0);
	}
	status=restarted>0?child_exit(restarted):-1;
	check(status==0,"a restarted pkgd finds the application in its launcher's group and stops it");
	check(!pkgd_test_running("hello-world"),"the application a restarted pkgd stopped has ended");
	check(other>0&&kill(other,0)==0&&waitpid(other,&status,WNOHANG)==0,
		"another process of the same user is left alone");
	if(other>0){
		(void)kill(other,SIGKILL);
		(void)waitpid(other,NULL,0);
	}
}

static void running_instance_tests(const char*first,const char*hash){
	char subject[256];pthread_t thread;prompt_operation operation={0};
	ipcbus_value*allowed=ipcbus_value_bool(true),*denied=ipcbus_value_bool(false);
	uid_t original_runtime,restored_runtime;pid_t pid=-1;
	int fd=-1;bool started=false,asked=false;int64_t prompt=0;
	install_as_request install={.uid=TEST_UID,.gid=TEST_GID};
	remove_as_request remove={.uid=TEST_UID,.id="hello-world"};
	check(allowed&&security_set("/installers/1002",allowed)==0,
		"grant a second installer for running-instance replacement");
	if(snprintf(subject,sizeof(subject),"hello-world\nsha256 %s",hash)>=(int)sizeof(subject)){
		check(0,"format running-instance install subject");goto done;
	}
	fd=open(first,O_RDONLY|O_CLOEXEC);install.fd=fd;
	operation=(prompt_operation){.run=install_as,.opaque=&install};
	started=fd>=0&&!pthread_create(&thread,NULL,run_prompt_operation,&operation);
	check(started,"start the first owner's package install");
	if(started)asked=prompt_find("Install package",subject,-1,&operation.finished,&prompt);
	check(asked,"the first owner's install requests approval");
	if(asked)check(answer_prompt(prompt,1)==0,"approve the first owner's install");
	if(started)pthread_join(thread,NULL);
	check(started&&operation.result==0,"the first owner's package install succeeds");
	if(fd>=0)close(fd);
	fd=-1;
	original_runtime=pkgd_test_runtime();
	check(original_runtime>=PKGD_APP_UID_BASE&&original_runtime<PKGD_APP_UID_END,
		"the replaced package has a retained runtime identity");
	operation=(prompt_operation){.run=remove_as,.opaque=&remove};
	started=!pthread_create(&thread,NULL,run_prompt_operation,&operation);
	check(started,"start the first owner's package removal");
	if(started)asked=prompt_find("Remove package",subject,-1,&operation.finished,&prompt);
	check(asked,"the first owner's removal requests approval");
	if(asked){
		pid=pkgd_test_launch_as(TEST_UID,TEST_GID);
		check(pid>0&&pkgd_test_running("hello-world"),
			"the first owner can launch while removal awaits approval");
			if(pid>0)check(app_cgroup_in(pid,"pkgd-app-"),
				"launched application is contained by its private cgroup");
		if(pid>0){
			pid_t failed=fork();
			if(!failed){
				int result;
				result=pkgd_test_startup();
				_exit(result<0&&!strcmp(pkgd_test_stage(),"startup-claim")?0:1);
			}
			check(failed>0&&child_exit(failed)==0&&pkgd_test_running("hello-world")&&
				kill(pid,0)==0&&app_cgroup_in(pid,"pkgd-app-"),
				"a second pkgd policy publication fails before stale cgroup reclaim");
			pid_t restart=fork();
			if(!restart)_exit(pkgd_test_reclaim_stale()==0?0:1);
			check(restart>0&&child_exit(restart)==0,
				"a restarted package service startup reclaims stale application scopes");
			check(!pkgd_test_running("hello-world"),
				"a stale application is removed from the running set after restart");
			check(kill(pid,0)<0&&errno==ESRCH,
				"a stale application process cannot survive package service restart");
		}
		check(answer_prompt(prompt,1)==0,"approve the first owner's removal");
	}
	if(started)pthread_join(thread,NULL);
	check(started&&operation.result==0,"the first owner's package removal succeeds");
	check(!pkgd_test_running("hello-world"),
		"removal stops an instance launched while approval was pending");
	if(pid>0)check(kill(pid,0)<0&&errno==ESRCH,
		"the stopped application process is reaped before removal finishes");
	fd=open(first,O_RDONLY|O_CLOEXEC);install.fd=fd;
	install.uid=1002;install.gid=1002;
	operation=(prompt_operation){.run=install_as,.opaque=&install};
	started=fd>=0&&!pthread_create(&thread,NULL,run_prompt_operation,&operation);
	check(started,"start the second owner's package install");
	if(started)asked=prompt_find("Install package",subject,-1,&operation.finished,&prompt);
	check(asked,"the second owner's install requests approval");
	if(asked)check(answer_prompt(prompt,1)==0,"approve the second owner's install");
	if(started)pthread_join(thread,NULL);
	check(started&&operation.result==0,"the second owner's package install succeeds");
	if(fd>=0)close(fd);
	fd=-1;
	restored_runtime=pkgd_test_runtime();
	check(restored_runtime==original_runtime,
		"reinstallation after removal keeps the indexed runtime identity");
	check(app_data_state("hello-world",restored_runtime,true,true)==0,
		"same-ID reinstallation creates a fresh empty runtime-owned data root");
	check(!pkgd_test_running("hello-world"),
		"reinstallation cannot observe the removed owner's application instance");
	if(pid>0)check(kill(pid,0)<0&&errno==ESRCH,
		"the removed owner's application process stays gone after reinstallation");
	check(pkgd_test_remove("hello-world")==0,"remove the second owner's package");
	check(fixture_key_setup("other.pem","/keys/other"),"trust a different publisher for the override stop test");
	fd=open(first,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&pkgd_test_install(fd)==0,"install a package before changing its publisher");
	if(fd>=0)close(fd);
	fd=-1;
	check(mkdir("/sys/fs/cgroup/" DELEGATED_CGROUP,0755)==0,"create a launcher's application cgroup");
	fd=open("/sys/fs/cgroup/" DELEGATED_CGROUP "/cgroup.procs",O_WRONLY|O_CLOEXEC);
	check(fd>=0,"open the launcher's application cgroup");
	pid=pkgd_test_launch_in(0,0,fd);
	fd=-1;
	check(pid>0&&pkgd_test_running("hello-world"),
		"launch an installed package before changing its publisher");
	if(pid>0)check(app_cgroup_in(pid,DELEGATED_CGROUP),
		"a delegated application stays in the cgroup its launcher chose");
	fd=open(fixture("other-v2.zip"),O_RDONLY|O_CLOEXEC);
	check(fd>=0&&pkgd_test_install(fd)==0,
		"an explicit override changes the installed package publisher");
	if(fd>=0)close(fd);
	fd=-1;
	check(!pkgd_test_running("hello-world"),
		"a publisher-changing override stops the previous application instance");
	if(pid>0)check(kill(pid,0)<0&&errno==ESRCH,
		"the publisher-changing override reaps the previous application process");
	adoption_tests();
	session_application_store_tests();
	session_query_tests();
	check(rmdir("/sys/fs/cgroup/" DELEGATED_CGROUP)==0,
		"stopping a delegated application leaves its cgroup to the launcher");
	{
		int bus=ipcbus_create();
		siginfo_t info;
		if(bus>=0)(void)pkgd_test_event_channel(bus);
		size_t live=pkgd_test_live_instances();
		pid=pkgd_test_launch_as(0,0);
		check(pid>0&&pkgd_test_live_instances()==live+1,"a launched application is a live instance");
		if(pid>0){
			(void)kill(pid,SIGKILL);
			(void)waitid(P_PID,pid,&info,WEXITED|WNOWAIT);
			pkgd_test_service_reap(bus);
			check(pkgd_test_live_instances()==live,"the service records the exit of an application it reaps");
		}
		if(bus>=0)ipcbus_destroy(bus);
	}
	check(pkgd_test_remove("hello-world")==0,"remove the override publisher test package");
done:
	if(fd>=0)close(fd);
	if(denied)check(security_set("/installers/1002",denied)==0,
		"revoke the second installer after running-instance tests");
	ipcbus_value_free(allowed);ipcbus_value_free(denied);
	if(!store_state(0)&&unlink(PKGD_INDEX)==0)
		check(1,"running-instance tests leave an empty package store");
	else check(0,"running-instance tests leave an empty package store");
	index_readback_tests();
	damaged_store_tests();
	broadcast_tests();
}

struct broadcast_event_state{
	bool exited,state,sequence_gap,detail_valid;
	bool lost,resynced;
	uint64_t sequence;
	char path[PKGD_PATH_MAX];
};

static volatile int broadcast_service_stop;
static pthread_t broadcast_service_thread;
static bool broadcast_service_started;
static pid_t broadcast_confd_child=-1;
static bool broadcast_confd_owned;
static void broadcast_service_stop_and_join(void);

static bool broadcast_confd_start(void)
{
	int bus;
	if((bus=ipcbus_create())>=0){
		ipcbus_value*info=NULL;
		bool ready=conf_namespace_current(bus,&info)==0;
		ipcbus_value_free(info);ipcbus_destroy(bus);
		if(ready)return true;
	}
	broadcast_confd_child=fork();
	if(broadcast_confd_child<0)return false;
	if(!broadcast_confd_child){
		char*const argv[]={"/bin/confd",NULL};
		execv(argv[0],argv);_exit(127);
	}
	broadcast_confd_owned=true;
	for(unsigned i=0;i<100;i++){
		int status;
		pid_t waited=waitpid(broadcast_confd_child,&status,WNOHANG);
		if(waited==broadcast_confd_child)return false;
		bus=ipcbus_create();
		if(bus>=0){
			ipcbus_value*info=NULL;
			bool ready=conf_namespace_current(bus,&info)==0;
			ipcbus_value_free(info);ipcbus_destroy(bus);
			if(ready)return true;
		}
		usleep(10000);
	}
	return false;
}

static void *broadcast_service_run(void *opaque)
{
	(void)opaque;
	(void)pkgd_service(&broadcast_service_stop);
	return NULL;
}

static bool broadcast_service_start(void)
{
	broadcast_service_stop=0;
	if(!broadcast_confd_start())return false;
	if(pthread_create(&broadcast_service_thread,NULL,broadcast_service_run,NULL)){
		broadcast_service_stop_and_join();
		return false;
	}
	broadcast_service_started=true;
	for(unsigned i=0;i<100;i++){
		int bus=ipcbus_create();
		ipcbus_result result={0};
		bool ready=bus>=0&&ipcbus_read_property(bus,PKGD_PATH,
			"FrameworkVersion",&result)==0;
		ipcbus_result_release(bus,&result);
		if(bus>=0)ipcbus_destroy(bus);
		if(ready)return true;
		usleep(10000);
	}
	broadcast_service_stop_and_join();
	return false;
}

static void broadcast_service_stop_and_join(void)
{
	if(broadcast_service_started){
		broadcast_service_stop=1;
		pkgd_service_wake();
		pthread_join(broadcast_service_thread,NULL);
		broadcast_service_started=false;
	}
	if(broadcast_confd_owned&&broadcast_confd_child>0){
		(void)kill(broadcast_confd_child,SIGTERM);
		(void)waitpid(broadcast_confd_child,NULL,0);
	}
	broadcast_confd_child=-1;
	broadcast_confd_owned=false;
}

static int package_list_status(const char*path,const char*method){
	int bus=ipcbus_create(),status;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(bus<0)return -errno;
	status=ipcbus_call_method(bus,path,method,NULL,&reply)<0?-errno:reply.status;
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);return status;
}

/* A process that runs until it is killed, in this group if there is one. */
static pid_t process_start(uid_t uid,const char*procs){
	int ready[2];pid_t child;char byte=0;
	if(pipe(ready)<0)return -1;
	child=fork();
	if(!child){
		int fd=procs?open(procs,O_WRONLY|O_CLOEXEC):-1;
		if(procs&&(fd<0||write(fd,"0",1)!=1))_exit(1);
		if(setgroups(0,NULL)<0||setgid(uid)<0||setuid(uid)<0||write(ready[1],&byte,1)!=1)_exit(1);
		for(;;)pause();
	}
	close(ready[1]);
	if(child>0&&read(ready[0],&byte,1)!=1){(void)kill(child,SIGKILL);(void)waitpid(child,NULL,0);child=-1;}
	close(ready[0]);return child;
}

static pid_t package_process_start(void){return process_start(PKGD_APP_UID_END-1U,NULL);}

static bool package_process_killed(pid_t child){
	int status=0;pid_t waited=0;
	if(child<=0)return false;
	for(unsigned tries=0;tries<200&&!(waited=waitpid(child,&status,WNOHANG));tries++)usleep(10000);
	if(!waited){(void)kill(child,SIGKILL);(void)waitpid(child,NULL,0);return false;}
	return waited==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL;
}

/* Starts the system's own service again, whose methods come some time after its process. */
static bool service_reopens(void){
	int listed=-ENOENT;
	if(!service_restart("pkgd"))return false;
	for(unsigned tries=0;tries<500&&(listed=package_list_status(PKGD_APPS_PATH,"Enumerate"));tries++)usleep(10000);
	return !listed;
}

/* What the service answers while it has no store, before runs a process that was there first. */
static void unavailable_store_checks(pid_t before){
	pid_t child;int status=-1;
	check(package_process_killed(before),"a process of a package ends when the store is unavailable");
	check(!package_list_status(PKGD_PACKAGES_PATH,"Snapshot")&&identity_status(PKGD_APP_UID_END-1,NULL,0,NULL)==-EIO&&
		package_list_status(PKGD_PATH,"Grants")==-EIO,"without the store no package is identified or granted anything");
	child=fork();
	if(!child){
		if(setgroups(0,NULL)<0||setgid(TEST_GID)<0||setuid(TEST_UID)<0)_exit(1);
		_exit(package_status("Stop","hello-world")==-EACCES?0:2);
	}
	check(child>0&&waitpid(child,&status,0)==child&&!status,"without the store only root stops packages");
	child=package_process_start();
	check(child>0&&!package_status("Stop","hello-world")&&package_process_killed(child),
		"Stop still ends the processes of packages without the store");
}

/* Changes a mount, as the storage coming back does, and waits for the packages. */
static bool store_recovers(void){
	const char*path="/run/pkgd-store-recovery";
	int listed=-EIO;
	bool mounted=(!mkdir(path,0700)||errno==EEXIST)&&!mount("tmpfs",path,"tmpfs",0,NULL);
	for(unsigned tries=0;mounted&&tries<300&&(listed=package_list_status(PKGD_PATH,"List"));tries++)usleep(10000);
	if(mounted)(void)umount(path);
	(void)rmdir(path);return !listed;
}

#include"index-cases.h"

static void untrusted_policy_tests(void){
	pid_t before=package_process_start();
	int bus=ipcbus_create();ipcbus_value*policy=NULL;
	check(bus>=0&&!conf_get(bus,PKGD_SECURITY_NS,"/",&policy)&&!namespace_delete(PKGD_SECURITY_NS)&&
		!namespace_create(PKGD_SECURITY_NS,TEST_UID,TEST_GID),"give the policy to someone else");
	check(service_reopens(),"pkgd starts with a policy others could have written");
	check(package_list_status(PKGD_PATH,"List")==-EIO,"an untrusted policy turns the packages off");
	unavailable_store_checks(before);
	check(!namespace_delete(PKGD_SECURITY_NS)&&store_recovers(),"the packages return once the policy can be trusted");
	check(policy&&!conf_set_tree(bus,PKGD_SECURITY_NS,"/",policy),"put the policy back");
	ipcbus_value_free(policy);if(bus>=0)ipcbus_destroy(bus);
}

/* An application the launcher's group holds may run as the session's user, as others do. */
static void session_application_store_tests(void){
	static const char procs[]="/sys/fs/cgroup/" DELEGATED_CGROUP "/cgroup.procs";
	const char*journal=PKGD_STORE "/transaction.json";
	pid_t app,inside,beside;
	uid_t session;
	gid_t group;
	int fd=open(procs,O_WRONLY|O_CLOEXEC),status;
	gui_session_app_ids(&session,&group);
	app=pkgd_test_launch_in(0,0,fd);
	inside=process_start(session,procs);
	beside=process_start(session,NULL);
	check(app>0&&inside>0&&beside>0,"start an application as the session's user, and another process beside it");
	check(write_test_file(journal,"{\"damaged\":")==0&&service_reopens()&&
		package_list_status(PKGD_PATH,"List")==-EIO,"pkgd starts again with a damaged store");
	check(package_process_killed(inside),"an application that runs as the session's user ends without the store");
	check(beside>0&&!waitpid(beside,&status,WNOHANG)&&!kill(beside,0),
		"what is no application of that user goes on without the store");
	if(beside>0){(void)kill(beside,SIGKILL);(void)waitpid(beside,NULL,0);}
	check(!pkgd_test_running("hello-world"),"nothing of the application is left");
	check(unlink(journal)==0&&store_recovers(),"the packages return after the application was stopped");
}

/* Damaged package data turns the packages off, not the service or what the data says. */
static void damaged_store_tests(void){
	static const char*const paths[]={PKGD_INDEX,PKGD_STORE "/transaction.json"};
	static const char damage[]="{\"damaged\":";
	const char*kept="app/damaged-store";
	for(size_t i=0;i<sizeof(paths)/sizeof(paths[0]);i++){
		char left[sizeof(damage)+1];int fd,installed;ssize_t length=-1;
		pid_t before=package_process_start();
		check(write_test_file(paths[i],damage)==0,"damage the package store");
		check(namespace_create(kept,TEST_UID,TEST_GID)==0,"create the settings of an application in it");
		check(service_reopens(),"pkgd starts with a damaged store and lists the image's own applications");
		unavailable_store_checks(before);
		fd=open(fixture("hello-world.zip"),O_RDONLY|O_CLOEXEC);
		installed=fd>=0?service_install_override(fd,true):0;
		check(package_list_status(PKGD_PATH,"List")==-EIO&&installed<0&&
			package_status("Launch","hello-world")==-EIO&&package_status("Clear","hello-world")==-EIO&&
			package_status("Remove","hello-world")==-EIO,"a damaged store lists, installs, starts and removes nothing");
		if(fd>=0)close(fd);
		check(namespace_exists(kept),"a damaged store does not remove application settings");
		if((fd=open(paths[i],O_RDONLY|O_CLOEXEC))>=0){length=read(fd,left,sizeof(left));close(fd);}
		check(length==(ssize_t)sizeof(damage)-1&&!memcmp(left,damage,sizeof(damage)-1),
			"the damaged file is left as it was");
		check(unlink(paths[i])==0&&!store_state(0),"nothing was added to the damaged store");
		check(store_recovers(),"the packages return without a restart once the store is repaired");
		(void)namespace_delete(kept);
	}
	untrusted_policy_tests();
}

static void broadcast_event_watch(int bus,int sub,const ipcbus_message*msg,void*opaque){
	struct broadcast_event_state*state=opaque;
	const char*kind;
	(void)bus;(void)sub;
	if(!state)return;
	if(msg->type==IPCBUS_MSG_LOST){
		ipcbus_result result={0};
		state->lost=true;
		if(!ipcbus_read_property(bus,state->path,"Process",&result)){
			state->resynced=ipcbus_view_string(ipcbus_view_get(
				result.value,"state"),NULL)!=NULL;
			ipcbus_result_release(bus,&result);
		}
		return;
	}
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	kind=ipcbus_view_string(ipcbus_view_get(msg->value,"kind"),NULL);
	if(kind&&!strcmp(kind,"exited"))state->exited=true;
	if(ipcbus_view_get(msg->value,"state").at)state->state=true;
	{
		int64_t sequence;
		ipcbus_view detail=ipcbus_view_get(msg->value,"detail");
		const char *reason=ipcbus_view_string(ipcbus_view_get(detail,
			"reason"),NULL);

		if(ipcbus_view_int(ipcbus_view_get(msg->value,"sequence"),
					  &sequence)&&sequence>0){
			if(state->sequence&&(uint64_t)sequence!=state->sequence+1)
				state->sequence_gap=true;
			state->sequence=(uint64_t)sequence;
		}
		state->detail_valid=ipcbus_view_type(ipcbus_view_get(
			msg->value,"detail"))==IPCBUS_TYPE_MAP&&reason&&
			!strcmp(reason,"process-exit");
	}
}

struct broadcast_prefix_state{bool changed;};
static void broadcast_prefix_watch(int bus,int sub,const ipcbus_message*msg,void*opaque){
	struct broadcast_prefix_state*state=opaque;
	(void)bus;(void)sub;
	if(state&&msg->type==IPCBUS_MSG_CHANGED)state->changed=true;
}

static int broadcast_property(int bus,const char*path,const char*name,
	ipcbus_result*result){
	memset(result,0,sizeof(*result));
	return ipcbus_read_property(bus,path,name,result);
}

static int desktop_service_probe(int bus,const char*path){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int error;

	if(!args||ipcbus_value_set(args,"path",ipcbus_value_string(path))<0){
		ipcbus_value_free(args);
		return ENOMEM;
	}
	if(ipcbus_call_method(bus,"/desktop/session","TestAppRead",args,
		&result)<0)
		error=errno;
	else
		error=result.status<0?-result.status:0;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	return error;
}

static bool service_app_events_probe(const char *unit, const char *expected)
{
	ipcbus_writer writer;
	int fd, status;
	char result[16] = {0};

	unlink("/run/pkgd-app-events-result");
	fd = open("/run/pkgd-app-events-result",
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd < 0 || fchmod(fd, 0666) < 0) {
		if (fd >= 0)
			close(fd);
		return false;
	}
	close(fd);
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "name");
	ipcbus_write_string(&writer, unit);
	ipcbus_write_map_end(&writer);
	status = call_status("/system/esysmgr", "Start", &writer);
	ipcbus_writer_fini(&writer);
	if (status < 0) {
		printf("app events probe %s start failed: %d\n", unit, status);
		return false;
	}
	for (unsigned int attempt = 0; attempt < 100; attempt++) {
		fd = open("/run/pkgd-app-events-result", O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			ssize_t length = read(fd, result, sizeof(result) - 1);

			close(fd);
			if (length > 0) {
				result[length] = 0;
				printf("app events probe %s expected %sgot %s", unit,
					expected, result);
				return !strcmp(result, expected);
			}
		}
		usleep(10000);
	}
	return false;
}

static bool service_app_events_hold_start(const char *path)
{
	ipcbus_writer writer;
	int fd, status;
	char result[32] = {0};
	ssize_t length;

	unlink("/run/pkgd-app-events-revoked");
	unlink("/run/pkgd-app-events-done");
	unlink("/run/pkgd-app-events-event");
	fd = open("/run/pkgd-app-events-ready",
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd < 0 || fchmod(fd, 0666) < 0)
	{
		if (fd >= 0)
			close(fd);
		return false;
	}
	close(fd);
	fd = open("/run/pkgd-app-events-revoked",
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd < 0 || fchmod(fd, 0666) < 0) {
		if (fd >= 0)
			close(fd);
		return false;
	}
	close(fd);
	fd = open("/run/pkgd-app-events-done",
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd < 0 || fchmod(fd, 0666) < 0) {
		if (fd >= 0)
			close(fd);
		return false;
	}
	close(fd);
	fd = open("/run/pkgd-app-events-event",
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd < 0 || fchmod(fd, 0666) < 0) {
		if (fd >= 0)
			close(fd);
		return false;
	}
	close(fd);
	fd = open("/run/pkgd-app-events-path",
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd < 0 || fchmod(fd, 0666) < 0) {
		if (fd >= 0)
			close(fd);
		return false;
	}
	if (write(fd, path, strlen(path)) != (ssize_t)strlen(path)) {
		close(fd);
		return false;
	}
	close(fd);
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "name");
	ipcbus_write_string(&writer, "test-role-app-events-hold");
	ipcbus_write_map_end(&writer);
	status = call_status("/system/esysmgr", "Start", &writer);
	ipcbus_writer_fini(&writer);
	if (status < 0) {
		printf("app events hold start failed: %d\n", status);
		return false;
	}
	for (unsigned int attempt = 0; attempt < 100; attempt++) {
		fd = open("/run/pkgd-app-events-ready", O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			length = read(fd, result, sizeof(result) - 1);
			close(fd);
			if (length > 0) {
				result[length] = 0;
				printf("app events hold ready: %s", result);
				return !strncmp(result, "allowed", 7);
			}
		}
		usleep(10000);
	}
	return false;
}

static bool service_app_events_hold_revoke(void)
{
	int fd;
	char result[16] = {0};
	ssize_t length;

	bool revoked=false;
	for (unsigned int attempt = 0; attempt < 100; attempt++) {
		fd = open("/run/pkgd-app-events-revoked", O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			length = read(fd, result, sizeof(result) - 1);
			close(fd);
			if (length > 0) {
				result[length] = 0;
				printf("app events hold revoke marker: %s", result);
			}
			if (length >= 7 && !strncmp(result, "revoked", 7)){
				revoked=true;
				break;
			}
			if (length >= 5 && !strncmp(result, "error", 5))
				break;
		}
		usleep(10000);
	}
	return revoked;
}

static void broadcast_tests(void){
	char fixture_path[PKGD_PATH_MAX],hash[65],descriptor[PKGD_PATH_MAX],path[PKGD_PATH_MAX];
	pkgd_manifest manifest={0};
	int fd=-1,bus=-1,events=-1,prefix_ready[2]={-1,-1};
	pid_t child=-1,prefix_child=-1;
	uint64_t instance,runtime;pid_t app=-1;
	struct broadcast_event_state event={0};
	bool setup=false;
	check(broadcast_service_start(),"start isolated pkgd service for broadcast tests");
	if(snprintf(fixture_path,sizeof(fixture_path),"%s",fixture("hello-world.zip"))>=
		(int)sizeof(fixture_path)||pkgd_read_archive(fixture_path,&manifest,hash)<0){
		check(0,"load app broadcast fixture");return;
	}
	check(security_setup(),"provision app broadcast trust policy");
	fd=open(fixture_path,O_RDONLY|O_CLOEXEC);
	pkgd_test_auto_confirm(true);
	int install_result=fd>=0?pkgd_test_install_as(TEST_UID,TEST_GID,fd):-1;
	pkgd_test_auto_confirm(false);
	check(install_result==0,
		"install app broadcast fixture for its human owner");
	if(fd>=0){close(fd);fd=-1;}
	if(snprintf(descriptor,sizeof(descriptor),PKGD_STORE "/pkg-%.16s/application.desktop",hash)<
		(int)sizeof(descriptor))
		setup=apps_status("Register","hello-world",descriptor)==0;
	check(setup,"register app broadcast fixture");
	check(setup&&namespace_settle()==0,"settle app broadcast namespace");
	bus=ipcbus_create();
	check(bus>=0&&pkgd_test_event_channel(bus)>=0,"initialize app instance bus");
	check(pipe(prefix_ready)==0,"create prefix watch synchronization");
	prefix_child=fork();
	if(!prefix_child){
		int client,sub;struct broadcast_prefix_state state={0};char byte='r';
		close(prefix_ready[0]);
		if(prctl(PR_AUX_SET_EXEC_ROLE,0,0,0,0)<0||setgroups(0,NULL)<0||setgid(TEST_UID)<0||setuid(TEST_UID)<0||
			(client=ipcbus_create())<0)_exit(1);
		sub=ipcbus_watch_properties(client,PKGD_APPS_PATH "/instances",
			broadcast_prefix_watch,&state);
		if(sub<0){
			if(errno!=EACCES||write(prefix_ready[1],&byte,1)!=1)_exit(1);
			ipcbus_destroy(client);_exit(0);
		}
		if(write(prefix_ready[1],&byte,1)!=1)_exit(1);
		for(unsigned int i=0;i<100;i++)(void)ipcbus_poll(client,100);
		ipcbus_close(sub);ipcbus_destroy(client);_exit(state.changed?1:0);
	}
	close(prefix_ready[1]);prefix_ready[1]=-1;
	if(prefix_ready[0]>=0){char byte;read(prefix_ready[0],&byte,1);}
	app=pkgd_test_launch_as(TEST_UID,TEST_GID);
	instance=pkgd_test_instance("hello-world");
	check(app>0&&instance>0,"launch app for property ABI checks");
	if(instance&&snprintf(path,sizeof(path),PKGD_APPS_PATH "/instances/i%llu",
		(unsigned long long)instance)<(int)sizeof(path)){
		ipcbus_result identity={0},process={0};
		check(broadcast_property(bus,path,"Identity",&identity)==0&&
			ipcbus_view_count(identity.value)==5&&
			ipcbus_view_string(ipcbus_view_get(identity.value,"package"),NULL),
			"instance Identity uses the documented schema");
		check(broadcast_property(bus,path,"Process",&process)==0&&
			ipcbus_view_count(process.value)==5&&
			ipcbus_view_string(ipcbus_view_get(process.value,"state"),NULL)&&
			!strcmp(ipcbus_view_string(ipcbus_view_get(process.value,"state"),NULL),"running"),
			"instance Process is the property state authority");
		ipcbus_result_release(bus,&identity);ipcbus_result_release(bus,&process);
		events=ipcbus_subscribe(bus,path,"Events",broadcast_event_watch,&event);
		strlcpy(event.path,path,sizeof(event.path));
		check(events>=0,"subscribe to instance non-state events");
		child=fork();
		if(!child){
			int client=ipcbus_create(),error=0;ipcbus_result one={0};
			if(prctl(PR_AUX_SET_EXEC_ROLE,0,0,0,0)<0||setgroups(0,NULL)<0||setgid(TEST_UID)<0||setuid(TEST_UID)<0||client<0)
				_exit(1);
			error=broadcast_property(client,path,"Process",&one);
			ipcbus_result_release(client,&one);ipcbus_destroy(client);
			_exit(error<0&&errno==EACCES?0:1);
		}
		check(child>0&&child_exit(child)==0,"human owner cannot read private Process");
		runtime=pkgd_test_runtime();
		child=fork();
		if(!child){
			int client,sub=-1,watch=-1,ok=0,subscribe_error=0;
			struct broadcast_prefix_state prefix={0};
			ipcbus_result one={0};
			if(prctl(PR_AUX_SET_EXEC_ROLE,0,0,0,0)<0||
				setgroups(0,NULL)<0||setgid(1002)<0||setuid(1002)<0)_exit(1);
			client=ipcbus_create();
			if(client>=0&&broadcast_property(client,path,"Process",&one)<0&&
				errno==EACCES){
				sub=ipcbus_subscribe(client,path,"Events",broadcast_event_watch,NULL);
				subscribe_error=errno;
				watch=ipcbus_watch_properties(client,PKGD_APPS_PATH "/instances",
					broadcast_prefix_watch,&prefix);
				ok=sub<0&&subscribe_error==EACCES&&
					(watch<0||!prefix.changed);
			}
			if(client>=0)ipcbus_result_release(client,&one);
			if(sub>=0)
				ipcbus_close(sub);
			if(watch>=0)
				ipcbus_close(watch);
			if(client>=0)
				ipcbus_destroy(client);
			_exit(ok?0:1);
		}
		check(child>0&&child_exit(child)==0,
			"a foreign app cannot read, subscribe or prefix-watch another owner");
		{
			int probe=desktop_service_probe(bus,path);

			if(probe&&probe!=ENOENT&&probe!=ENODEV)
				printf("desktop service probe: %s (%d)\n",strerror(probe),probe);
			check(probe==0||probe==ENOENT||probe==ENODEV,
				"the named desktop service role can read and watch the owner channel");
		{
			int path_fd = open("/run/pkgd-app-events-path",
				O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

			check(path_fd >= 0 && write(path_fd, path, strlen(path)) ==
				(ssize_t)strlen(path), "stage app instance path for service grants");
			if (path_fd >= 0)
				close(path_fd);
			check(service_app_events_probe("test-role-app-events", "allowed:0\n"),
				"a second service with the app-events grant can subscribe");
			check(service_app_events_probe("test-role-no-app-events", "denied:13\n"),
				"a service without the app-events grant is rejected");
		}
		}
		child=fork();
		if(!child){
			int client,ok=0;ipcbus_result one={0};
			if(setgroups(0,NULL)<0||setgid(runtime)<0||setuid(runtime)<0)_exit(1);
			client=ipcbus_create();
			ok=client>=0&&broadcast_property(client,path,"Process",&one)==0;
			ipcbus_result_release(client,&one);if(client>=0)ipcbus_destroy(client);
			_exit(ok?0:1);
		}
		check(child>0&&child_exit(child)==0,"runtime app principal can read private Process");
		bool revoked_hold=service_app_events_hold_start(path);
		check(revoked_hold,
			"subscribe before revoking the live app-events grant");
		if(revoked_hold)
			check(service_app_events_hold_revoke(),
				"revoke the live app-events grant");
		if(revoked_hold){
			check(pkgd_test_send_app_event(path)==0,
				"publish an event after the subscription maker exits");
		}
		check(pkgd_test_stop("hello-world")==0,
			"stop app while private watch is armed");
		if(revoked_hold){
			fd=open("/run/pkgd-app-events-revoked",
				O_WRONLY|O_TRUNC|O_CLOEXEC);
			if(fd>=0){
				(void)write(fd,"stop\n",5);
				close(fd);
			}
			struct stat event_stat;
			bool done=false;
			for(unsigned int i=0;i<400;i++){
				int done_fd=open("/run/pkgd-app-events-done",O_RDONLY|O_CLOEXEC);
				if(done_fd>=0){close(done_fd);done=true;break;}
				usleep(10000);
			}
			check(done&&!stat("/run/pkgd-app-events-event",&event_stat)&&
				event_stat.st_size==0,
				"maker-exited child receives no later app event");
		}
		check(prefix_child>0&&child_exit(prefix_child)==0,
			"prefix watcher cannot observe initial or terminal Process");
		for(unsigned int i=0;i<30&&!event.exited;i++)(void)ipcbus_poll(bus,100);
		check(event.exited&&!event.state&&event.sequence&&!event.sequence_gap&&
			event.detail_valid,
			"exit event has sequence/detail and carries no state replay");
		{
			ipcbus_message lost={.type=IPCBUS_MSG_LOST,.lost=1};

			event.lost=event.resynced=false;
			broadcast_event_watch(bus,events,&lost,&event);
			check(event.lost&&event.resynced,
				"app LOST resyncs the authoritative Process property");
		}
		memset(&process,0,sizeof(process));
		check(broadcast_property(bus,path,"Process",&process)==0&&
			!strcmp(ipcbus_view_string(ipcbus_view_get(process.value,"state"),NULL),"exited"),
			"Process records terminal state after exit");
		ipcbus_result_release(bus,&process);
	}
	if(prefix_ready[0]>=0)close(prefix_ready[0]);
	if(prefix_ready[1]>=0)close(prefix_ready[1]);
	if(events>=0)ipcbus_close(events);
	if(bus>=0)ipcbus_destroy(bus);
	if(setup){(void)apps_status("Unregister","hello-world",NULL);(void)pkgd_test_remove("hello-world");}
	broadcast_service_stop_and_join();
}


/* The unsigned fixture with an activity that is not launched twice. */
static int single_top_package(void){
	static const char from[]="\"exported\": true,",to[]="\"exported\": true, \"launchMode\": \"singleTop\",";
	static char data[65536],manifest[8192];
	zip_source_t*source=NULL,*text;zip_t*archive=NULL;zip_file_t*file;
	int input=open(fixture("unsigned.zip"),O_RDONLY|O_CLOEXEC),fd=-1;
	ssize_t length=input<0?-1:read(input,data,sizeof(data)),used=0;
	zip_int64_t entry;char*at;
	if(input>=0)close(input);
	if(length<=0||(size_t)length==sizeof(data)||
	   !(source=zip_source_buffer_create(data,(zip_uint64_t)length,0,NULL)))return -1;
	zip_source_keep(source);
	if(!(archive=zip_open_from_source(source,0,NULL))){zip_source_free(source);goto done;}
	if((entry=zip_name_locate(archive,"manifest.json",0))<0||
	   !(file=zip_fopen_index(archive,(zip_uint64_t)entry,0)))goto done;
	used=zip_fread(file,manifest,sizeof(manifest)-sizeof(to));
	(void)zip_fclose(file);
	if(used<=0||!(at=memmem(manifest,(size_t)used,from,sizeof(from)-1)))goto done;
	memmove(at+sizeof(to)-1,at+sizeof(from)-1,(size_t)(manifest+used-at)-(sizeof(from)-1));
	memcpy(at,to,sizeof(to)-1);
	used+=(ssize_t)(sizeof(to)-sizeof(from));
	if(!(text=zip_source_buffer(archive,manifest,(zip_uint64_t)used,0)))goto done;
	if(zip_file_replace(archive,(zip_uint64_t)entry,text,0)<0){zip_source_free(text);goto done;}
	if(zip_set_file_compression(archive,(zip_uint64_t)entry,ZIP_CM_STORE,0)<0||
	   zip_file_set_external_attributes(archive,(zip_uint64_t)entry,0,ZIP_OPSYS_UNIX,(S_IFREG|0644U)<<16)<0||
	   zip_close(archive)<0)goto done;
	archive=NULL;
	if(zip_source_open(source)<0)goto done;
	used=zip_source_read(source,data,sizeof(data));
	(void)zip_source_close(source);
	if(used>0&&(fd=open("/tmp/single-top.zip",O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600))>=0&&
	   (write(fd,data,(size_t)used)!=used||lseek(fd,0,SEEK_SET)<0)){close(fd);fd=-1;}
	(void)unlink("/tmp/single-top.zip");
done:
	if(archive)zip_discard(archive);
	zip_source_free(source);
	return fd;
}

typedef struct relaunch_told{
	int64_t pid,start;
	char package[64];
}relaunch_told;

static void relaunch_watch(int bus,int sub,const ipcbus_message*msg,void*opaque){
	relaunch_told*told=opaque;const char*package;
	(void)bus;(void)sub;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	(void)ipcbus_view_int(ipcbus_view_get(msg->value,"start_ns"),&told->start);
	if((package=ipcbus_view_string(ipcbus_view_get(msg->value,"package"),NULL)))
		(void)strlcpy(told->package,package,sizeof(told->package));
	(void)ipcbus_view_int(ipcbus_view_get(msg->value,"pid"),&told->pid);
}

/* A restarted pkgd has no way to hand arguments to what runs, nor starts another. */
static void adopted_relaunch_tests(void){
	pid_t held=-1,restarted;
	int fd,status=-1;
	check(mkdir("/sys/fs/cgroup/" DELEGATED_CGROUP,0755)==0,"create a launcher's group for a singleTop activity");
	fd=open("/sys/fs/cgroup/" DELEGATED_CGROUP "/cgroup.procs",O_WRONLY|O_CLOEXEC);
	if(fd>=0)held=pkgd_test_launch_in(0,0,fd);
	check(held>0,"launch a singleTop activity that outlives pkgd");
	if(held>0&&!(restarted=fork())){
		if(pkgd_test_adopt()<0||!pkgd_test_running("hello-world"))_exit(1);
		if(!pkgd_test_relaunch(-1,held))_exit(2);
		if(pkgd_test_relaunch_args()!=EBUSY)_exit(3);
		_exit(pkgd_test_stop("hello-world")<0?4:0);
	}
	if(held>0)status=restarted>0?child_exit(restarted):-1;
	check(status==0,"a singleTop activity found after a restart takes the next launch, or refuses its arguments");
	check(!pkgd_test_running("hello-world"),"the singleTop activity found after a restart has ended");
	check(rmdir("/sys/fs/cgroup/" DELEGATED_CGROUP)==0,"remove the launcher's group again");
}

static void relaunch_tests(void){
	int bus=ipcbus_create(),fd=single_top_package();relaunch_told told={0};uint64_t start=0;
	int channel=bus<0?-1:ipcbus_create_channel(bus,"/tests/pkgd-relaunch",PKGD_APPS_RELAUNCHED);
	check(fd>=0&&service_install_override(fd,true)==0,"install a package whose activity is not launched twice");
	if(fd>=0)close(fd);
	pid_t held=pkgd_test_launch_as(0,0);
	check(held>0&&channel>=0&&
		ipcbus_subscribe(bus,"/tests/pkgd-relaunch",PKGD_APPS_RELAUNCHED,relaunch_watch,&told)>=0&&
		pkgd_test_relaunch(channel,held),"a running singleTop activity takes the next launch");
	for(unsigned i=0;bus>=0&&!told.pid&&i<20;i++)(void)ipcbus_poll(bus,100);
	check(held>0&&told.pid==held&&!strcmp(told.package,"hello-world"),
		"the desktop shell is told which process took it, and of which package");
	check(held>0&&task_lookup_start_bus(bus,held,&start)==0&&start&&told.start==(int64_t)start,
		"and when that process started");
	start=0;
	check(task_lookup_start_bus(bus,getpid(),&start)==0&&start&&(int64_t)start!=told.start,
		"another process started at another time");
	if(held>0)check(pkgd_test_stop_child(held)==0,"the singleTop fixture is stopped");
	adopted_relaunch_tests();
	check(package_status("Remove","hello-world")==0,"remove the singleTop package");
	if(bus>=0)ipcbus_destroy(bus);
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)<0||setgid(TEST_GID)<0||setuid(TEST_UID)<0||(bus=ipcbus_create())<0)_exit(1);
		_exit(ipcbus_subscribe(bus,PKGD_APPS_PATH,PKGD_APPS_RELAUNCHED,relaunch_watch,&told)<0&&
			errno==EACCES?0:1);
	}
	check(child>0&&child_exit(child)==0,"only the session hears of launches that were taken");
}

static void publisher_tests(const char*first,const char*second){
	check(fixture_key_setup("other.pem","/keys/other")&&authenticate_fixture("other-v2.zip")==0,"trust a second publisher for takeover tests");
	int fd=open(fixture("other-v2.zip"),O_RDONLY|O_CLOEXEC);
	check(fd>=0&&service_install_fd(fd)<0&&errno==EKEYREJECTED,
		"root without override cannot replace an ID with another publisher");
	check(fd>=0&&service_install_override(fd,true)==0,"explicit root override transfers the publisher");
	if(fd>=0)close(fd);
	check(package_status("Remove","hello-world")==0,"remove the transferred package while retaining its history");
	fd=open(first,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&service_install_fd(fd)<0&&errno==EKEYREJECTED,"removed IDs retain their signing identity");
	check(fd>=0&&service_install_override(fd,true)==0,"root explicitly restores the original publisher and version");
	if(fd>=0)close(fd);
	fd=open(second,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&service_install_fd(fd)==0,"the original publisher can upgrade its restored package");
	if(fd>=0)close(fd);
	check(package_status("Remove","hello-world")==0,"remove version two while preserving the version floor");
	fd=open(first,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&service_install_fd(fd)<0&&errno==EKEYREJECTED,"removal cannot enable a signed version rollback");
	check(fd>=0&&service_install_override(fd,true)==0,"explicit root override permits a signed rollback");
	if(fd>=0)close(fd);
	check(pkgd_test_runtime()>=PKGD_APP_UID_BASE&&pkgd_test_launch()==0,
		"root installations launch under an unprivileged application identity");
	pid_t human=fork();
	if(!human){
		if(setgroups(0,NULL)<0||setgid(TEST_GID)<0||setuid(TEST_UID)<0)_exit(1);
		_exit(launch_status("hello-world","")==-EACCES?0:1);
	}
	check(human>0&&child_exit(human)==0,"a human user cannot launch a package root installed for itself");
	launch_admission_tests();
	app_identity_tests(first);
	check(package_status("Remove","hello-world")==0,"clean up the publisher test package");
	ipcbus_value*allowed=ipcbus_value_bool(true),*denied=ipcbus_value_bool(false);
	check(allowed&&security_set("/developer",allowed)==0,"enable developer mode for an unsigned installation");
	relaunch_tests();
	fd=open(fixture("unsigned.zip"),O_RDONLY|O_CLOEXEC);
	check(fd>=0&&service_install_override(fd,true)==0,"root explicitly installs an unsigned package");
	if(fd>=0)close(fd);
	check(denied&&security_set("/developer",denied)==0&&launch_status("hello-world","")==-EKEYREJECTED,
		"disabling developer mode prevents launch of an installed unsigned package");
	ipcbus_value_free(allowed);ipcbus_value_free(denied);
	check(package_status("Remove","hello-world")==0,"remove the unsigned installation");
	fd=open(first,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&service_install_override(fd,true)==0&&package_status("Remove","hello-world")==0,
		"restore signed history before the end-to-end launch");
	if(fd>=0)close(fd);
}

static void pending_prompt_reads(char*const remove_argv[]){
	pid_t child=spawn(remove_argv);int64_t prompt;
	bool asked=child>0&&prompt_wait(child,"Remove package","signer selftest",&prompt);
	check(asked,"approval prompt displays the signing key ID");
	if(!asked){if(child>0){kill(child,SIGKILL);child_exit(child);}return;}
	check(list_status(PKGD_PATH,"hello-world")&&enumerate_status("hello-world"),
		"List and Enumerate work while a mutation awaits approval");
	check(launch_status("hello-world","")==0&&package_status("Stop","hello-world")==0,
		"Launch and Stop work while a mutation awaits approval");
	check(answer_prompt(prompt,0)==0&&child_exit(child)!=0&&list_status(PKGD_PATH,"hello-world"),
		"nested reads preserve the pending mutation and its denial");
}

typedef struct concurrent_call{int fd,result,error;bool remove;}concurrent_call;

static void*concurrent_mutation(void*opaque){
	concurrent_call*call=opaque;
	call->result=call->remove?pkgd_test_remove("hello-world"):pkgd_test_install(call->fd);
	call->error=errno;return NULL;
}

static void admission_tests(const char*source){
	int fd=open(source,O_RDONLY|O_CLOEXEC);pthread_t install,remove;
	concurrent_call first={.fd=fd},second={.remove=true};
	check(fd>=0&&pkgd_test_admit()==0,"hold the shared index transaction admission");
	int a=pthread_create(&install,NULL,concurrent_mutation,&first);
	int b=pthread_create(&remove,NULL,concurrent_mutation,&second);
	if(!a)pthread_join(install,NULL);
	if(!b)pthread_join(remove,NULL);
	pkgd_test_release();if(fd>=0)close(fd);
	check(!a&&!b&&first.result<0&&second.result<0&&first.error==EBUSY&&second.error==EBUSY,
		"concurrent install and remove cannot enter an active transaction");
	check(pkgd_test_admit()==0,"transaction admission is reusable after contention");
	pkgd_test_release();
}

static int32_t stalled_prompt(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)call;(void)msg;(void)opaque;return -EIO;
}

static void timeout_tests(void){
	struct timespec start,end;int provider=ipcbus_create(),caller=ipcbus_create();
	int method=provider<0?-1:ipcbus_create_method(provider,"/tests/pkgd-stall","Request",stalled_prompt,NULL);
	check(PKGD_CALL_TIMEOUT>PKGD_PROMPT_TIMEOUT+16000,
		"client calls outlast the approval prompt and archive snapshot");
	clock_gettime(CLOCK_MONOTONIC,&start);errno=0;
	int result=caller<0?-1:pkgd_test_confirm(caller),saved=errno;
	clock_gettime(CLOCK_MONOTONIC,&end);
	check(method>=0&&result<0&&saved==ETIMEDOUT&&end.tv_sec-start.tv_sec<5,
		"a portal that never polls cannot hold a prompt past the IPC deadline");
	if(caller>=0)ipcbus_destroy(caller);
	if(provider>=0)ipcbus_destroy(provider);
	int stalled[2];
	check(pipe(stalled)==0,"create a stalled archive source");
	check(service_install_fd(stalled[0])<0,"a stalled pipe is rejected before archive input is read");
	close(stalled[0]);close(stalled[1]);
	int ready[2];
	if(pipe(ready)<0){check(0,"create teardown readiness pipe");return;}
	pid_t child=fork();
	if(!child){
		close(ready[0]);signal(SIGTERM,SIG_IGN);(void)write(ready[1],"x",1);
		for(;;)pause();
	}
	close(ready[1]);char byte;
	check(child>0&&read(ready[0],&byte,1)==1,"start an application that ignores TERM");
	close(ready[0]);clock_gettime(CLOCK_MONOTONIC,&start);
	result=child>0?pkgd_test_stop_child(child):-1;
	clock_gettime(CLOCK_MONOTONIC,&end);
	check(!result&&end.tv_sec-start.tv_sec<5&&waitpid(child,NULL,WNOHANG)<0&&errno==ECHILD,
		"application teardown escalates to KILL and reaps within its deadline");
}

static void concurrent_service_test(const char*source,const char*hash){
	char subject[256];int fd=open(source,O_RDONLY|O_CLOEXEC);int64_t prompt;
	snprintf(subject,sizeof(subject),"hello-world\nsha256 %s",hash);
	pid_t installer=fork();
	if(!installer){
		if(setgroups(0,NULL)<0||setgid(TEST_GID)<0||setuid(TEST_UID)<0)_exit(1);
		_exit(service_install_fd(fd)<0?1:0);
	}
	if(fd>=0)close(fd);
	if(installer<0||!prompt_wait(installer,"Install package",subject,&prompt)){
		if(installer>0){kill(installer,SIGKILL);child_exit(installer);}
		check(0,"concurrent install reaches its prompt");return;
	}
	pid_t remover=fork();
	if(!remover){int status=package_status("Remove","hello-world");_exit(!status?0:status==-EBUSY?2:1);}
	check(answer_prompt(prompt,1)==0,"approve the competing install");
	int installed=child_exit(installer),removed=remover>0?child_exit(remover):-1;
	check(!installed&&(removed==0||removed==2),"concurrent service mutations commit or report busy");
	if(removed==2)check(package_status("Remove","hello-world")==0,"retry the contended removal");
	check(!store_state(0)&&!pkgd_test_pending(),"competing calls leave no index or journal residue");
}

static void cancellation_test(const char*source,const char*hash){
	char subject[256];int64_t prompt;int fd=open(source,O_RDONLY|O_CLOEXEC);
	snprintf(subject,sizeof(subject),"hello-world\nsha256 %s",hash);
	pid_t child=fork();
	if(!child){
		if(setgroups(0,NULL)<0||setgid(TEST_GID)<0||setuid(TEST_UID)<0)_exit(1);
		_exit(service_install_fd(fd)<0?1:0);
	}
	if(fd>=0)close(fd);
	bool asked=child>0&&prompt_wait(child,"Install package",subject,&prompt);
	check(asked,"canceled install reaches the approval prompt");
	if(child>0){kill(child,SIGKILL);child_exit(child);}
	bool cleared=false;int bus=ipcbus_create();
	for(unsigned i=0;bus>=0&&i<100;i++){
		ipcbus_result reply={.timeout_ms=1000};
		if(ipcbus_call_method(bus,"/system/portal","TestInspect",NULL,&reply)==0&&
		   reply.status>=0&&!ipcbus_view_count(reply.value))cleared=true;
		ipcbus_result_release(bus,&reply);
		if(cleared)break;
		usleep(10000);
	}
	if(bus>=0)ipcbus_destroy(bus);
	check(asked&&cleared&&!store_state(0)&&package_status("Stop","hello-world")==-ENOENT,
		"disconnect cancels its prompt, releases admission and writes no package state");
}

static int prepare_package(const char*path){
	if(pkgd_test_pending()&&pkgd_test_recover()<0)return -1;
	pkgd_test_fault(0);
	if(pkgd_test_entry("hello-world",NULL,NULL)==0&&pkgd_test_remove("hello-world")<0)return -1;
	return install_file(path,0);
}

/* Rewrites the journal as if the boot that wrote it had numbered the device differently. */
static int renumber_data_device(void){
	static const char key[]="\"data_root_dev\":\"";
	const char*path=PKGD_STORE "/transaction.json";
	static char old[65536],renumbered[65536];
	ssize_t length;char*value,*end;int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	length=read(fd,old,sizeof(old)-1U);close(fd);
	if(length<=0)return -1;
	old[length]=0;
	if(!(value=strstr(old,key))||!(end=strchr(value+sizeof(key)-1U,'"')))return -1;
	snprintf(renumbered,sizeof(renumbered),"%.*s987654321%s",(int)(value+sizeof(key)-1U-old),old,end);
	return chmod(path,0600)||write_test_file(path,renumbered)||chmod(path,0444)?-1:0;
}

static void check_data_recovery(const char*name,const char*message){
	int recovered=pkgd_test_recover(),saved=errno;
	bool pending=pkgd_test_pending();
	int state=app_data_state("hello-world",0,false,false);
	int state_error=errno;
	if(recovered<0)
		printf("pkgd: %s recovery failed at %s: %s\n",name,pkgd_test_stage(),strerror(saved));
	else if(pending||state){
		printf("pkgd: %s recovery state: pending=%d data_state=%d",name,pending,state);
		if(state)printf(" data_error=%s",strerror(state_error));
		printf("\n");
	}
	check(recovered==0&&!pending&&state==0,message);
}

static void fault_transaction_tests(const char*first,const char*second){
	static const unsigned install_faults[]={
		PKGD_FAULT_STAGE_WRITE,PKGD_FAULT_STAGE_FSYNC,PKGD_FAULT_STAGE_RENAME,
		PKGD_FAULT_STAGE_MOUNT,PKGD_FAULT_INDEX_WRITE,PKGD_FAULT_INDEX_FSYNC_FILE,
		PKGD_FAULT_INDEX_RENAME,PKGD_FAULT_INDEX_FSYNC_DIR,
	};
	static const unsigned update_faults[]={
		PKGD_FAULT_OLD_RENAME,PKGD_FAULT_INDEX_WRITE,
		PKGD_FAULT_INDEX_FSYNC_FILE,PKGD_FAULT_INDEX_RENAME,PKGD_FAULT_INDEX_FSYNC_DIR,
	};
	static const unsigned remove_faults[]={
		PKGD_FAULT_REMOVE_UNMOUNT,PKGD_FAULT_REMOVE_RENAME,
		PKGD_FAULT_INDEX_WRITE,
		PKGD_FAULT_INDEX_FSYNC_FILE,PKGD_FAULT_INDEX_RENAME,PKGD_FAULT_INDEX_FSYNC_DIR,
	};
	static const unsigned update_rollback_faults[]={
		PKGD_FAULT_RECOVER_NEW_UNMOUNT,PKGD_FAULT_RECOVER_NEW_REMOVE,
		PKGD_FAULT_RECOVER_OLD_UNMOUNT,PKGD_FAULT_RECOVER_OLD_REMOVE,
		PKGD_FAULT_RECOVER_OLD_RENAME,PKGD_FAULT_RECOVER_OLD_MOUNT,
		PKGD_FAULT_RECOVER_STAGE_REMOVE,PKGD_FAULT_RECOVER_INDEX,PKGD_FAULT_RECOVER_FINISH,
	};
	static const unsigned update_forward_faults[]={
		PKGD_FAULT_RECOVER_NEW_MOUNT,PKGD_FAULT_RECOVER_TRASH_REMOVE,
		PKGD_FAULT_RECOVER_STAGE_REMOVE,PKGD_FAULT_RECOVER_FINISH,
	};
	static const unsigned remove_rollback_faults[]={
		PKGD_FAULT_RECOVER_OLD_UNMOUNT,PKGD_FAULT_RECOVER_OLD_REMOVE,
		PKGD_FAULT_RECOVER_OLD_RENAME,PKGD_FAULT_RECOVER_OLD_MOUNT,
		PKGD_FAULT_RECOVER_INDEX,PKGD_FAULT_RECOVER_FINISH,
	};
	static const unsigned remove_forward_faults[]={
		PKGD_FAULT_RECOVER_NEW_UNMOUNT,PKGD_FAULT_RECOVER_NEW_REMOVE,
		PKGD_FAULT_RECOVER_TRASH_REMOVE,PKGD_FAULT_RECOVER_FINISH,
	};
	pkgd_manifest*manifests=calloc(2,sizeof(*manifests));
	char first_hash[65],second_hash[65],message[160];
	int chown_recovery;
	if(!manifests||load(first,manifests)<0||load(second,manifests+1)<0){
		free(manifests);
		check(0,"load fault transaction packages");return;
	}
	if(pkgd_read_archive(first,manifests,first_hash)<0||
	   pkgd_read_archive(second,manifests+1,second_hash)<0){
		free(manifests);
		check(0,"hash fault transaction packages");return;
	}
	free(manifests);
	check(!store_state(0),"fault tests start with an empty store");
	check(crashed_install(first,1U<<PKGD_FAULT_DATA_BEGIN_CRASH)==0&&pkgd_test_pending(),
		"SIGKILL after transaction begin leaves a recoverable journal");
	pkgd_test_fault(0);
	check(pkgd_test_recover()==0&&!pkgd_test_pending()&&!store_state(0),
		"restart clears a transaction stopped before data preparation");
	check(crashed_install(first,1U<<PKGD_FAULT_DATA_IDENTITY_CRASH)==0&&pkgd_test_pending(),
		"SIGKILL after data root creation leaves a recoverable identity state");
	pkgd_test_fault(0);
	check(pkgd_test_recover()==0&&!pkgd_test_pending()&&!store_state(0),
		"restart recovers a root created before its identity journal write");
	check(crashed_install(first,1U<<PKGD_FAULT_DATA_CHOWN_CRASH)==0&&pkgd_test_pending(),
		"SIGKILL after data root creation before ownership leaves a recoverable state");
	pkgd_test_fault(0);
	chown_recovery=pkgd_test_recover();
	if(chown_recovery<0)printf("data root ownership recovery failed at %s: %s\n",
		pkgd_test_stage(),strerror(errno));
	check(chown_recovery==0&&!pkgd_test_pending()&&!store_state(0),
		"restart repairs ownership after an interrupted data root creation");
	for(size_t i=0;i<sizeof(install_faults)/sizeof(install_faults[0]);i++){
		snprintf(message,sizeof(message),"install fault %u leaves no residue",install_faults[i]);
		check(install_file(first,1U<<install_faults[i])<0,message);
		check(!store_state(0),"failed install has no directory, temp file or index");
		check(pkgd_test_entry("hello-world",NULL,NULL)<0,"failed install has no registry entry");
	}
	check(install_file(first,0)==0,"first package installs for rollback tests");
	check(!store_state(1)&&installed("hello-world",1,first_hash),
		"first package has clean state before update faults");
	for(size_t i=0;i<sizeof(update_faults)/sizeof(update_faults[0]);i++){
		snprintf(message,sizeof(message),"update fault %u rolls back",update_faults[i]);
		check(install_file(second,1U<<update_faults[i])<0,message);
		check(!store_state(1)&&installed("hello-world",1,first_hash)&&
			package_readable(first_hash)&&!package_readable(second_hash),
			"failed update restores the old root and index");
	}
	check(install_file(second,1U<<PKGD_FAULT_OLD_REMOVE)<0,
		"update cleanup failure is reported after commit");
	check(!store_state(1)&&installed("hello-world",2,second_hash)&&
		package_readable(second_hash)&&!package_readable(first_hash),
		"committed update cleanup converges on the new root");
	for(size_t i=0;i<sizeof(remove_faults)/sizeof(remove_faults[0]);i++){
		snprintf(message,sizeof(message),"remove fault %u rolls back",remove_faults[i]);
		pkgd_test_fault(1U<<remove_faults[i]);
		check(pkgd_test_remove("hello-world")<0,message);
		pkgd_test_fault(0);
		check(!store_state(1)&&installed("hello-world",2,second_hash)&&package_readable(second_hash),
			"failed removal restores the package root and index");
	}
	pkgd_test_fault(1U<<PKGD_FAULT_REMOVE_TRASH);
	check(pkgd_test_remove("hello-world")<0,"remove cleanup failure is reported after commit");
	pkgd_test_fault(0);
	check(!store_state(0)&&pkgd_test_entry("hello-world",NULL,NULL)<0,
		"committed removal cleanup converges on an empty store");
	for(size_t i=0;i<sizeof(update_rollback_faults)/sizeof(update_rollback_faults[0]);i++){
		unsigned fault=update_rollback_faults[i];
		if(prepare_package(first)<0){check(0,"prepare update rollback recovery test");return;}
		snprintf(message,sizeof(message),"update rollback secondary fault %u leaves a journal",fault);
		check(install_file(second,(1U<<PKGD_FAULT_INDEX_RENAME)|(1U<<fault))<0,message);
		check(pkgd_test_pending(),"failed update rollback remains pending");
		if(fault==PKGD_FAULT_RECOVER_FINISH)
			check(!store_check(1,true),"pending update transaction has durable metadata");
		check(pkgd_test_recover()==0,"restart completes update rollback recovery");
		check(!store_state(1),"recovered update rollback has one package root");
		check(installed("hello-world",1,first_hash)&&package_readable(first_hash)&&
			!package_readable(second_hash),"recovered update rollback restores the old package");
	}
	for(size_t i=0;i<sizeof(update_forward_faults)/sizeof(update_forward_faults[0]);i++){
		unsigned fault=update_forward_faults[i];
		if(prepare_package(first)<0){check(0,"prepare update forward recovery test");return;}
		snprintf(message,sizeof(message),"update forward secondary fault %u leaves a journal",fault);
		check(install_file(second,(1U<<PKGD_FAULT_OLD_REMOVE)|(1U<<fault))<0,message);
		check(pkgd_test_pending(),"failed update cleanup remains pending");
		if(fault==PKGD_FAULT_RECOVER_FINISH)
			check(!store_check(1,true),"pending committed update has durable metadata");
		check(pkgd_test_recover()==0,"restart completes committed update recovery");
		check(!store_state(1),"recovered committed update has one package root");
		check(installed("hello-world",2,second_hash)&&package_readable(second_hash)&&
			!package_readable(first_hash),"recovered committed update keeps the new package");
	}
	for(size_t i=0;i<sizeof(remove_rollback_faults)/sizeof(remove_rollback_faults[0]);i++){
		unsigned fault=remove_rollback_faults[i];
		if(prepare_package(second)<0){check(0,"prepare remove rollback recovery test");return;}
		snprintf(message,sizeof(message),"remove rollback secondary fault %u leaves a journal",fault);
		pkgd_test_fault((1U<<PKGD_FAULT_INDEX_RENAME)|(1U<<fault));
		check(pkgd_test_remove("hello-world")<0,message);
		pkgd_test_fault(0);
		check(pkgd_test_pending(),"failed remove rollback remains pending");
		if(fault==PKGD_FAULT_RECOVER_FINISH)
			check(!store_check(1,true),"pending remove rollback has durable metadata");
		check(pkgd_test_recover()==0,"restart completes remove rollback recovery");
		check(!store_state(1),"recovered remove rollback has one package root");
		check(installed("hello-world",2,second_hash)&&package_readable(second_hash),
			"recovered remove rollback restores the package");
	}
	for(size_t i=0;i<sizeof(remove_forward_faults)/sizeof(remove_forward_faults[0]);i++){
		unsigned fault=remove_forward_faults[i];
		if(prepare_package(second)<0){check(0,"prepare remove forward recovery test");return;}
		snprintf(message,sizeof(message),"remove forward secondary fault %u leaves a journal",fault);
		pkgd_test_fault((1U<<PKGD_FAULT_REMOVE_TRASH)|(1U<<fault));
		check(pkgd_test_remove("hello-world")<0,message);
		pkgd_test_fault(0);
		check(pkgd_test_pending(),"failed remove cleanup remains pending");
		if(fault==PKGD_FAULT_RECOVER_FINISH)
			check(!store_check(0,true),"pending committed remove has durable metadata");
		check(pkgd_test_recover()==0,"restart completes committed remove recovery");
		check(!store_state(0)&&pkgd_test_entry("hello-world",NULL,NULL)<0,
			"recovered committed remove has one consistent state");
	}
	if(prepare_package(first)<0||pkgd_test_remove("hello-world")<0){
		check(0,"prepare install crash recovery test");return;
	}
	if(prepare_package(first)<0){check(0,"prepare package without application data");return;}
	check(rmdir(PKGD_DATA "/hello-world/files")==0&&rmdir(PKGD_DATA "/hello-world/cache")==0&&
		rmdir(PKGD_DATA "/hello-world")==0&&pkgd_test_remove("hello-world")==0&&
		!pkgd_test_pending()&&!store_state(0),
		"removing a package without an application data directory completes");
	check(crashed_install(first,1U<<PKGD_FAULT_DATA_PREPARE_CRASH)==0&&pkgd_test_pending(),
		"SIGKILL after data preparation leaves a recoverable transaction");
	pkgd_test_fault(0);
	check_data_recovery("interrupted install","restart rolls back data from an interrupted install");
	if(prepare_package(first)<0){check(0,"prepare remove crash recovery test");return;}
	check(crashed_remove("hello-world",1U<<PKGD_FAULT_REMOVE_DATA_CRASH)==0&&pkgd_test_pending(),
		"SIGKILL before data removal leaves a recoverable transaction");
	pkgd_test_fault(0);
	check_data_recovery("interrupted removal","restart completes interrupted removal data cleanup");
	/* Device numbers are handed out again at every boot. */
	if(prepare_package(first)<0||pkgd_test_remove("hello-world")<0){check(0,"prepare renumbered install test");return;}
	check(crashed_install(first,1U<<PKGD_FAULT_DATA_PREPARE_CRASH)==0&&!renumber_data_device(),
		"a journal keeps the data directory of a boot that numbered it differently");
	pkgd_test_fault(0);
	check_data_recovery("renumbered install","an interrupted install rolls back after the devices are renumbered");
	if(prepare_package(first)<0){check(0,"prepare renumbered removal test");return;}
	check(crashed_remove("hello-world",1U<<PKGD_FAULT_REMOVE_DATA_CRASH)==0&&!renumber_data_device(),
		"a removal journal keeps the data directory of another numbering");
	pkgd_test_fault(0);
	check_data_recovery("renumbered removal","an interrupted removal completes after the devices are renumbered");
	if(prepare_package(first)<0){check(0,"prepare remove data retry test");return;}
	pkgd_test_fault((1U<<PKGD_FAULT_REMOVE_DATA)|(1U<<PKGD_FAULT_RECOVER_DATA_REMOVE));
	check(pkgd_test_remove("hello-world")<0&&pkgd_test_pending(),
		"failed data removal retains a pending transaction");
	pkgd_test_fault(0);
	check_data_recovery("cleanup retry","retry removes data after a cleanup failure");
	check(pkgd_test_recover()==0&&!pkgd_test_pending(),"recovery without a journal is a no-op");
}

static void mutable_fd_test(const char*source,const char*mutation,const char*expected_hash){
	const char*temporary="/tmp/pkgd-mutable.zip";char subject[256],actual_hash[65];
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	int fd=-1,result=-1;pid_t child=-1;int64_t prompt;bool asked=false;
	unlink(temporary);
	if(!manifest){check(0,"allocate mutable package manifest");goto done;}
	if(copy_file(source,temporary)<0){check(0,"copy mutable package");goto done;}
	if((fd=open(temporary,O_RDWR|O_CLOEXEC))<0){check(0,"open mutable package");goto done;}
	if(pkgd_read_archive(source,manifest,actual_hash)<0||strcmp(actual_hash,expected_hash)){
		check(0,"snapshot source hash");goto done;
	}
	if(snprintf(subject,sizeof(subject),"hello-world\nsha256 %s\ncode 1",expected_hash)>=(int)sizeof(subject)){
		check(0,"format mutable install subject");goto done;
	}
	child=fork();
	if(child<0){check(0,"fork mutable install");goto done;}
	if(!child){
		setgroups(0,NULL);setgid(TEST_GID);setuid(TEST_UID);
		_exit(service_install_fd(fd)==0?0:1);
	}
	asked=prompt_wait(child,"Install package",subject,&prompt);
	check(asked,"mutable fd install reaches the portal");
	if(asked){
		check(overwrite_fd(fd,mutation)==0,"mutate the caller archive after confirmation starts");
		check(answer_prompt(prompt,1)==0,"approve mutable fd install");
	}
	result=child_exit(child);child=-1;
	check(result==0,"install uses the pre-confirmation snapshot");
	check(installed("hello-world",1,expected_hash)&&stored_archive_matches(expected_hash),
		"stored archive matches the validated snapshot");
	check(pkgd_test_remove("hello-world")==0&&!store_state(0),"mutable fd test cleans up");
done:
	if(child>0){kill(child,SIGKILL);child_exit(child);}
	if(fd>=0)close(fd);
	free(manifest);
	unlink(temporary);
}

#define SYSTEM_DIR "/tmp/pkgd-system-packages"
#define SYSTEM_INVENTORY "/tmp/pkgd-system-inventory"

/* Starts the service with an image that has this package, or none. */
static int system_image_start(const char*archive){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));char hash[65]={0};
	int fd=-1,result=-1;
	if(!manifest||(mkdir(SYSTEM_DIR,0700)<0&&errno!=EEXIST))goto done;
	if(unlink(SYSTEM_DIR "/app.zip")<0&&errno!=ENOENT)goto done;
	if(archive&&(copy_file(archive,SYSTEM_DIR "/app.zip")<0||
	   pkgd_read_archive(archive,manifest,hash)<0))goto done;
	if((fd=open(SYSTEM_INVENTORY,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644))<0||
	   (archive&&(write(fd,hash,64)!=64||write(fd,"\n",1)!=1)))goto done;
	pkgd_test_system_image_inventory(SYSTEM_INVENTORY);
	pkgd_test_system_packages(SYSTEM_DIR);
	result=namespace_settle();
done:
	if(fd>=0)close(fd);
	free(manifest);return result;
}

static unsigned store_count(const char*prefix){
	char buffer[4096];unsigned count=0;ssize_t length;
	int directory=open(PKGD_STORE,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(directory<0)return 0;
	while((length=getdents64(directory,buffer,sizeof(buffer)))>0)
		for(size_t at=0;at<(size_t)length;){
			selftest_dirent*entry=(selftest_dirent*)(buffer+at);
			if(!entry->record_length||at+entry->record_length>(size_t)length)break;
			at+=entry->record_length;
			count+=!strncmp(entry->name,prefix,strlen(prefix));
		}
	close(directory);return count;
}

static bool namespace_holds(int bus,const char*name,int64_t expected){
	ipcbus_value*value=NULL;int64_t number=0;
	bool held=conf_get(bus,name,"/secret",&value)==0&&ipcbus_value_as_int(value,&number)&&number==expected;
	ipcbus_value_free(value);return held;
}

/* The application was a program of the image before it was a package of it. */
static void builtin_settings_tests(const char*archive){
	int bus=ipcbus_create();pid_t pid;
	check(bus>=0&&namespace_create("app/hello-world",PKGD_BUILTIN_UID_BASE+900U,PKGD_BUILTIN_UID_BASE+900U)==0&&
		conf_set(bus,"app/hello-world","/secret",ipcbus_value_int(7))==0,"a program of the image has settings");
	check(system_image_start(archive)==0&&pkgd_test_runtime()>=PKGD_APP_UID_BASE,"the image has it as a package now");
	check(namespace_holds(bus,"app/hello-world",7)&&namespace_owner("app/hello-world")==(int)pkgd_test_runtime(),
		"the package goes on with the settings of the program");
	errno=0;
	pid=pkgd_test_launch_as(0,0);
	if(pid<=0)printf("launch: %s\n",strerror(errno));
	check(pid>0&&pkgd_test_running("hello-world"),"the package starts with the settings of the program");
	check(pkgd_test_stop("hello-world")==0,"stop the package of the image");
	check(system_image_start(NULL)==0&&!store_state(0)&&!namespace_exists("app/hello-world"),"the image has it no more");
	check(namespace_create("app/hello-world",PKGD_BUILTIN_UID_BASE+900U,PKGD_BUILTIN_UID_BASE+900U)==0&&
		namespace_settle()==0&&namespace_exists("app/hello-world")&&namespace_delete("app/hello-world")==0,
		"the settings of a program wait for its package");
	/* Neither is known to have been the image's: a person, and an identity no package has. */
	for(size_t i=0;i<2;i++){
		uid_t owner=i?PKGD_APP_UID_END-1U:TEST_UID;char kept[64];
		snprintf(kept,sizeof(kept),"app/displaced-%u",(unsigned)owner);
		check(namespace_create("app/hello-world",owner,owner)==0&&
			conf_set(bus,"app/hello-world","/secret",ipcbus_value_int(8))==0&&system_image_start(archive)==0&&
			namespace_owner("app/hello-world")==(int)pkgd_test_runtime()&&!namespace_holds(bus,"app/hello-world",8)&&
			namespace_owner(kept)==(int)owner&&namespace_holds(bus,kept,8),
			"settings of an unknown owner are kept away from the package of the image");
		check(namespace_delete(kept)==0&&system_image_start(NULL)==0&&!store_state(0),"remove the package of the image");
	}
	check(unlink(PKGD_INDEX)==0&&access(PKGD_DATA "/hello-world",F_OK)<0&&errno==ENOENT,"no data is left behind");
	if(bus>=0)ipcbus_destroy(bus);
}

/* A test that forgets the history gets the same runtime ID again, which pkgd never does. */
static int displaced_data_remove(uid_t uid){
	char data[PKGD_PATH_MAX],path[PKGD_PATH_MAX+8];
	snprintf(data,sizeof(data),"%s/displaced-%u",PKGD_DATA,(unsigned)uid);
	for(size_t i=0;i<2;i++){
		snprintf(path,sizeof(path),"%s/%s",data,i?"cache":"files");
		(void)rmdir(path);
	}
	return rmdir(data);
}

/* A record that pkgd set aside, of the user and of the ID the image has. */
static void system_disabled_tests(const char*archive){
	ipcbus_value*allowed=ipcbus_value_bool(true),*denied=ipcbus_value_bool(false);
	int64_t code=0;
	check(allowed&&!security_set("/developer",allowed)&&
		!index_install("manifest.json",INDEX_MANIFEST("demo.bad","1","marker-bad")),
		"install the package that is to be disabled");
	index_damage();
	check(!system_image_start(archive)&&!pkgd_test_entry("hello-world",&code,NULL)&&index_kept_damaged(),
		"packages of the image come in beside a disabled record, which stays as it was");
	check(!system_image_start(NULL)&&index_kept_damaged()&&!pkgd_test_remove("demo.bad"),
		"and go again without it");
	check(!store_state(0)&&unlink(PKGD_INDEX)==0&&
		!index_install("manifest.json",INDEX_MANIFEST("hello-world","1","marker-bad")),
		"install a package with the ID of the image's");
	index_damage();
	check(!system_image_start(archive)&&!pkgd_test_entry("hello-world",&code,NULL)&&!index_kept_damaged()&&index_listed(),
		"the package of the image takes the place of a disabled one of its ID");
	check(!system_image_start(NULL)&&!store_state(0)&&unlink(PKGD_INDEX)==0&&displaced_data_remove(PKGD_APP_UID_BASE)==0,
		"reset the disabled package history");
	check(denied&&!security_set("/developer",denied),"require signatures again");
	ipcbus_value_free(allowed);ipcbus_value_free(denied);
	(void)unlink(INDEX_PACKAGE);
}

static void system_package_tests(const char*first,const char*second){
	char data[PKGD_PATH_MAX],settings[128],hash[65];struct stat st;int64_t code=0;
	int bus=ipcbus_create(),fd=open(first,O_RDONLY|O_CLOEXEC);uid_t user,system;
	unsigned roots;pid_t pid;
	check(bus>=0&&fd>=0&&pkgd_test_install(fd)==0&&namespace_settle()==0,
		"install the package whose ID the image takes");
	user=pkgd_test_runtime();
	snprintf(data,sizeof(data),"%s/displaced-%u",PKGD_DATA,(unsigned)user);
	snprintf(settings,sizeof(settings),"app/displaced-%u",(unsigned)user);
	check(user>=PKGD_APP_UID_BASE&&mkdir(PKGD_DATA "/hello-world/secret",0700)==0&&
		conf_set(bus,"app/hello-world","/secret",ipcbus_value_int(5))==0,"the package has data and settings");
	check(mkdir(PKGD_STORE "/pkg-0123456789abcdef",0755)==0&&mkdir(PKGD_STORE "/.sys-1-2",0755)==0&&
		mkdir(PKGD_STORE "/.sys-1-2/zipfs",0555)==0,"leave parts of an interrupted installation");
	pkgd_test_fault(1U<<PKGD_FAULT_STAGE_WRITE);
	check(system_image_start(second)==0&&!store_count(".sys-")&&pkgd_test_runtime()==user&&
		pkgd_test_entry("hello-world",&code,NULL)==0&&code==1&&!access(PKGD_DATA "/hello-world/secret",F_OK),
		"a system package that cannot be written leaves the installed one and nothing staged");
	pkgd_test_fault(0);
	roots=store_count("pkg-");
	pkgd_test_fail_readback();
	check(system_image_start(second)==0&&store_count("pkg-")==roots&&!store_count(".sys-")&&
		pkgd_test_runtime()==user&&pkgd_test_entry("hello-world",&code,hash)==0&&code==1&&
		stored_archive_matches(hash)&&!access(PKGD_DATA "/hello-world/secret",F_OK)&&
		namespace_holds(bus,"app/hello-world",5),
		"a system package that does not read back leaves the installed one whole and nothing of itself");
	pid=pkgd_test_launch_as(0,0);
	check(pid>0&&pkgd_test_running("hello-world")&&pkgd_test_stop("hello-world")==0,
		"the installed one still starts then");
	check(system_image_start(second)==0&&pkgd_test_entry("hello-world",&code,NULL)==0&&code==2,
		"the image takes over the ID");
	system=pkgd_test_runtime();
	check(system>=PKGD_APP_UID_BASE&&system!=user,"a system package does not run as the user's package");
	check(access(PKGD_DATA "/hello-world/secret",F_OK)<0&&errno==ENOENT&&
		snprintf(data+strlen(data),sizeof(data)-strlen(data),"/secret")>0&&!access(data,F_OK),
		"the user's data is kept out of reach of the system package");
	check(namespace_owner("app/hello-world")==(int)system&&!namespace_holds(bus,"app/hello-world",5)&&
		namespace_owner(settings)==(int)user&&namespace_holds(bus,settings,5),
		"the user's settings are kept out of reach of the system package");
	check(fd>=0&&lseek(fd,0,SEEK_SET)==0&&pkgd_test_install(fd)<0&&errno==EKEYREJECTED&&
		pkgd_test_runtime()==system,"the user's package does not get the ID of the system package back");
	check(conf_set(bus,"app/hello-world","/secret",ipcbus_value_int(6))==0&&store_count("pkg-")==2&&
		system_image_start(first)==0&&pkgd_test_entry("hello-world",&code,NULL)==0&&code==1&&
		pkgd_test_runtime()==system&&namespace_holds(bus,"app/hello-world",6),
		"the package of the next image keeps its identity and settings");
	check(store_count("pkg-")==2&&!access(PKGD_STORE "/pkg-0123456789abcdef",F_OK),
		"the package of the previous image is removed, and nothing else");
	check(rmdir(PKGD_STORE "/pkg-0123456789abcdef")==0&&system_image_start(NULL)==0&&!store_state(0)&&
		namespace_settle()==0&&!namespace_exists("app/hello-world")&&namespace_holds(bus,settings,5),
		"a package the image no longer has is removed, the user's settings stay");
	check(rmdir(data)==0&&lstat(PKGD_DATA "/hello-world",&st)<0&&errno==ENOENT,"no other data was made");
	check(displaced_data_remove(user)==0&&namespace_delete(settings)==0&&unlink(PKGD_INDEX)==0,"reset the system package history");
	pkgd_test_system_image_inventory(NULL);
	(void)unlink(SYSTEM_DIR "/app.zip");
	(void)rmdir(SYSTEM_DIR);
	(void)unlink(SYSTEM_INVENTORY);
	if(fd>=0)close(fd);
	if(bus>=0)ipcbus_destroy(bus);
}

static void service_tests(void){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	char hash[65],subject[256],descriptor[PKGD_PATH_MAX];
	char bad_path[512],install_path[512],replacement_path[512],mutation_path[512];
	uid_t runtime;
	snprintf(bad_path,sizeof(bad_path),"%s",fixture("unsafe-symlink.zip"));
	snprintf(install_path,sizeof(install_path),"%s",fixture("hello-world.zip"));
	snprintf(replacement_path,sizeof(replacement_path),"%s",fixture("hello-world-v2.zip"));
	snprintf(mutation_path,sizeof(mutation_path),"%s",fixture("unsafe-symlink.zip"));
	char*const bad_argv[]={"/bin/pkgd","pkg","install",bad_path,NULL};
	char*const install_argv[]={"/bin/confmgr-drop","1001","1001","/bin/pkgd","pkg","install",
		install_path,NULL};
	char*const remove_argv[]={"/bin/confmgr-drop","1001","1001","/bin/pkgd","pkg","remove","hello-world",NULL};
	if(!manifest||pkgd_read_archive(install_path,manifest,hash)<0){
		free(manifest);check(0,"load test package");return;
	}
	free(manifest);
	bool lifecycle=confd_available();
	check(security_setup(),"provision isolated root-controlled package trust policy");
	check(!store_state(0),"time zone package tests start clean");
	tzdata_tests();
	authenticity_tests();
	authorization_tests(install_path,false);
	check(package_status("Clear",".")==-EINVAL&&package_status("Clear","..")==-EINVAL,
		"clear rejects directory component identifiers before lookup");
	admission_tests(install_path);
	timeout_tests();
	check(pkgd_test_stalled_file(service_install_fd)==0&&package_status("Stop","hello-world")==-ENOENT,
		"a stalled regular file times out and leaves the daemon responsive");
	direct_zipfs_tests();
	check(!store_state(0),"package store starts clean");
	check(namespace_settle()==0&&
		!pkgd_test_namespaces_error()&&!pkgd_test_namespaces_pending(),
		"missing application index is a normal empty package state");
	int malformed=open(fixture("unauthenticated-malformed.zip"),O_RDONLY|O_CLOEXEC);
	check(malformed>=0&&pkgd_test_install(malformed)<0&&errno==EKEYREJECTED&&
		!strcmp(pkgd_test_stage(),"authenticate"),"signature failure precedes malformed manifest parsing");
	if(malformed>=0)close(malformed);
	static const char*const untrusted[]={"unsigned.zip","tampered-manifest.zip","tampered-content.zip","wrong-key.zip"};
	for(size_t i=0;i<sizeof(untrusted)/sizeof(untrusted[0]);i++){
		int fd=open(fixture(untrusted[i]),O_RDONLY|O_CLOEXEC);
		check(fd>=0&&service_install_fd(fd)<0&&!store_state(0)&&!pkgd_test_pending(),
			"unauthenticated install writes no package or journal files");
		if(fd>=0)close(fd);
	}
	fault_transaction_tests(install_path,replacement_path);
	check(!store_state(0)&&unlink(PKGD_INDEX)==0,"reset isolated fault-test version history");
	check(namespace_settle()==0,"reconcile namespaces after transaction recovery tests");
	builtin_settings_tests(install_path);
	system_disabled_tests(install_path);
	system_package_tests(install_path,replacement_path);
	int marker=open(PKGD_STORE "/transaction.json.tmp",
		O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0444);
	check(marker>=0&&write(marker,"P",1)==1&&!close(marker),
		"stage an in-flight journal before a second service instance starts");
	pid_t second=fork();
	if(!second){
		pkgd_test_fault(1U<<PKGD_FAULT_STARTUP_CLAIM);
		_exit(pkgd_test_startup()<0?0:1);
	}
	check(second>0&&child_exit(second)==0&&
		access(PKGD_STORE "/transaction.json.tmp",F_OK)==0,
		"a second instance fails at its bus claim before recovering the journal");
	check(unlink(PKGD_STORE "/transaction.json.tmp")==0&&!store_state(0),
		"the failed startup leaves no package or journal residue");
	concurrent_service_test(install_path,hash);
	cancellation_test(install_path,hash);
	mutable_fd_test(install_path,mutation_path,hash);
	check(!store_state(0),"transaction tests leave an empty store");
	check(child_exit(spawn(bad_argv))!=0,"privileged service rejects an unsafe archive");
	check(!store_state(0),"failed install leaves no staged state");
	int launch_fixture=open(install_path,O_RDONLY|O_CLOEXEC);
	check(launch_fixture>=0&&pkgd_test_install(launch_fixture)==0,
		"install a package for the production launch failure path");
	if(launch_fixture>=0)close(launch_fixture);
	pkgd_test_drop_privileges_error(EIO);
	check(pkgd_test_launch()<0&&!pkgd_test_running("hello-world"),
		"a package launch exits when privilege dropping fails");
	check(pkgd_test_spawn_headless("hello-world","/src/main.lua")<0,
		"a headless package exits when privilege dropping fails");
	pkgd_test_drop_privileges_error(0);
	apphost_launch_failure_test();
	check(pkgd_test_remove("hello-world")==0,
		"remove the production launch failure fixture");
	if(snprintf(subject,sizeof(subject),"hello-world\nsha256 %s",hash)>=(int)sizeof(subject)){
		check(0,"format install subject");return;
	}
	pid_t child=spawn(install_argv);
	check(reject_prompt(child,"Install package",subject,false,"non-root install denial is reported")!=0,
		"non-root install denial fails");
	check(!list_status(PKGD_PATH,"hello-world")&&!store_state(0),
		"denied non-root install writes no package state");
	child=spawn(install_argv);
	int64_t prompt;
	if(!prompt_wait(child,"Install package",subject,&prompt)){
		kill(child,SIGKILL);child_exit(child);check(0,"non-root install asks for approval");
		return;
	}
	check(!store_state(0),"non-root install writes nothing before approval");
	check(answer_prompt(prompt,1)==0,"non-root install approval is accepted");
	check(child_exit(child)==0,"approved non-root install succeeds");
	runtime=pkgd_test_runtime();
	check(runtime>=PKGD_APP_UID_BASE&&app_data_state("hello-world",runtime,true,true)==0,
		"installation creates a private runtime-owned application data directory");
	authorization_tests(install_path,true);
	granted_owner_tests(replacement_path);
	launch_integrity_tests(install_path,hash);
	app_identity_tests(install_path);
	app_uid_pidfd_test();
	pending_prompt_reads(remove_argv);
	check(pkgd_test_stalled_pool(pkgd_test_launch)==0,
		"four stalled installer readers cannot prevent an installed package launch");
	clear_boundary_tests();
	clear_large_test();
	clear_depth_limit_test();
	if(lifecycle){clear_state_test();clear_settings_test();}
	clear_writer_test("files",false,"Clear refuses success when a same-uid writer adds a final entry");
	clear_writer_test("files",true,"Clear refuses success when files gets an entry after it was verified");
	clear_writer_test("cache",true,"Clear refuses success when cache gets an entry after it was verified");
	rollback_boundary_test();
	check(list_status(PKGD_PATH,"hello-world")&&enumerate_status("hello-world"),
		"approved package is indexed and registered");
	grants_page_tests();
	if(lifecycle)check(namespace_exists("app/hello-world"),
		"installing an application creates its configuration namespace");
	if(lifecycle)check(namespace_delete("app/hello-world")==0&&namespace_settle()==0&&
		namespace_exists("app/hello-world")&&
		namespace_owner("app/hello-world")==(int)pkgd_test_runtime(),
		"namespace reconciliation restores a registered application invariant");
	check(!store_state(1),"installed package has the fixed ownership and modes");
	if(snprintf(descriptor,sizeof(descriptor),PKGD_STORE "/pkg-%.16s/application.desktop",hash)>=
	   (int)sizeof(descriptor)){check(0,"format application descriptor");return;}
	check(descriptor_contains(descriptor,"Name[zh_CN]=你好世界"),
		"installed descriptor keeps the supplied localized Name");
	check(published_policy(),"framework version and instance policy are published");
	char identity[128]={0};bool empty=false;
	check(identity_status(runtime,identity,sizeof(identity),&empty)==0&&!strcmp(identity,"hello-world")&&empty,
		"a runtime uid resolves to its package with no grants before F18");
	check(identity_status(PKGD_APP_UID_END-1,NULL,0,NULL)==-ENOENT,
		"an unknown runtime uid has no package identity");
	check(apps_status("Unregister","hello-world",NULL)==0,"root can unregister an application");
	if(lifecycle)check(!namespace_exists("app/hello-world"),
		"unregistering an application removes its configuration namespace");
	if(lifecycle)check(namespace_create("app/hello-world",0,0)==0&&namespace_settle()==0&&
		!namespace_exists("app/hello-world"),
		"namespace reconciliation removes an unregistered application namespace");
	if(lifecycle)check(pkgd_test_namespaces_settle(-1)<0&&pkgd_test_namespaces_pending()&&
		namespace_settle()==0&&!pkgd_test_namespaces_pending(),
		"namespace reconciliation retries after a transient failure");
	check(!enumerate_status("hello-world"),"unregistered application leaves the registry");
	check(launch_status("hello-world","hello-world.main")==-ENOENT,
		"unregistered application cannot be launched");
	check(launch_args_status("hello-world",LAUNCH_ARGS_ARRAY)==-ENOENT&&
		launch_args_status("hello-world",LAUNCH_ARGS_STRING)==-EINVAL&&
		launch_args_status("hello-world",LAUNCH_ARGS_BLOB)==-EINVAL&&
		launch_args_status("hello-world",LAUNCH_ARGS_LARGE)==-E2BIG&&
		launch_args_status("hello-world",LAUNCH_ARGS_DEEP)==-E2BIG,
		"launch arguments are bounded lists of plain values");
	check(apps_status("Register","hello-world",descriptor)==0,"root can register the package descriptor");
	if(lifecycle)check(namespace_exists("app/hello-world"),
		"registering an application recreates its configuration namespace");
	if(lifecycle)check(namespace_delete("app/hello-world")==0&&namespace_settle()==0&&
		namespace_exists("app/hello-world")&&
		namespace_owner("app/hello-world")==(int)pkgd_test_runtime(),
		"registering persists enough ownership to restore its namespace");
	check(enumerate_status("hello-world"),"registered application enters the registry");
	check(child_apps_call("Register","hello-world",descriptor)==0,
		"non-root application registration is rejected");
	check(child_apps_call("Unregister","hello-world",NULL)==0,
		"non-root application unregistration is rejected");
	check(launch_status("hello-world","hello-world.other")==-EINVAL,
		"an activity outside the package manifest is rejected");
	if(snprintf(subject,sizeof(subject),"hello-world\nsha256 %s",hash)>=(int)sizeof(subject)){
		check(0,"format remove subject");return;
	}
	child=spawn(remove_argv);
	check(reject_prompt(child,"Remove package",subject,false,"non-root removal denial is reported")!=0,
		"non-root removal denial fails");
	check(list_status(PKGD_PATH,"hello-world")&&!store_state(1),
		"denied non-root removal leaves the package intact");
	child=spawn(remove_argv);
	if(!prompt_wait(child,"Remove package",subject,&prompt)){
		kill(child,SIGKILL);child_exit(child);check(0,"non-root removal asks for approval");
		return;
	}
	check(!store_state(1),"non-root removal waits for approval");
	check(answer_prompt(prompt,1)==0,"non-root removal approval is accepted");
	check(child_exit(child)==0,"approved non-root removal succeeds");
	check(!list_status(PKGD_PATH,"hello-world")&&!store_state(0),
		"removed package has no registry or filesystem residue");
	check(app_data_state("hello-world",runtime,false,false)==0,
		"removing a package removes its application data directory");
	data_path_negative_tests(install_path);
	if(lifecycle)check(!namespace_exists("app/hello-world"),
		"removing a package removes its configuration namespace");
	if(lifecycle)check(namespace_create("app/orphan",0,0)==0&&namespace_settle()==0&&
		!namespace_exists("app/orphan"),
		"namespace reconciliation removes an orphaned application namespace");
	int first=open(install_path,O_RDONLY|O_CLOEXEC);
	check(first>=0&&service_install_fd(first)==0,"install a root-owned package for publisher tests");
	if(first>=0)close(first);
	check(pkgd_test_runtime()==runtime&&app_data_state("hello-world",runtime,true,true)==0,
		"reinstalling a package restores an empty directory with its retained runtime uid");
	publisher_tests(install_path,replacement_path);
	check(!store_state(0)&&unlink(PKGD_INDEX)==0,"reset isolated publisher history before end-to-end tests");
	running_instance_tests(install_path,hash);
	driving_approval_tests();
	interrupted_install_test(install_path);
	destructive_data_negative_tests(install_path);
}

static int window_call(int bus,const char*method,uint32_t client,uint32_t*opened){
	static const char path[]="/kernel/window/0";
	ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	ipcbus_writer writer;
	int status;
	int64_t id;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(client){
		ipcbus_write_key(&writer,"client");
		ipcbus_write_int(&writer,client);
	}
	ipcbus_write_map_end(&writer);
	status=ipcbus_call_method_writer(bus,path,method,&writer,&reply)<0?-errno:reply.status;
	if(!status&&opened){
		if(ipcbus_view_int(ipcbus_view_get(reply.value,"client"),&id)&&id>0&&id<=UINT32_MAX)
			*opened=(uint32_t)id;
		else status=-EPROTO;
	}
	ipcbus_result_release(bus,&reply);
	ipcbus_writer_fini(&writer);
	return status;
}

#define SESSION_CGROUP "/sys/fs/cgroup/system/desktop-session"
#define SYSTEM_CGROUP "/sys/fs/cgroup/system"
#define WINDOW_APPS_CGROUP SESSION_CGROUP "/0/apps"
#define WINDOW_APP_CGROUP WINDOW_APPS_CGROUP "/4000000000"
#define SCOPES_PATH "/system/esysmgr/sessions"

/* Where esysmgr places an application it starts on display 0. */
static bool window_app_cgroup_join(void){
	int fd=open(WINDOW_APP_CGROUP "/cgroup.procs",O_WRONLY|O_CLOEXEC);
	bool joined=fd>=0&&write(fd,"0",1)==1;
	if(fd>=0)close(fd);
	return joined;
}

static int session_launch(int bus){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	int status=-ENOMEM;
	if(args&&!ipcbus_value_set(args,"app",ipcbus_value_string("settings")))
		status=ipcbus_call_method(bus,"/system/desktop-session/0","LaunchApp",args,&reply)<0?-errno:reply.status;
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	return status;
}

static int scope_call(int bus,const char*method,const char*display,int64_t scope,pid_t pid,int64_t*made){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	int status;
	if(!args)return -ENOMEM;
	if(display){
		ipcbus_value_set(args,"user",ipcbus_value_int(0));
		ipcbus_value_set(args,"leader",ipcbus_value_int(pid));
		ipcbus_value_set(args,"display",ipcbus_value_string(display));
	}else{
		ipcbus_value_set(args,"scope",ipcbus_value_int(scope));
		if(pid)ipcbus_value_set(args,"pid",ipcbus_value_int(pid));
	}
	status=ipcbus_call_method(bus,SCOPES_PATH,method,args,&reply)<0?-errno:reply.status;
	if(!status&&made&&!ipcbus_view_int(ipcbus_view_get(reply.value,"scope"),made))status=-EPROTO;
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	return status;
}

static bool in_app_cgroup(pid_t pid,int64_t scope){
	char path[64],want[96],text[256];
	ssize_t length;
	int fd;
	snprintf(path,sizeof(path),"/proc/%d/cgroup",(int)pid);
	snprintf(want,sizeof(want),"0::/system/desktop-session/0/apps/%lld\n",(long long)scope);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return false;
	length=read(fd,text,sizeof(text)-1);
	close(fd);
	if(length<0)return false;
	text[length]=0;
	return !strcmp(text,want);
}

/* Runs as the session's own shell does: root, in the unit's group, without a role. */
static void app_scope_tests(void){
	int bus=ipcbus_create(),ready[2];
	int64_t scope=0;
	pid_t child,grandchild=0;
	check(bus>=0&&pipe2(ready,O_CLOEXEC)==0,"prepare the application scope fixture");
	if(!(child=fork())){
		pid_t inner=fork();
		if(!inner)for(;;)pause();
		(void)write(ready[1],&inner,sizeof(inner));
		for(;;)pause();
	}
	check(child>0&&read(ready[0],&grandchild,sizeof(grandchild))==sizeof(grandchild)&&grandchild>0,
		"start a child and a process of its own");
	check(scope_call(bus,"CreateScope","061",0,0,NULL)==-EINVAL,"a display is written without leading zeros");
	check(scope_call(bus,"CreateScope","0/shell",0,0,NULL)==-EINVAL,"a display names no other group");
	check(scope_call(bus,"CreateScope","0",0,grandchild,NULL)==-EACCES,
		"an application scope takes no leader its owner did not start");
	check(!scope_call(bus,"CreateScope","0",0,0,&scope)&&scope>0,"the session makes a scope for an application");
	check(scope_call(bus,"Join",NULL,scope,grandchild,NULL)==-EACCES,
		"no process its owner did not start joins an application scope");
	check(!scope_call(bus,"Join",NULL,scope,child,NULL)&&in_app_cgroup(child,scope),
		"a child of the owner becomes an application of the display");
	if(grandchild>0)kill(grandchild,SIGKILL);
	if(child>0){
		kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
	}
	check(!scope_call(bus,"Remove",NULL,scope,0,NULL),"the empty application scope is removed");
	close(ready[0]);
	close(ready[1]);
	ipcbus_destroy(bus);
}

static void app_scope_test(void){
	pid_t child=fork();
	if(!child){
		int fd=open(SESSION_CGROUP "/cgroup.procs",O_WRONLY|O_CLOEXEC);
		if(fd<0||write(fd,"0",1)!=1||prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)_exit(4);
		execv("/bin/pkgd-selftest",(char*[]){"pkgd-selftest","--app-scope",NULL});
		_exit(5);
	}
	check(child_exit(child)==0,"application scopes keep to the session and its own children");
}

static void window_acl_test(void){
	static const struct window_acl_case{
		uid_t uid;
		bool group,app;
		int open,create;
		const char*open_check,*create_check;
	}cases[]={
		{PKGD_APP_UID_BASE,false,false,-EACCES,-EACCES,
			"the package UID without the GUI group gets EACCES from Open",
			"the package UID without the GUI group gets EACCES from Create"},
		{PKGD_APP_UID_BASE,true,false,-EACCES,-EACCES,
			"the GUI group outside an application cgroup gets EACCES from Open",
			"the GUI group outside an application cgroup gets EACCES from Create"},
		{PKGD_APP_UID_BASE,true,true,0,-ENOENT,
			"the supervised package UID can open its own window client",
			"the GUI group gets ENOENT when naming a different bus's client"},
		{WINDOW_SESSION_APP_UID,true,false,-EACCES,-EACCES,
			"the session's application user outside an application cgroup gets EACCES from Open",
			"the session's application user outside an application cgroup gets EACCES from Create"},
		{WINDOW_SESSION_APP_UID,true,true,0,-ENOENT,
			"the session's application user can open its own window client",
			"the session's application user gets ENOENT when naming a different bus's client"},
	};
	bool made_apps,made_display;
	uint32_t foreign=0;
	int owner=ipcbus_create();
	if(owner<0||window_call(owner,"Open",0,&foreign)){
		check(0,"open a real window client on the fixture bus");
		if(owner>=0)ipcbus_destroy(owner);
		return;
	}
	made_display=mkdir(SESSION_CGROUP "/0",0755)==0;
	made_apps=mkdir(WINDOW_APPS_CGROUP,0755)==0;
	check(mkdir(WINDOW_APP_CGROUP,0755)==0,"create the fixture application cgroup");
	for(size_t index=0;index<ARRAY_SIZE(cases);index++){
		const struct window_acl_case*expected=&cases[index];
		pid_t child=fork();
		if(!child){
			const gid_t group=WINDOW_GUI_CLIENT_GID;
			const uid_t uid=expected->uid;
			uint32_t own=0;
			int bus,result=0;
			close(owner);
			if((expected->app&&!window_app_cgroup_join())||
			   setgroups(expected->group,expected->group?&group:NULL)<0||
			   setgid(uid)<0||setuid(uid)<0||(bus=ipcbus_create())<0)_exit(4);
			if(window_call(bus,"Open",0,&own)!=expected->open)result|=1;
			if(window_call(bus,"Create",foreign,NULL)!=expected->create)result|=2;
			if(window_call(bus,"ManagerClaim",own,NULL)!=-EACCES)result|=8;
			/* Its client has no window, so nothing of it holds the keyboard. */
			if(own&&(window_call(bus,"ClipboardQuery",own,NULL)!=-EACCES||
				window_call(bus,"ClipboardRead",own,NULL)!=-EACCES))result|=32;
			if(session_launch(bus)!=-EACCES)result|=16;
			if(own&&window_call(bus,"Close",own,NULL))result|=4;
			ipcbus_destroy(bus);
			_exit(result);
		}
		int status=child_exit(child);
		check(status>=0&&!(status&(1|4)),expected->open_check);
		check(status>=0&&!(status&(2|4)),expected->create_check);
		check(status>=0&&!(status&(8|4)),"no application manages the windows");
		check(status>=0&&!(status&(32|4)),"no application reads the clipboard from the background");
		check(status>=0&&!(status&(16|4)),"no application has the session launch another");
	}
	app_scope_test();
	check(rmdir(WINDOW_APP_CGROUP)==0,"remove the fixture application cgroup");
	if(made_apps)(void)rmdir(WINDOW_APPS_CGROUP);
	if(made_display)(void)rmdir(SESSION_CGROUP "/0");
	check(window_call(owner,"Close",foreign,NULL)==0,"close the fixture window client");
	ipcbus_destroy(owner);
}

/* Whether Set, Query and Read are all refused to the client. */
static bool window_clipboard_refused(gui_window_client*client){
	gui_window_clipboard_status status;
	gui_window_clipboard_read result;
	uint64_t generation;
	char text[16];
	return gui_window_client_clipboard_set_text(client,"app",3,&generation)<0&&errno==EACCES&&
		gui_window_client_clipboard_query(client,&status)<0&&errno==EACCES&&
		gui_window_client_clipboard_read_text(client,0,text,sizeof(text),false,&result)<0&&errno==EACCES;
}

/* The application's side: each byte of orders is a step, answered with whether it held. */
static void window_clipboard_app(int orders,int answers){
	const gid_t group=WINDOW_GUI_CLIENT_GID;
	gui_window_create_options options={
		.id=WINDOW_UAPI_ID_AUTO,
		.width=16,.height=16,.format=WINDOW_FORMAT_ARGB8888,
		.opacity=UINT8_MAX,.flags=WINDOW_CREATE_VISIBLE,
	};
	static gui_window_client client;
	gui_window_clipboard_status status;
	gui_window_clipboard_read result;
	uint64_t generation;
	uint32_t id=0;
	char order,text[16];
	gui_window_client_init(&client);
	if(!window_app_cgroup_join()||setgroups(1,&group)<0||
		setgid(WINDOW_SESSION_APP_UID)<0||setuid(WINDOW_SESSION_APP_UID)<0||
		gui_window_client_open(&client,0)<0||gui_window_client_create(&client,&options,&id)<0)id=0;
	if(write(answers,&id,sizeof(id))!=sizeof(id))_exit(1);
	while(read(orders,&order,1)==1){
		bool held;
		if(order=='r')held=window_clipboard_refused(&client);
		else held=!gui_window_client_clipboard_query(&client,&status)&&
			status.owner_window_id==WINDOW_UAPI_ID_AUTO&&!status.owner_pid&&
			!gui_window_client_clipboard_read_text(&client,0,text,sizeof(text),false,&result)&&
			result.copied==4&&!memcmp(text,"root",4)&&
			!gui_window_client_clipboard_set_text(&client,"app",3,&generation)&&
			!gui_window_client_clipboard_query(&client,&status)&&status.owner_pid==getpid();
		if(write(answers,&held,sizeof(held))!=sizeof(held))break;
	}
	_exit(0);
}

static bool window_clipboard_step(int orders,int answers,char order){
	bool held=false;
	return write(orders,&order,1)==1&&read(answers,&held,sizeof(held))==sizeof(held)&&held;
}

/*
 * The clipboard through the bus, with this process as the window manager and no
 * desktop running: an application reaches it only while its window has the focus,
 * and is not told who else filled it.
 */
static void window_clipboard_test(void){
	gui_window_create_options options={
		.id=WINDOW_UAPI_ID_AUTO,
		.width=16,.height=16,.format=WINDOW_FORMAT_ARGB8888,
		.opacity=UINT8_MAX,.flags=WINDOW_CREATE_VISIBLE,
	};
	static gui_window_client manager;
	gui_window_manager_status claimed;
	gui_window_clipboard_status status;
	int orders[2],answers[2];
	uint64_t generation,cookie=0;
	uint32_t id=0,own=0;
	bool made_system,made_session,made_apps,made_display;
	pid_t child;
	made_system=mkdir(SYSTEM_CGROUP,0755)==0;
	made_session=mkdir(SESSION_CGROUP,0755)==0;
	made_display=mkdir(SESSION_CGROUP "/0",0755)==0;
	made_apps=mkdir(WINDOW_APPS_CGROUP,0755)==0;
	check(mkdir(WINDOW_APP_CGROUP,0755)==0,"create the clipboard application cgroup");
	gui_window_client_init(&manager);
	if(gui_window_client_open(&manager,0)<0||gui_window_client_manager_claim(&manager,&claimed)<0||
		pipe(orders)<0||pipe(answers)<0){
		check(0,"manage the windows for the clipboard test");
		return;
	}
	if(!(child=fork())){
		close(orders[1]);close(answers[0]);
		window_clipboard_app(orders[0],answers[1]);
	}
	close(orders[0]);close(answers[1]);
	if(child<0)fprintf(stderr,"window clipboard: fork failed errno=%d\\n",errno);
	{
		ssize_t got=read(answers[0],&id,sizeof(id));
		fprintf(stderr,"window clipboard parent: child=%d read=%zd id=%u errno=%d\\n",child,got,id,errno);
		check(child>0&&got==sizeof(id),"an application makes its window");
	}
	check(!gui_window_client_clipboard_set_text(&manager,"root",4,&generation)&&
		!gui_window_client_clipboard_query(&manager,&status)&&status.owner_pid==getpid(),
		"the session fills the clipboard without a focused window");
	check(window_clipboard_step(orders[1],answers[0],'r'),
		"an application without the focus is refused");
	check(!gui_window_client_manager_set_visible(&manager,id,true,++cookie)&&
		!gui_window_client_manager_activate(&manager,id,false,++cookie)&&
		window_clipboard_step(orders[1],answers[0],'a'),
		"the focused application reads and writes without learning the other owner");
	check(!gui_window_client_create(&manager,&options,&own)&&
		!gui_window_client_manager_activate(&manager,own,false,++cookie)&&
		window_clipboard_step(orders[1],answers[0],'r'),
		"an application that lost the focus is refused");
	close(orders[1]);
	check(child_exit(child)==0,"the clipboard application exits");
	close(answers[0]);
	(void)gui_window_client_close(&manager);
	check(rmdir(WINDOW_APP_CGROUP)==0,"remove the clipboard application cgroup");
	if(made_apps)(void)rmdir(WINDOW_APPS_CGROUP);
	if(made_display)(void)rmdir(SESSION_CGROUP "/0");
	if(made_session)(void)rmdir(SESSION_CGROUP);
	if(made_system)(void)rmdir(SYSTEM_CGROUP);
}

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--window-clipboard")){
		window_clipboard_test();
		printf("window clipboard: %u checks, %u failures\n",checks,failures);
		return failures?1:0;
	}
	if(argc==2&&!strcmp(argv[1],"--broadcast")){
		broadcast_tests();
		printf("pkgd broadcast selftest: %u checks, %u failures\n",checks,failures);
		return failures?1:0;
	}
	if(argc==2&&!strcmp(argv[1],"--session-principal"))return session_principal_child();
	if(argc==2&&!strcmp(argv[1],"--window-acl")){
		window_acl_test();
		printf("apphost window ACL: %u checks, %u failures\n",checks,failures);
		return failures?1:0;
	}
	if(argc==2&&!strcmp(argv[1],"--app-scope")){
		app_scope_tests();
		printf("application scope: %u checks, %u failures\n",checks,failures);
		return failures?1:0;
	}
	if(argc==2&&!strcmp(argv[1],"--trust")){
		bool ok=security_setup();
		printf("pkgd selftest trust: %s\n",ok?"trusted":"failed");
		return ok?0:1;
	}
	if(argc==2&&!strcmp(argv[1],"--boot")){
		service_tests();
		printf("pkgd service selftest: %u checks, %u failures\n",checks,failures);
		return failures?1:0;
	}
	if(argc!=1&&(argc!=2||strcmp(argv[1],"--test"))){
		fprintf(stderr,"Usage: pkgd-selftest [--test|--boot|--window-acl|--window-clipboard|--trust]\n");return 2;
	}
	manifest_tests();
	package_privilege_policy_tests();
	fixture_tests();
	http_blocklist_tests();
	apphost_identity_test();
	printf("pkgd selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
