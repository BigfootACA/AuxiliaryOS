/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * SCSI host and command core
 */

#define TAG "scsi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/task/workqueue.h>
#include<kernel/storage/scsi.h>
#include<kernel/fs/filesystem.h>
#include"scsi-internal.h"

static spinlock hosts_lock=spinlock_initiator;
static scsi_host*hosts;
static unsigned next_host;

static void scsi_lock_for_remove(mutex*lock){
	while(mutex_trylock(lock)!=0)task_yield();
}

/*
 * An unbind takes the transport away from a working disk, so what its volumes
 * hold is written while I/O still passes. After a pulled cable this fails at
 * once and the data is discarded with the disk.
 */
static void scsi_flush_in_use(scsi_device*d){
	if(d->type!=SCSI_TYPE_DISK||(!d->disk.openers&&!blk_claimed(&d->disk)))return;
	int r=filesystem_sync_disk(&d->disk),flush=blk_flush(&d->disk);
	if(!r)r=flush;
	/* A pulled cable ends here too and is reported when the disk goes. */
	if(r&&r!=ENODEV&&r!=ENOMEDIUM)log_warn("%s: cannot write out before removal: %s",d->disk.name,strerror(r));
}

static bool scsi_disk_remove_busy(scsi_device*d){
	bool busy;
	uintn_t flags;
	if(!d)return false;
	spinlock_lock(&d->ref_lock);
	busy=d->users>1;
	spinlock_unlock(&d->ref_lock);
	if(busy||(d->type!=SCSI_TYPE_DISK&&d->type!=SCSI_TYPE_ROM))return busy;
	flags=spinlock_lock_irqsave(&d->disk.lifetime_lock);
	busy=d->disk.openers||d->disk.in_flight;
	spinlock_unlock_irqrestore(&d->disk.lifetime_lock,flags);
	return busy||blk_claimed(&d->disk);
}

void scsi_flush_host(scsi_host*h){
	scsi_device*d;
	if(unlikely(!h)||!h->registered)return;
	scsi_lock_for_remove(&h->scan_lock);
	if(h->online)for(d=h->devices;d;d=d->next)scsi_flush_in_use(d);
	mutex_unlock(&h->scan_lock);
}

scsi_host*scsi_host_alloc(const scsi_host_template*t,size_t private_size){
	scsi_host*h;
	if(unlikely(!t||!t->name||!t->queuecommand||private_size>SIZE_MAX-sizeof(*h)))EPRET(EINVAL);
	if(unlikely(!(h=zalloc(sizeof(*h)+private_size))))return NULL;
	h->template=t,h->allocated=true;
	if(private_size)h->hostdata=h+1;
	return h;
}

void scsi_host_free(scsi_host*h){
	if(unlikely(!h||!h->allocated||h->registered||h->devices))return;
	free(h);
}

int scsi_add_host(scsi_host*h,device*dev){
	scsi_host*at;
	unsigned local;
	if(unlikely(!h||!h->template||!h->template->name||!h->template->queuecommand))RET(EINVAL);
	if(unlikely(h->registered))RET(EEXIST);
	if(unlikely(h->devices))RET(EBUSY);
	if(!h->max_id)h->max_id=1;
	if(!h->max_lun)h->max_lun=1;
	if(!h->max_sectors)h->max_sectors=256;
	if(unlikely(h->max_id>SCSI_MAX_TARGETS||h->max_lun>SCSI_MAX_LUNS))RET(E2BIG);
	mutex_init(&h->lock,"scsi-host");
	mutex_init(&h->scan_lock,"scsi-scan");
	spinlock_lock(&hosts_lock);
	for(at=hosts;at;at=at->next)if(at==h){
		spinlock_unlock(&hosts_lock);
		RET(EEXIST);
	}
	for(local=0;;local++){
		bool used=false;
		for(at=hosts;at;at=at->next)
			if(at->dev==dev&&at->local_no==local){
				used=true;
				break;
			}
		if(!used)break;
	}
	h->host_no=next_host++,h->local_no=local;
	h->dev=dev,h->online=true,h->registered=true;
	h->next=hosts,hosts=h;
	spinlock_unlock(&hosts_lock);
	return 0;
}

