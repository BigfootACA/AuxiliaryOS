/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <sys/mount.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/inode.h>
#include <kernel/mm/writeback.h>
#include <kernel/task/task-api.h>
#include "mac-private.h"
#include "../../fs/core/fs.h"

/* What the test domain lacks: refused when enforcing, let through and recorded when permissive. */
struct verdict {
	bool enforcing;
	struct mac_cred *cred;
	uint32_t subject,saved;
	uint64_t denials;
};

static void enter(struct verdict *verdict)
{
	verdict->denials=mac_denial_count();
	verdict->saved=verdict->cred->sid;
	verdict->cred->sid=verdict->subject;
}

static bool leave(struct verdict *verdict,int error,unsigned missing,const char *name)
{
	verdict->cred->sid=verdict->saved;
	unsigned denials=(unsigned)(mac_denial_count()-verdict->denials);
	bool valid=error==(verdict->enforcing?EACCES:0)&&denials==(verdict->enforcing?1:missing);
	log_info("MAC test: %s %s %s (error %d, %u denials)",verdict->enforcing?"enforcing":"permissive",
		name,valid?"PASS":"FAIL",error,denials);
	return valid;
}

static unsigned links;

static int link_count(file *source,file *parent,const char *name)
{
	(void)source;(void)parent;(void)name;
	links++;
	return 0;
}

static bool link_test(struct verdict *verdict)
{
	static fs_driver linking;
	fs_driver *tmpfs=fs_driver_lookup("tmpfs");
	filesystem *fs=filesystem_new();
	file *root=file_new(),*source=NULL;
	bool valid=false;
	if(!tmpfs||!fs||!root){
		filesystem_unref(fs);
		goto out;
	}
	linking=*tmpfs;linking.fs_link=link_count;links=0;
	fs->drv=&linking;fs->anonymous=true;
	root->fs=fs;root->type=FILE_FOLDER;root->flags=FILE_RW;
	if(linking.fs_mount(fs,root)||file_create(root,&source,"source",FILE_RW,0600))goto out;
	enter(verdict);
	int error=file_link(source,root,"name");
	valid=leave(verdict,error,1,"hard link");
	valid&=links==(verdict->enforcing?0:1);
	file_unref(source);
	(void)writeback_global_sync_scope(fs);
out:
	file_unref(root);
	return valid;
}

/* The domain may replace the target, but not rename it, which is what an exchange does to it. */
static bool exchange_test(struct verdict *verdict)
{
	file *parent=NULL,*source=NULL,*target=NULL,*now=NULL;
	bool valid=false;
	if(file_open(NULL,&parent,"/tmp",FILE_READ|FILE_DIR)||
		file_create(parent,&source,"mac-exchange",FILE_RW,0600)||
		file_create(parent,&target,"mac-context",FILE_RW,0600))goto out;
	enter(verdict);
	int error=file_rename_flags(source,parent,"mac-context",FILE_RENAME_EXCHANGE);
	valid=leave(verdict,error,1,"rename exchange");
	valid&=!file_open(parent,&now,"mac-context",FILE_PATH)&&
		file_same_inode(now,verdict->enforcing?target:source);
out:
	if(now)file_unref(now);
	if(source)file_unref(source);
	if(target)file_unref(target);
	if(parent){
		(void)file_remove_name_kernel(parent,"mac-exchange");
		(void)file_remove_name_kernel(parent,"mac-context");
		file_unref(parent);
	}
	return valid;
}

struct replacement {
	struct verdict *verdict;
	file *parent,*fresh;
	uint32_t label;
};

/* Puts a file the domain may not replace at the target, once the rename has checked the old one. */
static void replace_target(void *context)
{
	struct replacement *change=context;
	struct mac_cred *cred=change->verdict->cred;
	if(change->fresh)return;
	cred->sid=change->verdict->saved;
	cred->fscreate=change->label;
	(void)file_remove_name_kernel(change->parent,"mac-target");
	(void)file_create(change->parent,&change->fresh,"mac-target",FILE_RW,0600);
	cred->fscreate=0;
	cred->sid=change->verdict->subject;
}

