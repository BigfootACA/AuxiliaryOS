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
#include<kernel/storage/block-registry.h>
#include"scsi-internal.h"

#define SCSI_SCAN_READY_RETRIES 5U
#define SCSI_SENSE_KEY_NOT_READY 0x02U
#define SCSI_SENSE_KEY_UNIT_ATTENTION 0x06U

#ifdef CONFIG_FULL_SELFTEST
static unsigned int scsi_scan_state_allocations;
static unsigned int scsi_scan_live_states;
static unsigned int scsi_scan_live_inquiries;
static scsi_host *scsi_scan_fail_next_lock_host;
static scsi_host *scsi_scan_live_host;

unsigned int scsi_test_scan_state_allocations(void)
{
	return __atomic_load_n(&scsi_scan_state_allocations,__ATOMIC_RELAXED);
}

static bool scsi_scan_is_test_host(scsi_host *host)
{
	return host == __atomic_load_n(&scsi_scan_live_host, __ATOMIC_RELAXED);
}

unsigned int scsi_test_scan_live_states(scsi_host *host)
{
	if (!scsi_scan_is_test_host(host))
		return 0;
	return __atomic_load_n(&scsi_scan_live_states, __ATOMIC_RELAXED);
}

unsigned int scsi_test_scan_live_inquiries(scsi_host *host)
{
	if (!scsi_scan_is_test_host(host))
		return 0;
	return __atomic_load_n(&scsi_scan_live_inquiries, __ATOMIC_RELAXED);
}

void scsi_test_fail_next_scan_lock(scsi_host *host)
{
	__atomic_store_n(&scsi_scan_live_host, host, __ATOMIC_RELAXED);
	__atomic_store_n(&scsi_scan_live_states, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&scsi_scan_live_inquiries, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&scsi_scan_fail_next_lock_host, host, __ATOMIC_RELAXED);
}
#endif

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

static uint8_t scsi_scan_level(const uint8_t*inquiry){
	uint8_t level=inquiry[2]&0x0fU;
	if(level>=2U||(level==1U&&(inquiry[3]&0x0fU)==1U))level++;
	return level;
}

static void scsi_disk_update_policy(scsi_device*d,bool write_protected,bool known){
	gendisk*disk=&d->disk;
	bool policy_read_only=disk->readonly_policy&&disk->readonly_policy->enabled;
	bool read_only=write_protected||d->type==SCSI_TYPE_ROM||policy_read_only;
	bool hardware_read_only=write_protected||d->type==SCSI_TYPE_ROM;
	d->write_protected=write_protected;
	d->write_protected_known=known;
	spinlock_lock(&disk->lifetime_lock);
	disk->read_only=read_only;
	disk->hardware_read_only=hardware_read_only;
	disk->protection_valid=known||d->ufs_info_valid;
	disk->write_protected=write_protected;
	spinlock_unlock(&disk->lifetime_lock);
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++){
		gendisk*partition=disk->partitions[i];
		if(!partition)continue;
		spinlock_lock(&partition->lifetime_lock);
		partition->read_only=read_only;
		partition->hardware_read_only=hardware_read_only;
		spinlock_unlock(&partition->lifetime_lock);
		blk_disk_notify_policy_change(partition);
	}
	blk_disk_notify_policy_change(disk);
}

static void scsi_disk_update_capacity(
	scsi_device*d,uint64_t capacity,uint32_t sector_size,uint32_t physical_block_size
){
	uint64_t ratio=sector_size/BLOCK_SECTOR_SIZE;
	if(!physical_block_size||physical_block_size<sector_size||
		physical_block_size%sector_size)physical_block_size=sector_size;
	__atomic_store_n(&d->logical_blocks,capacity,__ATOMIC_RELAXED);
	__atomic_store_n(&d->sector_size,sector_size,__ATOMIC_RELAXED);
	__atomic_store_n(&d->physical_block_size,physical_block_size,__ATOMIC_RELAXED);
	d->disk.capacity=capacity*ratio;
	d->disk.logical_block_size=sector_size;
	d->disk.physical_block_size=physical_block_size;
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++){
		gendisk*partition=d->disk.partitions[i];
		sector_t available;
		if(!partition)continue;
		available=partition->start_sector<d->disk.capacity?
			d->disk.capacity-partition->start_sector:0;
		partition->capacity=MIN(partition->partition_capacity,available);
		partition->physical_block_size=physical_block_size;
		partition->alignment_offset=blk_disk_alignment_offset(&d->disk,
			partition->start_sector-d->disk.start_sector);
	}
}

