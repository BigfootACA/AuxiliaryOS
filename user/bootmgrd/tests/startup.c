/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include"../bootmgrd.h"
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/wait.h>

#define TEST_PATH "/test/bootmgr-startup"

static struct{unsigned phase,attempts,stop,boot,set,exposed,permissive;}*shared;
extern int __real_ipcbus_create_method(int bus,const char*path,const char*name,
	ipcbus_method_cb fn,void*data);
extern int __wrap_ipcbus_create_method(int bus,const char*path,const char*name,
	ipcbus_method_cb fn,void*data);

int __wrap_ipcbus_create_method(int bus,const char*path,const char*name,
	ipcbus_method_cb fn,void*data){
	int handle=__real_ipcbus_create_method(bus,path,name,fn,data);
	unsigned phase=!strcmp(name,"Boot")?1:!strcmp(name,"SetNextBoot")?2:
		!strcmp(name,"EfiSetVariable")?3:!strcmp(name,"EfiSetVariables")?4:0;
	if(handle>=0&&phase&&!strcmp(path,TEST_PATH)){
		mode_t mode=0;
		size_t len=0;
		if(ipcbus_get_perm(handle,NULL,NULL,&mode,NULL,&len)<0||(mode&0077))
			shared->exposed++;
		if(shared->permissive)(void)ipcbus_chmod(handle,0777);
		/* Let callers queue before registration returns to the daemon. */
		__atomic_store_n(&shared->phase,phase,__ATOMIC_RELEASE);
		test_wait_while(__atomic_load_n(&shared->attempts,__ATOMIC_ACQUIRE)<phase*32)
			usleep(1000);
	}
	return handle;
}

static int scan(bootmenu_list*list){
	bootmenu_entry*entry=bootmenu_list_add(list);
	if(!entry)return -1;
	strlcpy(entry->id,"disk0",sizeof(entry->id));
	entry->action=BOOTMENU_ACTION_EFI;
	return 0;
}

static int boot(const bootmenu_entry*entry,int32_t*code,uint64_t*status){
	(void)entry;
	__atomic_add_fetch(&shared->boot,1,__ATOMIC_RELAXED);
	*code=0;*status=0;
	return 0;
}

static int set(int bus,ipcbus_writer*writer){
	(void)bus;(void)writer;
	shared->set++;
	return 0;
}

static void reply(int bus,int async,const ipcbus_message*msg,void*data){
	(void)bus;(void)async;(void)msg;(void)data;
}

static int attacker(void){
	static const uint8_t guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
	static const uint8_t option[]={
		1,0,0,0,4,0,'X',0,0,0,0x7f,0xff,4,0,
	};
	const char*method;
	int bus;
	if(setgroups(0,NULL)||setgid(1001)||setuid(1001)||(bus=ipcbus_create())<0)return 1;
	ipcbus_set_timeout(bus,TEST_WAIT_MS);
	for(unsigned phase=1;phase<=4;phase++){
		test_wait_while(__atomic_load_n(&shared->phase,__ATOMIC_ACQUIRE)<phase)usleep(1000);
		for(unsigned i=0;i<32;i++){
			ipcbus_writer writer;
			ipcbus_writer_init(&writer,NULL,0);
			ipcbus_write_map_begin(&writer);
				if(phase<=2){
				ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,"disk0");
			}else{
					if(phase==4){
						ipcbus_write_key(&writer,"Variables");
						ipcbus_write_array_begin(&writer);
						ipcbus_write_map_begin(&writer);
					}
				ipcbus_write_key(&writer,"Name");
				ipcbus_write_string(&writer,"BootNext");
				ipcbus_write_key(&writer,"Guid");
				ipcbus_write_blob(&writer,guid,sizeof(guid));
				ipcbus_write_key(&writer,"Attributes");
				ipcbus_write_int(&writer,7);
				ipcbus_write_key(&writer,"Data");
				ipcbus_write_blob(&writer,option,sizeof(option));
				if(phase==4){
					ipcbus_write_map_end(&writer);
					ipcbus_write_array_end(&writer);
				}
			}
			ipcbus_write_map_end(&writer);
				method=phase==1?"Boot":phase==2?"SetNextBoot":
					phase==3?"EfiSetVariable":"EfiSetVariables";
				(void)ipcbus_call_method_async_writer(bus,TEST_PATH,
					method,&writer,0,reply,NULL);
			ipcbus_writer_fini(&writer);
			__atomic_add_fetch(&shared->attempts,1,__ATOMIC_RELEASE);
		}
	}
	test_wait_while(!__atomic_load_n(&shared->stop,__ATOMIC_ACQUIRE))(void)ipcbus_poll(bus,10);
	(void)ipcbus_destroy(bus);
	return 0;
}

int main(void){
	bootmgrd server;
	const bootmgrd_ops ops={.scan=scan,.boot=boot,.efi_set_variable=set,
		.efi="/test/bootmgr-startup-efi",.devices="/test/bootmgr-startup-devices"};
	bool passed=true;
	shared=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(shared==MAP_FAILED)return 1;
	for(unsigned trial=0;trial<2;trial++){
		pid_t pid;
		int status=0;
		memset(shared,0,sizeof(*shared));
		shared->permissive=trial;
		if((pid=fork())<0)return 1;
		if(!pid)_exit(attacker());
		int r=bootmgrd_open(&server,TEST_PATH,&ops);
		if(!r)while(__atomic_load_n(&shared->attempts,__ATOMIC_ACQUIRE)<128)
			if(bootmgrd_step(&server,0)<0){r=-1;break;}
		struct pollfd queued={.fd=server.bus,.events=POLLIN};
		test_wait_while(!r&&poll(&queued,1,0)>0)
			if(bootmgrd_step(&server,0)<0)r=-1;
		__atomic_store_n(&shared->stop,1,__ATOMIC_RELEASE);
		pid_t done=0;
		test_wait_while(!r&&!(done=test_waitpid(pid,&status,WNOHANG)))
			if(bootmgrd_step(&server,1)<0)r=-1;
		if(done!=pid)(void)kill(pid,SIGKILL);
		if(done!=pid)while(waitpid(pid,&status,0)<0&&errno==EINTR);
		bool ok=!r&&WIFEXITED(status)&&!WEXITSTATUS(status)&&shared->attempts==128&&
			!shared->exposed&&!shared->boot&&!shared->set;
		printf("bootmgrd startup: %s (%s, attempts %u, exposed %u, Boot %u, Set %u)\n",
			ok?"passed":"FAIL:",trial?"permissive":"private",shared->attempts,
			shared->exposed,shared->boot,shared->set);
		passed&=ok;
		bootmgrd_close(&server);
	}
	munmap(shared,4096);
	return passed?0:1;
}
