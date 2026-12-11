/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<linux/sync_file.h>
#include<kernel/core/log.h>
#include<kernel/dma/fence.h>
#include<kernel/dma/sync-file.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;
static unsigned released;
#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: sync-file: %s",s);}}while(0)

typedef struct test_fence{
	dma_fence base;
	spinlock lock;
	uint64_t deadline;
}test_fence;

static const char*test_name(dma_fence*f){(void)f;return "sync-test";}
static void test_release(dma_fence*f){
	__atomic_add_fetch(&released,1,__ATOMIC_RELAXED);
	free(container_of(f,test_fence,base));
}
static void test_deadline(dma_fence*f,uint64_t ns){container_of(f,test_fence,base)->deadline=ns;}
static const dma_fence_ops test_ops={
	.get_driver_name=test_name,.get_timeline_name=test_name,
	.release=test_release,.set_deadline=test_deadline,
};
static dma_fence*new_fence(void){
	test_fence*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	spinlock_init(&f->lock);
	dma_fence_init(&f->base,&test_ops,&f->lock,dma_fence_context_alloc(1),1);
	return &f->base;
}
typedef struct test_callback{unsigned count;dma_fence_cb cb;}test_callback;
static void count_callback(dma_fence*f,dma_fence_cb*cb){
	(void)f;
	container_of(cb,test_callback,cb)->count++;
}

static int merge_limit_test(mm_struct*mm,uintn_t user){
	file*all=NULL;
	int r=0;
	for(unsigned i=0;i<1025;i++){
		dma_fence*f=new_fence();
		if(!f){r=ENOMEM;break;}
		file*next=sync_file_create(f);
		dma_fence_put(f);
		if(!next){r=ENOMEM;break;}
		if(!all){all=next;continue;}
		int fd=fd_install(next,0,0);
		if(fd<0){file_unref(next);r=-fd;break;}
		struct sync_merge_data merge={.fd2=fd};
		intn_t result=0;
		mm_copy_to_user(mm,user,&merge,sizeof(merge));
		r=file_ioctl(all,SYNC_IOC_MERGE,user,mm,&result);
		fd_close(fd);
		if(i==1024){
			check(r==E2BIG,"reject fan-in beyond 1024 unique pending timelines");
			if(r==E2BIG)r=0;
			break;
		}
		if(r)break;
		mm_copy_from_user(mm,&merge,user,sizeof(merge));
		file*joined=fd_get(merge.fence);
		fd_close(merge.fence);
		file_unref(all);
		all=joined;
		if(!all){r=EIO;break;}
	}
	file_unref(all);
	return r;
}

