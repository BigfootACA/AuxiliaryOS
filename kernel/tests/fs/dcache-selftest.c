/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/core/fs.h"
#undef TAG
#define TAG "dcache-test"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/dcache.h>
#include<kernel/core/log.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>

static unsigned lookups,passed,failed,revalidations;
static bool remote_valid=true;
static fs_driver counted;
static int(*lookup)(file*,file**,const char*,file_flag);

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

static int counted_lookup(file*parent,file**out,const char*name,file_flag flags){
	__atomic_add_fetch(&lookups,1,__ATOMIC_RELAXED);
	char folded[FILE_NAME_MAX];
	if(counted.case_insensitive){
		strlcpy(folded,name,sizeof(folded));
		for(char*p=folded;*p;p++)if(*p>='A'&&*p<='Z')*p+='a'-'A';
		name=folded;
	}
	return lookup(parent,out,name,flags);
}

static bool revalidate(file*parent,struct inode*node,uint64_t time){
	(void)parent;(void)node;(void)time;
	revalidations++;
	return remote_valid;
}

static int remove_held(void*context){
	return file_remove(context);
}

static int rename_held(void*context){
	file*fo=context;
	return file_rename(fo,fo->parent,"held");
}

static bool blocks(task*thread){
	bool blocked=false;
	selftest_wait_loop("a change waits for the removal"){
		sched_lock_acquire();
		blocked=thread->state==TASK_SLEEP;
		sched_lock_release();
		if(blocked)break;
		task_yield();
	}
	return blocked;
}

// runs a change that meets a removal, and ends its wait with that removal or a fatal signal
static int meet_removal(int(*change)(void*),file*fo,mount_remove_guard*guard,int sig,bool*waited){
	int code=-1;
	task*thread=task_create_kernel_ex("meet-removal",change,fo,TASK_PRIORITY_DEFAULT,false);
	*waited=false;
	if(!thread||!(thread->signals=signal_state_new())||task_start(thread)){
		if(thread)task_free(thread);
		filesystem_mount_path_remove_end(guard);
		return -1;
	}
	*waited=blocks(thread);
	if(sig)signal_send(thread,sig,SI_KERNEL,0);
	if(sig!=SIGKILL){
		*waited=*waited&&blocks(thread);
		filesystem_mount_path_remove_end(guard);
	}
	if(selftest_task_join(thread,&code))code=-1;
	if(sig==SIGKILL)filesystem_mount_path_remove_end(guard);
	return code;
}

#define REMOVALS 40U
static void removal_wait(file*root){
	static mount_remove_guard guards[REMOVALS];
	static char paths[REMOVALS][16];
	file*held=NULL,*other=NULL,*now=NULL;
	bool waited,free_again=true;
	unsigned begun=0;
	if(!check(!file_create(root,&held,"held",FILE_RW,0600)&&!file_create(root,&other,"other",FILE_RW,0600),
		"create files to remove"))goto out;
	for(;begun<REMOVALS;begun++){
		snprintf(paths[begun],sizeof(paths[begun]),"/gone-%u",begun);
		if(filesystem_mount_path_remove_begin(held,paths[begun],&guards[begun]))break;
	}
	check(begun==REMOVALS,"as many removals as there are tasks run at a time");
	check(filesystem_mount_path_remove_begin(held,"/gone-7/below",&(mount_remove_guard){0})==EBUSY,
		"a task does not wait for its own");
	while(begun)filesystem_mount_path_remove_end(&guards[--begun]);
	for(unsigned i=0;i<REMOVALS;i++)free_again&=!filesystem_mount_remove_path_blocked(paths[i]);
	check(free_again,"and each of them ends");
	if(!check(!filesystem_mount_path_remove_begin(held,"/held",&guards[0]),"begin a removal"))goto out;
	check(meet_removal(remove_held,held,&guards[0],SIGKILL,&waited)==EINTR&&waited&&
		!file_lookup(root,&now,"held",FILE_READ)&&file_same_inode(now,held),
		"a killed task stops waiting for one and removes nothing");
	if(!check(!filesystem_mount_path_remove_begin(held,"/held",&guards[0]),"begin it again"))goto out;
	check(!meet_removal(rename_held,other,&guards[0],SIGUSR1,&waited)&&waited,
		"a rename over the name waits, whatever other signal comes");
	if(!check(!filesystem_mount_path_remove_begin(other,"/held",&guards[0]),"begin one of the new file"))goto out;
	check(!meet_removal(remove_held,other,&guards[0],0,&waited)&&waited,"another removal waits as well");
	check(file_remove(held)==ENOENT&&file_remove(other)==ENOENT,"and nothing is left for a third");
out:
	file_unref(now);file_unref(held);file_unref(other);
}

typedef struct target_race{
	file*root,*fresh;
	unsigned calls,changes;
	bool failed;
}target_race;

