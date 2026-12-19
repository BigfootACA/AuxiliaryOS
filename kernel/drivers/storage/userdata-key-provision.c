// SPDX-License-Identifier: GPL-2.0-only
#include<errno.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/crypt/crypto.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task-api.h>
#include<kernel/storage/userdata-key.h>
#include<kernel/storage/device-mapper.h>
#include"../../fs/optical/optical.h"
#include"userdata-key-private.h"

#define USERDATA_KEYS_VOLUME_MAX 4U

#ifndef __weak
#define __weak __attribute__((weak,visibility("hidden")))
#endif

typedef struct userdata_keys_binding{
	userdata_keys_volume_id identity;
	userdata_key_source*source;
	bool used;
}userdata_keys_binding;

extern int f2fs_fscrypt_key_add(struct optical_super*super,const void*raw,
	size_t raw_size,const uint8_t expected[FSCRYPT_KEY_IDENTIFIER_SIZE],
	uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]) __weak;
extern int f2fs_fscrypt_key_remove(struct optical_super*super,
	const uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]) __weak;
extern size_t dm_default_key_states(userdata_keys_dm_state*states,
	size_t count) __weak;

static userdata_keys_binding bindings[USERDATA_KEYS_VOLUME_MAX];
static mutex bindings_lock=mutex_initiator("userdata-keys");

static userdata_keys_binding*find_binding_label(struct optical_super*super){
	if(!super||!super->disk||major(super->disk->dev)!=DM_MAJOR||
		!super->disk->part_label[0])return NULL;
	for(unsigned index=0;index<USERDATA_KEYS_VOLUME_MAX;index++){
		userdata_keys_binding*binding=&bindings[index];
		if(!binding->used)continue;
		if(!strcmp(binding->identity.label,super->disk->part_label))return binding;
	}
	return NULL;
}

static bool backing_matches(const userdata_keys_f2fs_ops*ops,
	const userdata_keys_volume_id*identity,const userdata_keys_dm_state*state){
	gendisk*backing;
	bool match=false;
	if(!ops->get_backing||!ops->put_backing)return false;
	if(!(backing=ops->get_backing(identity->backing)))return false;
	if(backing->start_sector==identity->backing_start)
		match=backing->partition.scheme==BLK_PARTITION_GPT&&
			!memcmp(backing->partition.unique_guid,identity->unique_guid,
				sizeof(identity->unique_guid));
	if(match&&(state->offset>backing->capacity||
		state->length>backing->capacity-state->offset))match=false;
	ops->put_backing(backing);
	return match;
}

static int find_binding_live(struct optical_super*super,
	const userdata_keys_f2fs_ops*ops,userdata_keys_binding**out){
	userdata_keys_dm_state*states;
	size_t count;
	int r=ENOENT;
	*out=NULL;
	if(!super||!super->disk||!ops||!ops->states)return ENOTSUP;
	if(major(super->disk->dev)!=DM_MAJOR)return ENOENT;
	if(!(states=calloc(DM_DEVICES_MAX,sizeof(*states))))return ENOMEM;
	count=ops->states(states,DM_DEVICES_MAX);
	for(size_t live=0;live<count&&live<DM_DEVICES_MAX;live++){
		if(states[live].detached||strcmp(states[live].name,super->disk->name))continue;
		for(unsigned index=0;index<USERDATA_KEYS_VOLUME_MAX;index++){
			userdata_keys_binding*binding=&bindings[index];
			const userdata_keys_volume_id*identity=&binding->identity;
			if(!binding->used||strcmp(super->disk->part_label,identity->label))continue;
			if(strcmp(states[live].backing,identity->backing)||
				states[live].backing_start!=identity->backing_start||
				states[live].start!=identity->start||
				states[live].offset!=identity->offset||
				states[live].params.wrapped_key!=identity->wrapped_key||
				states[live].params.skip!=identity->skip||
				states[live].params.iv_offset!=identity->iv_offset||
				states[live].params.dun_start!=identity->dun_start||
				states[live].params.sector_size!=identity->sector_size)continue;
			if(!backing_matches(ops,identity,&states[live]))continue;
			*out=binding;
			r=0;
			goto out;
		}
	}
out:
	crypto_memzero(states,DM_DEVICES_MAX*sizeof(*states));
	free(states);
	return r;
}

