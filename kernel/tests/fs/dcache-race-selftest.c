/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dcache-race-test"
#include<kernel/fs/dcache.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<stdlib.h>
#include<errno.h>

#define CACHE_ROUNDS 300U
typedef struct cache_race{
	file*root;
	unsigned go,published,readers_done,mutations,reads,shrinks;
}cache_race;

static void await_start(cache_race*test){
	while(!__atomic_load_n(&test->go,__ATOMIC_ACQUIRE))task_yield();
}

static int mutate(void*context){
	cache_race*test=context;
	await_start(test);
	for(unsigned i=0;i<CACHE_ROUNDS;i++){
		file*fo=NULL;
		int r=file_create(test->root,&fo,"race-entry",FILE_RW,0600);
		if(!r)r=file_pwrite(fo,0,"x",1);
		if(!r){
			__atomic_store_n(&test->published,i+1,__ATOMIC_RELEASE);
			while(__atomic_load_n(&test->readers_done,__ATOMIC_ACQUIRE)<2*(i+1))
				task_yield();
		}else __atomic_store_n(&test->published,CACHE_ROUNDS,__ATOMIC_RELEASE);
		if(!r)r=file_rename(fo,test->root,"moved-entry");
		if(!r)r=file_remove(fo);
		file_unref(fo);
		if(r)return r;
		test->mutations++;
	}
	return 0;
}

static int read_paths(void*context){
	cache_race*test=context;
	int result=0;
	await_start(test);
	for(unsigned i=0;i<CACHE_ROUNDS;i++){
		while(__atomic_load_n(&test->published,__ATOMIC_ACQUIRE)<=i)task_yield();
		file*fo=NULL;
		int r=file_lookup(test->root,&fo,"race-entry",FILE_READ);
		if(!r){
			char byte=0;
			size_t done=0;
			r=file_read(fo,&byte,1,&done);
			file_unref(fo);
			if(!r&&done==1&&byte=='x')
				__atomic_add_fetch(&test->reads,1,__ATOMIC_RELAXED);
			else if(!result)result=r?:EIO;
		}else if(!result)result=r;
		__atomic_add_fetch(&test->readers_done,1,__ATOMIC_RELEASE);
	}
	return result;
}

static int reclaim_paths(void*context){
	cache_race*test=context;
	await_start(test);
	for(unsigned i=0;i<CACHE_ROUNDS;i++){
		test->shrinks+=shrink_dcache_sb(test->root->fs,1);
		task_yield();
	}
	return 0;
}

static int dcache_race_selftest(void){
	cache_race*test=zalloc(sizeof(*test));
	filesystem*sb=filesystem_new();
	file*root=file_new();
	task*workers[4]={0};
	int r=ENOMEM;
	unsigned started=0;
	if(!test||!sb||!root){filesystem_unref(sb);file_unref(root);free(test);return r;}
	sb->drv=fs_driver_lookup("tmpfs");sb->anonymous=true;
	root->fs=sb;root->type=FILE_FOLDER;root->flags=FILE_RW;test->root=root;
	if(!sb->drv){r=ENODEV;goto out;}
	if((r=sb->drv->fs_mount(sb,root)))goto out;
	for(unsigned i=0;i<4;i++){
		workers[i]=task_create_kernel_ex("cache-race",i==0?mutate:i==3?reclaim_paths:read_paths,
			test,TASK_PRIORITY_DEFAULT,false);
		if(!workers[i]){r=ENOMEM;break;}
		if((r=task_start(workers[i]))){task_free(workers[i]);workers[i]=NULL;break;}
		started++;
	}
	__atomic_store_n(&test->go,1,__ATOMIC_RELEASE);
	for(unsigned i=0;i<started;i++){
		int result=0,joined=task_join(workers[i],&result);
		if(joined)return joined;
		if(!r)r=result;
	}
	if(!r&&test->mutations!=CACHE_ROUNDS)r=EIO;
	if(!r){
		file*fo=NULL;
		if(file_lookup(root,&fo,"race-entry",FILE_READ)!=ENOENT)r=EIO;
		file_unref(fo);fo=NULL;
		if(file_lookup(root,&fo,"moved-entry",FILE_READ)!=ENOENT)r=EIO;
		file_unref(fo);
	}
out:
	log_info("dcache race self test done: %u mutations, %u reads, %u reclaimed, %u failures",
		test->mutations,test->reads,test->shrinks,r?1:0);
	file_unref(root);free(test);
	return r;
}

REGISTER_DRIVER_SELFTEST(dcache_race,"dcache-race","lookup rename unlink reclaim races",dcache_race_selftest,SELFTEST_DEFAULT);
