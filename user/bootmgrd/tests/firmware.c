/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../bootmgrd.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<efi/boot-variable.h>

#define PATH "/kernel/efi/firmware/variables"
static const uint8_t test_guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
	0xaa,0x0d,0,0xe0,0x98,3,0x2b,0x8c};
static bootmenu_entry no_runtime_entry={.action=BOOTMENU_ACTION_EFI};
static unsigned failures;

static void check(bool ok,const char*text){
	printf("firmware variables: %s %s\n",ok?"PASS":"FAIL:",text);
	if(!ok)failures++;
}

static void request(ipcbus_writer*w,const char*name,int64_t attrs,const void*bytes,size_t size){
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Name");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"Guid");ipcbus_write_blob(w,test_guid,16);
	ipcbus_write_key(w,"Attributes");ipcbus_write_int(w,attrs);
	ipcbus_write_key(w,"Data");
	if(bytes)ipcbus_write_blob(w,bytes,size);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
}

static int operation(int bus,const char*method,const char*name,int64_t attrs,const void*bytes,size_t size,ipcbus_result*result){
	ipcbus_writer w;
	request(&w,name,attrs,bytes,size);
	int r=ipcbus_call_method_writer(bus,PATH,method,&w,result);
	ipcbus_writer_fini(&w);
	return r<0?-errno:(int)result->status;
}

static int daemon_call(unsigned membership,const char*method,const char*name,int64_t attrs,const void*data,size_t size){
	fflush(stdout);
	pid_t child=fork();
	if(child<0)return -errno;
	if(!child){
		gid_t group=BOOTMGRD_BOOT_GID;
		if(seteuid(0)||setgroups(membership==2?1:0,&group)||
			setgid(membership==1?group:65534)||
			prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)||setuid(65534))_exit(127);
		int client=ipcbus_create();
		if(client<0)_exit(127);
		ipcbus_writer input;
		request(&input,name,attrs,data,size);
		ipcbus_result result={0};
		int r=ipcbus_call_method_writer(client,BOOTMGR_BUS_PATH,method,&input,&result);
		r=r<0?-errno:(int)result.status;
		if(!r&&!strcmp(method,"EfiVariables")){
			bool current=false;
			ipcbus_view variables=ipcbus_view_get(result.value,"Variables");
			for(size_t i=0;i<ipcbus_view_count(variables);i++){
				ipcbus_view item=ipcbus_view_at(variables,i);
				const char*n=ipcbus_view_string(ipcbus_view_get(item,"Name"),NULL);
				if(n&&!strcmp(n,"BootCurrent"))current=true;
				if(ipcbus_view_type(ipcbus_view_get(item,"Data"))!=IPCBUS_TYPE_INVALID)r=-EPROTO;
			}
			if(!current)r=-EPROTO;
		}
		ipcbus_result_release(client,&result);
		ipcbus_writer_fini(&input);
		ipcbus_destroy(client);
		_exit(r<0?-r:0);
	}
	int status;
	while(waitpid(child,&status,0)<0)if(errno!=EINTR)return -errno;
	return WIFEXITED(status)?-WEXITSTATUS(status):-EIO;
}

static int daemon_set(int bus,const char*name,int64_t attrs,const void*data,size_t size){
	(void)bus;
	return daemon_call(1,"EfiSetVariable",name,attrs,data,size);
}

static int euid_drop_revokes_role(void){
	pid_t child=fork();
	if(child<0)return -errno;
	if(!child){
		int child_bus=-1;
		ipcbus_result result={0};
		int r=seteuid(65534);
		if(!r&&(child_bus=ipcbus_create())<0)r=-errno;
		if(!r)r=operation(child_bus,"Get","BootF1A7",0,NULL,0,&result);
		if(child_bus>=0){
			ipcbus_result_release(child_bus,&result);
			ipcbus_destroy(child_bus);
		}
		_exit(r==-EACCES?0:1);
	}
	int status;
	while(waitpid(child,&status,0)<0)if(errno!=EINTR)return -errno;
	return WIFEXITED(status)&&WEXITSTATUS(status)==0?0:EIO;
}

static int set(int bus,const char*name,int64_t attrs,const void*data,size_t size){
	ipcbus_result result={0};
	int r=operation(bus,"Set",name,attrs,data,size,&result);
	ipcbus_result_release(bus,&result);
	return r;
}