static bool same_identity(const userdata_keys_volume_id*a,
	const userdata_keys_volume_id*b){
	return !strcmp(a->label,b->label)&&!strcmp(a->backing,b->backing)&&
		a->backing_start==b->backing_start&&a->start==b->start&&
		a->offset==b->offset&&a->wrapped_key==b->wrapped_key&&a->skip==b->skip&&
		a->iv_offset==b->iv_offset&&a->dun_start==b->dun_start&&
		a->sector_size==b->sector_size&&a->gpt==b->gpt&&
		!memcmp(a->unique_guid,b->unique_guid,sizeof(a->unique_guid));
}

int userdata_keys_bind_volume(struct optical_super*super,
	const userdata_keys_volume_id*identity,userdata_key_source*source){
	userdata_keys_binding*slot=NULL,*existing;
	int r=0;
	if(!super||!super->disk||major(super->disk->dev)!=DM_MAJOR||
		!super->disk->part_label[0]||!identity||!identity->label[0]||
		!identity->backing[0]||!source)return EINVAL;
	if(!memchr(identity->label,0,sizeof(identity->label))||
		!memchr(identity->backing,0,sizeof(identity->backing)))return EINVAL;
	if(strcmp(identity->label,super->disk->part_label))return EINVAL;
	static const uint8_t nil_guid[16]={0};
	if(!identity->gpt||!memcmp(identity->unique_guid,nil_guid,sizeof(nil_guid)))return EINVAL;
	if((r=mutex_lock(&bindings_lock)))return r;
	existing=find_binding_label(super);
	if(existing){
		if(existing->source!=source||!same_identity(&existing->identity,identity))r=EEXIST;
		else existing->used=true;
		goto out;
	}
	for(unsigned index=0;index<USERDATA_KEYS_VOLUME_MAX;index++)
		if(!bindings[index].used){slot=&bindings[index];break;}
	if(!slot){r=ENOSPC;goto out;}
	*slot=(userdata_keys_binding){.identity=*identity,.source=source,.used=true};
out:
	mutex_unlock(&bindings_lock);
	return r;
}

void userdata_keys_unbind_volume(struct optical_super*super){
	if(!super||!super->disk)return;
	mutex_lock_uninterruptible(&bindings_lock);
	userdata_keys_binding*binding=find_binding_label(super);
	if(binding){
		memset(binding,0,sizeof(*binding));
		log_info("userdata keys unbound from volume");
	}
	mutex_unlock(&bindings_lock);
}

int userdata_keys_provision_super_with_ops(struct optical_super*super,
	const userdata_keys_f2fs_ops*ops){
	static const userdata_key_role roles[]={USERDATA_KEY_SYSTEM_DE,USERDATA_KEY_USER_CE};
	uint8_t identifiers[2][FSCRYPT_KEY_IDENTIFIER_SIZE]={{0}};
	uint8_t added=0;
	userdata_keys_binding*binding;
	int first=0,r=0;
	if(!super||!super->disk)return EINVAL;
	if(!ops||!ops->add||!ops->remove||!ops->states||!ops->get_backing||
		!ops->put_backing)return ENOTSUP;
	if((first=mutex_lock(&bindings_lock)))return first;
	if((r=find_binding_live(super,ops,&binding)))goto out;
	if(binding->source->poisoned){r=EROFS;goto out;}
	for(unsigned index=0;index<ARRAY_SIZE(roles);index++){
		userdata_key_role role=roles[index];
		const userdata_key_material*material=NULL;
		r=userdata_key_source_acquire(binding->source,role,USERDATA_KEY_RAW,&material);
		if(r)break;
		if(!material||material->form!=USERDATA_KEY_RAW||
			material->size!=USERDATA_KEY_RAW_SIZE){
			r=EPROTO;
			userdata_key_source_forget_role(binding->source,role);
			break;
		}
		r=ops->add(super,material->bytes,material->size,NULL,identifiers[index]);
		userdata_key_source_forget_role(binding->source,role);
		if(r==EEXIST){r=0;continue;}
		if(r)break;
		added|=BIT(role);
	}
	if(!r)log_info("provisioned DE and CE keys for bound userdata volume");
out:
	if(r&&added){
		for(unsigned index=0;index<ARRAY_SIZE(roles);index++)
			if(added&BIT(roles[index])){
				int cleanup=ops->remove(super,identifiers[index]);
				if(cleanup)log_error("userdata key rollback failed: %s",
					strerror(cleanup));
			}
	}
	for(unsigned index=0;index<ARRAY_SIZE(identifiers);index++)
		crypto_memzero(identifiers[index],sizeof(identifiers[index]));
	mutex_unlock(&bindings_lock);
	return r;
}

