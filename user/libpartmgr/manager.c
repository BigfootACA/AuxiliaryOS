/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ipcbus.h>
#include <bootctrl.h>
#include "manager.h"

#define BLKSSZGET 0x1268U
#define BLKGETSIZE64 0x80081272U

struct partmgr_manager {
	int fd;
	char block_path[IPCBUS_PATH_MAX];
	unsigned format;
	unsigned gpt_flags;
	unsigned gpt_status;
	unsigned sector_size;
	uint64_t sectors;
	gpt *gpt;
	struct partmgr_mbr mbr;
	struct partmgr_mbr_snapshot *snapshot;
	struct partmgr_transaction *transaction;
	bool loaded;
	bool committed;
	bool block;
	bool creating;
};

static pthread_mutex_t managers_lock=PTHREAD_MUTEX_INITIALIZER;

static int manager_root(void){return geteuid()==0?0:EACCES;}

static int manager_read(void *context,uint64_t lba,void *buffer,size_t size){
	struct partmgr_manager *manager=context;
	off_t offset;
	ssize_t result;
	if(lba>INT64_MAX/size)return EOVERFLOW;
	offset=(off_t)(lba*size);
	do result=pread(manager->fd,buffer,size,offset);while(result<0&&errno==EINTR);
	return result==(ssize_t)size?0:result<0?errno:EIO;
}

static int manager_write(void *context,uint64_t lba,const void *buffer,size_t size){
	struct partmgr_manager *manager=context;
	off_t offset;
	ssize_t result;
	if(lba>INT64_MAX/size)return EOVERFLOW;
	offset=(off_t)(lba*size);
	do result=pwrite(manager->fd,buffer,size,offset);while(result<0&&errno==EINTR);
	return result==(ssize_t)size?0:result<0?errno:EIO;
}

static int manager_sync(void *context){
	return fsync(((struct partmgr_manager *)context)->fd)<0?errno:0;
}

static void manager_clear(struct partmgr_manager *manager){
	partmgr_transaction_destroy(manager->transaction);
	manager->transaction=NULL;
	partmgr_mbr_snapshot_free(manager->snapshot);
	manager->snapshot=NULL;
	gpt_free(manager->gpt);
	manager->gpt=NULL;
	manager->loaded=false;
	manager->committed=false;
	manager->creating=false;
	manager->format=0;
}

static int manager_partition_edit(struct partmgr_manager *manager,const char *action){
	ipcbus_value *request=NULL;
	ipcbus_result result={0};
	int bus=-1,error=0;
	bool have_result=false;
	if(!manager->block)return 0;
	if((bus=ipcbus_create())<0)return errno;
	if(!(request=ipcbus_value_map())){error=ENOMEM;goto out;}
	if(ipcbus_value_set(request,"disk",ipcbus_value_fd(manager->fd))<0||
	   ipcbus_value_set(request,"action",ipcbus_value_string(action))<0||
	   (manager->block_path[0]&&
	    ipcbus_value_set(request,"path",ipcbus_value_string(manager->block_path))<0)){
		error=ENOMEM;goto out;
	}
	if(ipcbus_call_method(bus,"/kernel/block","PartitionEdit",request,&result)<0){
		error=errno;goto out;
	}
	have_result=true;
	if(result.status<0)error=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)error=EIO;
out:
	if(have_result)ipcbus_result_release(bus,&result);
	ipcbus_value_free(request);
	if(bus>=0)ipcbus_destroy(bus);
	return error;
}

static int manager_reload_gpt(struct partmgr_manager *manager){
	gpt *table=NULL;
	unsigned status=0;
	int error;
	error=gpt_load_ex(manager->fd,0,manager->gpt_flags,&table,&status);
	if(error)return errno;
	manager->gpt=table;
	manager->gpt_status=status;
	manager->format=1;
	manager->loaded=true;
	return 0;
}

