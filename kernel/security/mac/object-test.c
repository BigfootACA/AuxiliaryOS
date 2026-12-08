/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <stdio.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/shmem.h>
#include <kernel/mm/vma.h>
#include "mac-private.h"
#include "../../ipc/ipcbus/ipcbus-private.h"

static int call_refs(const char *name,file *input,const unsigned char *digest,int expected)
{
	ipcbus_entry *entry=NULL;
	int error=ipcbus_entry_get(IPCBUS_KIND_METHOD,"/kernel/security",name,false,&entry);
	if(error)return error;
	spinlock_lock(&entry->lock);
	ipcbus_method *method=ipcbus_method_get(entry->m);
	spinlock_unlock(&entry->lock);
	ipcbus_entry_put(entry);
	if(!method)return ENOENT;
	uint64_t buffer[32];
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,0);
	if(digest){ipcbus_write_key(&writer,"digest");ipcbus_write_blob(&writer,digest,32);}
	ipcbus_write_map_end(&writer);
	const void *data=NULL;size_t size=0;
	error=ipcbus_writer_finish(&writer,&data,&size);
	int before=file_ref_count(input);
	for(unsigned i=0;i<8&&!error;i++){
		ipcbus_kcall call={.req=data,.req_len=size,.files=&input,.nfiles=1,.mm=task_current()->mm};
		int32_t status=0;
		error=ipcbus_kmethod_invoke(method,&call,&status);
		int wanted=i&&!expected&&!strcmp(name,"Load")?ESTALE:expected;
		if(!error&&status!=-wanted)error=EIO;
	}
	int after=file_ref_count(input);
	log_info("MAC object refs: %s expected=%d before=%d after=%d %s",name,expected,before,after,
		!error&&before==after?"PASS":"FAIL");
	if(before!=after)error=EIO;
	ipcbus_writer_fini(&writer);
	ipcbus_method_put(method);
	return error;
}

