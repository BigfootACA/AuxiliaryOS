/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ext4.h"
#include<kernel/core/initdata.h>
#include<kernel/fs/dcache.h>
#include<kernel/crypt/crypto.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task-api.h>

static ext_super*crypt_super(file*fo){
	if(!fo||!fo->fs||fo->fs->drv!=&ext4_driver)return NULL;
	return ext_file_super(fo);
}

int ext_fscrypt_add_key(file*fo,const void*raw,size_t size,const uint8_t*expected,uint8_t*id){
	ext_super*sb=crypt_super(fo);
	int r;
	if(!sb||!(sb->incompat&EXT_INCOMPAT_ENCRYPT))return ENOTSUP;
	mutex_lock_uninterruptible(&sb->lock);
	r=ext_check_media(sb);
	if(!r)r=fscrypt_keyring_add(&sb->keys,raw,size,expected,id);
	mutex_unlock(&sb->lock);
	return r;
}

int ext_fscrypt_remove_key(file*fo,const uint8_t id[16]){
	ext_super*sb=crypt_super(fo);
	int r;
	if(!sb||!(sb->incompat&EXT_INCOMPAT_ENCRYPT))return ENOTSUP;
	mutex_lock_uninterruptible(&sb->lock);
	r=fscrypt_keyring_remove(&sb->keys,id);
	mutex_unlock(&sb->lock);
	if(!r){
		if((r=dcache_mutation_begin(sb->fs))==0)
			dcache_mutation_end(sb->fs);
	}
	return r;
}

int ext_fscrypt_set_policy(file*fo,const fscrypt_policy_info*policy){
	ext_super*sb=crypt_super(fo);
	ext_node*node=ext_file_node(fo);
	int r;
	if(!policy)return EINVAL;
	if(!sb)return ENOTSUP;
	if(!ext_node_is_dir(node))return ENOTDIR;
	mutex_lock_uninterruptible(&sb->lock);
	if(node->flags&EXT_ENCRYPT_FL)
		r=fscrypt_policies_equal(&node->crypt.policy,policy)?0:EEXIST;
	else if(sb->read_only)r=EROFS;
	else if(!(r=ext_dir_empty(node))&&!(r=ext_quota_check_ids(sb,node->uid,node->gid,node->projid))&&
		!(r=ext_txn_begin(sb))){
		r=ext_crypt_set_policy(node,policy,NULL);
		if(!r){
			/* The block count and quota of a context kept in its own block. */
			r=ext_inode_sync(node);
			if(r)ext_crypt_forget_nonce(node);
		}
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	return r;
}

static int get_directory(ipcbus_kcall*call,ipcbus_view request,file**out){
	pid_t pid;
	uid_t uid;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return EPERM;
	if(pid){
		task*t=task_find_get(pid);
		if(!t)return ESRCH;
		bool admin=task_capable(t,NS_CAP_SYS_ADMIN);
		task_put(t);
		if(!admin)return EPERM;
	}
	file*fo=ipcbus_kcall_file(call,ipcbus_view_get(request,"directory"));
	if(!fo)return EBADF;
	if(!crypt_super(fo)||fo->type!=FILE_FOLDER||fo->url_view){
		file_unref(fo);
		return ENOTSUP;
	}
	*out=fo;
	return 0;
}

static int reply(ipcbus_kcall*call,const uint8_t*identifier){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	if(identifier)ipcbus_write_blob(&w,identifier,FSCRYPT_KEY_IDENTIFIER_SIZE);
	else ipcbus_write_null(&w);
	int r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r;
}

static int add_key(ipcbus_kcall*call,void*unused){
	ipcbus_view request=ipcbus_kcall_request(call),expect;
	file*dir=NULL,*key=NULL;
	uint8_t raw[65],identifier[16];
	const void*expected=NULL;
	size_t size;
	int r=get_directory(call,request,&dir);
	(void)unused;
	if(r)return -r;
	expect=ipcbus_view_get(request,"identifier");
	if(expect.at){
		expected=ipcbus_view_blob(expect,&size);
		if(!expected||size!=sizeof(identifier)){r=EINVAL;goto out;}
	}
	key=ipcbus_kcall_file(call,ipcbus_view_get(request,"key"));
	if(!key){r=EBADF;goto out;}
	if(key->type!=FILE_NORMAL||!(key->flags&FILE_READ)){r=EINVAL;goto out;}
	r=file_read_at(key,0,raw,sizeof(raw),&size);
	if(!r)r=ext_fscrypt_add_key(dir,raw,size,expected,identifier);
	crypto_memzero(raw,sizeof(raw));
	if(!r)r=reply(call,identifier);
out:
	if(key)file_unref(key);
	file_unref(dir);
	return -r;
}

static int remove_key(ipcbus_kcall*call,void*unused){
	ipcbus_view request=ipcbus_kcall_request(call);
	file*dir=NULL;
	size_t size;
	int r=get_directory(call,request,&dir);
	(void)unused;
	if(r)return -r;
	const void*id=ipcbus_view_blob(ipcbus_view_get(request,"identifier"),&size);
	r=id&&size==16?ext_fscrypt_remove_key(dir,id):EINVAL;
	file_unref(dir);
	if(!r)r=reply(call,NULL);
	return -r;
}

static int set_policy(ipcbus_kcall*call,void*unused){
	ipcbus_view request=ipcbus_kcall_request(call);
	file*dir=NULL;
	size_t size;
	fscrypt_policy_info policy;
	int r=get_directory(call,request,&dir);
	(void)unused;
	if(r)return -r;
	const void*wire=ipcbus_view_blob(ipcbus_view_get(request,"policy"),&size);
	r=wire?fscrypt_policy_decode(wire,size,&policy):EINVAL;
	if(!r)r=ext_fscrypt_set_policy(dir,&policy);
	file_unref(dir);
	if(!r)r=reply(call,NULL);
	return -r;
}

static const kobject_bus_method methods[]={
	{.name="AddKey",.call=add_key,.mode=0500,.group=0},
	{.name="RemoveKey",.call=remove_key,.mode=0500,.group=0},
	{.name="SetPolicy",.call=set_policy,.mode=0500,.group=0},
};

static const kobject_bus_desc desc={.methods=methods,.nmethods=ARRAY_SIZE(methods)};

static void init_fscrypt_control(void){
	kobject_bus*bus;
	int r=kobject_bus_register("/kernel/fscrypt",&desc,NULL,&bus);
	if(r)log_error("fscrypt control: %d",r);
}
REGISTER_TASK_INIT(init_fscrypt_control);