static bool replace_test(struct verdict *verdict)
{
	struct replacement change={.verdict=verdict};
	file *source=NULL,*target=NULL,*now=NULL;
	bool valid=false;
	if(mac_context_to_sid("system_u:object_r:test_protected_t:s0",&change.label)||
		file_open(NULL,&change.parent,"/tmp",FILE_READ|FILE_DIR)||
		file_create(change.parent,&source,"mac-source",FILE_RW,0600)||
		file_create(change.parent,&target,"mac-target",FILE_RW,0600))goto out;
	file_rename_target_set_test_hook(replace_target,&change);
	enter(verdict);
	int error=file_rename(source,change.parent,"mac-target");
	valid=leave(verdict,error,1,"rename over a new target");
	file_rename_target_set_test_hook(NULL,NULL);
	valid&=change.fresh&&!file_open(change.parent,&now,"mac-target",FILE_PATH)&&
		file_same_inode(now,verdict->enforcing?change.fresh:source);
out:
	if(now)file_unref(now);
	if(source)file_unref(source);
	if(target)file_unref(target);
	if(change.fresh)file_unref(change.fresh);
	if(change.parent){
		(void)file_remove_name_kernel(change.parent,"mac-source");
		(void)file_remove_name_kernel(change.parent,"mac-target");
		file_unref(change.parent);
	}
	return valid;
}

static int mount_at(const char *path,int (*change)(file *at,file *other,uint64_t flags),file *other,uint64_t flags)
{
	file *at=NULL;
	int error=file_open(NULL,&at,path,FILE_PATH|FILE_DIR);
	if(!error)error=change(at,other,flags);
	if(at)file_unref(at);
	return error;
}

static int detach(file *at,file *other,uint64_t flags)
{
	(void)other;(void)flags;
	return filesystem_umount(at);
}

static bool mount_test(struct verdict *verdict)
{
	static const char from[]="/tmp/mac-mount-from",to[]="/tmp/mac-mount-to";
	file *root=NULL,*source=NULL,*target=NULL,*mounted=NULL;
	bool valid=false;
	if(file_open(NULL,&root,"/tmp",FILE_READ|FILE_DIR)||
		file_mkdir(root,&source,"mac-mount-from",0755)||file_mkdir(root,&target,"mac-mount-to",0755)||
		filesystem_mount(source,"tmpfs","mac-vfs-test",NULL,NULL))goto out;
	if(file_open(NULL,&mounted,from,FILE_PATH|FILE_DIR))goto unmount;
	enter(verdict);
	int error=filesystem_remount(mounted,MS_REMOUNT|MS_BIND|MS_NOSUID);
	valid=leave(verdict,error,1,"remount");
	// shared and slave are not supported, which only a caller let past the hook gets to hear
	static const uint64_t kinds[]={MS_SHARED,MS_SLAVE,MS_UNBINDABLE,MS_PRIVATE|MS_REMOUNT};
	for(unsigned i=0;i<4;i++){
		enter(verdict);
		error=filesystem_set_propagation(mounted,kinds[i],false);
		valid&=leave(verdict,i<2&&error==EOPNOTSUPP?0:error,2,"mount propagation");
	}
	enter(verdict);
	error=filesystem_bind(mounted,target,false);
	valid&=leave(verdict,error,2,"bind mount");
	if(!error)valid&=!mount_at(to,detach,NULL,0);
	enter(verdict);
	error=filesystem_move(mounted,target);
	valid&=leave(verdict,error,2,"mount move");
	file_unref(mounted);
	if(!error){
		valid&=!mount_at(to,detach,NULL,0);
		goto out;
	}
unmount:
	valid&=!mount_at(from,detach,NULL,0);
out:
	if(target)file_unref(target);
	if(source)file_unref(source);
	if(root){
		(void)file_remove_name_kernel(root,"mac-mount-from");
		(void)file_remove_name_kernel(root,"mac-mount-to");
		file_unref(root);
	}
	return valid;
}

/* A handle on a mount that moved away does not change the one now at its old path, which nobody checked. */
static bool stale_mount_test(void)
{
	static const char from[]="/tmp/mac-mount-from",to[]="/tmp/mac-mount-to";
	file *root=NULL,*source=NULL,*target=NULL,*moved=NULL,*now=NULL;
	bool valid=false;
	if(file_open(NULL,&root,"/tmp",FILE_READ|FILE_DIR)||
		file_mkdir(root,&source,"mac-mount-from",0755)||file_mkdir(root,&target,"mac-mount-to",0755)||
		filesystem_mount(source,"tmpfs","mac-vfs-old",NULL,NULL))goto out;
	if(file_open(NULL,&moved,from,FILE_PATH|FILE_DIR)||filesystem_move(moved,target))goto unmount;
	// the mount took over the handle it was given
	file_unref(source),source=NULL;
	if(file_open(NULL,&source,from,FILE_READ|FILE_DIR)||
		filesystem_mount(source,"tmpfs","mac-vfs-new",NULL,NULL)||
		file_open(NULL,&now,from,FILE_PATH|FILE_DIR))goto unmount;
	int remount=filesystem_remount(moved,MS_REMOUNT|MS_BIND|MS_NOSUID);
	int private=filesystem_set_propagation(moved,MS_PRIVATE,false);
	valid=remount==EBUSY&&private==EBUSY&&!(file_mount_flags(now)&MS_NOSUID);
	valid&=!filesystem_remount(now,MS_REMOUNT|MS_BIND|MS_NOSUID)&&
		!filesystem_set_propagation(now,MS_PRIVATE,false)&&(file_mount_flags(now)&MS_NOSUID);
	log_info("MAC test: stale mount handle %s (remount %d, propagation %d)",valid?"PASS":"FAIL",remount,private);
unmount:
	if(!now)log_error("MAC test: cannot set up a stale mount handle");
	if(now)file_unref(now);
	if(moved)file_unref(moved);
	(void)mount_at(from,detach,NULL,0);
	(void)mount_at(to,detach,NULL,0);
out:
	if(target)file_unref(target);
	if(source)file_unref(source);
	if(root){
		(void)file_remove_name_kernel(root,"mac-mount-from");
		(void)file_remove_name_kernel(root,"mac-mount-to");
		file_unref(root);
	}
	return valid;
}

