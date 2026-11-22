/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

struct fd_flags_race_state{
	int source;
	int target;
	bool hook_entered;
	bool replacement_done;
	int close_result;
	int replacement_result;
};

static struct fd_flags_race_state*fd_flags_active;

static void fd_flags_pause(int fd){
	struct fd_flags_race_state*state=fd_flags_active;
	if(!state||fd!=state->target)return;
	__atomic_store_n(&state->hook_entered,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<200&&!__atomic_load_n(
		&state->replacement_done,__ATOMIC_ACQUIRE);i++)task_msleep(1);
}

static int fd_flags_replace(void*argument){
	struct fd_flags_race_state*state=argument;
	while(!__atomic_load_n(&state->hook_entered,__ATOMIC_ACQUIRE))
		task_yield();
	__atomic_store_n(&state->close_result,(int)syscall_dispatch(
		SYS_close,(uintn_t)state->target,0,0,0,0,0
	),__ATOMIC_RELEASE);
	/* dup2 is provided by the userspace dup3 wrapper in this kernel. */
	__atomic_store_n(&state->replacement_result,(int)syscall_dispatch(
		SYS_dup3,(uintn_t)state->source,(uintn_t)state->target,0,0,0,0
	),__ATOMIC_RELEASE);
	__atomic_store_n(&state->replacement_done,true,__ATOMIC_RELEASE);
	return 0;
}

static int fd_flags_race_once(
	fd_table*files,int source,int target,int command,uintn_t argument,
	int expected,int expected_final
){
	struct fd_flags_race_state state={
		.source=source,.target=target,.close_result=-1,
		.replacement_result=-1,
	};
	task*worker=NULL;
	int code=-1,result,final;
	worker=task_create_kernel_ex("fd-flags-replace",fd_flags_replace,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker)return EIO;
	worker->files=fdtable_ref(files);
	fd_flags_active=&state;
	fd_flags_test_set_hook(fd_flags_pause);
	if(task_start(worker)){
		fd_flags_test_set_hook(NULL);
		fd_flags_active=NULL;
		task_free(worker);
		return EIO;
	}
	result=(int)syscall_dispatch(
		SYS_fcntl,(uintn_t)target,(uintn_t)command,argument,0,0,0
	);
	fd_flags_test_set_hook(NULL);
	fd_flags_active=NULL;
	if(task_join(worker,&code)||code||
		!__atomic_load_n(&state.replacement_done,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&state.close_result,__ATOMIC_ACQUIRE)!=0||
		__atomic_load_n(&state.replacement_result,__ATOMIC_ACQUIRE)!=target)
		return EIO;
	final=(int)syscall_dispatch(
		SYS_fcntl,(uintn_t)target,F_GETFD,0,0,0,0
	);
	return result==expected&&final==expected_final?0:EFAULT;
}

static int fd_flags_race_test(void){
	task*current=task_current();
	fd_table*files=NULL;
	file*source_file=NULL,*target_file=NULL;
	fd_table*saved_files=NULL;
	bool attached=false;
	int source=-1,target=-1,error=0;
	unsigned passed=0,failures=0;
	if(!current)return EIO;
	if(!(files=fdtable_new())||!(source_file=file_new())||
		!(target_file=file_new())){
		error=ENOMEM;
		goto out;
	}
	saved_files=current->files;
	current->files=files;
	attached=true;
	if((source=fd_install(source_file,0,0))<0)goto out;
	source_file=NULL;
	if((target=fd_install(target_file,0,0))<0)goto out;
	target_file=NULL;
	for(unsigned round=0;round<8;round++){
		if(syscall_dispatch(SYS_fcntl,(uintn_t)target,F_SETFD,
			FD_CLOEXEC,0,0,0)||
			fd_flags_race_once(files,source,target,F_GETFD,0,
				FD_CLOEXEC,0))failures++;
		if(syscall_dispatch(SYS_fcntl,(uintn_t)target,F_SETFD,0,0,0,0)||
			fd_flags_race_once(files,source,target,F_SETFD,FD_CLOEXEC,
				0,0))failures++;
	}
	passed=16-failures;
	current->files=saved_files;
	attached=false;
	if(failures)log_error("FAIL: descriptor flags race had %u failures",failures);
	else log_info("descriptor flags race: %u checks, 0 failures",passed);
	fdtable_unref(files);
	return failures?EIO:0;
out:
	if(attached)current->files=saved_files;
	if(files)fdtable_unref(files);
	if(source_file)file_unref(source_file);
	if(target_file)file_unref(target_file);
	return error?:EIO;
}

REGISTER_DRIVER_SELFTEST(fd_flags_race,"fd-flags-race",
	"close and dup2 cannot race descriptor flags lookup",fd_flags_race_test,
	SELFTEST_DEFAULT);