typedef struct scsi_scan_target_state{
	scsi_host*host;
	unsigned target,lun;
	scsi_device**out;
	scsi_device probe,*device;
	uint8_t*inquiry;
	uint64_t capacity;
	uint32_t sector_size,physical_block_size;
	bool write_protected,known;
	int r;
}scsi_scan_target_state;

static void scsi_scan_free_inquiry(scsi_scan_target_state *state)
{
	if (!state->inquiry)
		return;
	free(state->inquiry);
	state->inquiry = NULL;
#ifdef CONFIG_FULL_SELFTEST
	if (scsi_scan_is_test_host(state->host))
		__atomic_sub_fetch(&scsi_scan_live_inquiries, 1, __ATOMIC_RELAXED);
#endif
}

static void scsi_scan_free_state(scsi_scan_target_state *state)
{
#ifdef CONFIG_FULL_SELFTEST
	bool tracked = scsi_scan_is_test_host(state->host);
#endif
	free(state);
#ifdef CONFIG_FULL_SELFTEST
	if (tracked)
		__atomic_sub_fetch(&scsi_scan_live_states, 1, __ATOMIC_RELAXED);
#endif
}

static void scsi_scan_target_done(scsi_scan_target_state*state){
	mutex_unlock(&state->host->scan_lock);
	scsi_scan_free_inquiry(state);
}

static void scsi_scan_target_fail(scsi_scan_target_state*state){
	free(state->device);
	state->device=NULL;
}