int bootmgrd_firmware_test(void){
	static const uint8_t option[]={1,0,0,0,4,0,0,0,0x7f,0xff,4,0};
	ipcbus_result result={0};
	int console=open("/dev/console",O_WRONLY);
	if(console>=0){dup2(console,1);close(console);}
	int bus=ipcbus_create();
	if(bus<0)return 1;
	ipcbus_set_timeout(bus,1000);
	int listed=daemon_call(1,"EfiVariables","",0,NULL,0);
	check(!listed||listed==-EOPNOTSUPP,"official daemon serves primary bootadmin");
	int r=operation(bus,"Get","BootF1A7",0,NULL,0,&result);
	ipcbus_result_release(bus,&result);
	/* Never overwrite a preexisting variable, even in the disposable store. */
	check(r==-ENOENT||r==-EOPNOTSUPP,"test variable is absent or runtime is unsupported");
	if(r==-EOPNOTSUPP){
		check(daemon_set(bus,"BootF1A7",7,option,sizeof(option))==-EOPNOTSUPP,
			"official daemon reports unsupported runtime");
		strlcpy(no_runtime_entry.path,"/efi/globals.efi",sizeof(no_runtime_entry.path));
		check(!bootmgrd_boot_efi(&no_runtime_entry,NULL,NULL),
			"an EFI item uses the default runtime without firmware variables");
		puts("firmware variables: unsupported runtime passed");
		puts("firmware variables: no-runtime EFI boot passed");
		goto denied;
	}
	if(r!=-ENOENT)goto done;
	static const uint8_t truncated[]={1,0,0,0};
	static const uint8_t malformed[]={1,0,0,0,4,0,0,0,0x7f,0xfe,4,0};
	static const uint8_t invalid_node[]={
		1,0,0,0,12,0,'x',0,0,0,6,1,8,0,0,0,0,0,0x7f,0xff,4,0,
	};
	check(daemon_set(bus,"BootF1A7",7|0x40,truncated,sizeof(truncated))==-EINVAL,
		"daemon append rejects a truncated boot load option");
	check(daemon_set(bus,"BootF1A7",7|0x40,malformed,sizeof(malformed))==-EINVAL,
		"daemon append rejects a malformed boot load option");
	check(daemon_set(bus,"Boot0099",7,invalid_node,sizeof(invalid_node))==-EINVAL,
		"daemon rejects an unsupported device path node");
	check(daemon_set(bus,"Boot0099",7|0x40,invalid_node,sizeof(invalid_node))==-EINVAL,
		"daemon append applies the same device path policy");
	r=operation(bus,"Get","Boot0099",0,NULL,0,&result);
	ipcbus_result_release(bus,&result);
	check(r==-ENOENT,"rejected device path append writes nothing");
	r=operation(bus,"Get","BootF1A7",0,NULL,0,&result);
	ipcbus_result_release(bus,&result);
	check(r==-ENOENT,"rejected boot option append writes nothing");
	r=operation(bus,"Set","BootF1A7",7,option,sizeof(option),&result);
	check(!r,"real firmware write");
	ipcbus_result_release(bus,&result);
	check(!euid_drop_revokes_role(),"an euid change revokes the service role");
	r=operation(bus,"Get","BootF1A7",0,NULL,0,&result);
	size_t size=0;
	const void*data=ipcbus_view_blob(ipcbus_view_get(result.value,"Data"),&size);
	check(!r&&size==sizeof(option)&&data&&!memcmp(data,option,size),"real firmware readback");
	ipcbus_result_release(bus,&result);
	uint8_t alternate[sizeof(option)];
	memcpy(alternate,option,sizeof(option));alternate[0]=0;
	check(!daemon_call(2,"EfiSetVariable","BootF1A7",7,alternate,sizeof(alternate)),
		"supplementary bootadmin writes through the official daemon");
	check(daemon_call(0,"EfiSetVariable","BootF1A7",0,NULL,0)==-EACCES,
		"nonmember cannot delete through the official daemon");
	check(daemon_call(0,"EfiVariables","",0,NULL,0)==-EACCES,
		"nonmember cannot list through the official daemon");
	check(!daemon_call(2,"EfiVariables","",0,NULL,0),"supplementary bootadmin lists through the official daemon");
	r=operation(bus,"Get","BootF1A7",0,NULL,0,&result);
	data=ipcbus_view_blob(ipcbus_view_get(result.value,"Data"),&size);
	check(!r&&data&&size==sizeof(alternate)&&!memcmp(data,alternate,size),
		"supplementary write readback survives denied deletion");
	ipcbus_result_release(bus,&result);
	r=operation(bus,"Get","BootCurrent",0,NULL,0,&result);
	check(!r,"real firmware exposes BootCurrent");
	ipcbus_result_release(bus,&result);
	r=ipcbus_call_method(bus,PATH,"List",NULL,&result);
	bool current=false;
	ipcbus_view variables=ipcbus_view_get(result.value,"Variables");
	for(size_t i=0;i<ipcbus_view_count(variables);i++){
		const char*name=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(variables,i),"Name"),NULL);
		if(name&&!strcmp(name,"BootCurrent"))current=true;
	}
	check(r>=0&&!result.status&&current,"real firmware List retains read-only BootCurrent");
	ipcbus_result_release(bus,&result);
	check(daemon_set(bus,"BootCurrent",7,"\0\0",2)==-EACCES,"BootCurrent remains read-only through daemon");
	uint8_t*oversize=calloc(1,EFI_BOOT_DATA_MAX);
	check(oversize!=NULL,"allocate a structurally valid oversized firmware value");
	if(oversize){
		memcpy(oversize,option,sizeof(option));
		r=daemon_set(bus,"BootF1A7",7,oversize,EFI_BOOT_DATA_MAX);
		printf("firmware variables: firmware size refusal errno %d\n",-r);
		check(r==-EINVAL||r==-ENOSPC,"real firmware refuses its variable size limit");
		free(oversize);
	}
	check(daemon_set(bus,"BootF1A7",7,"entry",5)==-EINVAL,"daemon rejects invalid load option");
	check(set(bus,"BootNext",7,"x",1)==-EINVAL,"invalid typed write rejected");
	check(set(bus,"BootF1A7",0,option,sizeof(option))==-EINVAL,"invalid deletion rejected");
	check(set(bus,"SecureBoot",7,option,1)==-EACCES,"security variable rejected");
	check(set(bus,"BootF1A7",3,option,sizeof(option))==-EINVAL,"invalid attributes rejected");
	check(set(bus,"BootOrder",7|0x40,"\1",1)==-EINVAL,
		"append cannot make a boot order odd length");
	check(set(bus,"BootNext",7|0x40,"\1\0\0",3)==-EINVAL,
		"creating BootNext with an append-sized value is rejected");
	uint8_t optional=0x6d;
	check(!daemon_set(bus,"BootF1A7",7|0x40,&optional,1),"append validates the complete value");
	r=operation(bus,"Get","BootF1A7",0,NULL,0,&result);
	data=ipcbus_view_blob(ipcbus_view_get(result.value,"Data"),&size);
	check(!r&&data&&size==sizeof(alternate)+1&&!memcmp(data,alternate,sizeof(alternate))&&
		((const uint8_t*)data)[size-1]==optional,
		"append readback contains exactly one appended byte");
	ipcbus_result_release(bus,&result);
	check(!daemon_set(bus,"BootF1A7",0,NULL,0),"real firmware deletion");
	r=operation(bus,"Get","BootF1A7",0,NULL,0,&result);
	check(r==-ENOENT,"deleted variable is absent");
	ipcbus_result_release(bus,&result);
denied:
	check(!seteuid(0),"restore uid before testing an untrusted root caller");
	check(!prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0),"drop the trusted service identity");
	r=operation(bus,"Get","BootF1A7",0,NULL,0,&result);
	check(r==-EACCES,"uid zero without the declared service is denied");
	ipcbus_result_release(bus,&result);
	check(set(bus,"BootF1A7",7,option,sizeof(option))==-EACCES,"untrusted writes are denied");
done:
	printf("firmware variables: %s\n",failures?"FAIL:":"all checks passed");
	fflush(stdout);
	ipcbus_destroy(bus);
	const char *stage="/run/firmware-variables-result.tmp";
	FILE*file=fopen(stage,"w");
	if(!file)return 1;
	bool written=fprintf(file,"%u\n",failures)>0;
	if(fclose(file)||!written||rename(stage,"/run/firmware-variables-result")<0){
		unlink(stage);
		return 1;
	}
	return failures?1:0;
}