static int manager_mbr_geometry(struct partmgr_manager *manager,uint64_t *sectors){
	struct stat info;
	uint64_t bytes;
	if(manager->block){
		int logical;
		if(ioctl(manager->fd,BLKSSZGET,&logical)<0||ioctl(manager->fd,BLKGETSIZE64,&bytes)<0)
			return errno;
		if(logical<=0||(manager->sector_size&&manager->sector_size!=(unsigned)logical))return EINVAL;
		manager->sector_size=logical;
	}else{
		if(fstat(manager->fd,&info)<0)return errno;
		if(info.st_size<0)return EINVAL;
		bytes=info.st_size;
		if(!manager->sector_size)manager->sector_size=512;
	}
	if(manager->sector_size<512||manager->sector_size>65536||
	   (manager->sector_size&(manager->sector_size-1))||bytes%manager->sector_size||
	   bytes>INT64_MAX||bytes/manager->sector_size<2)return EINVAL;
	*sectors=bytes/manager->sector_size;
	return 0;
}

static int manager_reload_mbr(struct partmgr_manager *manager){
	int error=manager_mbr_geometry(manager,&manager->sectors);
	if(error)return error;
	error=partmgr_mbr_snapshot_read(manager_read,manager,manager->sectors,
		manager->sector_size,&manager->mbr,&manager->snapshot);
	if(error)return error;
	manager->format=2;
	manager->loaded=true;
	return 0;
}

int partmgr_manager_open(const char *device,const char *block_path,
	struct partmgr_manager **out){
	struct partmgr_manager *manager;
	struct stat info;
	size_t length;
	int fd;
	if(!out||!device)return EINVAL;
	*out=NULL;
	if(manager_root())return EACCES;
	if((fd=open(device,O_RDWR|O_CLOEXEC))<0)return errno;
	if(fstat(fd,&info)<0){int error=errno;close(fd);return error;}
	if(!S_ISBLK(info.st_mode)&&(!S_ISREG(info.st_mode)||block_path)){close(fd);return ENOTBLK;}
	if(!(manager=calloc(1,sizeof(*manager)))){int error=errno;close(fd);return error;}
	manager->fd=fd;
	manager->block=S_ISBLK(info.st_mode);
	int lock_result=flock(fd,LOCK_EX|(manager->block?0:LOCK_NB));
	if(lock_result<0){
		int error=errno;
		close(fd);
		free(manager);
		return error;
	}
	if(block_path){
		length=strlen(block_path);
		if(!length||length>=sizeof(manager->block_path)){
			partmgr_manager_close(manager);return EINVAL;
		}
		memcpy(manager->block_path,block_path,length+1);
	}
	*out=manager;
	return 0;
}

void partmgr_manager_close(struct partmgr_manager *manager){
	if(!manager)return;
	manager_clear(manager);
	flock(manager->fd,LOCK_UN);
	if(manager->fd>=0)close(manager->fd);
	free(manager);
}

int partmgr_manager_load_gpt(struct partmgr_manager *manager,unsigned flags,
	unsigned *status){
	int error;
	if(!manager||flags&~GPT_LOAD_DEGRADED)return EINVAL;
	if((error=manager_root()))return error;
	if((error=pthread_mutex_lock(&managers_lock)))return error;
	if(manager->committed){pthread_mutex_unlock(&managers_lock);return EBUSY;}
	manager_clear(manager);
	manager->gpt_flags=flags;
	error=manager_reload_gpt(manager);
	if(status)*status=error?0:manager->gpt_status;
	pthread_mutex_unlock(&managers_lock);
	return error;
}

int partmgr_manager_create_gpt_ex(struct partmgr_manager *manager,
	const uint8_t disk_guid[16],unsigned flags){
	gpt *table=NULL;
	int error;
	if(!manager||!disk_guid)return EINVAL;
	if((error=manager_root()))return error;
	if((error=pthread_mutex_lock(&managers_lock)))return error;
	if(manager->committed){pthread_mutex_unlock(&managers_lock);return EBUSY;}
	manager_clear(manager);
	if(gpt_create_ex(manager->fd,0,disk_guid,flags,&table)<0)error=errno;
	else{
		manager->gpt=table;manager->gpt_flags=0;manager->gpt_status=0;
		manager->format=1;manager->loaded=true;manager->creating=true;error=0;
	}
	pthread_mutex_unlock(&managers_lock);
	return error;
}

int partmgr_manager_create_gpt(struct partmgr_manager *manager,const uint8_t disk_guid[16]){
	return partmgr_manager_create_gpt_ex(manager,disk_guid,0);
}

