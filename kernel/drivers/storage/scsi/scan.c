/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * SCSI target discovery
 */

#define TAG "scsi-scan"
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
#include<kernel/core/log.h>
#include<kernel/storage/scsi.h>
#include"scsi-internal.h"

#define SCSI_SCAN_READY_RETRIES 5U
#define SCSI_SENSE_KEY_NOT_READY 0x02U
#define SCSI_SENSE_KEY_UNIT_ATTENTION 0x06U

static bool scsi_scan_decode_sense(const uint8_t*sense,unsigned*key,unsigned*asc){
	unsigned response=sense[0]&0x7fU;
	if(response==0x70U||response==0x71U){
		*key=sense[2]&0x0fU;
		*asc=sense[12];
		return true;
	}
	if(response==0x72U||response==0x73U){
		*key=sense[1]&0x0fU;
		*asc=sense[2];
		return true;
	}
	return false;
}

static bool scsi_scan_retry_sense(const uint8_t*sense){
	unsigned key,asc;
	if(!scsi_scan_decode_sense(sense,&key,&asc))return false;
	return key==SCSI_SENSE_KEY_UNIT_ATTENTION||(key==SCSI_SENSE_KEY_NOT_READY&&asc==0x04U);
}

static int scsi_scan_test_unit_ready(scsi_device*d){
	uint8_t cdb[6]={SCSI_OP_TEST_UNIT_READY},sense[SCSI_SENSE_SIZE];
	int r=EIO;
	for(unsigned attempt=0;attempt<SCSI_SCAN_READY_RETRIES;attempt++){
		memzero(sense,sizeof(sense));
		r=scsi_execute(d,cdb,sizeof(cdb),SCSI_DATA_NONE,NULL,0,sense);
		if(!r||!scsi_scan_retry_sense(sense))return r;
		if(attempt+1U<SCSI_SCAN_READY_RETRIES)usleep(1000U<<attempt);
	}
	return r;
}

/* INQUIRY text is space padded, though some devices (UFS among them) pad with
 * NUL; neither the padding nor any other unprintable byte belongs in a name. */
static void inquiry_string(char*out,size_t out_size,const uint8_t*in,size_t length){
	size_t start=0,end=length,n=0;
	while(start<length&&(in[start]==' '||!in[start]))start++;
	while(end>start&&(in[end-1]==' '||!in[end-1]))end--;
	for(size_t i=start;i<end&&n<out_size-1;i++)
		if(in[i]>=0x20&&in[i]<0x7f)out[n++]=(char)in[i];
	out[n]=0;
}

int scsi_scan_target(scsi_host*h,unsigned target,unsigned lun,scsi_device**out){
	uint8_t inquiry[36];
	scsi_device probe={.host=h,.target=target,.lun=lun,.online=true},*d;
	uint64_t capacity;
	uint32_t sector_size;
	int r;
	if(out)*out=NULL;
	if(unlikely(!h||target>=h->max_id||lun>=h->max_lun))RET(EINVAL);
	if(unlikely((r=mutex_lock(&h->scan_lock))!=0))return r;
	if(unlikely(!h->registered||!h->online)){
		r=ENODEV;
		goto done;
	}
	if((d=scsi_device_lookup_locked(h,target,lun))){
		if(out&&unlikely(!(*out=scsi_device_get(d))))r=ENODEV;
		else r=0;
		goto done;
	}
	memzero(inquiry,sizeof(inquiry));
	if(unlikely((r=scsi_inquiry(&probe,inquiry,sizeof(inquiry)))!=0))goto done;
	if((inquiry[0]&0xe0)==0x60||(inquiry[0]&0x1f)==SCSI_TYPE_NO_DEVICE){
		r=ENODEV;
		goto done;
	}
	if(unlikely(!(d=zalloc(sizeof(*d))))){
		r=ENOMEM;
		goto done;
	}
	d->host=h,d->target=target,d->lun=lun,d->online=true,d->users=1;
	spinlock_init(&d->ref_lock);
	d->type=inquiry[0]&0x1f,d->removable=!!(inquiry[1]&0x80);
	inquiry_string(d->vendor,sizeof(d->vendor),inquiry+8,8);
	inquiry_string(d->model,sizeof(d->model),inquiry+16,16);
	inquiry_string(d->revision,sizeof(d->revision),inquiry+32,4);
	if(d->type==SCSI_TYPE_DISK||d->type==SCSI_TYPE_ROM){
		if(unlikely((r=scsi_scan_test_unit_ready(d))!=0))goto fail;
		if(unlikely((r=scsi_read_capacity(d,&capacity,&sector_size))!=0))goto fail;
		if(unlikely(!capacity||sector_size<BLOCK_SECTOR_SIZE||sector_size%BLOCK_SECTOR_SIZE||capacity>UINT64_MAX/(sector_size/BLOCK_SECTOR_SIZE))){
			r=EOVERFLOW;
			goto fail;
		}
		d->logical_blocks=capacity,d->sector_size=sector_size;
		d->write_protected=d->type==SCSI_TYPE_ROM;
		if(unlikely((r=scsi_disk_add(d))!=0))goto fail;
	}
	d->next=h->devices,h->devices=d,h->device_count++;
	if(out)*out=scsi_device_get(d);
	log_info("scsi%u:%u:%u: %s %s %s type %u",h->host_no,target,lun,d->vendor,d->model,d->revision,d->type);
	r=0;
	goto done;
fail:
	free(d);
	done:
	mutex_unlock(&h->scan_lock);
	return r;
}

