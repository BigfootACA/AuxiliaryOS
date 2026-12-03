/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <sys/types.h>
#include <stdio.h>
#include <kernel/core/kernel.h>
#include <kernel/fs/filesystem.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/mm/shmem.h>
#include "mac-private.h"

static int policy_method(ipcbus_kcall *call,void *private)
{
	struct task *task=task_current();
	if(!task||!ipcbus_kcall_mm(call)||task->mm!=ipcbus_kcall_mm(call))return -EACCES;
	int error=mac_admin("load_policy",true);
	if(error)return -error;
	size_t digest_size;
	const void *digest=ipcbus_view_blob(ipcbus_view_get(ipcbus_kcall_request(call),"digest"),&digest_size);
	if(!digest||digest_size!=32)return -EINVAL;
	struct file *input=ipcbus_kcall_file(call,ipcbus_view_get(ipcbus_kcall_request(call),"fd"));
	if(!input)return -EINVAL;
	file_read_guard *guard=NULL;
	unsigned seals=0,required=SHMEM_SEAL_SEAL|SHMEM_SEAL_GROW|SHMEM_SEAL_SHRINK;
	bool stable=input->type==FILE_NORMAL&&(input->flags&FILE_READ)&&
		!shmem_get_seals(input,&seals)&&(seals&required)==required;
	if(!stable)error=file_read_guard_acquire(input,&guard);
	size_t size=0;
	void *data=NULL;
	if(!error)error=file_get_size(input,&size);
	if(!error&&(size<80||size>MAC_POLICY_MAX_SIZE))error=E2BIG;
	if(!error&&!(data=malloc(size)))error=ENOMEM;
	if(!error)error=file_pread(input,0,data,size);
	if(!error&&memcmp((unsigned char*)data+32,digest,32))error=EBADMSG;
	if(!error)error=private?mac_validate_image(data,size):mac_load_image(data,size);
	free(data);
	file_read_guard_release(guard);
	file_unref(input);
	return -error;
}

static int boolean_method(ipcbus_kcall *call,void *private)
{
	(void)private;
	ipcbus_view request=ipcbus_kcall_request(call);
	size_t size;
	bool value;
	const char *name=ipcbus_view_string(ipcbus_view_get(request,"name"),&size);
	if(!name||!size||size>=MAC_CONTEXT_MAX||memchr(name,0,size)||
		!ipcbus_view_bool(ipcbus_view_get(request,"value"),&value))return -EINVAL;
	return -mac_change_boolean(name,value);
}

static int relabel_method(ipcbus_kcall *call,void *private)
{
	(void)private;
	struct task *task=task_current();
	file *guarded[8];
	unsigned int guarded_count = 0;
	if(!task||!ipcbus_kcall_mm(call)||task->mm!=ipcbus_kcall_mm(call))return -EACCES;
	int error=security_capable(task,NS_CAP_MAC_ADMIN);
	if(error)return -error;
	struct file *input=ipcbus_kcall_file(call,ipcbus_view_get(ipcbus_kcall_request(call),"fd"));
	if(!input)return -EINVAL;
	if(input->type==FILE_CHAR||input->type==FILE_BLOCK){error=EOPNOTSUPP;goto out;}
	char path[FILE_PATH_MAX];
	if(!file_get_path(input,path,sizeof(path))){error=EINVAL;goto out;}
	struct file *inode=input;
	for(;;){
		if (guarded_count >= ARRAY_SIZE(guarded)) {
			error = E2BIG;
			goto out;
		}
		error = file_mount_writer_get(inode);
		if (error)
			goto out;
		guarded[guarded_count++] = inode;
		if (inode->url_view || (file_mount_flags(inode) & MS_RDONLY)) {
			error = EROFS;
			goto out;
		}
		if(!inode->alias_of)break;
		inode=inode->alias_of;
	}
	if(!inode->fs||!inode->fs->drv||!inode->fs->drv->fs_setxattr){error=EOPNOTSUPP;goto out;}
	uint32_t sid;
	error=mac_file_default_sid(inode,&sid);
	if(error)goto out;
	sid=mac_match_label(5,path,sid);
	char context[MAC_CONTEXT_MAX];size_t size=sizeof(context);
	error=mac_sid_to_context(sid,context,&size);
	if(!error)error=security_inode_setxattr(inode,"security.auxlabel",context,size-1,0);
	if(!error)error=inode->fs->drv->fs_setxattr(inode,"security.auxlabel",context,size-1,0);
	if(!error)security_inode_post_setxattr(inode,"security.auxlabel");
out:
	while (guarded_count)
		file_mount_writer_put(guarded[--guarded_count]);
	file_unref(input);
	return -error;
}

