/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Exercise the real descriptor code with its allocations unavailable. */
#define zalloc close_exec_test_alloc
#include"../kernel/task/fd.c"
#include<stdio.h>

static unsigned int released;
static unsigned int record_closes;
static file *expected_record_file;
static fd_table fixture;

void file_record_close(file *fo, void *process)
{
	if(fo!=expected_record_file||process!=&fixture||fixture.lock.val)abort();
	record_closes++;
}

void*close_exec_test_alloc(size_t size){
	(void)size;
	return NULL;
}

void spinlock_lock(spinlock*lock){
	lock->val=1;
}

void spinlock_unlock(spinlock*lock){
	lock->val=0;
}

void file_fd_unref(file*fo){
	fo->fd_refs--;
}

void file_unref(file*fo){
	if(fixture.lock.val)abort();
	fo->refcnt--;
	released++;
}

int main(void){
	file closed={.refcnt=1,.fd_refs=1},kept={.refcnt=1,.fd_refs=1};

	expected_record_file=&closed;
	fixture.fds[1]=(fd_entry){.f=&closed,.flags=FD_CLOEXEC,.dir_pos=17};
	fixture.fds[FD_MAX-1]=(fd_entry){.f=&closed,.flags=FD_CLOEXEC};
	closed.refcnt=closed.fd_refs=2;
	fixture.fds[2]=(fd_entry){.f=&kept};
	fdtable_close_exec(&fixture);
	bool good=!fixture.fds[1].f&&!fixture.fds[1].flags&&
		!fixture.fds[1].dir_pos&&!fixture.fds[FD_MAX-1].f&&
		fixture.fds[2].f==&kept&&kept.refcnt==1&&kept.fd_refs==1&&
		!closed.refcnt&&!closed.fd_refs&&released==2&&record_closes==2;
	puts(good?"PASS: CLOEXEC closes without allocations":
		"FAIL: CLOEXEC files remain open when allocation fails");
	return good?0:1;
}
