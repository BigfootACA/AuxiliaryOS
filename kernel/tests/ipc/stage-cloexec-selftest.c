/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/fd.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/syscall.h>
#include<kernel/tests/selftest.h>

static int staged_descriptor(ipcbus_kcall*call,void*opaque){
	ipcbus_writer writer;
	file*files[]={opaque};
	const void*data;
	size_t length;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_fd(&writer,0);
	int r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kcall_reply_stage(call,data,length,files,1);
	if(!r)ipcbus_kcall_reply_commit(call);
	ipcbus_writer_fini(&writer);
	return r?-r:0;
}

static int stage_cloexec_selftest(void){
	task*caller=task_current();
	mm_struct*original_mm=caller->mm,*mm=mm_new();
	fd_table*original_files=caller->files,*table=fdtable_new();
	ipcbus_kmethod*method=NULL;
	file*fo=eventfd_file_new(0);
	const uintn_t base=0x52000000;
	const char path[]="/ktest/stage-cloexec",name[]="Open";
	unsigned int passed=0,failed=0;
	bool borrowed=false;
	int bus=-1,r=ENOMEM;
	if(!mm||!table||!fo)goto out;
	if((r=mm_map_area(mm,base,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,NULL,0)))goto out;
	if((r=mm_zero_user(mm,base,2*PAGE_SIZE)))goto out;
	if((r=mm_copy_to_user(mm,base,path,sizeof(path)))||
		(r=mm_copy_to_user(mm,base+128,name,sizeof(name))))goto out;
	if((r=ipcbus_kmethod_create(path,name,staged_descriptor,fo,&method)))goto out;
	caller->mm=mm;
	caller->files=table;
	borrowed=true;
	bus=(int)syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
	if(bus<0){r=-bus;goto out;}
	for(unsigned int cloexec=0;cloexec<2;cloexec++){
		struct ipcbus_call_args args={
			.path=base,.name=base+128,.reply=base+512,.reply_cap=256,
			.reply_fds=base+1024,.reply_fds_cap=1,
			.flags=cloexec?IPCBUS_CLOEXEC:0,
		};
		int32_t received=-1;
		if((r=mm_copy_to_user(mm,base+256,&args,sizeof(args)))||
			(r=mm_copy_to_user(mm,base+1024,&received,sizeof(received))))break;
		intn_t result=syscall_dispatch(SYS_ipcbus_call,
			(uintn_t)bus,base+256,0,0,0,0);
		bool good=result>=0&&!mm_copy_from_user(mm,&received,base+1024,sizeof(received));
		spinlock_lock(&table->lock);
		good=good&&received>=0&&received<FD_MAX&&table->fds[received].f==fo&&
			!!(table->fds[received].flags&FD_CLOEXEC)==!!cloexec;
		spinlock_unlock(&table->lock);
		if(good)passed++;
		else{
			failed++;
			log_error("FAIL: staged reply preserves caller CLOEXEC=%u",cloexec);
		}
		if(received>=0)fd_close(received);
	}
out:
	if(borrowed){
		if(bus>=0)fd_close(bus);
		caller->mm=original_mm;
		caller->files=original_files;
	}
	if(method)ipcbus_kmethod_destroy(method);
	if(table)fdtable_unref(table);
	if(fo)file_unref(fo);
	if(mm)mm_unref(mm);
	if(r||!passed){failed++;log_error("FAIL: staged reply fixture (%d)",r);}
	log_info("staged CLOEXEC self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(stage_cloexec,"stage-cloexec","staged descriptor flags",stage_cloexec_selftest,SELFTEST_DEFAULT);
