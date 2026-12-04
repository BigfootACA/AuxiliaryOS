/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../uefi-dxe-load.h"
#include<tests/wait.h>
#include<efi/efi_status.h>
#include<ipcbus.h>
#include<errno.h>
#include<pthread.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<fcntl.h>

static unsigned passed,failed;
static uint64_t watched;
static bool running;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;printf("FAIL: %s (errno=%d)\n",message,errno);}
}
static void load_check(bool good,const char*message,const char*error){
	if(!good)printf("DETAIL: %s: %s\n",message,error);
	check(good,message);
}

static void changed(int bus,int handle,const ipcbus_message*message,void*priv){
	int64_t id;
	(void)bus;(void)handle;(void)priv;
	if(message->type!=IPCBUS_MSG_EVENT||!ipcbus_view_int(
		ipcbus_view_get(ipcbus_view_get(message->value,"runtime"),"id"),&id)||(uint64_t)id!=watched)return;
	const char*action=ipcbus_view_string(ipcbus_view_get(message->value,"action"),NULL);
	if(action&&!strcmp(action,"Running"))running=true;
}

static bool event_wait(int bus,bool*seen){
	test_wait_while(!*seen)if(ipcbus_poll(bus,100)<0)return false;
	return *seen;
}

static void test_config(void){
	static uefi_dxe_config config;
	char error[UEFI_DXE_ERROR_MAX];
	char long_path[UEFI_DXE_PATH_MAX+16];
	uefi_dxe_config_init(&config);
	check(!config.path[0]&&config.runtime==UEFI_DXE_DEFAULT_RUNTIME&&!config.generation,
		"a new configuration names no file and the default runtime");
	*error=0;
	check(uefi_dxe_validate(&config,error,sizeof(error))<0&&errno==EINVAL&&*error,
		"a load without a file is refused with a message");
	check(uefi_dxe_set_path(&config,NULL,error,sizeof(error))<0&&errno==EINVAL,
		"a missing file name is refused");
	check(uefi_dxe_set_path(&config,"",error,sizeof(error))<0&&errno==EINVAL,
		"an empty file name is refused");
	memset(long_path,'/',sizeof(long_path));
	long_path[sizeof(long_path)-1]=0;
	check(uefi_dxe_set_path(&config,long_path,error,sizeof(error))<0&&errno==ENAMETOOLONG,
		"an oversized file name is refused");
	check(!uefi_dxe_set_path(&config,"/efi/driver.efi",error,sizeof(error))&&
		!strcmp(config.path,"/efi/driver.efi"),
		"a file name is kept as given");
	check(uefi_dxe_set_path(&config,"/tmp/driver.efi",error,sizeof(error))<0&&errno==EINVAL,
		"a file outside the EFI root is refused");
	check(uefi_dxe_set_path(&config,"/efi/../tmp/driver.efi",error,sizeof(error))<0&&errno==EINVAL,
		"a parent traversal cannot leave the EFI root");
	check(uefi_dxe_set_runtime(&config,0,0,error,sizeof(error))<0&&errno==EINVAL,
		"runtime zero is refused");
	check(!uefi_dxe_set_runtime(&config,7,3,error,sizeof(error))&&
		config.runtime==7&&config.generation==3,
		"a chosen runtime keeps its id and generation");
	check(uefi_dxe_add_argument(&config,NULL,error,sizeof(error))<0&&errno==EINVAL,
		"a missing argument is refused");
	check(!uefi_dxe_add_argument(&config,"one",error,sizeof(error))&&
		!uefi_dxe_add_argument(&config,"two words",error,sizeof(error))&&
		!uefi_dxe_add_argument(&config,"名称",error,sizeof(error))&&
		config.arguments_size==4+10+strlen("名称")+1,
		"load options append as NUL terminated words");
	check(!memcmp(config.arguments,"one\0two words\0",14),
		"load options keep their words in order");
	check(!uefi_dxe_add_argument(&config,"",error,sizeof(error))&&
		config.arguments_size==4+10+strlen("名称")+2,
		"an empty load option stays an empty word");
	check(!uefi_dxe_validate(&config,error,sizeof(error)),
		"a named file in a chosen runtime validates");
	{
		static char huge[UEFI_DXE_ARGUMENT_BYTES];
		memset(huge,'x',sizeof(huge));
		huge[sizeof(huge)-1]=0;
		check(uefi_dxe_add_argument(&config,huge,error,sizeof(error))<0&&errno==E2BIG,
			"oversized load options are refused");
	}
	check(uefi_dxe_set_path(NULL,"/efi/driver.efi",error,sizeof(error))<0&&errno==EINVAL&&
		uefi_dxe_validate(NULL,error,sizeof(error))<0&&errno==EINVAL,
		"a missing configuration is refused");
}

