/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../../fs/core/fs.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct tmpfs_append_case{
	file*fo;
	volatile bool*go;
	unsigned count;
	int result;
	char value;
}tmpfs_append_case;

static int tmpfs_append_writer(void*arg){
	tmpfs_append_case*test=arg;
	while(!__atomic_load_n(test->go,__ATOMIC_ACQUIRE))task_yield();
	for(unsigned i=0;i<test->count;i++){
		size_t wrote=0;
		test->result=file_write(test->fo,&test->value,1,&wrote);
		if(test->result||wrote!=1){
			if(!test->result)test->result=EIO;
			break;
		}
	}
	file_unref(test->fo);
	test->fo=NULL;
	return test->result;
}

static int selftest(void){
	file*mount=NULL,*seed=NULL,*verify=NULL;
	task*threads[2]={0};
	tmpfs_append_case cases[2]={0};
	volatile bool go=false;
	const unsigned writes=4096;
	size_t size=0;
	int status[2]={EIO,EIO},r;
	bool mounted=false,started[2]={false,false};
	passed=failed=0;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0){
		check(false,"append: open a mount point");
		return EIO;
	}
	if(filesystem_mount(mount,"tmpfs","append",NULL,NULL)!=0){
		check(false,"append: mount tmpfs");
		file_unref(mount);
		return EIO;
	}
	mounted=true;
	if(file_open(NULL,&seed,"/usr/lib/log",FILE_RW|FILE_CREATE)!=0){
		check(false,"append: create the log file");
		goto done;
	}
	file_unref(seed),seed=NULL;
	for(unsigned i=0;i<2;i++){
		char value=i?'b':'a';
		if(file_open(NULL,&cases[i].fo,"/usr/lib/log",FILE_WRITE|FILE_APPEND)!=0){
			check(false,"append: open independent descriptions");
			goto done;
		}
		cases[i].go=&go,cases[i].count=writes,cases[i].value=value;
		threads[i]=task_create_kernel_ex("tmpfs-append",tmpfs_append_writer,
			&cases[i],TASK_PRIORITY_DEFAULT,false);
		if(!threads[i]){
			check(false,"append: create writer task");
			goto done;
		}
		threads[i]->signals=signal_state_new();
		if(!threads[i]->signals){
			task_free(threads[i]),threads[i]=NULL;
			check(false,"append: create writer signal state");
			goto done;
		}
		r=task_start(threads[i]);
		if(r){
			task_free(threads[i]),threads[i]=NULL;
			check(false,"append: start writer task");
			goto done;
		}
		started[i]=true;
	}
	__atomic_store_n(&go,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<2;i++)if(started[i]){
		r=task_join(threads[i],&status[i]);
		check(!r&&status[i]==0,"append: writer completes successfully");
		if(!r)threads[i]=NULL;
	}
	check(!file_open(NULL,&verify,"/usr/lib/log",FILE_READ)&&
		!file_get_size(verify,&size)&&size==(size_t)writes*2,
		"independent O_APPEND writers preserve every byte");
	if(verify)file_unref(verify),verify=NULL;
done:
	if(!go)__atomic_store_n(&go,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<2;i++){
		if(threads[i]&&started[i]){
			(void)task_join(threads[i],&status[i]);
			threads[i]=NULL;
		}else if(threads[i])task_free(threads[i]);
		if(cases[i].fo)file_unref(cases[i].fo),cases[i].fo=NULL;
	}
	if(verify)file_unref(verify);
	if(seed)file_unref(seed);
	check(mounted&&filesystem_umount(mount)==0,"append: unmount tmpfs");
	file_unref(mount);
	log_info("tmpfs append selftest done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(tmpfs_append,"tmpfs-append",
	"atomic append placement",selftest,SELFTEST_DEFAULT);