int scsi_remove_host(scsi_host*h){
	scsi_host**at;
	scsi_device*d,*next;
	int first_error=0;
	if(unlikely(!h))RET(EINVAL);
	if(!h->registered)return 0;
	scsi_lock_for_remove(&h->scan_lock);
	/* Check all users before taking the host offline.  A failed unbind must
	 * leave mounted disks online so their filesystems can continue writing. */
	for(d=h->devices;d;d=d->next)if(scsi_disk_remove_busy(d)){
		mutex_unlock(&h->scan_lock);
		return EBUSY;
	}
	if(h->online)for(d=h->devices;d;d=d->next)scsi_flush_in_use(d);
	scsi_lock_for_remove(&h->lock);
	h->online=false;
	for(d=h->devices;d;d=d->next)d->online=false;
	mutex_unlock(&h->lock);
	/* del_disk() first unpublishes every node, then reports EBUSY until old
	* file users and requests have drained. Keep the host transport allocated
	* across that retry window. */
	for(d=h->devices;d;d=d->next){
		int r=scsi_disk_remove(d);
		if(r&&!first_error)first_error=r;
		spinlock_lock(&d->ref_lock);
		d->removing=true;
		if(d->users!=1&&!first_error)first_error=EBUSY;
		spinlock_unlock(&d->ref_lock);
	}
	if(first_error){
		mutex_unlock(&h->scan_lock);
		return first_error;
	}
	spinlock_lock(&hosts_lock);
	for(at=&hosts;*at;at=&(*at)->next)if(*at==h){
		*at=h->next;
		break;
	}
	h->next=NULL,h->registered=false;
	spinlock_unlock(&hosts_lock);
	d=h->devices,h->devices=NULL,h->device_count=0;
	mutex_unlock(&h->scan_lock);
	while(d){
		next=d->next;
		spinlock_lock(&d->ref_lock);
		WARN_ON(d->users!=1);
		d->users=0;
		spinlock_unlock(&d->ref_lock);
		free(d),d=next;
	}
	return 0;
}

// a host whose remove waits for its disks' users to go
typedef struct scsi_late_remove{
	delayed_work work;
	scsi_host*host;
	void(*release)(void*arg);
	void*arg;
	unsigned delay_ms;
}scsi_late_remove;

#define SCSI_REMOVE_RETRY_MS 100U
#define SCSI_REMOVE_RETRY_MAX_MS 3200U

static void scsi_remove_host_retry(work_struct*work){
	scsi_late_remove*late=container_of(to_delayed_work(work),scsi_late_remove,work);
	int r=scsi_remove_host(late->host);
	if(r==EBUSY){
		/* A volume left mounted keeps its disk until the user lets go. */
		late->delay_ms=MIN(late->delay_ms*2U,SCSI_REMOVE_RETRY_MAX_MS);
		(void)schedule_delayed_work(&late->work,late->delay_ms);
		return;
	}
	if(r)log_warn("removing a SCSI host later failed: %s, it is kept",strerror(r));
	else{
		scsi_host_free(late->host);
		if(late->release)late->release(late->arg);
	}
	// nothing touches a work item once its function has returned
	free(late);
}

int scsi_remove_host_later(scsi_host*host,void(*release)(void*arg),void*arg){
	scsi_late_remove*late;
	if(unlikely(!host))RET(EINVAL);
	if(unlikely(!(late=zalloc(sizeof(*late)))))RET(ENOMEM);
	INIT_DELAYED_WORK(&late->work,scsi_remove_host_retry);
	late->host=host;
	late->release=release;
	late->arg=arg;
	late->delay_ms=SCSI_REMOVE_RETRY_MS;
	(void)schedule_delayed_work(&late->work,late->delay_ms);
	return 0;
}

int scsi_remove_target(scsi_host*h,unsigned target,unsigned lun){
	scsi_device**at,*d;
	int r;
	if(unlikely(!h||target>=h->max_id||!scsi_lun_allowed(h,lun)))RET(EINVAL);
	if(unlikely((r=mutex_lock(&h->scan_lock))!=0))return r;
	if(unlikely((r=mutex_lock(&h->lock))!=0)){
		mutex_unlock(&h->scan_lock);
		return r;
	}
	for(at=&h->devices;*at;at=&(*at)->next)
		if((*at)->target==target&&(*at)->lun==lun)break;
	d=*at;
	if(!d){
		mutex_unlock(&h->lock);
		mutex_unlock(&h->scan_lock);
		return ENODEV;
	}
	mutex_unlock(&h->lock);
	if(d->online)scsi_flush_in_use(d);
	d->online=false;
	r=scsi_disk_remove(d);
	spinlock_lock(&d->ref_lock);
	d->removing=true;
	if(!r&&d->users!=1)r=EBUSY;
	spinlock_unlock(&d->ref_lock);
	if(r){
		mutex_unlock(&h->scan_lock);
		return r;
	}
	*at=d->next;
	d->next=NULL;
	if(h->device_count)h->device_count--;
	spinlock_lock(&d->ref_lock);
	d->users=0;
	spinlock_unlock(&d->ref_lock);
	mutex_unlock(&h->scan_lock);
	free(d);
	return 0;
}

