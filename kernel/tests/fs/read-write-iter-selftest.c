/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rw-iter-test"
#include"../fixtures/fs-iter-count.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/task/signal.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/uio.h>
#include<kernel/mm/writeback.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define ADDRESS 0x2800000
#define VECTOR (ADDRESS+2*1024*1024)
#define LENGTH (1024*1024)
static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

static void clear_pending(void){
	signal_state*s=task_current()->signals;
	spinlock_lock(&s->lock);
	s->pending=0;
	spinlock_unlock(&s->lock);
}

static intn_t io(unsigned nr,int fd,uintn_t buffer,size_t count,off_t offset){
#if WORD_SIZE==4
	if(nr==SYS_pread64)nr=180;
	if(nr==SYS_pwrite64)nr=181;
	return syscall_dispatch(nr,fd,buffer,count,0,(uint32_t)offset,(uint64_t)offset>>32);
#else
	return syscall_dispatch(nr,fd,buffer,count,offset,0,0);
#endif
}

static void offset_checks(mm_struct*mm,file*fo,int fd,fs_iter_count*state){
	file_flag flags=fo->flags;
	off_t original=fo->pos;
	for(unsigned positioned=0;positioned<2;positioned++)for(unsigned append=0;append<2;append++)
	for(unsigned write=0;write<2;write++)for(unsigned vector=0;vector<2;vector++)for(unsigned large=0;large<2;large++){
		size_t length=large?2*PAGE_SIZE:1,first=MIN(length,PAGE_SIZE),before=0,after=0;
		off_t offset=large?INT64_MAX-PAGE_SIZE:INT64_MAX;
		struct iovec vec[]={{(void*)ADDRESS,first},{(void*)(ADDRESS+first),length-first}};
		if(mm_write_user(mm,VECTOR,vec,sizeof(vec))||file_get_size(fo,&before)){
			check(false,"prepare offset overflow request");goto done;
		}
		fo->flags=append?flags|FILE_APPEND:flags&~FILE_APPEND;
		fo->pos=positioned?37:offset;
		off_t saved=fo->pos;
		if(state)state->reads=state->writes=0;
		unsigned nr=positioned?
			(vector?(write?SYS_pwritev:SYS_preadv):(write?SYS_pwrite64:SYS_pread64)):
			(vector?(write?SYS_writev:SYS_readv):(write?SYS_write:SYS_read));
		intn_t result=io(nr,fd,vector?VECTOR:ADDRESS,vector?2:length,offset);
		bool unchanged=!file_get_size(fo,&after)&&before==after;
		char description[128];
		snprintf(description,sizeof(description),"%s overflow: positioned=%u append=%u write=%u vector=%u large=%u",
			fo->fs->drv->name,positioned,append,write,vector,large);
		check(result==-EINVAL&&fo->pos==saved&&unchanged&&(!state||(!state->reads&&!state->writes)),description);
	}
	fo->flags=flags&~FILE_APPEND;
	fo->pos=37;
	check(io(SYS_pread64,fd,ADDRESS,1,INT64_MAX-1)==0&&fo->pos==37,
		"read ending at INT64_MAX remains a valid EOF request");
done:
	fo->flags=flags;
	fo->pos=original;
}

static void append_checks(mm_struct*mm,file*fo,int fd,fs_iter_count*state){
	file_flag flags=fo->flags;
	off_t original=fo->pos;
	fo->flags|=FILE_APPEND;
	for(unsigned vector=0;vector<2;vector++)for(unsigned kind=0;kind<4;kind++){
		if(!state&&kind==1)continue;
		if(state){state->size=3;state->zero_write=kind==1;state->writes=0;}
		else if(file_truncate(fo,3)){check(false,"prepare append file size");goto done;}
		fo->pos=1;
		size_t length=kind==2?0:kind==3?2*PAGE_SIZE:1;
		uintn_t buffer=kind==0?ADDRESS+LENGTH:kind==3?ADDRESS+LENGTH-PAGE_SIZE:ADDRESS;
		size_t first=MIN(length,PAGE_SIZE),size=0;
		struct iovec vec[]={{(void*)buffer,first},{(void*)(buffer+first),length-first}};
		if(mm_write_user(mm,VECTOR,vec,sizeof(vec))){check(false,"prepare append vector");goto done;}
		intn_t result=io(vector?SYS_writev:SYS_write,fd,vector?VECTOR:buffer,vector?2:length,0);
		intn_t expected=kind==0?-EFAULT:kind==3?(intn_t)PAGE_SIZE:0;
		off_t ending=kind==3?3+PAGE_SIZE:1;
		size_t extent=kind==3?3+PAGE_SIZE:3;
		char description[128];
		snprintf(description,sizeof(description),"%s append %s vector=%u preserves or commits only transferred bytes",
			fo->fs->drv->name,kind==0?"EFAULT":kind==1?"zero callback":kind==2?"zero length":"partial EFAULT",vector);
		check(result==expected&&fo->pos==ending&&!file_get_size(fo,&size)&&size==extent&&
			(kind!=1||state->writes==1),description);
	}
done:
	if(state)state->zero_write=false;
	fo->flags=flags;
	fo->pos=original;
}

