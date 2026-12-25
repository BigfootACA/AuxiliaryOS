/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dcache-test"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/dcache.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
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