scsi_device*scsi_device_lookup_locked(scsi_host*h,unsigned target,unsigned lun){
	scsi_device*d;
	if(unlikely(!h))return NULL;
	for(d=h->devices;d;d=d->next)
		if(d->target==target&&d->lun==lun)return d;
	return NULL;
}

scsi_device*scsi_device_lookup(scsi_host*h,unsigned target,unsigned lun){
	scsi_device*d;
	int r;
	if(unlikely(!h))return NULL;
	if(unlikely((r=mutex_lock(&h->scan_lock))!=0)){
		errno=r;
		return NULL;
	}
	d=scsi_device_get(scsi_device_lookup_locked(h,target,lun));
	mutex_unlock(&h->scan_lock);
	return d;
}

scsi_device*scsi_device_get(scsi_device*d){
	scsi_device*result=d;
	if(unlikely(!d))return NULL;
	spinlock_lock(&d->ref_lock);
	if(!d->users||d->removing)result=NULL;
	else d->users++;
	spinlock_unlock(&d->ref_lock);
	return result;
}

void scsi_device_put(scsi_device*d){
	if(unlikely(!d))return;
	spinlock_lock(&d->ref_lock);
	if(WARN_ON(d->users<=1)){
		spinlock_unlock(&d->ref_lock);
		return;
	}
	d->users--;
	spinlock_unlock(&d->ref_lock);
}

/*
 * A host without autosense leaves a CHECK CONDITION with no sense, and the
 * target holds it until asked: ask now, with the host lock still held so no
 * other command can clear it first.  The command keeps its own error.  The
 * 18 bytes of fixed format sense are asked for, all a target gives unasked
 * for more, since such hosts cannot end a transfer short.
 */
static void scsi_request_sense_locked(scsi_command*cmd){
	scsi_command request={0};
	request.device=cmd->device,request.cdb_len=6;
	request.timeout_ms=cmd->timeout_ms;
	request.cdb[0]=SCSI_OP_REQUEST_SENSE,request.cdb[4]=SCSI_FIXED_SENSE_SIZE;
	request.data=cmd->sense,request.data_len=SCSI_FIXED_SENSE_SIZE;
	request.direction=SCSI_DATA_FROM_DEVICE,request.resid=request.data_len;
	if(cmd->device->host->template->queuecommand(&request)||request.result||request.status!=SCSI_STATUS_GOOD){
		memzero(cmd->sense,sizeof(cmd->sense));
		return;
	}
	cmd->sense_len=request.data_len-MIN(request.resid,request.data_len);
}

