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
#include<kernel/log.h>
#include<kernel/scsi.h>
#include"scsi-internal.h"

static void inquiry_string(char*out,size_t out_size,const uint8_t*in,size_t length){
	size_t start=0,end=length,n;
	while(start<length&&in[start]==' ')start++;
	while(end>start&&in[end-1]==' ')end--;
	n=MIN(end-start,out_size-1);
	for(size_t i=0;i<n;i++)out[i]=in[start+i]>=0x20&&in[start+i]<0x7f?
		(char)in[start+i]:'?';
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
	if(unlikely(!h->registered||!h->online)){r=ENODEV;goto done;}
	if((d=scsi_device_lookup_locked(h,target,lun))){
		if(out)*out=d;
		r=0;
		goto done;
	}
	memzero(inquiry,sizeof(inquiry));
	if(unlikely((r=scsi_inquiry(&probe,inquiry,sizeof(inquiry)))!=0))goto done;
	if((inquiry[0]&0xe0)==0x60||(inquiry[0]&0x1f)==SCSI_TYPE_NO_DEVICE){
		r=ENODEV;
		goto done;
	}
	if(unlikely(!(d=zalloc(sizeof(*d))))){r=ENOMEM;goto done;}
	d->host=h,d->target=target,d->lun=lun,d->online=true;
	d->type=inquiry[0]&0x1f,d->removable=!!(inquiry[1]&0x80);
	inquiry_string(d->vendor,sizeof(d->vendor),inquiry+8,8);
	inquiry_string(d->model,sizeof(d->model),inquiry+16,16);
	inquiry_string(d->revision,sizeof(d->revision),inquiry+32,4);
	if(d->type==SCSI_TYPE_DISK){
		if(unlikely((r=scsi_test_unit_ready(d))!=0))goto fail;
		if(unlikely((r=scsi_read_capacity(d,&capacity,&sector_size))!=0))goto fail;
		if(unlikely(!capacity||sector_size<BLOCK_SECTOR_SIZE||
			sector_size%BLOCK_SECTOR_SIZE||
			capacity>UINT64_MAX/(sector_size/BLOCK_SECTOR_SIZE))){
			r=EOVERFLOW;
			goto fail;
		}
		d->logical_blocks=capacity,d->sector_size=sector_size;
		if(unlikely((r=scsi_disk_add(d))!=0))goto fail;
	}
	d->next=h->devices,h->devices=d,h->device_count++;
	if(out)*out=d;
	log_info("scsi%u:%u:%u: %s %s %s type %u",h->host_no,target,lun,
		d->vendor,d->model,d->revision,d->type);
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