static int f2fs_add(struct optical_super*super,const void*raw,size_t size,
	const uint8_t expected[FSCRYPT_KEY_IDENTIFIER_SIZE],
	uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]){
	if(!f2fs_fscrypt_key_add)return ENOTSUP;
	return f2fs_fscrypt_key_add(super,raw,size,expected,identifier);
}

static int f2fs_remove(struct optical_super*super,
	const uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]){
	if(!f2fs_fscrypt_key_remove)return ENOTSUP;
	return f2fs_fscrypt_key_remove(super,identifier);
}

static size_t f2fs_states(userdata_keys_dm_state*states,size_t count){
	return dm_default_key_states?dm_default_key_states(states,count):0;
}

static gendisk*f2fs_get_backing(const char*name){
	return name?blk_disk_get_by_name(name):NULL;
}

static void f2fs_put_backing(gendisk*disk){
	if(disk)blk_disk_put(disk);
}

static const userdata_keys_f2fs_ops f2fs_ops={
	.add=f2fs_add,
	.remove=f2fs_remove,
	.states=f2fs_states,
	.get_backing=f2fs_get_backing,
	.put_backing=f2fs_put_backing,
};

int userdata_keys_provision_super(struct optical_super*super){
	return userdata_keys_provision_super_with_ops(super,&f2fs_ops);
}

int userdata_keys_check_root(file*root,userdata_key_source*source){
	optical_super*super;
	userdata_keys_binding*binding;
	int r;
	if(!root||root->type!=FILE_FOLDER||(root->flags&FILE_RW)!=FILE_READ||
		!root->fs||!root->fs->drv||strcmp(root->fs->drv->name,"f2fs")||
		!(super=root->fs->userdata)||!super->root||root->ino!=super->root->ino||
		!super->disk||strcmp(super->disk->part_label,"userdata"))return EACCES;
	if((r=mutex_lock(&bindings_lock)))return r;
	r=find_binding_live(super,&f2fs_ops,&binding);
	if(!r&&binding->source!=source)r=EACCES;
	mutex_unlock(&bindings_lock);
	return r;
}

static int provision_call(ipcbus_kcall*call,void*data){
	ipcbus_view request;
	ipcbus_writer reply;
	const char*view_mountpoint;
	const void*reply_data;
	char mountpoint[FILE_PATH_MAX];
	size_t length=0,reply_size=0;
	optical_super*super;
	file*directory=NULL;
	pid_t pid;
	uid_t uid;
	int r;
	(void)data;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return -EACCES;
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	if(pid){
		task*sender=task_find_get(pid);
		bool admin;
		if(!sender)return -ESRCH;
		admin=task_capable(sender,NS_CAP_SYS_ADMIN);
		task_put(sender);
		if(!admin)return -EPERM;
	}
	request=ipcbus_kcall_request(call);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	view_mountpoint=ipcbus_view_string(ipcbus_view_get(request,"mountpoint"),&length);
	if(!view_mountpoint||!length||length>=sizeof(mountpoint)||view_mountpoint[0]!='/'||
		memchr(view_mountpoint,0,length))return -EINVAL;
	memcpy(mountpoint,view_mountpoint,length);
	mountpoint[length]=0;
	if((r=file_open(NULL,&directory,mountpoint,FILE_READ|FILE_NOFOLLOW)))return -r;
	if(!directory->fs||!directory->fs->drv||strcmp(directory->fs->drv->name,"f2fs")||
		!(super=directory->fs->userdata)){r=EINVAL;goto out;}
	if((r=userdata_keys_provision_super(super)))goto out;
	ipcbus_writer_init(&reply,NULL,0);
	ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"provisioned");ipcbus_write_int(&reply,2);
	ipcbus_write_map_end(&reply);
	r=ipcbus_writer_finish(&reply,&reply_data,&reply_size);
	if(!r)r=ipcbus_kcall_reply(call,reply_data,reply_size);
	ipcbus_writer_fini(&reply);
out:
	file_close(directory);
	log_info("userdata Provision mountpoint=%s r=%d",mountpoint,r);
	return r?-r:0;
}

static void userdata_keys_init(void){
	ipcbus_kmethod*method=NULL;
	int r=ipcbus_kmethod_create_group("/kernel/userdata","Provision",0,0,0600,
		provision_call,NULL,&method);
	if(r)log_error("userdata Provision method: %s",strerror(r));
}
REGISTER_TASK_INIT(userdata_keys_init);