int partmgr_manager_load_mbr(struct partmgr_manager *manager,unsigned sector_size){
	int error;
	if(!manager)return EINVAL;
	if((error=manager_root()))return error;
	if((error=pthread_mutex_lock(&managers_lock)))return error;
	if(manager->committed){pthread_mutex_unlock(&managers_lock);return EBUSY;}
	manager_clear(manager);
	manager->sector_size=sector_size;
	error=manager_reload_mbr(manager);
	pthread_mutex_unlock(&managers_lock);
	return error;
}

gpt *partmgr_manager_gpt(struct partmgr_manager *manager){
	return manager&&manager->format==1&&manager->loaded?manager->gpt:NULL;
}

struct partmgr_mbr *partmgr_manager_mbr(struct partmgr_manager *manager){
	return manager&&manager->format==2&&manager->loaded?&manager->mbr:NULL;
}

bool partmgr_manager_committed(const struct partmgr_manager *manager){
	return manager&&manager->committed;
}

int partmgr_manager_repair(struct partmgr_manager *manager,unsigned source){
	int error;
	if(!manager||manager->format!=1||!manager->gpt)return EINVAL;
	if((error=manager_root()))return error;
	if((error=pthread_mutex_lock(&managers_lock)))return error;
	error=gpt_repair(manager->gpt,source)<0?errno:0;
	pthread_mutex_unlock(&managers_lock);
	return error;
}

static int manager_check_entry(const gpt_entry *entry,
	const install_partition_authorization *authorization){
	install_partition_class type,unique;
	size_t length;
	if(!entry)return 0;
	length=strlen(entry->name);
	type=install_protected_partition_classify(entry->name,length,entry->type);
	unique=install_protected_partition_classify(NULL,0,entry->guid);
	if(type==INSTALL_PARTITION_ALWAYS_DENY||unique==INSTALL_PARTITION_ALWAYS_DENY)return EPERM;
	if(type==INSTALL_PARTITION_INSTALL_TARGET||unique==INSTALL_PARTITION_INSTALL_TARGET){
		size_t end=length;
		while(end&&strchr(" \t\r\n",entry->name[end-1]))end--;
		if(!authorization||!authorization->verified||
		   !install_protected_partition_authorized(entry->name,end,authorization))return EPERM;
		int slot=install_protected_partition_slot(entry->name,end);
		if(slot>=0&&(authorization->active_slot<0||authorization->active_slot==slot))return EPERM;
	}
	return 0;
}

static int manager_check_change(const gpt_entry *before,const gpt_entry *after,void *data){
	int error=manager_check_entry(before,data);
	return error?error:manager_check_entry(after,data);
}

static int manager_check_gpt(struct partmgr_manager *manager,
	const install_partition_authorization *authorization){
	if(!manager||!manager->gpt)return EINVAL;
	return gpt_foreach_change(manager->gpt,manager_check_change,
		(void *)authorization);
}

static int manager_active_slot(void){
	ipcbus_result reply={0};
	int bus=ipcbus_create(),slot=-1;
	if(bus<0)return -1;
	if(ipcbus_read_property(bus,"/kernel/boot","CommandLine",&reply)==0&&reply.status>=0){
		const char *text=ipcbus_view_string(reply.value,NULL);
		if(text)slot=bootctrl_get_current_slot(text);
	}
	ipcbus_result_release(bus,&reply);
	ipcbus_destroy(bus);
	return slot<0?-1:slot;
}

