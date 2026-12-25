/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/writeback.h>
#include <kernel/task/task-api.h>
#include "mac-private.h"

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

int mac_vfs_test(bool enforcing)
{
	struct verdict verdict={.enforcing=enforcing,.cred=mac_task_cred(task_current())};
	if(mac_context_to_sid("system_u:system_r:test_vfs_source_t:s0",&verdict.subject))return EINVAL;
	bool valid=link_test(&verdict);
	return valid?0:EIO;
}
