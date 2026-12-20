/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include<aux/efi.h>
#include<ipcbus.h>
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned passed,failed;
static uint64_t watched;
static bool running,disconnected;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;printf("FAIL: %s (errno=%d)\n",message,errno);}
}

static void changed(int bus,int handle,const ipcbus_message*message,void*priv){
	int64_t id;
	(void)bus;(void)handle;(void)priv;
	if(message->type!=IPCBUS_MSG_EVENT||!ipcbus_view_int(
		ipcbus_view_get(ipcbus_view_get(message->value,"runtime"),"id"),&id)||(uint64_t)id!=watched)return;
	const char*action=ipcbus_view_string(ipcbus_view_get(message->value,"action"),NULL);
	if(action&&!strcmp(action,"Running"))running=true;
	if(action&&!strcmp(action,"Disconnected"))disconnected=true;
}

static bool event_wait(int bus,bool*seen){
	test_wait_while(!*seen)if(ipcbus_poll(bus,100)<0)return false;
	return *seen;
}

typedef struct runner{
	aux_efi_run_request request;
	int ready[2];
	int result,error;
}runner;

static void*run_thread(void*priv){
	runner*r=priv;
	int bus=ipcbus_create();
	int error=errno;
	(void)write(r->ready[1],&bus,sizeof(bus));
	if(bus<0){r->result=-1;r->error=error;return NULL;}
	r->result=aux_efi_run(bus,&r->request);
	r->error=errno;
	ipcbus_destroy(bus);
	return NULL;
}

static void test_disconnect(int bus,bool kill_caller){
	aux_efi_domain_request domain={.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	if(aux_efi_create(bus,&domain)<0){check(false,"create a runtime for cancellation");return;}
	watched=domain.id;running=false;disconnected=false;
	static runner r;
	memset(&r,0,sizeof(r));
	r.request.id=domain.id;r.request.generation=domain.generation;
	strcpy(r.request.path,"/efi/hold.efi");
	if(kill_caller){
		pid_t child=fork();
		if(child==0){
			int own=ipcbus_create();
			int result=own<0?-1:aux_efi_run(own,&r.request);
			if(own>=0)ipcbus_destroy(own);
			_exit(result<0?1:0);
		}
		check(child>0&&event_wait(bus,&running),"caller starts an EFI image before SIGKILL");
		if(child>0){
			check(kill(child,SIGKILL)==0,"kill the blocked EFI caller");
			check(event_wait(bus,&disconnected),"SIGKILL produces a cancellation event");
			int status;
			check(waitpid(child,&status,0)==child&&WIFSIGNALED(status),"killed caller has no orphan waiter");
		}
	}else{
		pthread_t thread;
		if(pipe(r.ready)<0){check(false,"create the runner handshake");goto done;}
		int created=pthread_create(&thread,NULL,run_thread,&r);
		check(!created,"start a thread with its own bus");
		if(!created){
			int own=-1;
			check(read(r.ready[0],&own,sizeof(own))==sizeof(own)&&event_wait(bus,&running),"EFI run waits before its bus closes");
			if(own>=0)check(!close(own),"close the last bus fd during Run");
			check(event_wait(bus,&disconnected),"bus close produces a cancellation event");
			check(!pthread_join(thread,NULL)&&r.result<0&&
				(r.error==ECANCELED||r.error==ECONNRESET||r.error==EPIPE),"closed bus cancels and reaps the EFI image");
		}
		close(r.ready[0]);close(r.ready[1]);
	}
done:
	check(aux_efi_query(bus,&domain)<0&&errno==ENOENT,"cancelled runtime is no longer registered");
	(void)aux_efi_terminate(bus,&domain);
}

static void test_permissions(void){
	pid_t child=fork();
	if(child==0){
		if(setuid(65534)<0)_exit(1);
		int bus=ipcbus_create();
		aux_efi_domain_request domain={0};
		ipcbus_result result={0};
		bool denied=bus>=0&&aux_efi_create(bus,&domain)<0&&errno==EACCES&&
			ipcbus_read_property(bus,AUX_EFI_BUS_PATH,"Runtimes",&result)<0&&errno==EACCES;
		if(bus>=0)ipcbus_destroy(bus);
		_exit(denied?0:1);
	}
	int status;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"runtime state and actions retain root-only access");
}