static void test_status_names(void){
	check(uefi_dxe_status_name(EFI_SUCCESS)&&
		!strcmp(uefi_dxe_status_name(EFI_SUCCESS),"SUCCESS"),
		"success has a name");
	check(uefi_dxe_status_name(EFI_OUT_OF_RESOURCES)&&
		!strcmp(uefi_dxe_status_name(EFI_OUT_OF_RESOURCES),"OUT_OF_RESOURCES"),
		"an out of resources error has a name");
	check(uefi_dxe_status_name(EFI_NOT_FOUND)&&
		!strcmp(uefi_dxe_status_name(EFI_NOT_FOUND),"NOT_FOUND"),
		"a not found error has a name");
	check(uefi_dxe_status_name(EFI_SECURITY_VIOLATION)&&
		!strcmp(uefi_dxe_status_name(EFI_SECURITY_VIOLATION),"SECURITY_VIOLATION"),
		"a security violation has a name");
	check(uefi_dxe_status_name(EFI_WARN_UNKNOWN_GLYPH)&&
		!strcmp(uefi_dxe_status_name(EFI_WARN_UNKNOWN_GLYPH),"WARN_UNKNOWN_GLYPH"),
		"a warning keeps its warning name");
	check(!uefi_dxe_status_name(UINT64_C(0x80000000000000ff)),
		"an unknown error has no name");
	check(!uefi_dxe_status_name(UINT64_C(12345)),
		"an unknown warning has no name");
}

static void test_format_result(void){
	uefi_dxe_result result={0};
	result.status=EFI_OUT_OF_RESOURCES,result.exit_code=1,result.status_valid=true;
	static const uint16_t exit_data16[]={'E','x','i','t','D','a','t','a',0};
	memcpy(result.exit_data,exit_data16,sizeof(exit_data16));
	result.exit_data_size=sizeof(exit_data16);
	char text[UEFI_DXE_RESULT_MAX];
	uefi_dxe_format_result(&result,text,sizeof(text));
	check(!strcmp(text,"EFI_STATUS=OUT_OF_RESOURCES (0x8000000000000009), exit code 1, ExitData=ExitData"),
		"a named status formats with its value and exit code");
	result.status=UINT64_C(0x80000000000000ff),result.exit_code=0;
	result.exit_data[0]=0;
	result.exit_data_size=0;
	uefi_dxe_format_result(&result,text,sizeof(text));
	check(!strcmp(text,"EFI_STATUS=0x80000000000000ff, exit code 0, ExitData=(none)"),
		"an unnamed status formats as a value");
	result.status_valid=false,result.exit_code=3;
	uefi_dxe_format_result(&result,text,sizeof(text));
	check(!strcmp(text,"no EFI_STATUS, exit code 3, ExitData=(none)"),
		"a plain exit formats without a status");
	uefi_dxe_format_result(NULL,text,sizeof(text));
	check(!*text,"a missing result formats as an empty string");
	uefi_dxe_format_result(&result,text,10);
	check(!text[9],"a short buffer stays terminated");
}

static void test_format_runtime(void){
	aux_efi_domain_info info={
		.id=2,.generation=5,.pages=1024,.free_pages=900,
		.state=AUX_EFI_DOMAIN_LIVE,.execution=AUX_EFI_EXECUTION_EL0,
	};
	char text[UEFI_DXE_LINE_MAX];
	uefi_dxe_format_runtime(&info,text,sizeof(text));
	check(!strcmp(text,"el0, live, 900/1024 pages free"),
		"a live runtime formats with level, state and free pages");
	info.execution=AUX_EFI_EXECUTION_NATIVE,info.state=AUX_EFI_DOMAIN_DYING;
	uefi_dxe_format_runtime(&info,text,sizeof(text));
	check(!strcmp(text,"native, dying, 900/1024 pages free"),
		"a dying native runtime keeps its names");
	info.execution=AUX_EFI_EXECUTION_UNKNOWN,info.state=AUX_EFI_DOMAIN_UNKNOWN;
	uefi_dxe_format_runtime(&info,text,sizeof(text));
	check(!strcmp(text,"unknown, unknown, 900/1024 pages free"),
		"an unnamed level or state formats as unknown");
	uefi_dxe_format_runtime(NULL,text,sizeof(text));
	check(!*text,"a missing runtime formats as an empty string");
}

typedef struct runner{
	uefi_dxe_config config;
	int ready[2];
	int result,error;
}runner;