// someone else puts a new file at the target of a rename that was just checked
static void target_change(void*context){
	target_race*race=context;
	if(++race->calls>race->changes)return;
	file_unref(race->fresh);race->fresh=NULL;
	int r=file_remove_name_kernel(race->root,"race-to");
	if((r&&r!=ENOENT)||file_create(race->root,&race->fresh,"race-to",FILE_RW,0600))race->failed=true;
}

static int target_rename(file*root,target_race*race,unsigned changes,bool present,unsigned flags,bool*renamed){
	file*from=NULL,*to=NULL,*now=NULL,*left=NULL;
	*race=(target_race){.root=root,.changes=changes};
	int r=file_create(root,&from,"race-from",FILE_RW,0600);
	if(!r&&present)r=file_create(root,&to,"race-to",FILE_RW,0600);
	if(!r){
		file_rename_target_set_test_hook(target_change,race);
		r=file_rename_flags(from,root,"race-to",flags);
		file_rename_target_set_test_hook(NULL,NULL);
	}else race->failed=true;
	*renamed=!file_lookup(root,&now,"race-to",FILE_READ)&&file_same_inode(now,from);
	(void)file_lookup(root,&left,"race-from",FILE_READ);
	if(!*renamed)race->failed|=!file_same_inode(now,race->fresh)||!file_same_inode(left,from);
	else if(flags&FILE_RENAME_EXCHANGE)race->failed|=!file_same_inode(left,race->fresh);
	else race->failed|=left!=NULL;
	file_unref(race->fresh);race->fresh=NULL;
	file_unref(left);file_unref(now);file_unref(to);file_unref(from);
	(void)file_remove_name_kernel(root,"race-from");
	(void)file_remove_name_kernel(root,"race-to");
	return r;
}

/* What a rename replaces is what its checks saw, or the checks run again. */
static void rename_target(file*root){
	target_race race;
	bool renamed;
	check(!target_rename(root,&race,0,true,0,&renamed)&&renamed&&!race.failed&&race.calls==1,
		"a target nobody touches is checked once");
	check(!target_rename(root,&race,1,true,0,&renamed)&&renamed&&!race.failed&&race.calls==2,
		"a target that changed is checked again");
	check(!target_rename(root,&race,1,false,0,&renamed)&&renamed&&!race.failed&&race.calls==2,
		"and so is one that was not there before");
	check(target_rename(root,&race,1,false,FILE_RENAME_NOREPLACE,&renamed)==EEXIST&&!renamed&&!race.failed,
		"which a rename that may not replace refuses");
	check(!target_rename(root,&race,1,true,FILE_RENAME_EXCHANGE,&renamed)&&renamed&&!race.failed&&race.calls==2,
		"an exchange takes the changed target");
	check(target_rename(root,&race,UINT_MAX,true,0,&renamed)==EBUSY&&!renamed&&!race.failed,
		"a target that keeps changing is left alone in the end");
}