static int mode_read(ipcbus_writer *writer,const ipcbus_kread *read,void *private)
{
	(void)read;(void)private;
	unsigned mode=mac_get_mode();
	return ipcbus_write_string(writer,mode==0?"disabled":mode==1?"permissive":"enforcing");
}
static int mode_review(ipcbus_kproperty *property,ipcbus_view value,
	const ipcbus_sender *sender,void *private)
{
	(void)property;(void)sender;(void)private;
	size_t size;
	const char *text=ipcbus_view_string(value,&size);
	if(!text)return -EINVAL;
	if(size==10&&!memcmp(text,"permissive",10))return -mac_set_mode(1);
	if(size==9&&!memcmp(text,"enforcing",9))return -mac_set_mode(2);
	return -EINVAL;
}
static int status_read(ipcbus_writer *writer,const ipcbus_kread *read,void *private)
{
	(void)read;
	switch((uintptr_t)private){
	case 0:{
		char serial[21];
		snprintf(serial,sizeof(serial),"%llu",(unsigned long long)mac_active_serial());
		return ipcbus_write_string(writer,serial);
	}
	case 1:return ipcbus_write_int(writer,mac_active_generation());
	case 2:return ipcbus_write_int(writer,mac_denial_count());
	default:return ipcbus_write_bool(writer,mac_policy_locked());
	}
}

static int avc_stats_read(ipcbus_writer *writer,const ipcbus_kread *read,void *private)
{
	(void)read;(void)private;
	uint64_t hits,misses;
	mac_avc_stats(&hits,&misses);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"hits");ipcbus_write_int(writer,hits);
	ipcbus_write_key(writer,"misses");ipcbus_write_int(writer,misses);
	return ipcbus_write_map_end(writer);
}

static void mac_object_init(void)
{
	ipcbus_kmethod *method;
	ipcbus_kproperty *property;
	int error=ipcbus_kmethod_create_group("/kernel/security","Load",0,0,0700,policy_method,NULL,&method);
	if(!error)error=ipcbus_kmethod_create_group("/kernel/security","Validate",0,0,0700,policy_method,(void*)1,&method);
	if(!error)error=ipcbus_kmethod_create_group("/kernel/security","SetBoolean",0,0,0700,boolean_method,NULL,&method);
	if(!error)error=ipcbus_kmethod_create_group("/kernel/security","Relabel",0,0,0700,relabel_method,NULL,&method);
	if(!error)error=ipcbus_kproperty_create_lazy("/kernel/security","Mode",IPCBUS_PROP_REVIEW,0644,mode_review,mode_read,NULL,&property);
	if(!error)error=ipcbus_kproperty_create_lazy("/kernel/security","Serial",IPCBUS_PROP_READONLY,0444,NULL,status_read,(void*)0,&property);
	if(!error)error=ipcbus_kproperty_create_lazy("/kernel/security","Generation",IPCBUS_PROP_READONLY,0444,NULL,status_read,(void*)1,&property);
	if(!error)error=ipcbus_kproperty_create_lazy("/kernel/security","Denials",IPCBUS_PROP_READONLY,0444,NULL,status_read,(void*)2,&property);
	if(!error)error=ipcbus_kproperty_create_lazy("/kernel/security","AvcStats",IPCBUS_PROP_READONLY,0444,NULL,avc_stats_read,NULL,&property);
	if(!error)error=ipcbus_kproperty_create_lazy("/kernel/security","Locked",IPCBUS_PROP_READONLY,0444,NULL,status_read,(void*)3,&property);
	PANIC_IF(error,"cannot publish MAC policy interfaces");
}
REGISTER_TASK_INIT(mac_object_init);