static void*load_thread(void*priv){
	runner*r=priv;
	uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX];
	int bus=ipcbus_create();
	r->error=errno;
	(void)write(r->ready[1],&bus,sizeof(bus));
	if(bus<0){r->result=-1;return NULL;}
	r->result=uefi_dxe_load(bus,&r->config,&result,error,sizeof(error));
	if(r->result<0)r->error=errno;
	ipcbus_destroy(bus);
	return NULL;
}

static bool scan_has(int bus,uint64_t id){
	static aux_efi_domain_info infos[UEFI_DXE_RUNTIMES_MAX];
	size_t count=0;
	if(uefi_dxe_scan(bus,infos,UEFI_DXE_RUNTIMES_MAX,&count,NULL,0)<0)return false;
	for(size_t i=0;i<count;i++)if(infos[i].id==id)return true;
	return false;
}

static void test_live(int bus){
	static uefi_dxe_config config;
	static uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX];
	char text[UEFI_DXE_RESULT_MAX];
	aux_efi_domain_request domain={.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	static aux_efi_domain_info infos[UEFI_DXE_RUNTIMES_MAX];
	size_t count=0;
	check(!uefi_dxe_scan(bus,infos,UEFI_DXE_RUNTIMES_MAX,&count,error,sizeof(error)),
		"scan the registered runtimes");
	check(uefi_dxe_scan(bus,infos,0,&count,error,sizeof(error))<0&&errno==EINVAL,
		"a scan without capacity is refused");
	check(!aux_efi_create(bus,&domain)&&domain.id>1,
		"create a runtime to load into");
	check(scan_has(bus,domain.id),"a created runtime shows up in the scan");
	uefi_dxe_config_init(&config);
	check(!uefi_dxe_set_path(&config,"/efi/uefi-app-result.efi",error,sizeof(error))&&
		!uefi_dxe_add_argument(&config,"one",error,sizeof(error))&&
		!uefi_dxe_add_argument(&config,"two words",error,sizeof(error))&&
		!uefi_dxe_add_argument(&config,"名称",error,sizeof(error))&&
		!uefi_dxe_add_argument(&config,"",error,sizeof(error)),
		"name the success fixture with its load options");
	(void)unlink("/efi/dxe-escape.efi");
	bool staged=!symlink("/efi/uefi-app-result.efi","/efi/dxe-escape.efi");
	check(staged,"stage a symlink boundary fixture");
	if(staged){
		check(!uefi_dxe_set_path(&config,"/efi/dxe-escape.efi",error,sizeof(error)),
			"name the symlink boundary fixture");
		check(uefi_dxe_load(bus,&config,&result,error,sizeof(error))<0&&errno==ELOOP,
			"the loader refuses an EFI-root symlink image");
		(void)unlink("/efi/dxe-escape.efi");
	}
	check(!uefi_dxe_set_path(&config,"/efi/uefi-app-result.efi",error,sizeof(error)),
		"restore the success fixture after the path boundary test");
	load_check(!uefi_dxe_load(bus,&config,&result,error,sizeof(error))&&
		result.status_valid&&result.status==EFI_ABORTED&&result.exit_code==1&&
		result.exit_data_size==sizeof(u"UEFI-APP-EXIT")&&
		!memcmp(result.exit_data,u"UEFI-APP-EXIT",sizeof(u"UEFI-APP-EXIT")),
		"load a clean image in the default runtime",error);
	check(!uefi_dxe_set_path(&config,"/efi/uefi-app-error.efi",error,sizeof(error)),
		"name the failing fixture");
	load_check(!uefi_dxe_load(bus,&config,&result,error,sizeof(error))&&
		result.status_valid&&result.status==EFI_OUT_OF_RESOURCES&&result.exit_code,
		"a failing image keeps its full EFI status and exit code",error);
	uefi_dxe_format_result(&result,text,sizeof(text));
	check(!!strstr(text,"OUT_OF_RESOURCES"),"the failure text names the status");
	check(!uefi_dxe_set_path(&config,"/efi/absent.efi",error,sizeof(error)),
		"name an absent fixture");
	*error=0;
	check(uefi_dxe_load(bus,&config,&result,error,sizeof(error))<0&&
		errno==ENOENT&&*error,
		"loading an absent file reports the error with a message");
	load_check(!uefi_dxe_set_path(&config,"/efi/not-pe.efi",error,sizeof(error))&&
		uefi_dxe_load(bus,&config,&result,error,sizeof(error))<0&&
		errno==ENOEXEC&&strstr(error,"Not a PE/COFF"),
		"a non-PE image reports a clear load error",error);
	load_check(!uefi_dxe_set_path(&config,"/efi/wrong.efi",error,sizeof(error))&&
		uefi_dxe_load(bus,&config,&result,error,sizeof(error))<0&&
		errno==ENOEXEC&&strstr(error,"architecture"),
		"a wrong image architecture reports a clear load error",error);
	config.runtime=domain.id,config.generation=domain.generation+1;
	check(!uefi_dxe_set_path(&config,"/efi/uefi-app-result.efi",error,sizeof(error)),
		"name the success fixture again");
	check(uefi_dxe_load(bus,&config,&result,error,sizeof(error))<0&&errno==ESTALE,
		"a stale runtime generation refuses the load");
	check(uefi_dxe_unload(bus,domain.id,domain.generation+1,error,sizeof(error))<0&&
		errno==ESTALE,
		"a stale runtime generation refuses the unload");
	check(!uefi_dxe_unload(bus,domain.id,domain.generation,error,sizeof(error)),
		"unload the idle runtime");
	check(!scan_has(bus,domain.id),"an unloaded idle runtime is released");
	config.runtime=domain.id,config.generation=0;
	check(uefi_dxe_load(bus,&config,&result,error,sizeof(error))<0&&errno==ENOENT,
		"an unloaded runtime refuses loads");
	/* A blocked load must end when its runtime is unloaded. */
	aux_efi_domain_request held={.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	if(aux_efi_create(bus,&held)<0){check(false,"create a runtime for the unload race");return;}
	int sub=ipcbus_subscribe(bus,AUX_EFI_BUS_PATH,"Changed",changed,NULL);
	check(sub>=0,"subscribe to the runtime lifecycle events");
	watched=held.id,running=false;
	static runner r;
	memset(&r,0,sizeof(r));
	uefi_dxe_config_init(&r.config);
	r.config.runtime=held.id,r.config.generation=held.generation;
	check(!uefi_dxe_set_path(&r.config,"/efi/hold.efi",error,sizeof(error)),
		"name the holding fixture");
	pthread_t thread;
	if(pipe(r.ready)<0)check(false,"create the loader handshake");
	else{
		int own=-1;
		check(!pthread_create(&thread,NULL,load_thread,&r),"start the blocked load");
		check(read(r.ready[0],&own,sizeof(own))==sizeof(own)&&event_wait(bus,&running),
			"the holding image runs before the unload");
		check(!uefi_dxe_unload(bus,held.id,held.generation,error,sizeof(error)),
			"unload the runtime with a running image");
		check(!pthread_join(thread,NULL),"the blocked load ends when the runtime is unloaded");
		close(r.ready[0]),close(r.ready[1]);
		if(own>=0)close(own);
	}
	if(sub>=0)ipcbus_close(sub);
	aux_efi_domain_request query={.id=held.id,.generation=held.generation};
	check(aux_efi_query(bus,&query)<0&&errno==ENOENT,
		"the unloaded runtime is no longer registered");
}

/* The window-level resident-image test, in ui-selftest.c. */
extern void uefi_dxe_ui_tests(int bus,unsigned*passed,unsigned*failed);

int main(void){
	static unsigned char dos[64]={ 'M','Z' };
	static unsigned char pe[8]={ 'P','E',0,0,0x86,0x64,0,0 };
	int fixture=open("/efi/args.efi",O_RDONLY|O_CLOEXEC);
	if(fixture>=0){
		int copy=open("/efi/valid.efi",O_WRONLY|O_CREAT|O_TRUNC,0755);
	static char buffer[4096];
		ssize_t length;
		if(copy>=0){while((length=read(fixture,buffer,sizeof(buffer)))>0)(void)write(copy,buffer,(size_t)length);close(copy);}
		close(fixture);
	}
	fixture=open("/efi/not-pe.efi",O_WRONLY|O_CREAT|O_TRUNC,0755);
	if(fixture>=0){(void)write(fixture,"not pe",6);close(fixture);}
	fixture=open("/efi/wrong.efi",O_WRONLY|O_CREAT|O_TRUNC,0755);
	if(fixture>=0){
		dos[60]=64;
		(void)write(fixture,dos,sizeof(dos));
		(void)write(fixture,pe,sizeof(pe));
		close(fixture);
	}
	test_config();
	test_status_names();
	test_format_result();
	test_format_runtime();
	int bus=ipcbus_create();
	check(bus>=0,"open ipcbus");
	if(bus>=0){
		test_live(bus);
		uefi_dxe_ui_tests(bus,&passed,&failed);
		ipcbus_destroy(bus);
	}
	printf("UEFI DXE load self test done: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