static int manager_commit(struct partmgr_manager *manager,
	const install_partition_authorization *authorization,bool dry){
	struct partmgr_transaction *transaction=NULL;
	install_partition_authorization live_authorization;
	bool claimed=false;
	int rollback=0,error;
	if(!manager||!manager->loaded)return EINVAL;
	if((error=manager_root()))return error;
	if((error=pthread_mutex_lock(&managers_lock)))return error;
	if(manager->committed){error=EBUSY;goto out;}
	if((error=manager_partition_edit(manager,"claim")))goto out;
	claimed=manager->block;
	if(manager->format==1){
		if(claimed&&authorization&&authorization->verified){
			live_authorization=*authorization;
			live_authorization.active_slot=manager_active_slot();
			authorization=&live_authorization;
		}
		error=manager_check_gpt(manager,authorization);
		if(error)goto out;
		if(dry){error=gpt_check_commit(manager->gpt)<0?errno:0;goto out;}
		if(gpt_commit(manager->gpt)<0){error=errno;goto out;}
		error=manager_partition_edit(manager,"rescan");
		if(error&&gpt_revert(manager->gpt)<0)error=EUCLEAN;
		if(!error)manager->committed=true;
		goto out;
	}
	if(manager->format!=2){error=EINVAL;goto out;}
	uint64_t sectors;
	if((error=manager_mbr_geometry(manager,&sectors)))goto out;
	if(sectors!=manager->sectors||sectors!=manager->mbr.sectors){error=ESTALE;goto out;}
	error=partmgr_mbr_stage(&manager->mbr,manager->sector_size,manager_read,
		manager_write,manager_sync,manager,&transaction);
	if(!error)error=partmgr_mbr_snapshot_watch(manager->snapshot,transaction);
	if(!error)error=dry?partmgr_transaction_check(transaction):
		partmgr_transaction_commit(transaction,&rollback);
	if(error){
		if(rollback)error=EUCLEAN;
		partmgr_transaction_destroy(transaction);
		goto out;
	}
	if(!dry){
		error=manager_partition_edit(manager,"rescan");
		if(error){
			if(partmgr_transaction_revert(transaction,&rollback)||rollback)error=EUCLEAN;
		}else{
			manager->transaction=transaction;
			transaction=NULL;
			manager->committed=true;
		}
	}
	partmgr_transaction_destroy(transaction);
out:
	if(claimed){
		int release=manager_partition_edit(manager,"release");
		if(!error&&release)error=release;
	}
	pthread_mutex_unlock(&managers_lock);
	return error;
}

int partmgr_manager_commit(struct partmgr_manager *manager){
	return manager_commit(manager,NULL,false);
}

int partmgr_manager_commit_authorized(struct partmgr_manager *manager,
	const install_partition_authorization *authorization){
	return manager_commit(manager,authorization,false);
}

int partmgr_manager_check(struct partmgr_manager *manager,
	const install_partition_authorization *authorization){
	return manager_commit(manager,authorization,true);
}

static int manager_revert(struct partmgr_manager *manager){
	bool gpt_format=manager->format==1;
	int error,rollback=0,release;
	if((error=manager_partition_edit(manager,"claim")))return error;
	if(gpt_format)error=gpt_revert(manager->gpt)<0?errno:0;
	else error=partmgr_transaction_revert(manager->transaction,&rollback);
	if(rollback)error=EUCLEAN;
	if(!error){
		error=manager_partition_edit(manager,"rescan");
		if(error){
			int restore=gpt_format?(gpt_commit(manager->gpt)<0?errno:0):
				partmgr_transaction_commit(manager->transaction,&rollback);
			if(restore||rollback)error=EUCLEAN;
		}else manager->committed=false;
	}
	release=manager_partition_edit(manager,"release");
	return error?error:release;
}

int partmgr_manager_rollback(struct partmgr_manager *manager){
	int error;
	if(!manager||!manager->loaded)return EINVAL;
	if((error=manager_root()))return error;
	if((error=pthread_mutex_lock(&managers_lock)))return error;
	if(manager->committed&&(error=manager_revert(manager)))goto out;
	if(manager->creating)manager_clear(manager),error=0;
	else if(manager->format==1){
		error=gpt_discard(manager->gpt)<0?errno:0;
		if(!error){
			gpt_free(manager->gpt);
			manager->gpt=NULL;
			manager->loaded=false;
			error=manager_reload_gpt(manager);
		}
	}else if(manager->format==2){
		partmgr_transaction_destroy(manager->transaction);
		manager->transaction=NULL;
		partmgr_mbr_snapshot_free(manager->snapshot);
		manager->snapshot=NULL;
		manager->loaded=false;
		error=manager_reload_mbr(manager);
	}else error=EINVAL;
out:
	pthread_mutex_unlock(&managers_lock);
	return error;
}

int partmgr_manager_rescan(struct partmgr_manager *manager){
	int error;
	if(!manager||!manager->loaded)return EINVAL;
	if((error=manager_root()))return error;
	if((error=pthread_mutex_lock(&managers_lock)))return error;
	error=manager_partition_edit(manager,"rescan");
	pthread_mutex_unlock(&managers_lock);
	return error;
}
