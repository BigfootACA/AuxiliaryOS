/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A pidfd pins a task identity after its pid number has been reaped.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<poll.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/pidfd.h>
#include<kernel/task/poll.h>
#include"task.h"

typedef struct pidfd{
	task*tsk;
}pidfd;

static wait_queue pidfd_exit_waiters=wait_queue_initiator("pidfd-exit");

static task*pidfd_task(task*t){
	task*successor;
	if(!t)return NULL;
	// a process that ended while in execve keeps its leader
	while(!__atomic_load_n(&t->group_exited,__ATOMIC_ACQUIRE)&&
		(successor=__atomic_load_n(&t->exec_successor,__ATOMIC_ACQUIRE)))
		t=successor;
	return t;
}

static int pidfd_close(file*fo){
	pidfd*p=fo->private;
	fo->private=NULL;
	if(!p)return 0;
	task_put(p->tsk);
	free(p);
	return 0;
}

static uint32_t pidfd_poll(file*fo,poll_table*table){
	pidfd*p=fo->private;
	task*t;
	poll_wait(fo,&pidfd_exit_waiters,table);
	if(!p||!p->tsk)return POLLIN|POLLHUP;
	t=pidfd_task(p->tsk);
	return t->state==TASK_ZOMBIE||t->state==TASK_DEAD?
		POLLIN|POLLHUP:0;
}

static const file_operations pidfd_ops={
	.close=pidfd_close,
	.poll=pidfd_poll,
};

file*pidfd_file_new(task*t){
	pidfd*p;
	file*fo;
	if(!t){
		task_put(t);
		EPRET(EINVAL);
	}
	if(!(p=zalloc(sizeof(*p)))){
		task_put(t);
		EPRET(ENOMEM);
	}
	if(!(fo=file_new())){
		task_put(t);
		free(p);
		EPRET(ENOMEM);
	}
	p->tsk=t;
	fo->private=p;
	fo->ops=&pidfd_ops;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR;
	fo->flags=FILE_READ;
	strlcpy(fo->name,"anon_inode:[pidfd]",sizeof(fo->name));
	return fo;
}

int pidfd_create(task*t,int*out){
	if(!out){task_put(t);RET(EINVAL);}
	file*fo=pidfd_file_new(t);
	int fd;
	if(!fo)return errno?:ENOMEM;
	if((fd=fd_install(fo,0,FD_CLOEXEC))<0){
		file_unref(fo);
		return -fd;
	}
	*out=fd;
	return 0;
}

bool pidfd_is_file(const file*fo){
	return fo&&fo->ops==&pidfd_ops;
}

task*pidfd_get_task(file*fo){
	pidfd*p;
	if(!pidfd_is_file(fo)||!(p=fo->private)||!p->tsk)return NULL;
	return task_get(pidfd_task(p->tsk));
}

void pidfd_task_exit(task*tsk){
	(void)tsk;
	wait_queue_wake_all(&pidfd_exit_waiters);
}