int mac_object_test(void)
{
	struct task *task=task_current();
	struct mac_cred *cred=mac_task_cred(task),saved=*cred;
	uint8_t role=task->aux_role;
	char unit[sizeof(task->aux_role_unit)];memcpy(unit,task->aux_role_unit,sizeof(unit));
	mm_struct *old_mm=task->mm,*test_mm=old_mm?:mm_new();
	if(!test_mm)return ENOMEM;
	uint32_t sid;
	int error=mac_context_to_sid("system_u:system_r:confd_t:s0",&sid);
	if(error){if(!old_mm)mm_unref(test_mm);return error;}
	task->mm=test_mm;cred->sid=sid;task->aux_role=AUX_ROLE_SERVICE;
	strlcpy(task->aux_role_unit,"confd",sizeof(task->aux_role_unit));
	bool valid=true;
	file *input=NULL,*node=NULL,*device=NULL;
	file *relabel_mount = NULL, *relabel_file = NULL;
	file *bind_target = NULL, *bind_file = NULL;
	bool relabel_mounted = false, bind_mounted = false;
	char bind_path[FILE_PATH_MAX];
	const void *builtin=NULL;size_t size=0;
	void *data=NULL;
	error=kifs_image_file("/etc/security/policy.bin",&builtin,&size);
	if(!error&&!(data=malloc(size)))error=ENOMEM;
	if(!error)memcpy(data,builtin,size);
	if(!error)error=shmem_file_create("mac-policy-ref",size,FILE_RW,&input);
	if(!error){
		unsigned char digest[32]={1};
		valid&=!call_refs("Validate",input,digest,ETXTBSY);
		valid&=!call_refs("Load",input,digest,ETXTBSY);
		shmem_allow_sealing(input);
		error=shmem_add_seals(input,SHMEM_SEAL_SEAL|SHMEM_SEAL_GROW|SHMEM_SEAL_SHRINK);
		if(!error){
			valid&=!call_refs("Validate",input,digest,EBADMSG);
			valid&=!call_refs("Load",input,digest,EBADMSG);
		}
		for(unsigned i=0;i<8&&!error;i++){
			uint64_t serial=mac_active_serial()+1;
			for(unsigned j=0;j<8;j++)((unsigned char*)data)[16+j]=serial>>(j*8);
			error=mac_digest(data,size,(unsigned char*)data+32);
			if(!error)error=file_pwrite(input,0,data,size);
			if(!error){
				valid&=!call_refs("Validate",input,(unsigned char*)data+32,0);
				valid&=!call_refs("Load",input,(unsigned char*)data+32,0);
			}
		}
	}
	if(!error)error=file_open(NULL,&node,"/tmp/mac-relabel-refs",FILE_CREATE|FILE_RW);
	if(!error){
		valid&=!call_refs("Relabel",node,NULL,0);
		node->url_view=true;
		valid&=!call_refs("Relabel",node,NULL,EROFS);
		node->url_view=false;
		struct filesystem *fs=node->fs;
		node->fs=NULL;
		valid&=!call_refs("Relabel",node,NULL,EOPNOTSUPP);
		node->fs=fs;
	}
	if (!error) {
		error = file_mkdir(filesystem_get_root(), &relabel_mount,
			"mac-relabel-mount", 0755);
		if (!error) {
			error = filesystem_mount(relabel_mount, "tmpfs", "mac-relabel",
				NULL, NULL);
			relabel_mounted = !error;
		}
		if (!error) {
			error = file_create(relabel_mount, &relabel_file,
				"target", FILE_RW, 0644);
		}
		if (!error) {
			file_unref(relabel_file);
			relabel_file = NULL;
			error = file_open(relabel_mount, &relabel_file, "target", FILE_READ);
		}
		if (!error) {
			int writer_error;
			valid &= !call_refs("Relabel", relabel_file, NULL, 0);
			writer_error = file_mount_writer_get(relabel_file);
			valid &= writer_error == 0;
			if (!writer_error) {
				valid &= filesystem_remount(relabel_mount,
					MS_REMOUNT | MS_RDONLY) == EBUSY;
				file_mount_writer_put(relabel_file);
			}
			if (filesystem_remount(relabel_mount,
				MS_REMOUNT | MS_RDONLY) != 0) {
				error = EIO;
			} else {
				valid &= !call_refs("Relabel", relabel_file, NULL, EROFS);
				if (filesystem_remount(relabel_mount, MS_REMOUNT) != 0)
					error = EIO;
			}
		}
	}
	if (!error) {
		error = file_mkdir(filesystem_get_root(), &bind_target,
			"mac-relabel-bind", 0755);
		if (!error) {
			error = filesystem_bind(relabel_mount, bind_target, false);
			bind_mounted = !error;
		}
		if (!error && filesystem_remount(bind_target,
			MS_BIND | MS_REMOUNT | MS_RDONLY) != 0)
			error = EIO;
		if (!error) {
			if (!file_get_path(bind_target, bind_path, sizeof(bind_path)) ||
				strlcat(bind_path, "/target", sizeof(bind_path)) >=
					 sizeof(bind_path)) {
				error = ENAMETOOLONG;
			} else {
				error = file_open(NULL, &bind_file, bind_path, FILE_READ);
			}
			if (!error)
				valid &= !call_refs("Relabel", bind_file, NULL, EROFS);
		}
	}
	if(!error)error=file_open(NULL,&device,"/dev/null",FILE_RW);
	if(!error)valid&=!call_refs("Relabel",device,NULL,EOPNOTSUPP);
	if(device)file_unref(device);
	if (bind_file)
		file_unref(bind_file);
	if (bind_mounted) {
		(void)filesystem_umount(bind_target);
		bind_mounted = false;
	}
	if (bind_target) {
		(void)file_remove(bind_target);
		file_unref(bind_target);
	}
	if (relabel_file) {
		(void)file_remove(relabel_file);
		file_unref(relabel_file);
	}
	if (relabel_mounted) {
		(void)filesystem_umount(relabel_mount);
		relabel_mounted = false;
	}
	if (relabel_mount) {
		(void)file_remove(relabel_mount);
		file_unref(relabel_mount);
	}
	if(node){file_remove(node);file_unref(node);}
	if(input)file_unref(input);
	free(data);
	*cred=saved;task->aux_role=role;memcpy(task->aux_role_unit,unit,sizeof(unit));
	task->mm=old_mm;
	if(!old_mm){mm_deactivate();mm_unref(test_mm);}
	return error?:valid?0:EIO;
}