static int dcache_selftest(void){
	filesystem*fs=filesystem_new();
	file*root=file_new(),*anchor=NULL,*handle=NULL;
	fs_driver*tmpfs=fs_driver_lookup("tmpfs");
	passed=failed=lookups=0;
	if(!fs||!root||!tmpfs){
		filesystem_unref(fs);file_unref(root);
		return ENOMEM;
	}
	counted=*tmpfs;lookup=tmpfs->fs_open;counted.fs_open=counted_lookup;
	fs->drv=&counted;fs->anonymous=true;
	root->fs=fs;root->type=FILE_FOLDER;root->flags=FILE_RW;
	if(!check(!counted.fs_mount(fs,root),"mount counted tmpfs"))goto out;
	if(!check(!file_create(root,&anchor,"present",FILE_RW,0600),"create cached file"))goto out;
	if(!check(!file_pwrite(anchor,0,"x",1),"write the cached mapping fixture"))goto out;
	unsigned before=lookups;
	for(unsigned i=0;i<10000;i++){
		int r=file_lookup(root,&handle,"present",FILE_READ);
		if(r||!handle||handle==anchor||handle->pos){
			check(false,"independent positive lookup");goto out;
		}
		if(i==1){
			char byte=0;
			if(!check(handle->f_mapping&&
				!file_pread(handle,0,&byte,1)&&byte=='x',
				"cached tmpfs open restores its file mapping"))goto out;
		}
		handle->pos=13;file_unref(handle);handle=NULL;
	}
	check(lookups-before<=1,"10000 positive lookups call the driver at most once");
	before=lookups;
	for(unsigned i=0;i<10000;i++)if(file_lookup(root,&handle,"absent",FILE_READ)!=ENOENT){
		check(false,"negative lookup returns ENOENT");goto out;
	}
	check(lookups-before==1,"10000 negative lookups call the driver once");
	check(dcache_count(fs)>=2,"positive and negative entries reside in the cache");
	size_t target=dcache_count(NULL);
	spinlock reclaim_lock=spinlock_initiator;
	spinlock_lock(&reclaim_lock);
	size_t reclaimed=shrink_dcache_memory(target);
	spinlock_unlock(&reclaim_lock);
	check(reclaimed>=2&&!dcache_count(fs),
		"memory shrinker discards names without sleeping");
	selftest_wait_while(__atomic_load_n(&fs->cache_refs,__ATOMIC_ACQUIRE))task_yield();
	check(!__atomic_load_n(&fs->cache_refs,__ATOMIC_ACQUIRE),"deferred inode eviction releases superblock references");
	check(!file_lookup(root,&handle,"present",FILE_READ),"positive lookup survives deferred eviction");
	file_unref(handle);handle=NULL;
	check(file_lookup(root,&handle,"absent",FILE_READ)==ENOENT,"negative lookup survives deferred eviction");
	check(shrink_dcache_sb(fs,SIZE_MAX)>=2&&!dcache_count(fs),"shrinker discards cached names");
	before=lookups;
	check(file_lookup(root,&handle,"absent",FILE_READ)==ENOENT&&lookups==before+1,
		"lookup reaches the driver after reclaim");
	check(!file_create(root,&handle,"absent",FILE_RW,0600),"create invalidates a negative entry");
	file_unref(handle);handle=NULL;
	check(!file_lookup(root,&handle,"absent",FILE_READ),"created name resolves after a negative hit");
	file_unref(handle);handle=NULL;
	check(!file_rename(anchor,root,"renamed"),"rename cached inode");
	check(file_lookup(root,&handle,"present",FILE_READ)==ENOENT,"old name vanishes after rename");
	check(!file_lookup(root,&handle,"renamed",FILE_READ)&&handle->f_inode==anchor->f_inode,
		"renamed inode retains its identity");
	file_unref(handle);handle=NULL;
	check(file_lookup(root,&handle,"linked",FILE_READ)==ENOENT&&!file_link(anchor,root,"linked")&&
		!file_lookup(root,&handle,"linked",FILE_READ)&&handle->f_inode==anchor->f_inode,
		"link invalidates a negative entry and shares the inode");
	check(!file_remove(handle),"unlink the second name");
	file_unref(handle);handle=NULL;
	check(file_lookup(root,&handle,"linked",FILE_READ)==ENOENT,"the second name vanishes after unlink");
	check(!file_remove(anchor)&&file_lookup(root,&handle,"renamed",FILE_READ)==ENOENT,
		"unlink invalidates the destination");
	removal_wait(root);
	file*dir=NULL;
	check(!file_mkdir(root,&dir,"folder",0700),"create directory");
	check(!file_remove(dir),"remove empty directory");
	file_unref(dir);
	check(file_lookup(root,&handle,"folder",FILE_READ)==ENOENT,"rmdir invalidates its cached directory");
	check(file_lookup(root,&handle,"owned",FILE_READ)==ENOENT,
		"cache a negative owner-created name");
	check(!file_create_owner(root,&handle,"owned",FILE_RW,0600,0,0),
		"create an owner-assigned entry after a negative lookup");
	file_unref(handle);handle=NULL;
	check(!file_lookup(root,&handle,"owned",FILE_READ),
		"owner creation invalidates its negative dentry");
	file_unref(handle);handle=NULL;
	rename_target(root);
	dcache_invalidate(fs);counted.case_insensitive=true;
	check(file_lookup(root,&handle,"MIXED",FILE_READ)==ENOENT,"cache a folded negative name");
	check(!file_create(root,&handle,"mixed",FILE_RW,0600),"create the other case of a negative name");
	file_unref(handle);handle=NULL;
	check(!file_lookup(root,&handle,"MIXED",FILE_READ),"casefolded negative is invalidated by create");
	file_unref(handle);handle=NULL;
	dcache_invalidate(fs);counted.case_insensitive=false;
	counted.fs_d_revalidate=revalidate;remote_valid=true;revalidations=0;
	check(!file_lookup(root,&handle,"absent",FILE_READ),"populate a revalidated entry");
	file_unref(handle);handle=NULL;
	before=lookups;
	check(!file_lookup(root,&handle,"absent",FILE_READ)&&lookups==before&&revalidations,
		"valid remote entry avoids a lookup");
	file_unref(handle);handle=NULL;
	remote_valid=false;
	check(!file_lookup(root,&handle,"absent",FILE_READ)&&lookups==before+1,
		"invalid remote entry forces a lookup");
	file_unref(handle);handle=NULL;
	remote_valid=true;
	check(file_lookup(root,&handle,"remote",FILE_READ)==ENOENT,"populate remote negative");
	file*remote=NULL;
	check(!counted.fs_create(root,&remote,"remote",FILE_RW,0600),"remote creates without local invalidation");
	file_unref(remote);
	remote_valid=false;
	check(!file_lookup(root,&handle,"remote",FILE_READ),"revalidate invalidates a remote negative");
	file_unref(handle);handle=NULL;
	counted.fs_d_revalidate=NULL;
out:
	file_unref(handle);file_unref(anchor);file_unref(root);
	log_info("dcache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dcache,"dcache","inode and path caches",dcache_selftest,SELFTEST_DEFAULT);
