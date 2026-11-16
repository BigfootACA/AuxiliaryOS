/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<aux/efi.h>
#include<ipcbus.h>
#include<tests/wait.h>
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

static uint64_t runtime_id;
static bool running;

static void changed(int bus,int handle,const ipcbus_message*message,void*context){
	int64_t id;
	(void)bus;
	(void)handle;
	(void)context;
	if(message->type!=IPCBUS_MSG_EVENT||!ipcbus_view_int(
		ipcbus_view_get(ipcbus_view_get(message->value,"runtime"),"id"),&id)||
		(uint64_t)id!=runtime_id)return;
	const char*action=ipcbus_view_string(ipcbus_view_get(message->value,"action"),NULL);
	if(action&&!strcmp(action,"Running"))running=true;
}

static void*hold(void*context){
	aux_efi_run_request*request=context;
	int bus=ipcbus_create();
	if(bus>=0){
		(void)aux_efi_run(bus,request);
		ipcbus_destroy(bus);
	}
	return NULL;
}

int main(void){
	const char payload[]="efi-initrd-test";
	int bus=ipcbus_create(),fd=-1,peer=-1,unreadable=-1,subscription=-1,result=1;
	pthread_t thread;
	bool started=false;
	static aux_efi_run_request request,other;
	aux_efi_domain_request domain={.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	if(bus<0||aux_efi_create(bus,&domain)<0)goto done;
	runtime_id=domain.id;
	fd=open("/tmp/efi-initrd-isolation",O_CREAT|O_TRUNC|O_RDWR,0600);
	if(fd<0||write(fd,payload,sizeof(payload)-1)!=(ssize_t)sizeof(payload)-1||lseek(fd,3,SEEK_SET)!=3)goto done;
	request=(aux_efi_run_request){.id=domain.id,.generation=domain.generation,
		.has_initrd=1,.initrd_fd=fd,.path="/efi/loadfile2-initrd-probe.efi"};
	if(aux_efi_run(bus,&request)<0||!request.status_valid||request.status||request.exit_code||
		lseek(fd,0,SEEK_CUR)!=3)goto done;
	subscription=ipcbus_subscribe(bus,AUX_EFI_BUS_PATH,"Changed",changed,NULL);
	if(subscription<0)goto done;
	strcpy(request.path,"/efi/hold.efi");
	if(pthread_create(&thread,NULL,hold,&request))goto done;
	started=true;
	test_wait_while(!running)if(ipcbus_poll(bus,100)<0)goto done;
	other=(aux_efi_run_request){.id=domain.id,.generation=domain.generation,
		.path="/efi/loadfile2-initrd-absent.efi"};
	if(aux_efi_run(bus,&other)<0||!other.status_valid||other.status||other.exit_code||
		lseek(fd,0,SEEK_CUR)!=3)goto done;
	strcpy(other.path,"/efi/loadfile2-denied-probe.efi");
	if(aux_efi_run(bus,&other)<0||!other.status_valid||other.status||other.exit_code)goto done;
	unreadable=open("/tmp/efi-initrd-isolation",O_WRONLY);
	if(unreadable<0)goto done;
	other.has_initrd=1;
	other.initrd_fd=unreadable;
	if(aux_efi_run(bus,&other)>=0||errno!=EACCES)goto done;
	const char peer_payload[]="efi-initrd-peer";
	peer=open("/tmp/efi-initrd-peer",O_CREAT|O_TRUNC|O_RDWR,0600);
	if(peer<0||write(peer,peer_payload,sizeof(peer_payload)-1)!=(ssize_t)sizeof(peer_payload)-1||
		lseek(peer,5,SEEK_SET)!=5)goto done;
	strcpy(other.path,"/efi/loadfile2-initrd-peer.efi");
	other.has_initrd=1;
	other.initrd_fd=peer;
	if(aux_efi_run(bus,&other)<0||!other.status_valid||other.status||other.exit_code||
		lseek(peer,0,SEEK_CUR)!=5||lseek(fd,0,SEEK_CUR)!=3)goto done;
	result=0;
done:
	if(started){
		(void)aux_efi_terminate(bus,&domain);
		(void)pthread_join(thread,NULL);
	}else if(domain.id)(void)aux_efi_destroy(bus,&domain);
	if(subscription>=0)ipcbus_close(subscription);
	if(unreadable>=0)close(unreadable);
	if(peer>=0)close(peer);
	if(fd>=0)close(fd);
	if(bus>=0)ipcbus_destroy(bus);
	puts(result?"FAIL: EFI initrd FD isolation":"EFI initrd FD isolation passed");
	return result;
}
