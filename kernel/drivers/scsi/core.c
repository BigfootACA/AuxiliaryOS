/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * SCSI host and command core
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/spinlock.h>
#include<kernel/scsi.h>
#include"scsi-internal.h"

static spinlock hosts_lock=spinlock_initiator;
static scsi_host*hosts;
static unsigned next_host;

static void scsi_lock_for_remove(mutex*lock){
	while(mutex_trylock(lock)!=0)task_yield();
}

scsi_host*scsi_host_alloc(const scsi_host_template*t,size_t private_size){
	scsi_host*h;
	if(unlikely(!t||!t->name||!t->queuecommand||
		private_size>SIZE_MAX-sizeof(*h)))EPRET(EINVAL);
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
	if(unlikely(!h||!h->template||!h->template->name||
		!h->template->queuecommand))RET(EINVAL);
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
	h->host_no=next_host++,h->dev=dev,h->online=true,h->registered=true;
	h->next=hosts,hosts=h;
	spinlock_unlock(&hosts_lock);
	return 0;
}

void scsi_remove_host(scsi_host*h){
	scsi_host**at;
	if(unlikely(!h||!h->registered))return;
	scsi_lock_for_remove(&h->scan_lock);
	scsi_lock_for_remove(&h->lock);
	h->online=false;
	for(scsi_device*d=h->devices;d;d=d->next)scsi_disk_offline(d);
	mutex_unlock(&h->lock);
	spinlock_lock(&hosts_lock);
	for(at=&hosts;*at;at=&(*at)->next)if(*at==h){
		*at=h->next;
		break;
	}
	h->next=NULL,h->registered=false;
	spinlock_unlock(&hosts_lock);
	mutex_unlock(&h->scan_lock);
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
	d=scsi_device_lookup_locked(h,target,lun);
	mutex_unlock(&h->scan_lock);
	return d;
}

int scsi_execute(scsi_device*d,const void*cdb,unsigned cdb_len,
	scsi_data_direction dir,void*data,size_t data_len,uint8_t*sense
){
	scsi_command cmd={0};
	int r;
	if(unlikely(!d||!d->host||!cdb||!cdb_len||cdb_len>SCSI_MAX_CDB_SIZE))RET(EINVAL);
	if(unlikely(dir>SCSI_DATA_FROM_DEVICE||((data_len!=0)!=!!data)||
		(dir==SCSI_DATA_NONE&&data_len)))RET(EINVAL);
	if(unlikely(!d->online||!d->host->online))RET(ENODEV);
	cmd.device=d,cmd.cdb_len=cdb_len,cmd.data=data,cmd.data_len=data_len;
	cmd.direction=dir,cmd.resid=data_len;
	memcpy(cmd.cdb,cdb,cdb_len);
	memzero(cmd.sense,sizeof(cmd.sense));
	if(unlikely((r=mutex_lock(&d->host->lock))!=0))return r;
	if(unlikely(!d->host->online))r=ENODEV;
	else r=d->host->template->queuecommand(&cmd);
	mutex_unlock(&d->host->lock);
	if(!r)r=cmd.result;
	if(!r&&cmd.resid)r=EIO;
	if(sense)memcpy(sense,cmd.sense,sizeof(cmd.sense));
	return r;
}