static struct {
	fs_driver *tmpfs;
	int error;
	unsigned labels,visible;
} labelling;

static int label_probe(file *fo,const char *name,const void *value,size_t size,int flags)
{
	labelling.labels++;
	if(!mutex_trylock(&fo->fs->namespace_lock)){
		labelling.visible++;
		mutex_unlock(&fo->fs->namespace_lock);
	}
	return labelling.error?labelling.error:labelling.tmpfs->fs_setxattr(fo,name,value,size,flags);
}

static int remove_fails(file *fo)
{
	(void)fo;
	return EIO;
}

/* A new file has its label before anyone can look it up, or it is not there. */
static bool label_test(void)
{
	static fs_driver probed;
	static const char *const names[]={"file","opened","node","link"};
	filesystem *fs=filesystem_new();
	file *root=file_new();
	struct mac_cred *cred=mac_task_cred(task_current());
	uint32_t label=0,sid=0;
	bool valid=false;
	labelling=(typeof(labelling)){.tmpfs=fs_driver_lookup("tmpfs")};
	if(!labelling.tmpfs||!fs||!root||mac_context_to_sid("system_u:object_r:test_protected_t:s0",&label)){
		filesystem_unref(fs);
		goto out;
	}
	probed=*labelling.tmpfs;probed.fs_setxattr=label_probe;
	fs->drv=&probed;fs->anonymous=true;
	root->fs=fs;root->type=FILE_FOLDER;root->flags=FILE_RW;
	if(probed.fs_mount(fs,root))goto out;
	valid=true;
	for(unsigned i=0;i<8;i++){
		file *made=NULL,*found=NULL;
		const char *name=names[i%4];
		labelling.error=i<4?ENOSPC:0;
		cred->fscreate=label;
		int error=i%4==0?file_create(root,&made,name,FILE_RW,0600):
			i%4==1?file_open(root,&made,name,FILE_CREATE|FILE_RW):
			i%4==2?file_mknod(root,&made,name,FILE_PIPE,0600,0):
			file_symlink(root,&made,name,"file");
		cred->fscreate=0;
		int lookup=file_lookup(root,&found,name,FILE_PATH|FILE_NOFOLLOW);
		if(i<4)valid&=error==ENOSPC&&lookup==ENOENT;
		else valid&=!error&&!lookup&&!mac_file_sid(found,&sid)&&sid==label;
		if(found)file_unref(found);
		if(made)file_unref(made);
	}
	// the caller hears why there is no file, not why it could not be taken back
	file *stuck=NULL;
	probed.fs_remove=remove_fails;
	labelling.error=ENOSPC;
	cred->fscreate=label;
	valid&=file_create(root,&stuck,"stuck",FILE_RW,0600)==ENOSPC&&!stuck;
	cred->fscreate=0;
	probed.fs_remove=labelling.tmpfs->fs_remove;
	valid&=labelling.labels==9&&!labelling.visible;
	log_info("MAC test: label of a new file %s (%u set, %u of them in sight)",valid?"PASS":"FAIL",
		labelling.labels,labelling.visible);
	(void)writeback_global_sync_scope(fs);
out:
	file_unref(root);
	return valid;
}

int mac_vfs_test(bool enforcing)
{
	struct verdict verdict={.enforcing=enforcing,.cred=mac_task_cred(task_current())};
	if(mac_context_to_sid("system_u:system_r:test_vfs_source_t:s0",&verdict.subject))return EINVAL;
	bool valid=link_test(&verdict);
	valid&=exchange_test(&verdict);
	valid&=replace_test(&verdict);
	valid&=mount_test(&verdict);
	valid&=stale_mount_test();
	valid&=label_test();
	return valid?0:EIO;
}