static int scsi_scan_target_do(scsi_scan_target_state*state){
	scsi_device*d;
#ifdef CONFIG_FULL_SELFTEST
	scsi_host *fail_host = state->host;

	if (__atomic_compare_exchange_n(&scsi_scan_fail_next_lock_host, &fail_host, NULL,
					false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
		state->r = EINTR;
	else
		state->r = mutex_lock(&state->host->scan_lock);
#else
	state->r=mutex_lock(&state->host->scan_lock);
#endif
	if(state->r){
		scsi_scan_free_inquiry(state);
		return state->r;
	}
	if(!state->host->registered||!state->host->online){state->r=ENODEV;goto done;}
	d=scsi_device_lookup_locked(state->host,state->target,state->lun);
	if(d){
		state->r=state->out&&!(*state->out=scsi_device_get(d))?ENODEV:0;
		goto done;
	}
	memzero(state->inquiry,36);
	state->r=scsi_inquiry(&state->probe,state->inquiry,36);
	if(state->r)goto done;
	if((state->inquiry[0]&0xe0)==0x60||
		(state->inquiry[0]&0x1f)==SCSI_TYPE_NO_DEVICE){state->r=ENODEV;goto done;}
	state->device=zalloc(sizeof(*state->device));
	if(!state->device){state->r=ENOMEM;goto done;}
	d=state->device,d->host=state->host,d->target=state->target,d->lun=state->lun;
	d->online=true,d->users=1;
	d->boot_lun=state->host->allow_boot_luns&&state->lun>=SCSI_WLUN_BOOT_FIRST&&
		state->lun<=SCSI_WLUN_BOOT_LAST;
	spinlock_init(&d->ref_lock);
	d->type=state->inquiry[0]&0x1f;
	d->scsi_level=scsi_scan_level(state->inquiry);
	d->removable=!!(state->inquiry[1]&0x80);
	d->inquiry_protect=!!(state->inquiry[5]&1U);
	inquiry_string(d->vendor,sizeof(d->vendor),state->inquiry+8,8);
	inquiry_string(d->model,sizeof(d->model),state->inquiry+16,16);
	inquiry_string(d->revision,sizeof(d->revision),state->inquiry+32,4);
	if(d->type==SCSI_TYPE_DISK||d->type==SCSI_TYPE_ROM){
		state->r=scsi_scan_test_unit_ready(d);
		if(state->r)goto fail;
		state->r=scsi_read_capacity(d,&state->capacity,&state->sector_size,
			&state->physical_block_size);
		if(state->r)goto fail;
		if(!state->capacity||state->sector_size<BLOCK_SECTOR_SIZE||
			state->sector_size%BLOCK_SECTOR_SIZE||
			state->capacity>UINT64_MAX/(state->sector_size/BLOCK_SECTOR_SIZE)){
			state->r=EOVERFLOW;goto fail;
		}
		d->logical_blocks=state->capacity,d->sector_size=state->sector_size;
		d->physical_block_size=state->physical_block_size;
		state->known=true;
		if(d->boot_lun)state->write_protected=true;
		else if(scsi_mode_sense_write_protected(d,&state->write_protected))
			state->write_protected=true,state->known=false;
		/* Discard is never issued under a read-only host, so do not probe for it. */
		if(d->type==SCSI_TYPE_DISK&&!(state->host->readonly_policy&&
			state->host->readonly_policy->enabled))
			(void)scsi_probe_discard(d);
		state->r=state->host->template->prepare_device?
			state->host->template->prepare_device(d):0;
		if(state->r)state->write_protected=true,state->known=false;
		if(d->ufs_write_protected)state->write_protected=true;
		if(d->ufs_info_valid)state->known=true;
		d->write_protected=state->write_protected;
		d->write_protected_known=state->known;
		if(unlikely((state->r=scsi_disk_add(d))!=0))goto fail;
	}
	d->next=state->host->devices,state->host->devices=d,state->host->device_count++;
	if(state->out)*state->out=scsi_device_get(d);
	log_info("scsi%u:%u:%u: %s %s %s type %u",state->host->host_no,state->target,
		state->lun,d->vendor,d->model,d->revision,d->type);
	state->r=0;
	goto done;
fail:
	scsi_scan_target_fail(state);
done:
	scsi_scan_target_done(state);
	return state->r;
}

int scsi_scan_target(scsi_host*h,unsigned target,unsigned lun,scsi_device**out){
	scsi_scan_target_state*state;
	int r;
	if(out)*out=NULL;
	if(unlikely(!h||target>=h->max_id||!scsi_lun_allowed(h,lun)))RET(EINVAL);
	state=malloc(sizeof(*state));
	if(unlikely(!state))RET(ENOMEM);
#ifdef CONFIG_FULL_SELFTEST
	__atomic_add_fetch(&scsi_scan_state_allocations,1,__ATOMIC_RELAXED);
	if (scsi_scan_is_test_host(h))
		__atomic_add_fetch(&scsi_scan_live_states, 1, __ATOMIC_RELAXED);
#endif
	memzero(state,sizeof(*state));
	state->host=h,state->target=target,state->lun=lun,state->out=out;
	state->probe.host=h,state->probe.target=target,state->probe.lun=lun;
	state->probe.online=true;
	state->inquiry=malloc(36);
#ifdef CONFIG_FULL_SELFTEST
	if (state->inquiry && scsi_scan_is_test_host(h))
		__atomic_add_fetch(&scsi_scan_live_inquiries, 1, __ATOMIC_RELAXED);
#endif
	if (!state->inquiry) {
		scsi_scan_free_state(state);
		RET(ENOMEM);
	}
	r=scsi_scan_target_do(state);
	scsi_scan_free_state(state);
	return r;
}

static int scan_lun(scsi_host*host,unsigned target,unsigned lun){
	return scsi_scan_target(host,target,lun,NULL);
}

static int visit_host_luns(scsi_host*h,int(*visit)(scsi_host*,unsigned,unsigned)){
	int first=0;
	if(unlikely(!h||!h->registered||!h->online))RET(EINVAL);
	unsigned limit=h->max_lun;
	if(h->allow_boot_luns&&limit<=SCSI_WLUN_BOOT_LAST)limit=SCSI_WLUN_BOOT_LAST+1;
	for(unsigned target=0;target<h->max_id;target++)
		for(unsigned lun=0;lun<limit;lun++){
			if(!scsi_lun_allowed(h,lun))continue;
			int r=visit(h,target,lun);
			if(r==ENODEV||r==ENOMEDIUM||r==EAGAIN)continue;
			if(r&&r!=EEXIST&&!first)first=r;
		}
	return first;
}

int scsi_scan_host(scsi_host*h){
	return visit_host_luns(h,scan_lun);
}

int scsi_rescan_target(scsi_host*h,unsigned target,unsigned lun){
	uint64_t capacity,ratio;
	uint32_t sector_size,physical_block_size;
	scsi_device*d;
	bool write_protected=false;
	int r;
	if(unlikely(!h||target>=h->max_id||!scsi_lun_allowed(h,lun)))RET(EINVAL);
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
	if((r=scsi_read_capacity(d,&capacity,&sector_size,&physical_block_size))!=0)
		goto done;
	if(unlikely(!capacity||sector_size<BLOCK_SECTOR_SIZE||sector_size%BLOCK_SECTOR_SIZE)){
		r=EOVERFLOW;
		goto done;
	}
	ratio=sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(capacity>UINT64_MAX/ratio)){
		r=EOVERFLOW;
		goto done;
	}
	if((r=mutex_lock(&d->disk.partition_lock))!=0)goto done;
	if((r=mutex_lock(&d->disk.raw_io_lock))!=0)goto unlock_partitions;
	if(unlikely(sector_size!=d->sector_size)){
		scsi_disk_update_policy(d,true,false);
		r=EINVAL;
		goto unlock_raw_io;
	}
	r=d->boot_lun?0:scsi_mode_sense_write_protected(d,&write_protected);
	if(r)write_protected=true;
	if(d->boot_lun)write_protected=true;
	if(d->type==SCSI_TYPE_DISK&&!(h->readonly_policy&&h->readonly_policy->enabled))
		(void)scsi_probe_discard(d);
	bool previous_ufs_info=d->ufs_info_valid;
	bool previous_ufs_write_protected=d->ufs_write_protected;
	uint32_t previous_device_descriptor_crc = d->ufs_device_descriptor_crc;
	uint32_t previous_unit_descriptor_crc = d->ufs_unit_descriptor_crc;
	bool known;
	d->ufs_info_valid=false,d->ufs_write_protected=false;
	d->ufs_device_descriptor_crc = 0;
	d->ufs_unit_descriptor_crc = 0;
	int prepare_result=h->template->prepare_device?
		h->template->prepare_device(d):0;
	if(d->ufs_info_valid)r=0;
	known=r==0;
	if(prepare_result){
		if(previous_ufs_info){
			d->ufs_info_valid=true;
			d->ufs_write_protected=previous_ufs_write_protected;
			d->ufs_device_descriptor_crc = previous_device_descriptor_crc;
			d->ufs_unit_descriptor_crc = previous_unit_descriptor_crc;
			known=true;
		}else{
			write_protected=true;
			known=false;
		}
		if(!r)r=prepare_result;
	}
	if(d->ufs_write_protected)write_protected=true;
	if(d->ufs_info_valid&&!prepare_result)known=true;
	spinlock_lock(&d->disk.lifetime_lock);
	d->disk.max_discard_sectors=d->discard_supported?d->discard_max_blocks*ratio:0;
	{
		uint64_t granularity=(uint64_t)(d->discard_granularity?:1U)*d->sector_size;
		d->disk.discard_granularity=granularity>UINT_MAX?UINT_MAX:(unsigned)granularity;
	}
	d->disk.discard_zeroes=d->discard_zeroes;
	d->disk.boot_lun_valid=d->ufs_info_valid;
	d->disk.boot_lun_enabled=d->ufs_boot_enabled;
	d->disk.boot_lun=d->ufs_boot_lun;
	d->disk.ufs_device_descriptor_crc = d->ufs_device_descriptor_crc;
	d->disk.ufs_unit_descriptor_crc = d->ufs_unit_descriptor_crc;
	d->disk.lun_valid=d->ufs_info_valid;
	d->disk.lun=(uint8_t)d->lun;
	spinlock_unlock(&d->disk.lifetime_lock);
	scsi_disk_update_policy(d,write_protected,known);
	scsi_disk_update_capacity(d,capacity,sector_size,physical_block_size);
unlock_raw_io:
	mutex_unlock(&d->disk.raw_io_lock);
unlock_partitions:
	mutex_unlock(&d->disk.partition_lock);
done:
	mutex_unlock(&h->scan_lock);
	return r;
}

static int rescan_lun(scsi_host*h,unsigned target,unsigned lun){
	int result=scsi_rescan_target(h,target,lun);
	if(result==ENODEV||result==ENOMEDIUM){
		result=scsi_remove_target(h,target,lun);
		if(result==ENODEV)result=scan_lun(h,target,lun);
	}
	return result;
}

int scsi_rescan_host(scsi_host*h){
	return visit_host_luns(h,rescan_lun);
}