static int sync_file_selftest(void){
	task*current=task_current();
	mm_struct*old_mm=current->mm,*mm=mm_new();
	fd_table*old_files=current->files,*table=fdtable_new();
	dma_fence*a=new_fence(),*b=new_fence();
	dma_fence*c=NULL,*timeline=NULL;
	file*fa=NULL,*fb=NULL,*merged=NULL,*ordered=NULL,*older=NULL;
	const uintn_t user=0x53000000;
	intn_t result=0;
	int second=-1,joined=-1,ordered_fd=-1,r=ENOMEM;
	bool borrowed=false;
	passed=failed=0;
	if(!mm||!table||!a||!b)goto out;
	if((r=mm_map_area(mm,user,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,NULL,0)))goto out;
	current->mm=mm,current->files=table,borrowed=true;
	r=ENOMEM;
	fa=sync_file_create(a),fb=sync_file_create(b);
	if(!fa||!fb)goto out;
	check(!file_poll(fa,NULL),"pending fence is not readable");
	wait_queue*queues[1];
	uint64_t generations[1];
	poll_table poll={.queues=queues,.generations=generations,.capacity=1};
	check(!file_poll(fa,&poll)&&poll.count==1,"poll registers its wait queue before readiness check");
	test_callback callback={0};
	check(!dma_fence_add_callback(a,&callback.cb,count_callback),"register callback");
	check(dma_fence_add_callback(a,&callback.cb,count_callback)==EALREADY,"reject duplicate callback");
	check(dma_fence_remove_callback(a,&callback.cb),"remove callback before close");
	check(!dma_fence_add_callback(a,&callback.cb,count_callback),"rearm removed callback");
	timeline=new_fence(),c=new_fence();
	if(!timeline||!c)goto out;
	c->context=timeline->context,c->seqno=timeline->seqno+1;
	dma_fence_signal(c);
	older=sync_file_create(timeline);
	file*newer=sync_file_create(c);
	if(!older||!newer)goto out;
	ordered_fd=fd_install(newer,0,0);
	if(ordered_fd<0){file_unref(newer);goto out;}
	struct sync_merge_data ordered_merge={.fd2=ordered_fd,.fence=-1};
	mm_copy_to_user(mm,user,&ordered_merge,sizeof(ordered_merge));
	int ordered_result=file_ioctl(older,SYNC_IOC_MERGE,user,mm,&result);
	bool ordered_ok=!ordered_result&&!mm_copy_from_user(mm,&ordered_merge,
		user,sizeof(ordered_merge));
	check(ordered_ok,
		"merge keeps an older same-timeline fence");
	if(ordered_ok&&ordered_merge.fence>=0){
		ordered=fd_get(ordered_merge.fence);
		fd_close(ordered_merge.fence);
	}
	if(ordered){
		struct sync_file_info ordered_info={0};
		mm_copy_to_user(mm,user,&ordered_info,sizeof(ordered_info));
		check(!file_ioctl(ordered,SYNC_IOC_FILE_INFO,user,mm,&result)&&
			!mm_copy_from_user(mm,&ordered_info,user,sizeof(ordered_info))&&
			ordered_info.status==0,"a newer same-timeline signal does not signal early");
		dma_fence_signal(timeline);
		ordered_info=(struct sync_file_info){0};
		mm_copy_to_user(mm,user,&ordered_info,sizeof(ordered_info));
		check(!file_ioctl(ordered,SYNC_IOC_FILE_INFO,user,mm,&result)&&
			!mm_copy_from_user(mm,&ordered_info,user,sizeof(ordered_info))&&
			ordered_info.status==1,"the older same-timeline fence completes the merge");
	}
	fd_close(ordered_fd);
	ordered_fd=-1;
	second=fd_install(file_ref(fb),0,0);
	if(second<0){file_unref(fb);goto out;}
	struct sync_merge_data merge={.name="joined",.fd2=second};
	mm_copy_to_user(mm,user,&merge,sizeof(merge));
	r=file_ioctl(fa,SYNC_IOC_MERGE,user,mm,&result);
	mm_copy_from_user(mm,&merge,user,sizeof(merge));
	joined=merge.fence;
	check(!r&&(merged=fd_get(joined)),"MERGE publishes a descriptor");
	if(!merged)goto out;
	uint32_t merged_flags=0;
	check(!fd_get_flags(joined,&merged_flags)&&
		merged_flags&FD_CLOEXEC,"merged descriptor is CLOEXEC");
	merge=(struct sync_merge_data){.fd2=joined};
	mm_copy_to_user(mm,user,&merge,sizeof(merge));
	int dedup_result=file_ioctl(merged,SYNC_IOC_MERGE,user,mm,&result);
	mm_copy_from_user(mm,&merge,user,sizeof(merge));
	file*dedup=dedup_result?NULL:fd_get(merge.fence);
	struct sync_file_info dedup_info={0};
	mm_copy_to_user(mm,user,&dedup_info,sizeof(dedup_info));
	check(dedup&&!file_ioctl(dedup,SYNC_IOC_FILE_INFO,user,mm,&result)&&
		!mm_copy_from_user(mm,&dedup_info,user,sizeof(dedup_info))&&dedup_info.num_fences==2,
		"nested self-merge flattens and deduplicates pending contexts");
	file_unref(dedup);
	if(!dedup_result)fd_close(merge.fence);
	struct sync_file_info info={0};
	mm_copy_to_user(mm,user,&info,sizeof(info));
	check(!file_ioctl(merged,SYNC_IOC_FILE_INFO,user,mm,&result)&&
		!mm_copy_from_user(mm,&info,user,sizeof(info))&&info.num_fences==2&&info.status==0,
		"FILE_INFO counts pending leaf fences");
	struct sync_set_deadline deadline={.deadline_ns=123456789};
	mm_copy_to_user(mm,user,&deadline,sizeof(deadline));
	check(!file_ioctl(merged,SYNC_IOC_SET_DEADLINE,user,mm,&result)&&
		container_of(a,test_fence,base)->deadline==deadline.deadline_ns&&
		container_of(b,test_fence,base)->deadline==deadline.deadline_ns,"deadline reaches both producers");
	check(!dma_fence_signal(a)&&file_poll(fa,NULL)==POLLIN&&!file_poll(merged,NULL),
		"one signaled input leaves merged file pending");
	check(poll_table_sources_changed(&poll),"signal wakes registered poll sources");
	check(callback.count==1&&dma_fence_add_callback(a,&callback.cb,count_callback)==ENOENT,
		"callback runs once and late registration reports completion");
	check(!dma_fence_set_error(b,-EIO)&&!dma_fence_signal(b)&&file_poll(merged,NULL)==POLLIN,
		"error completes a fence and merged poll");
	check(dma_fence_signal(b)==EALREADY&&dma_fence_set_error(b,-EINVAL)==EALREADY,
		"completion status is immutable");
	info=(struct sync_file_info){.num_fences=2,.sync_fence_info=user+256};
	mm_copy_to_user(mm,user,&info,sizeof(info));
	struct sync_fence_info details[2]={0};
	check(!file_ioctl(merged,SYNC_IOC_FILE_INFO,user,mm,&result)&&
		!mm_copy_from_user(mm,&info,user,sizeof(info))&&info.status==-EIO&&
		!mm_copy_from_user(mm,details,user+256,sizeof(details))&&
		details[0].status==1&&details[1].status==-EIO&&details[0].timestamp_ns&&details[1].timestamp_ns,
		"FILE_INFO exports error and monotonic timestamps");
	merge=(struct sync_merge_data){.name="completed",.fd2=second};
	mm_copy_to_user(mm,user,&merge,sizeof(merge));
	r=file_ioctl(fa,SYNC_IOC_MERGE,user,mm,&result);
	mm_copy_from_user(mm,&merge,user,sizeof(merge));
	file*completed_merge=r?NULL:fd_get(merge.fence);
	struct sync_file_info completed_info={.num_fences=2,
		.sync_fence_info=user+256};
	struct sync_fence_info completed_details[2]={0};
	mm_copy_to_user(mm,user,&completed_info,sizeof(completed_info));
	check(completed_merge&&!file_ioctl(completed_merge,SYNC_IOC_FILE_INFO,
		user,mm,&result)&&!mm_copy_from_user(mm,&completed_info,user,
		sizeof(completed_info))&&completed_info.num_fences==2&&
		completed_info.status==-EIO&&!mm_copy_from_user(mm,
		completed_details,user+256,sizeof(completed_details))&&
		completed_details[0].status==1&&
		completed_details[1].status==-EIO,
		"completed merge preserves every child and the worst error");
	if(!r)fd_close(merge.fence);
	file_unref(completed_merge);
	info.flags=1;
	mm_copy_to_user(mm,user,&info,sizeof(info));
	check(file_ioctl(merged,SYNC_IOC_FILE_INFO,user,mm,&result)==EINVAL,"reject unknown info flags");
	check(file_ioctl(merged,SYNC_IOC_FILE_INFO,0,mm,&result)==EFAULT,"reject invalid user pointer");
	check(file_ioctl(merged,0,user,mm,&result)==ENOTTY,"reject unknown ioctl");
	check(!merge_limit_test(mm,user),"bounded repeated merges release all leaf references");
	size_t count=fd_count();
	int available=fd_reserve(0);
	if(available>=0)fd_unreserve(available);
	merge=(struct sync_merge_data){.fd2=second};
	mm_copy_to_user(mm,user,&merge,sizeof(merge));
	mm_protect_area(mm,user,PAGE_SIZE,PROT_READ);
	check(file_ioctl(fa,SYNC_IOC_MERGE,user,mm,&result)==EFAULT&&fd_count()==count,
		"failed result copy does not publish or leak a descriptor");
	int after=fd_reserve(0);
	check(after>=0&&after==available,"failed result copy releases reserved slot");
	if(after>=0)fd_unreserve(after);
	r=0;
out:
	if(ordered_fd>=0)fd_close(ordered_fd);
	file_unref(ordered),file_unref(older);
	file_unref(merged),file_unref(fa),file_unref(fb);
	if(borrowed)current->mm=old_mm,current->files=old_files;
	if(table)fdtable_unref(table);
	if(mm)mm_unref(mm);
	dma_fence_put(a),dma_fence_put(b),dma_fence_put(c),dma_fence_put(timeline);
	if(r){failed++;log_error("FAIL: sync-file fixture: %d",r);}
	log_info("sync-file self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(sync_file,"sync-file","DMA fence and Linux sync_file ABI",sync_file_selftest,SELFTEST_DEFAULT);

static int sync_file_linux_selftest(void){
	dma_fence*a=new_fence(),*b=new_fence();
	file*fa=NULL,*fb=NULL,*console=NULL;
	task*child=NULL;
	int r=ENOMEM,code=-1;
	if(!a||!b)goto out;
	dma_fence_signal(a);
	dma_fence_set_error(b,-EIO);
	dma_fence_signal(b);
	fa=sync_file_create(a),fb=sync_file_create(b);
	if(!fa||!fb)goto out;
	if((r=file_open_retry(NULL,&console,"/dev/console",FILE_WRITE)))goto out;
	char*argv[]={"/usr/bin/linux-static-sync-file",NULL};
	child=user_task_create_format_args("linux-sync-file",argv[0],argv,NULL,"elf",NULL,NULL);
	if(!child){r=errno?:ENOMEM;goto out;}
	if((r=user_task_set_stdio(child,fa,fb,console)))goto out;
	if((r=task_start(child)))goto out;
	r=selftest_task_join(child,&code);
	child=NULL;
	if(!r&&code)r=EIO;
out:
	if(child)user_task_discard(child);
	file_unref(fa),file_unref(fb),file_unref(console);
	dma_fence_put(a),dma_fence_put(b);
	return r;
}

REGISTER_DRIVER_SELFTEST(sync_file_linux,"sync-file-linux","system Linux headers and libc sync_file ABI",
	sync_file_linux_selftest,SELFTEST_EXPLICIT);

typedef struct race_fixture{
	completion start,done;
	dma_fence*fence;
}race_fixture;

static int signal_worker(void*opaque){
	race_fixture*fixture=opaque;
	for(;;){
		int r=wait_for_completion(&fixture->start);
		if(r)return r;
		dma_fence*f=fixture->fence;
		if(!f)return 0;
		dma_fence_signal(f);
		complete(&fixture->done);
	}
}

static int sync_file_race_selftest(void){
	race_fixture fixture={0};
	completion_init(&fixture.start,"sync-start");
	completion_init(&fixture.done,"sync-done");
	task*worker=task_create_kernel_ex("sync-signal",signal_worker,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return ENOMEM;
	int r=task_start(worker),code=-1;
	if(r){task_free(worker);return r;}
	unsigned iterations=0;
	for(;iterations<256;iterations++){
		unsigned before=__atomic_load_n(&released,__ATOMIC_RELAXED);
		dma_fence*f=new_fence();
		if(!f){r=ENOMEM;break;}
		file*fo=sync_file_create(f);
		if(!fo){dma_fence_put(f);r=ENOMEM;break;}
		fixture.fence=f;
		complete(&fixture.start);
		file_unref(fo);
		r=selftest_wait_completion(&fixture.done);
		if(!r&&dma_fence_get_status(f)!=1)r=EIO;
		dma_fence_put(f);
		if(__atomic_load_n(&released,__ATOMIC_RELAXED)!=before+1)r=EIO;
		if(r)break;
	}
	fixture.fence=NULL;
	complete(&fixture.start);
	int joined=selftest_task_join(worker,&code);
	if(!r)r=joined?:code;
	log_info("sync-file close/signal race: %u passed, %u failed",iterations,r?1U:0U);
	return r;
}

REGISTER_DRIVER_SELFTEST(sync_file_race,"sync-file-race","concurrent callback removal and completion",
	sync_file_race_selftest,SELFTEST_DEFAULT);