int main(void){
	int bus=ipcbus_create();
	check(bus>=0,"open ipcbus");
	if(bus<0)return 1;
	struct stat st;
	check(stat("/dev/efi",&st)<0&&errno==ENOENT,"EFI has no character device");
	int sub=ipcbus_subscribe(bus,AUX_EFI_BUS_PATH,"Changed",changed,NULL);
	check(sub>=0,"subscribe to EFI lifecycle events");
	test_permissions();
	aux_efi_domain_request domain={.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	check(!aux_efi_create(bus,&domain)&&domain.id>1&&domain.info.pages==1024,"create an EFI runtime through a typed map");
	aux_efi_domain_request stale=domain;
	stale.generation++;
	check(aux_efi_destroy(bus,&stale)<0&&errno==ESTALE,"reject stale runtime actions");
	check(!aux_efi_query(bus,&domain)&&domain.info.state==AUX_EFI_DOMAIN_LIVE,"read live runtime state");
	static aux_efi_run_request run={.path="/efi/error.efi"};
	run.id=domain.id;run.generation=domain.generation;
	check(!aux_efi_run(bus,&run)&&run.status_valid&&run.status==UINT64_C(0x8000000000000009)&&run.exit_code,
		"preserve full EFI_STATUS and exit code");
	strcpy(run.path,"/efi/args.efi");
	static const char arguments[]="one\0two words\0名称\0";
	memcpy(run.arguments,arguments,sizeof(arguments));run.arguments_size=sizeof(arguments);
	check(!aux_efi_run(bus,&run)&&run.status_valid&&!run.status&&!run.exit_code,"preserve LoadOptions words");
	strcpy(run.path,"/efi/reset-action.efi");
	run.arguments_size=0;
	run.reset_to_runner=1;
	check(!aux_efi_run(bus,&run)&&run.reset_requested&&run.reset_type==2&&
		!run.reset_status&&run.reset_data_size==4&&run.reset_data[0]=='X'&&
		!run.reset_data[1]&&!run.reset_data[2]&&!run.reset_data[3],
		"EL0 ResetSystem returns to its runner after reset notifications");
	check(!aux_efi_create(bus,&domain)&&domain.info.state==AUX_EFI_DOMAIN_LIVE,
		"recreate an EFI runtime after its reset");
	memset(&run,0,sizeof(run));
	run.id=domain.id;run.generation=domain.generation;
	strcpy(run.path,"/efi/absent.efi");
	check(aux_efi_run(bus,&run)<0&&errno==ENOENT,"report image loading failures");
	strcpy(run.path,"/efi/globals.efi");
	run.arguments_size=0;
	check(!aux_efi_run(bus,&run)&&run.status_valid&&!run.status&&!run.exit_code,
		"seeded EFI globals use spec byte encodings, attributes and write protection");
	check(!aux_efi_destroy(bus,&domain)&&domain.info.state==AUX_EFI_DOMAIN_DEAD,"destroy and report the final runtime state");
	aux_efi_domain_request vm={
		.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL1,.handoff=AUX_EFI_HANDOFF_VM,
	};
	if(aux_efi_create(bus,&vm)){
		check(errno==ENOTSUP,"VM handoff reports unsupported without an EL2 engine");
	}else{
		check(vm.info.handoff==AUX_EFI_HANDOFF_VM,"create an EFI VM handoff domain");
		static aux_efi_run_request vm_run;
		memset(&vm_run,0,sizeof(vm_run));
		vm_run.id=vm.id;vm_run.generation=vm.generation;
		strcpy(vm_run.path,"/efi/reset.efi");
		vm_run.reset_to_runner=1;
		check(!aux_efi_run(bus,&vm_run)&&vm_run.reset_requested&&vm_run.reset_type==1,
			"ResetSystem before EBS records a VM handoff reset");
		errno=0;
		check(aux_efi_destroy(bus,&vm)<0&&errno==ENOENT,
			"ResetSystem removes the aborted EFI VM handoff domain");
	}
	static aux_efi_domain_request many[66];
	size_t count=0;
	for(;count<66;count++)if(aux_efi_create(bus,&many[count])<0)break;
	check(count==66,"create more than one registry page of runtimes");
	static aux_efi_list_request list={.capacity=64};
	check(!aux_efi_list(bus,&list)&&list.count==64&&list.next,"enumerate a full runtime page");
	list.cursor=list.next;
	check(!aux_efi_list(bus,&list)&&list.count>=2&&!list.next,"enumeration keeps runtimes beyond the first page");
	for(size_t i=0;i<count;i++)check(!aux_efi_destroy(bus,&many[i]),"release enumerated runtime");
	if(sub>=0){test_disconnect(bus,false);test_disconnect(bus,true);ipcbus_close(sub);}
	ipcbus_destroy(bus);
	printf("EFI bus self test done: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
