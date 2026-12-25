/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The calls that wait for descriptors by the numbers of 32 bit ARM, which other programs cannot make. */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<context.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/restart.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../task/task.h"

#undef TAG
#define TAG "poll-compat"
#define BASE 0x38000000
#define TIME_AT (BASE+64)
#define GUARD 0xa5a5a5a5U
#define BRIEF_MS 20
#define LONG_MS 20000

static unsigned failed;

static void check(bool ok,const char*what){
	if(ok)return;
	failed++;
	log_error("FAIL: %s",what);
}

// a file, which is always ready to be read, and then nothing at all
static void poll_select(mm_struct*mm,int fd){
	uint32_t whole[4]={5,0,GUARD,GUARD},left[4]={0};
	uintn_t set=(uintn_t)1<<fd;
	intn_t r;
	bool done=!mm_write_user(mm,BASE,&set,sizeof(set))&&!mm_write_user(mm,TIME_AT,whole,sizeof(whole));
	r=syscall_dispatch_internal(SYS_compat_pselect6_time32,(uintn_t)fd+1,BASE,0,0,TIME_AT,0);
	done=done&&!mm_copy_from_user(mm,left,TIME_AT,sizeof(left));
	check(done&&r==1,"pselect6 with a time of 32 bits reports a ready descriptor");
	check(done&&left[0]<whole[0]&&left[1]<1000000000U&&(left[0]||left[1]),"pselect6 tells how much of a time of 32 bits is left");
	check(done&&left[2]==GUARD&&left[3]==GUARD,"pselect6 writes no more than a time of 32 bits");

	whole[0]=0,whole[1]=BRIEF_MS*1000000;
	done=!mm_write_user(mm,TIME_AT,whole,sizeof(whole));
	r=syscall_dispatch_internal(SYS_compat_pselect6_time32,0,0,0,0,TIME_AT,0);
	done=done&&!mm_copy_from_user(mm,left,TIME_AT,sizeof(left));
	check(done&&!r&&!left[0]&&!left[1],"pselect6 leaves none of a time of 32 bits that is over");
}

static void poll_deadline(task*t){
	uint64_t started=timer_read_milliseconds();
	intn_t r=syscall_dispatch_internal(SYS_compat_poll,0,0,BRIEF_MS,0,0,0);
	check(!r&&timer_read_milliseconds()-started>=BRIEF_MS,"poll waits for the milliseconds it was given");
	started=timer_read_milliseconds();
	t->restart.resumed=true,t->restart.deadline=started+BRIEF_MS;
	r=syscall_dispatch_internal(SYS_compat_poll,0,0,LONG_MS,0,0,0);
	started=timer_read_milliseconds()-started;
	check(!r&&started>=BRIEF_MS&&started<LONG_MS,"poll made again ends when it would have");
}

static int poll_compat_selftest(void){
	task*t=task_current();
	task_restart saved=t->restart;
	mm_struct*mm=mm_new(),*old_mm=t->mm;
	fd_table*files=fdtable_new(),*old_files=t->files;
	file*fo=NULL;
	int fd=-1;
	failed=0;
	if(mm&&files){
		t->mm=mm,t->files=files;
		if(!mm_map_area(mm,BASE,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
			!file_open(NULL,&fo,"/usr/lib/libc.so",FILE_READ)&&(fd=fd_install(fo,0,0))>=0)fo=NULL;
	}
	check(fd>=0,"prepare the memory and descriptor of a program");
	if(fd>=0){
		poll_select(mm,fd);
		poll_deadline(t);
		fd_close(fd);
	}
	t->mm=old_mm,t->files=old_files;
	t->restart=saved;
	if(fo)file_unref(fo);
	if(mm)mm_unref(mm);
	if(files)fdtable_unref(files);
	log_info("poll compat self test: %u failed",failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(poll_compat,"poll-compat","waiting for descriptors by 32 bit ARM numbers",poll_compat_selftest,SELFTEST_DEFAULT);
