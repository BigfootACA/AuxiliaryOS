/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <sys/types.h>
#include <stdio.h>
#include <kernel/task/perm.h>
#include <kernel/fs/filesystem.h>
#include "mac-private.h"
#include "../../ipc/ipcbus/ipcbus-private.h"

static uint32_t entry_sid(const struct ipcbus_entry *entry)
{
	uint32_t *sid=security_blob_get(entry->lsm_security,SECURITY_BLOB_IPCBUS_ENTRY,&mac_operations);
	return sid&&*sid?*sid:MAC_SID_BUS;
}

static uint32_t sender_sid(const struct perm_cred *sender)
{
	if(!sender)return mac_task_sid(task_current());
	uint64_t sid=security_identity_value(&sender->security,&mac_operations);
	return sid?sid:MAC_SID_UNLABELED;
}

static uint32_t name_sid(const char *path,const char *name,uint32_t parent)
{
	char full[IPCBUS_PATH_MAX+IPCBUS_NAME_MAX];
	int length=snprintf(full,sizeof(full),"%s%s%s",path,*name&&strcmp(path,"/")?"/":"",name);
	if(length<0||length>=(int)sizeof(full))return MAC_SID_UNLABELED;
	uint32_t sid=mac_match_label(1,full,MAC_NONE);
	if(sid!=MAC_NONE)return sid;
	const char *leaf=*name?name:strrchr(path,'/');
	if(!*name&&leaf)leaf++;
	int error=mac_transition(1,mac_task_sid(task_current()),parent,"ipcbus_name",leaf,&sid);
	if(error==ENOENT||error==EAGAIN)return parent;
	if(error)return MAC_SID_UNLABELED;
	return sid;
}

int mac_ipcbus_conn_alloc(struct ipcbus_conn *conn)
{
	uint32_t *sid=security_blob_get(conn->lsm_security,SECURITY_BLOB_IPCBUS_CONN,&mac_operations);
	if(sid)*sid=mac_task_sid(task_current());
	return 0;
}

int mac_ipcbus_entry_alloc(struct ipcbus_entry *entry)
{
	uint32_t *sid=security_blob_get(entry->lsm_security,SECURITY_BLOB_IPCBUS_ENTRY,&mac_operations);
	if(!sid)return EINVAL;
	*sid=mac_match_label(1,entry->key,MAC_SID_BUS);
	return 0;
}

void mac_ipcbus_entry_parent(struct ipcbus_entry *entry,struct ipcbus_entry *parent)
{
	uint32_t *sid=security_blob_get(entry->lsm_security,SECURITY_BLOB_IPCBUS_ENTRY,&mac_operations);
	if(sid)*sid=name_sid(entry->key,entry->name?:"",parent?entry_sid(parent):MAC_SID_BUS);
}

int mac_ipcbus_name_create(const char *path,const char *name,unsigned kind)
{
	char prefix[IPCBUS_PATH_MAX];
	strlcpy(prefix,path,sizeof(prefix));
	if(kind==IPCBUS_KIND_PATH&&strcmp(prefix,"/")){
		char *slash=strrchr(prefix,'/');
		if(slash==prefix)slash[1]=0;else if(slash)*slash=0;
	}
	ipcbus_entry *parent=NULL;
	uint32_t parent_sid=mac_match_label(1,prefix,MAC_SID_BUS);
	if(!ipcbus_entry_get(IPCBUS_KIND_PATH,prefix,"",false,&parent)){
		parent_sid=entry_sid(parent);ipcbus_entry_put(parent);
	}
	uint32_t sid=name_sid(path,name,parent_sid);
	return mac_check(mac_task_sid(task_current()),sid,"ipcbus_name","create");
}

int mac_ipcbus_name_policy(const char *path,uint32_t uid,int64_t gid)
{
	(void)uid;(void)gid;
	return mac_check(mac_task_sid(task_current()),mac_match_label(1,path,MAC_SID_BUS),"ipcbus_name","setattr");
}

int mac_ipcbus_method_call(const struct perm_cred *sender,struct ipcbus_entry *entry)
{
	if(!strcmp(entry->key,"/system/config/security")){
		int capability=sender?
			security_cred_capable(&sender->security,sender->caps,NS_CAP_MAC_ADMIN):
			security_capable(task_current(),NS_CAP_MAC_ADMIN);
		if(capability)return capability;
		int error=mac_check(sender_sid(sender),MAC_SID_SECURITY,"security","request_policy");
		if(error)return error;
	}
	return mac_check(sender_sid(sender),entry_sid(entry),"ipcbus_method","call");
}
int mac_ipcbus_property_read(const struct perm_cred *sender,struct ipcbus_entry *entry)
{
	return mac_check(sender_sid(sender),entry_sid(entry),"ipcbus_property","read");
}
int mac_ipcbus_property_write(const struct perm_cred *sender,struct ipcbus_entry *entry)
{
	return mac_check(sender_sid(sender),entry_sid(entry),"ipcbus_property","write");
}
int mac_ipcbus_channel_subscribe(struct ipcbus_conn *conn,struct ipcbus_entry *entry,unsigned mode)
{
	(void)conn;(void)mode;
	return mac_check(mac_task_sid(task_current()),entry_sid(entry),"ipcbus_channel","subscribe");
}
int mac_ipcbus_channel_send(struct ipcbus_entry *entry,bool kernel_sender)
{
	uint32_t sid=kernel_sender?MAC_SID_KERNEL:mac_task_sid(task_current());
	return mac_check(sid,entry_sid(entry),"ipcbus_channel","send");
}
int mac_ipcbus_monitor(struct ipcbus_conn *conn,const char *prefix,unsigned mode)
{
	(void)conn;(void)mode;
	return mac_check(mac_task_sid(task_current()),mac_match_label(1,prefix,MAC_SID_BUS),"ipcbus_name","monitor");
}
int mac_ipcbus_setperm(const struct perm_cred *sender,struct ipcbus_entry *entry)
{
	return mac_check(sender_sid(sender),entry_sid(entry),"ipcbus_name","setattr");
}
int mac_ipcbus_fd_pass(struct file *file) { return mac_file_receive(file); }
int mac_ipcbus_shm_map(struct file *file,uint64_t offset,uint64_t size,bool write)
{
	(void)offset;(void)size;return mac_file_permission(file,FILE_READ|(write?FILE_WRITE:0));
}
