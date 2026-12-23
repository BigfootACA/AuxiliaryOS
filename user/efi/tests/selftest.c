/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include<aux/efi.h>
#include<ipcbus.h>
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/mount.h>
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

/* A Run request built by hand, for what the client library never sends. */
static int raw_run(int bus,const aux_efi_domain_request*domain,int image,const char*path){
	ipcbus_writer w;
	ipcbus_result result={.timeout_ms=-1};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");
	ipcbus_write_int(&w,(int64_t)domain->id);
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,(int64_t)domain->generation);
	ipcbus_write_key(&w,"image");
	if(image<0)ipcbus_write_int(&w,0);
	else ipcbus_write_fd(&w,image);
	if(path){
		ipcbus_write_key(&w,"path");
		ipcbus_write_string(&w,path);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_call_method_writer(bus,AUX_EFI_BUS_PATH,"Run",&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0)return -1;
	int error=result.status<0?-result.status:result.status?EPROTO:0;
	ipcbus_result_release(bus,&result);
	errno=error;
	return error?-1:0;
}

static bool copy_image(const char*from,int to){
	char data[4096];
	int in=open(from,O_RDONLY|O_CLOEXEC);
	ssize_t length=-1;
	if(in<0)return false;
	while((length=read(in,data,sizeof(data)))>0)if(write(to,data,(size_t)length)!=length){
		length=-1;
		break;
	}
	close(in);
	return !length;
}

/* error.efi ran from the descriptor. */
static bool runs_error_image(int bus,const aux_efi_domain_request*domain,int image){
	static aux_efi_run_request run;
	memset(&run,0,sizeof(run));
	run.id=domain->id;run.generation=domain->generation;
	run.image_fd=image;run.has_image=1;
	return !aux_efi_run(bus,&run)&&run.status_valid&&run.status==UINT64_C(0x8000000000000009);
}

/* umount() is refused for as long as anything still holds a file there. */
static bool unmounted(const char*dir){
	int r=-1;
	test_wait_while((r=umount(dir))<0&&errno==EBUSY)sched_yield();
	return !r;
}

static int new_file(const char*path,const char*from){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0700);
	if(fd<0)return -1;
	bool written=from?copy_image(from,fd):write(fd,"not an image",12)==12;
	close(fd);
	return written?open(path,O_RDONLY|O_CLOEXEC):-1;
}

static void test_image_descriptor(int bus,const aux_efi_domain_request*domain){
	static const char dir[]="/tmp/efi-image",image[]="/tmp/efi-image/image.efi",
		other[]="/tmp/efi-image/other.efi",source[]="/efi/error.efi";
	(void)mkdir("/tmp",0777);
	if((mkdir(dir,0700)&&errno!=EEXIST)||mount("tmpfs",dir,"tmpfs",0,NULL)){
		check(false,"mount a directory for images");
		return;
	}
	int fd=new_file(image,source);
	check(fd>=0,"copy an image");
	check(raw_run(bus,domain,fd,image)<0&&errno==EINVAL,"an image and a path together are refused");
	if(fd>=0)close(fd);
	const struct{const char*path;int flags;const char*message;}bad[]={
		{image,O_WRONLY,"a write-only image descriptor is refused"},
		{image,O_PATH,"a path descriptor is refused"},
		{dir,O_RDONLY|O_DIRECTORY,"a directory is refused"},
		{"/dev/null",O_RDONLY,"a device is refused"},
	};
	for(size_t i=0;i<sizeof(bad)/sizeof(*bad);i++){
		fd=open(bad[i].path,bad[i].flags|O_CLOEXEC);
		check(fd>=0&&raw_run(bus,domain,fd,NULL)<0&&errno==EBADF,bad[i].message);
		if(fd>=0)close(fd);
	}
	check(raw_run(bus,domain,-1,NULL)<0&&errno==EBADF,"an image that is no descriptor is refused");
	check(unmounted(dir),"refused descriptors are released");

	if(mount("tmpfs",dir,"tmpfs",0,NULL)){check(false,"mount for a failing load");return;}
	fd=new_file(image,NULL);
	check(fd>=0&&!runs_error_image(bus,domain,fd),"what is no image does not load");
	if(fd>=0)close(fd);
	check(unmounted(dir),"a failed load releases the file");

	if(mount("tmpfs",dir,"tmpfs",0,NULL)){check(false,"mount for a failing start");return;}
	fd=new_file(image,source);
	int writer=open("/dev/null",O_WRONLY|O_CLOEXEC);
	const int streams[3]={writer,-1,-1};
	static aux_efi_run_request run;
	memset(&run,0,sizeof(run));
	run.id=domain->id;run.generation=domain->generation;
	run.image_fd=fd;run.has_image=1;
	check(fd>=0&&writer>=0&&aux_efi_run_streams(bus,&run,streams)<0&&errno==EBADF,
		"an unreadable stdin fails the run before it starts");
	if(writer>=0)close(writer);
	if(fd>=0)close(fd);
	check(unmounted(dir),"a run that never started releases the file");

	if(mount("tmpfs",dir,"tmpfs",0,NULL)){check(false,"mount for replaced images");return;}
	fd=new_file(image,source);
	int replacement=new_file(other,NULL);
	check(fd>=0&&replacement>=0&&!rename(other,image),"replace the path of an open image");
	if(replacement>=0)close(replacement);
	check(fd>=0&&runs_error_image(bus,domain,fd),"the opened file runs, not what its path names now");
	if(fd>=0)close(fd);
	fd=new_file(image,source);
	check(fd>=0&&!unlink(image)&&runs_error_image(bus,domain,fd),"a deleted image runs");
	if(fd>=0)close(fd);
	check(unmounted(dir),"finished runs release the file");
	(void)rmdir(dir);

	fd=memfd_create("image",0);
	check(fd>=0&&copy_image(source,fd)&&runs_error_image(bus,domain,fd),"a memfd image runs");
	if(fd>=0)close(fd);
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
	test_image_descriptor(bus,&domain);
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