static int scsi_execute_crypt_flags_timeout(
	scsi_device*d,const void*cdb,unsigned cdb_len,scsi_data_direction dir,
	void*data,size_t data_len,uint8_t*sense,const bio_crypt_ctx*crypt_ctx,
	blk_crypto_keyslot*crypt_keyslot,bool short_ok,size_t*transferred,uint32_t timeout_ms,
	scsi_result*result
){
	scsi_command cmd={0};
	bio_crypt_ctx last;
	int r;
	if(transferred)*transferred=0;
	if(unlikely(!d||!d->host||!cdb||!cdb_len||cdb_len>SCSI_MAX_CDB_SIZE))RET(EINVAL);
	if(unlikely(dir>SCSI_DATA_FROM_DEVICE||((data_len!=0)!=!!data)||(dir==SCSI_DATA_NONE&&data_len)))RET(EINVAL);
	if(crypt_ctx){
		blk_crypto_profile*profile=d->host->crypto_profile;
		unsigned unit;
		if(unlikely(!crypt_ctx->bc_key||dir==SCSI_DATA_NONE||!data_len))RET(EINVAL);
		if(unlikely(!profile||!blk_crypto_config_supported(profile,&crypt_ctx->bc_key->crypto_cfg)))RET(ENOTSUP);
		if(unlikely(profile->num_slots&&!crypt_keyslot))RET(EINVAL);
		unit=crypt_ctx->bc_key->crypto_cfg.data_unit_size;
		if(unlikely(!unit||data_len%unit))RET(EINVAL);
		last=*crypt_ctx;
		if(unlikely((r=bio_crypt_ctx_advance(&last,data_len-unit))!=0))return r;
	}else if(unlikely(crypt_keyslot))RET(EINVAL);
	if(unlikely(!d->online||!d->host->online))RET(ENODEV);
	cmd.device=d,cmd.cdb_len=cdb_len,cmd.data=data,cmd.data_len=data_len;
	cmd.direction=dir,cmd.resid=data_len,cmd.timeout_ms=timeout_ms;
	if(crypt_ctx){
		cmd.crypt_key=crypt_ctx->bc_key,cmd.crypt_keyslot=crypt_keyslot;
		memcpy(cmd.crypt_dun,crypt_ctx->bc_dun,sizeof(cmd.crypt_dun));
	}
	memcpy(cmd.cdb,cdb,cdb_len);
	memzero(cmd.sense,sizeof(cmd.sense));
	if(unlikely((r=mutex_lock(&d->host->lock))!=0))return r;
	if(unlikely(!d->host->online))r=ENODEV;
	else r=d->host->template->queuecommand(&cmd);
	if(d->host->template->mode_sense_snapshot&&
		(cmd.cdb[0]==SCSI_OP_MODE_SENSE_6||cmd.cdb[0]==SCSI_OP_MODE_SENSE_10))
		d->host->template->mode_sense_snapshot(d,&cmd);
	if(!r&&cmd.status==SCSI_STATUS_CHECK_CONDITION&&!cmd.sense_len&&cmd.cdb[0]!=SCSI_OP_REQUEST_SENSE)
		scsi_request_sense_locked(&cmd);
	mutex_unlock(&d->host->lock);
	if(!r)r=cmd.result;
	if(!r&&cmd.resid&&!(short_ok&&dir==SCSI_DATA_FROM_DEVICE&&
		(((const uint8_t*)cdb)[0]==SCSI_OP_INQUIRY||
		((const uint8_t*)cdb)[0]==SCSI_OP_MODE_SENSE_6||
		((const uint8_t*)cdb)[0]==SCSI_OP_MODE_SENSE_10||
		((const uint8_t*)cdb)[0]==SCSI_OP_MAINTENANCE_IN)))r=EIO;
	if(!r&&transferred)*transferred=data_len-MIN(cmd.resid,data_len);
	if(sense)memcpy(sense,cmd.sense,sizeof(cmd.sense));
	if(result){
		result->status=cmd.status;
		result->sense_len=cmd.sense_len;
		result->transferred=!r?data_len-MIN(cmd.resid,data_len):0;
	}
	return r;
}

int scsi_execute_crypt_flags(
	scsi_device*d,const void*cdb,unsigned cdb_len,scsi_data_direction dir,
	void*data,size_t data_len,uint8_t*sense,const bio_crypt_ctx*crypt_ctx,
	blk_crypto_keyslot*crypt_keyslot,bool short_ok,size_t*transferred
){
	return scsi_execute_crypt_flags_timeout(d,cdb,cdb_len,dir,data,data_len,sense,
		crypt_ctx,crypt_keyslot,short_ok,transferred,0,NULL);
}

int scsi_execute_crypt(
	scsi_device*d,const void*cdb,unsigned cdb_len,scsi_data_direction dir,
	void*data,size_t data_len,uint8_t*sense,const bio_crypt_ctx*crypt_ctx,
	blk_crypto_keyslot*crypt_keyslot
){
	return scsi_execute_crypt_flags(d,cdb,cdb_len,dir,data,data_len,sense,
		crypt_ctx,crypt_keyslot,false,NULL);
}

int scsi_execute(
	scsi_device*d,const void*cdb,unsigned cdb_len,scsi_data_direction dir,
	void*data,size_t data_len,uint8_t*sense
){
	return scsi_execute_crypt(d,cdb,cdb_len,dir,data,data_len,sense,NULL,NULL);
}

int scsi_execute_timeout(
	scsi_device*d,const void*cdb,unsigned cdb_len,scsi_data_direction dir,
	void*data,size_t data_len,uint8_t*sense,uint32_t timeout_ms
){
	return scsi_execute_crypt_flags_timeout(d,cdb,cdb_len,dir,data,data_len,sense,
		NULL,NULL,false,NULL,timeout_ms,NULL);
}

int scsi_execute_timeout_result(
	scsi_device*d,const void*cdb,unsigned cdb_len,scsi_data_direction dir,
	void*data,size_t data_len,uint8_t*sense,uint32_t timeout_ms,
	bool short_ok,scsi_result*result
){
	return scsi_execute_crypt_flags_timeout(d,cdb,cdb_len,dir,data,data_len,sense,
		NULL,NULL,short_ok,NULL,timeout_ms,result);
}
