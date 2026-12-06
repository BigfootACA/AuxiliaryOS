/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <sys/types.h>
#include <stdio.h>
#include <sys/mman.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/security/read-file.h>
#include <kernel/task/exec.h>
#include "mac-private.h"

static int system_check(const char *permission)
{
	return mac_check(mac_task_sid(task_current()),MAC_SID_KERNEL,"system",permission);
}
int mac_settime(void) { return system_check("settime"); }
int mac_syslog(unsigned action) { (void)action;return system_check("syslog"); }
int mac_locked_down(unsigned reason)
{
	return system_check(reason==LOCKDOWN_KEXEC?"kexec":"lockdown");
}
int mac_namespace_unshare(uintptr_t flags) { (void)flags;return system_check("namespace"); }
int mac_namespace_install(unsigned type) { (void)type;return system_check("namespace"); }
int mac_cgroup_attach(struct task *task,const void *group)
{
	(void)group;return mac_check(mac_task_sid(task_current()),mac_task_sid(task),"process","setsched");
}
int mac_task_movememory(struct task *task)
{
	return mac_check(mac_task_sid(task_current()),mac_task_sid(task),"process","setattr");
}
int mac_kernel_module_request(const char *name) { (void)name;return system_check("module_load"); }
int mac_kernel_load_data(unsigned id,const void *data,size_t size)
{
	(void)data;(void)size;
	return id==READING_POLICY?mac_admin("load_policy",true):system_check(id==READING_KEXEC_IMAGE||id==READING_KEXEC_INITRAMFS?"kexec":"module_load");
}
int mac_kernel_read_file(struct file *file,unsigned id,bool contents)
{
	(void)file;(void)contents;
	if(id==READING_POLICY)return mac_admin("load_policy",true);
	return system_check(id==READING_KEXEC_IMAGE||id==READING_KEXEC_INITRAMFS?"kexec":id==READING_FIRMWARE?"firmware_load":"module_load");
}
int mac_file_mprotect(struct mm_struct *mm,uintptr_t address,size_t length,unsigned prot)
{
	(void)mm;(void)address;(void)length;
	return prot&PROT_EXEC?mac_check(mac_task_sid(task_current()),mac_task_sid(task_current()),"process","execmem"):0;
}

int mac_devfs_node_init(struct devfs_entry *entry)
{
	uint32_t *sid=security_blob_get(devfs_security_blob(entry),SECURITY_BLOB_DEVFS,&mac_operations);
	char path[FILE_PATH_MAX];
	int n=snprintf(path,sizeof(path),"/dev/%s",devfs_entry_name(entry));
	if(n<0||n>=(int)sizeof(path))return ENAMETOOLONG;
	if(sid)*sid=mac_match_label(2,path,MAC_SID_DEVICE);
	return 0;
}
int mac_device_open(struct file *file,const struct devfs_entry *entry)
{
	uint32_t sid=MAC_SID_DEVICE;
	if(entry){
		char path[FILE_PATH_MAX];
		int n=snprintf(path,sizeof(path),"/dev/%s",devfs_entry_name(entry));
		if(n<0||n>=(int)sizeof(path))return ENAMETOOLONG;
		sid=mac_match_label(2,path,sid);
	}
	const char *class_name=file&&file->type==FILE_BLOCK?"blk_file":"chr_file";
	int error=mac_check(mac_task_sid(task_current()),sid,class_name,"open");
	struct mac_file *opened=file?security_blob_get(file->security,SECURITY_BLOB_FILE,&mac_operations):NULL;
	if(!error&&opened)opened->device=sid;
	return error;
}
int mac_device_ioctl(struct file *file,uint64_t command)
{
	return mac_file_ioctl(file,command,0);
}