static void count_tests(mm_struct*mm,bool native){
	fs_iter_count state={.size=LENGTH,.capacity=LENGTH+PAGE_SIZE};
	file*fo=NULL;
	int fd=-1;
	char sample[32];
	state.data=malloc(state.capacity);
	if(!check(state.data!=NULL,"allocate fixture contents"))return;
	for(size_t n=0;n<state.capacity;n++)state.data[n]=(char)(n*13+7);
	if(!check((fo=fs_iter_count_file(&state,native))!=NULL,"create counting filesystem"))goto done;
	fd=fd_install(file_ref(fo),0,0);
	if(!check(fd>=0,"install counting file descriptor"))goto done;
	check(io(SYS_read,fd,ADDRESS,LENGTH,0)==LENGTH,"read one MiB through the syscall");
	check(state.reads==(native?1:LENGTH/PAGE_SIZE),"driver calls: native one, bounce one per page");
	check(fo->pos==LENGTH,"read advances the shared position exactly once");
	check(!mm_copy_from_user(mm,sample,ADDRESS+LENGTH-32,32)&&
		!memcmp(sample,state.data+LENGTH-32,32),"large read reaches the final bytes");
	struct iovec vec[]={{(void*)ADDRESS,17},{NULL,0},{(void*)(ADDRESS+17),LENGTH-17}};
	check(!mm_write_user(mm,VECTOR,vec,sizeof(vec)),"import multi-segment vector metadata");
	fo->pos=0;state.reads=0;
	check(io(SYS_readv,fd,VECTOR,3,0)==LENGTH,"readv consumes the complete vector");
	check(state.reads==(native?1:LENGTH/PAGE_SIZE),"readv dispatches the vector as one iterator");
	fo->pos=0;state.writes=0;
	check(io(SYS_writev,fd,VECTOR,3,0)==LENGTH,"writev consumes the complete vector");
	check(state.writes==(native?1:LENGTH/PAGE_SIZE),"writev dispatches the vector as one iterator");
	fo->pos=31;state.reads=0;
	check(io(SYS_pread64,fd,ADDRESS,97,9)==97&&fo->pos==31,"pread preserves the description offset");
	check(io(SYS_pwrite64,fd,ADDRESS,97,9)==97&&fo->pos==31,"pwrite preserves the description offset");
	check(io(SYS_preadv,fd,VECTOR,3,0)==LENGTH&&fo->pos==31,"preadv preserves the description offset");
	check(io(SYS_pwritev,fd,VECTOR,3,0)==LENGTH&&fo->pos==31,"pwritev preserves the description offset");
	fo->pos=0;state.short_limit=37;state.reads=0;
	check(io(SYS_read,fd,ADDRESS,LENGTH,0)==37&&fo->pos==37&&state.reads==1,
		"a short read stops without a second driver call");
	fo->pos=0;state.writes=0;
	check(io(SYS_write,fd,ADDRESS,LENGTH,0)==37&&fo->pos==37&&state.writes==1,
		"a short write stops without consuming the suffix");
	state.short_limit=0;fo->pos=0;
	check(io(SYS_read,fd,ADDRESS+LENGTH-PAGE_SIZE,2*PAGE_SIZE,0)==PAGE_SIZE&&fo->pos==PAGE_SIZE,
		"EFAULT after progress returns bytes and commits only their offset");
	check(io(SYS_read,fd,ADDRESS+LENGTH,PAGE_SIZE,0)==-EFAULT&&fo->pos==PAGE_SIZE,
		"EFAULT before progress leaves the file position unchanged");
	fo->pos=0;
	check(io(SYS_write,fd,ADDRESS+LENGTH-PAGE_SIZE,2*PAGE_SIZE,0)==PAGE_SIZE&&fo->pos==PAGE_SIZE,
		"partial write EFAULT commits the accessible prefix");
	state.size=23;fo->pos=0;fo->flags|=FILE_APPEND;
	check(io(SYS_writev,fd,VECTOR,3,0)==LENGTH&&fo->pos==23+LENGTH&&state.size==23+LENGTH,
		"O_APPEND places the entire vector at EOF");
	fo->pos=7;state.size=23;
	check(io(SYS_pwrite64,fd,ADDRESS,13,0)==13&&fo->pos==7&&state.size==36,
		"Linux pwrite with O_APPEND appends without changing file position");
	fo->flags&=~FILE_APPEND;fo->pos=0;state.size=LENGTH;state.interrupt=true;
	check(io(SYS_read,fd,ADDRESS,LENGTH,0)==LENGTH&&fo->pos==LENGTH,
		"SIGUSR1 after progress does not shorten a regular file read");
	fo->pos=0;
	check(io(SYS_read,fd,ADDRESS,LENGTH,0)==LENGTH&&fo->pos==LENGTH,
		"pending SIGUSR1 does not interrupt a regular file read");
	clear_pending();
	fo->pos=0;
	check(io(SYS_write,fd,ADDRESS,LENGTH,0)==LENGTH&&fo->pos==LENGTH,
		"SIGUSR1 after progress does not shorten a regular file write");
	fo->pos=0;
	check(io(SYS_write,fd,ADDRESS,LENGTH,0)==LENGTH&&fo->pos==LENGTH,
		"pending SIGUSR1 does not interrupt a regular file write");
	clear_pending();
	state.interrupt=false;
	if(!native){
		state.stationary=true;fo->pos=0;
		check(io(SYS_write,fd,ADDRESS,32,0)==32&&io(SYS_write,fd,ADDRESS,32,0)==32&&!fo->pos,
			"legacy command writes preserve the callback's stationary position");
		check(io(SYS_read,fd,ADDRESS+LENGTH-PAGE_SIZE,2*PAGE_SIZE,0)==PAGE_SIZE&&!fo->pos,
			"partial user copy also preserves a stationary legacy read position");
		state.stationary=false;
	}
	vec[0]=(struct iovec){(void*)ADDRESS,32};
	vec[1]=(struct iovec){(void*)(ADDRESS+LENGTH),32};
	check(!mm_write_user(mm,VECTOR,vec,2*sizeof(*vec)),"prepare faulting vector");
	fo->pos=0;
	check(io(SYS_readv,fd,VECTOR,2,0)==32&&fo->pos==32,"readv stops at the faulting segment");
	fo->pos=0;
	check(io(SYS_writev,fd,VECTOR,2,0)==32&&fo->pos==32,"writev stops at the faulting segment");
	fo->pos=0;state.reads=0;
	check(io(SYS_readv,fd,VECTOR+PAGE_SIZE-sizeof(*vec),2,0)==-EFAULT&&!state.reads&&!fo->pos,
		"invalid vector metadata is rejected before driver dispatch");
	vec[0]=(struct iovec){(void*)ADDRESS,(size_t)INTN_MAX};
	vec[1]=(struct iovec){(void*)ADDRESS,1};
	(void)mm_write_user(mm,VECTOR,vec,2*sizeof(*vec));
	check(io(SYS_writev,fd,VECTOR,2,0)==-EINVAL,"vector length sum cannot overflow ssize_t");
	offset_checks(mm,fo,fd,&state);
	append_checks(mm,fo,fd,&state);
done:
	if(fd>=0)fd_close(fd);
	if(fo&&fo->fs)(void)writeback_global_sync_scope(fo->fs);
	if(fo)file_unref(fo);
	free(state.data);
}

