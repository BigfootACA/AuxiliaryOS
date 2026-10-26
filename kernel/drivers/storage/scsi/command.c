/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Common SCSI command builders
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/storage/scsi.h>
#include"scsi-internal.h"

uint16_t scsi_get_be16(const void*p){
	const uint8_t*b=p;
	return ((uint16_t)b[0]<<8)|b[1];
}

uint32_t scsi_get_be32(const void*p){
	const uint8_t*b=p;
	return ((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
}

uint64_t scsi_get_be64(const void*p){
	const uint8_t*b=p;
	return ((uint64_t)scsi_get_be32(b)<<32)|scsi_get_be32(b+4);
}

void scsi_put_be16(void*p,uint16_t v){
	uint8_t*b=p;
	b[0]=(uint8_t)(v>>8),b[1]=(uint8_t)v;
}

void scsi_put_be32(void*p,uint32_t v){
	uint8_t*b=p;
	b[0]=(uint8_t)(v>>24),b[1]=(uint8_t)(v>>16);
	b[2]=(uint8_t)(v>>8),b[3]=(uint8_t)v;
}

void scsi_put_be64(void*p,uint64_t v){
	uint8_t*b=p;
	scsi_put_be32(b,(uint32_t)(v>>32));
	scsi_put_be32(b+4,(uint32_t)v);
}

int scsi_test_unit_ready(scsi_device*d){
	uint8_t cdb[6]={SCSI_OP_TEST_UNIT_READY};
	return scsi_execute(d,cdb,sizeof(cdb),SCSI_DATA_NONE,NULL,0,NULL);
}

int scsi_inquiry(scsi_device*d,void*data,size_t len){
	uint8_t cdb[6]={SCSI_OP_INQUIRY};
	if(unlikely(!data||len<5||len>UINT8_MAX))RET(EINVAL);
	cdb[4]=(uint8_t)len;
	return scsi_execute(d,cdb,sizeof(cdb),SCSI_DATA_FROM_DEVICE,data,len,NULL);
}

int scsi_inquiry_vpd(
	scsi_device*d,uint8_t page,void*data,size_t len,size_t*actual
){
	uint8_t cdb[6]={SCSI_OP_INQUIRY,1,page,0,0,0},*buffer=data;
	size_t transferred=0,reported;
	int r;
	if(unlikely(!data||len<4||len>UINT16_MAX||!actual))RET(EINVAL);
	*actual=0;
	cdb[3]=(uint8_t)(len>>8);
	cdb[4]=(uint8_t)len;
	r=scsi_execute_crypt_flags(d,cdb,sizeof(cdb),SCSI_DATA_FROM_DEVICE,
		data,len,NULL,NULL,NULL,true,&transferred);
	if(r)return r;
	if(transferred<4U||buffer[1]!=page)return EPROTO;
	reported=((size_t)buffer[2]<<8|buffer[3])+4U;
	if(transferred<MIN(reported,len))return EPROTO;
	*actual=MIN(reported,len);
	return 0;
}

int scsi_read_capacity(scsi_device*d,uint64_t*blocks,uint32_t*sector_size){
	uint8_t cdb10[10]={SCSI_OP_READ_CAPACITY_10},data10[8];
	uint32_t last,size;
	int r;
	if(unlikely(!blocks||!sector_size))RET(EINVAL);
	if(unlikely((r=scsi_execute(d,cdb10,sizeof(cdb10),SCSI_DATA_FROM_DEVICE,data10,sizeof(data10),NULL))!=0))return r;
	last=scsi_get_be32(data10),size=scsi_get_be32(data10+4);
	if(last!=UINT32_MAX){
		*blocks=(uint64_t)last+1,*sector_size=size;
		return 0;
	}else{
		uint8_t cdb16[16]={SCSI_OP_SERVICE_ACTION_IN,SCSI_SAI_READ_CAPACITY_16};
		uint8_t data16[32];
		scsi_put_be32(cdb16+10,sizeof(data16));
		if(unlikely((r=scsi_execute(d,cdb16,sizeof(cdb16),SCSI_DATA_FROM_DEVICE,data16,sizeof(data16),NULL))!=0))return r;
		uint64_t last64=scsi_get_be64(data16);
		if(unlikely(last64==UINT64_MAX))RET(EOVERFLOW);
		*blocks=last64+1,*sector_size=scsi_get_be32(data16+8);
		return 0;
	}
}

static int scsi_rw(
	scsi_device*d,uint64_t lba,uint32_t blocks,void*data,bool write,
	const bio_crypt_ctx*crypt_ctx,blk_crypto_keyslot*crypt_keyslot
){
	uint8_t cdb[16]={0};
	size_t bytes;
	unsigned len;
	if(unlikely(!d||!data||!blocks||!d->sector_size||blocks>SIZE_MAX/d->sector_size))RET(EINVAL);
	bytes=(size_t)blocks*d->sector_size;
	if(unlikely(lba>d->logical_blocks||blocks>d->logical_blocks-lba))RET(EIO);
	if(unlikely(d->host&&d->host->max_sectors&&(uint64_t)bytes>(uint64_t)d->host->max_sectors*BLOCK_SECTOR_SIZE))RET(E2BIG);
	if(lba<=UINT32_MAX&&blocks<=UINT16_MAX&&lba+blocks-1<=UINT32_MAX){
		cdb[0]=write?SCSI_OP_WRITE_10:SCSI_OP_READ_10;
		scsi_put_be32(cdb+2,(uint32_t)lba);
		scsi_put_be16(cdb+7,(uint16_t)blocks);
		len=10;
	}else{
		cdb[0]=write?SCSI_OP_WRITE_16:SCSI_OP_READ_16;
		scsi_put_be64(cdb+2,lba);
		scsi_put_be32(cdb+10,blocks);
		len=16;
	}
	return scsi_execute_crypt(d,cdb,len,write?SCSI_DATA_TO_DEVICE:SCSI_DATA_FROM_DEVICE,data,bytes,NULL,crypt_ctx,crypt_keyslot);
}

int scsi_read_blocks(scsi_device*d,uint64_t lba,uint32_t blocks,void*data){
	return scsi_rw(d,lba,blocks,data,false,NULL,NULL);
}

int scsi_write_blocks(scsi_device*d,uint64_t lba,uint32_t blocks,const void*data){
	return scsi_rw(d,lba,blocks,(void*)data,true,NULL,NULL);
}

int scsi_read_blocks_crypt(
	scsi_device*d,uint64_t lba,uint32_t blocks,void*data,
	const bio_crypt_ctx*crypt_ctx,blk_crypto_keyslot*crypt_keyslot
){
	return scsi_rw(d,lba,blocks,data,false,crypt_ctx,crypt_keyslot);
}

int scsi_write_blocks_crypt(
	scsi_device*d,uint64_t lba,uint32_t blocks,const void*data,
	const bio_crypt_ctx*crypt_ctx,blk_crypto_keyslot*crypt_keyslot
){
	return scsi_rw(d,lba,blocks,(void*)data,true,crypt_ctx,crypt_keyslot);
}

int scsi_synchronize_cache(scsi_device*d){
	uint8_t cdb[10]={SCSI_OP_SYNCHRONIZE_CACHE};
	return scsi_execute(d,cdb,sizeof(cdb),SCSI_DATA_NONE,NULL,0,NULL);
}