int scsi_scan_host(scsi_host*h){
	int first=0;
	if(unlikely(!h||!h->registered||!h->online))RET(EINVAL);
	for(unsigned target=0;target<h->max_id;target++)
		for(unsigned lun=0;lun<h->max_lun;lun++){
			int r=scsi_scan_target(h,target,lun,NULL);
			if(r==ENODEV||r==ENOMEDIUM||r==EAGAIN)continue;
			if(r&&r!=EEXIST&&!first)first=r;
		}
	return first;
}

int scsi_rescan_target(scsi_host*h,unsigned target,unsigned lun){
	uint64_t capacity,ratio;
	uint32_t sector_size;
	scsi_device*d;
	int r;
	if(unlikely(!h||target>=h->max_id||lun>=h->max_lun))RET(EINVAL);
	if(unlikely((r=mutex_lock(&h->scan_lock))!=0))return r;
	d=scsi_device_lookup_locked(h,target,lun);
	if(unlikely(!d||!d->online||!h->online)){
		r=ENODEV;
		goto done;
	}
	if(d->type!=SCSI_TYPE_DISK&&d->type!=SCSI_TYPE_ROM){
		r=0;
		goto done;
	}
	if((r=scsi_read_capacity(d,&capacity,&sector_size))!=0)goto done;
	if(unlikely(!capacity||sector_size<BLOCK_SECTOR_SIZE||sector_size%BLOCK_SECTOR_SIZE)){
		r=EOVERFLOW;
		goto done;
	}
	ratio=sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(capacity>UINT64_MAX/ratio)){
		r=EOVERFLOW;
		goto done;
	}
	d->logical_blocks=capacity;
	d->sector_size=sector_size;
	d->disk.capacity=capacity*ratio;
	d->disk.logical_block_size=sector_size;
	r=0;
done:
	mutex_unlock(&h->scan_lock);
	return r;
}

int scsi_rescan_host(scsi_host*h){
	int first=0;
	if(unlikely(!h||!h->registered||!h->online))RET(EINVAL);
	for(unsigned target=0;target<h->max_id;target++)for(unsigned lun=0;lun<h->max_lun;lun++){
		int r=scsi_rescan_target(h,target,lun);
		if(r==ENODEV||r==ENOMEDIUM){
			r=scsi_remove_target(h,target,lun);
			if(r==ENODEV)r=scsi_scan_target(h,target,lun,NULL);
		}
		if(r==ENODEV||r==ENOMEDIUM||r==EAGAIN||r==EEXIST)continue;
		if(r&&!first)first=r;
	}
	return first;
}