static unsigned synced,synced_locked;

static int sync_probe(file*fo,off_t start,off_t end,bool datasync){
	(void)start;(void)end;(void)datasync;
	synced++;
	if(mutex_trylock(&fo->pos_lock))synced_locked++;
	else mutex_unlock(&fo->pos_lock);
	return 0;
}

// others may use the handle while a synchronous write waits for the device
static void sync_tests(file*fo,int fd){
	static fs_driver probed;
	fs_driver*drv=fo->fs->drv;
	file_flag flags=fo->flags;
	probed=*drv;probed.fs_fsync=sync_probe;
	synced=synced_locked=0;
	fo->fs->drv=&probed;fo->flags|=FILE_SYNC;fo->pos=0;
	intn_t wrote=io(SYS_write,fd,ADDRESS,PAGE_SIZE,0);
	fo->flags=flags;fo->fs->drv=drv;
	if(!check(wrote==PAGE_SIZE&&synced,"a synchronous write reaches the device")||
		!check(!synced_locked,"and waits for it without the position lock"))
		log_info("wrote %ld, %u syncs, %u of them locked",(long)wrote,synced,synced_locked);
}

static void tmpfs_tests(mm_struct*mm){
	file*fo=NULL;
	int fd=-1;
	if(!check(!file_open(NULL,&fo,"/tmp/rw-iter-selftest",FILE_CREATE|FILE_RW),"create native tmpfs file"))return;
	fd=fd_install(file_ref(fo),0,0);
	if(!check(fd>=0,"install tmpfs descriptor"))goto done;
	check(io(SYS_write,fd,ADDRESS,LENGTH,0)==LENGTH,"tmpfs accepts a one MiB user iterator");
	check(io(SYS_pread64,fd,ADDRESS,LENGTH,0)==LENGTH&&fo->pos==LENGTH,"tmpfs reads a positioned iterator");
	check(!signal_send(task_current(),SIGUSR1,SI_KERNEL,0),"post nonfatal signal before tmpfs I/O");
	fo->pos=0;
	check(io(SYS_read,fd,ADDRESS,LENGTH,0)==LENGTH&&fo->pos==LENGTH,
		"pending SIGUSR1 does not interrupt native tmpfs reads");
	fo->pos=0;
	check(io(SYS_write,fd,ADDRESS,LENGTH,0)==LENGTH&&fo->pos==LENGTH,
		"pending SIGUSR1 does not interrupt native tmpfs writes");
	clear_pending();
	fo->pos=0;
	check(io(SYS_read,fd,ADDRESS+LENGTH-PAGE_SIZE,2*PAGE_SIZE,0)==PAGE_SIZE&&fo->pos==PAGE_SIZE,
		"tmpfs partial EFAULT advances only copied bytes");
	size_t size=0;
	check(!file_truncate(fo,0),"truncate the native tmpfs file");
	fo->pos=0;
	check(io(SYS_write,fd,ADDRESS+LENGTH-PAGE_SIZE,2*PAGE_SIZE,0)==PAGE_SIZE&&
		!file_get_size(fo,&size)&&size==PAGE_SIZE,"tmpfs partial write extends by copied bytes");
	fo->pos=3*PAGE_SIZE;
	check(io(SYS_write,fd,ADDRESS+LENGTH,PAGE_SIZE,0)==-EFAULT&&
		!file_get_size(fo,&size)&&size==PAGE_SIZE,"failed tmpfs write cannot extend a hole");
	offset_checks(mm,fo,fd,NULL);
	append_checks(mm,fo,fd,NULL);
	sync_tests(fo,fd);
done:
	if(fd>=0)fd_close(fd);
	if(fo&&fo->fs)(void)writeback_global_sync_scope(fo->fs);
	(void)file_remove(fo);
	file_unref(fo);
}

static int selftest(void){
	passed=failed=0;
	task*t=task_current();
	mm_struct*mm=mm_new(),*saved_mm=t->mm;
	fd_table*files=fdtable_new(),*saved_files=t->files;
	signal_state*signals=signal_state_new(),*saved_signals=t->signals;
	if(!check(mm&&files&&signals,"allocate isolated syscall state"))goto done;
	t->mm=mm;t->files=files;t->signals=signals;
	if(check(!mm_map_area(mm,ADDRESS,LENGTH,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_map_area(mm,VECTOR,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),
		"map user data and vector metadata with an inaccessible suffix")){
		count_tests(mm,true);
		count_tests(mm,false);
		tmpfs_tests(mm);
	}
	t->mm=saved_mm;t->files=saved_files;t->signals=saved_signals;
done:
	if(mm)mm_unref(mm);
	if(files)fdtable_unref(files);
	if(signals)signal_state_free(signals);
	log_info("read write iterator self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(read_write_iter,"read-write-iter","Filesystem iterator syscall dispatch",selftest,SELFTEST_DEFAULT);
