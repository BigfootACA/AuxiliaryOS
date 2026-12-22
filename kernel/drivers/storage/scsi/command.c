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

static uint32_t scsi_physical_block_size(const uint8_t*data,uint32_t sector_size){
	uint64_t physical=(uint64_t)sector_size<<(data[13]&0xfU);
	return physical>=sector_size&&physical<=UINT32_MAX?(uint32_t)physical:sector_size;
}

/* Match Linux sd_try_rc16_first: old devices and optical media must not see
 * the optional command, while newer SCSI devices or protected media may use it. */
static bool scsi_read_capacity_16_allowed(const scsi_device*d){
	if(!d||d->type==SCSI_TYPE_ROM||d->scsi_level<=SCSI_LEVEL_2)return false;
	return d->scsi_level>SCSI_LEVEL_SPC_2||d->inquiry_protect;
}

static int scsi_read_capacity_16(
	scsi_device*d,uint64_t*blocks,uint32_t*sector_size,
	uint32_t*physical_block_size,bool*lbpme
){
	uint8_t cdb[16]={SCSI_OP_SERVICE_ACTION_IN,SCSI_SAI_READ_CAPACITY_16},data[32];
	uint64_t last;
	uint32_t size;
	int r;
	scsi_put_be32(cdb+10,sizeof(data));
	if(unlikely((r=scsi_execute(d,cdb,sizeof(cdb),SCSI_DATA_FROM_DEVICE,
		data,sizeof(data),NULL))!=0))return r;
	last=scsi_get_be64(data);
	if(unlikely(last==UINT64_MAX))RET(EOVERFLOW);
	size=scsi_get_be32(data+8);
	*blocks=last+1,*sector_size=size;
	if(physical_block_size)*physical_block_size=scsi_physical_block_size(data,size);
	if(lbpme)*lbpme=!!(data[14]&0x80U);
	return 0;
}

int scsi_read_capacity(scsi_device*d,uint64_t*blocks,uint32_t*sector_size,
	uint32_t*physical_block_size
){
	uint8_t cdb10[10]={SCSI_OP_READ_CAPACITY_10},data10[8];
	uint32_t last,size,physical;
	uint64_t blocks16;
	uint32_t sector16;
	int r;
	if(unlikely(!d||!blocks||!sector_size))RET(EINVAL);
	d->lbpme=false;
	if(physical_block_size)*physical_block_size=0;
	if(unlikely((r=scsi_execute(d,cdb10,sizeof(cdb10),SCSI_DATA_FROM_DEVICE,
		data10,sizeof(data10),NULL))!=0))return r;
	last=scsi_get_be32(data10),size=scsi_get_be32(data10+4);
	if(last==UINT32_MAX){
		*blocks=(uint64_t)last+1U,*sector_size=size;
		if(!scsi_read_capacity_16_allowed(d)){
			if(physical_block_size)*physical_block_size=size;
			return 0;
		}
		if((r=scsi_read_capacity_16(d,blocks,sector_size,
			physical_block_size,&d->lbpme))!=0){
			*blocks=(uint64_t)last+1U,*sector_size=size;
			if(physical_block_size)*physical_block_size=size;
		}
		return 0;
	}
	*blocks=(uint64_t)last+1,*sector_size=size;
	if(physical_block_size&&scsi_read_capacity_16_allowed(d)){
		physical=size;
		if(!scsi_read_capacity_16(d,&blocks16,&sector16,&physical,&d->lbpme)&&
			sector16==size)*physical_block_size=physical;
		else *physical_block_size=size;
	}else if(physical_block_size)*physical_block_size=size;
	return 0;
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

static void mode_sense_log_failure(scsi_device*d,const uint8_t*cdb,size_t length,
	const uint8_t*sense,int error)
{
	unsigned key=0,asc=0,ascq=0;
	if(sense&&sense[0]){
		unsigned response=sense[0]&0x7fU;
		if((response==0x70U||response==0x71U)&&sense[7]>=6U){
			key=sense[2]&0x0fU,asc=sense[12],ascq=sense[13];
		}else if((response==0x72U||response==0x73U)&&sense[7]>=2U){
			key=sense[1]&0x0fU,asc=sense[2],ascq=sense[3];
		}
	}
	log_error("scsi%u:%u:%u: MODE SENSE CDB %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
		"failed (%s) sense %02x %02x %02x %02x key=%u asc=%02x ascq=%02x",
		d->host->host_no,d->target,d->lun,
		length>0?cdb[0]:0,length>1?cdb[1]:0,length>2?cdb[2]:0,length>3?cdb[3]:0,
		length>4?cdb[4]:0,length>5?cdb[5]:0,length>6?cdb[6]:0,length>7?cdb[7]:0,
		length>8?cdb[8]:0,length>9?cdb[9]:0,strerror(error),
		sense?sense[0]:0,sense?sense[1]:0,sense?sense[2]:0,sense?sense[3]:0,
		key,asc,ascq);
}

int scsi_normalize_unit_serial(
	const uint8_t*data,size_t length,char*out,size_t out_size,
	size_t*bad_offset,uint8_t*bad_value
){
	size_t start=0,end=length,used=0;
	if(unlikely(!data||!out||out_size<2U))RET(EINVAL);
	if(bad_offset)*bad_offset=0;
	if(bad_value)*bad_value=0;
	while(start<end&&(data[start]==' '||data[start]==0))start++;
	while(end>start&&(data[end-1]==' '||data[end-1]==0))end--;
	if(unlikely(!start&&end==length&&length==0))RET(EINVAL);
	if(unlikely(end-start>=out_size))RET(ENOSPC);
	for(size_t index=start;index<end;index++){
		if(unlikely(data[index]<0x20U||data[index]>0x7eU)){
			if(bad_offset)*bad_offset=index;
			if(bad_value)*bad_value=data[index];
			RET(EPROTO);
		}
		out[used++]=(char)data[index];
	}
	if(unlikely(!used))RET(EINVAL);
	out[used]=0;
	return 0;
}

int scsi_mode_sense_write_protected(scsi_device*d,bool*protected){
	uint8_t cdb[10],data[8],sense[SCSI_SENSE_SIZE];
	bool first_10=d&&d->host&&d->host->template&&d->host->template->use_10_for_ms;
	unsigned first_len=first_10?10U:6U,second_len=first_10?6U:10U;
	int first_error=0,second_error=0;
	int r;
	if(unlikely(!d||!protected))RET(EINVAL);
	*protected=false;
	for(unsigned attempt=0;attempt<2U;attempt++){
		unsigned cdb_len=attempt?second_len:first_len;
		bool is_10=cdb_len==10U;
		size_t length=is_10?8U:4U,wp_offset=is_10?3U:2U,transferred=0;
		memzero(cdb,sizeof(cdb));
		memzero(data,sizeof(data));
		data[wp_offset]=0x80U;
		memzero(sense,sizeof(sense));
		cdb[0]=is_10?SCSI_OP_MODE_SENSE_10:SCSI_OP_MODE_SENSE_6;
		cdb[1]=0x08,cdb[2]=0x3f;
		cdb[is_10?8:4]=(uint8_t)length;
		r=scsi_execute_crypt_flags(d,cdb,cdb_len,SCSI_DATA_FROM_DEVICE,
			data,length,sense,NULL,NULL,true,&transferred);
		if(!r&&transferred!=length)r=EPROTO;
		if(!r){
			*protected=!!(data[wp_offset]&0x80U);
			if(attempt)log_debug("scsi%u:%u:%u: MODE SENSE(%u) failed; MODE SENSE(%u) succeeded, write_protect=%u",
				d->host->host_no,d->target,d->lun,first_len==10U?10U:6U,
				cdb_len==10U?10U:6U,*protected?1U:0U);
			return 0;
		}
		if(!attempt)first_error=r;
		else second_error=r;
	}
	if(d->host&&d->host->template&&d->host->template->write_protected&&
		!d->host->template->write_protected(d,protected)){
		log_debug("scsi%u:%u:%u: MODE SENSE(%u/%u) failed; transport reports write_protect=%u",
			d->host->host_no,d->target,d->lun,first_len==10U?10U:6U,
			second_len==10U?10U:6U,*protected?1U:0U);
		return 0;
	}
	/* The transport callback has the raw UPIU for UFS; generic hosts get the SCSI dump. */
	if(d->host&&d->host->template&&d->host->template->mode_sense_failure)
		d->host->template->mode_sense_failure(d,cdb,second_len,sense,second_error);
	else
		mode_sense_log_failure(d,cdb,second_len,sense,second_error?:first_error);
	return second_error?:first_error;
}
int scsi_probe_discard(scsi_device*d){
	uint8_t lbp[8]={0},limits[32]={0},capacity[32]={0};
	uint8_t cdb[12]={SCSI_OP_MAINTENANCE_IN,SCSI_MI_REPORT_SUPPORTED_OPCODES,
		1,SCSI_OP_UNMAP,0,0,0,0,0,14,0,0};
	uint8_t supported[14]={0};
	uint8_t cap16[16]={SCSI_OP_SERVICE_ACTION_IN,SCSI_SAI_READ_CAPACITY_16};
	size_t actual=0;
	uint32_t blocks=0,granularity=0;
	bool b2_valid=false,lbpu=false,report=false;
	int r;
	if(unlikely(!d))RET(EINVAL);
	d->discard_supported=false;
	d->discard_zeroes=false;
	d->lbpme=false;
	d->discard_max_blocks=0;
	d->discard_granularity=0;
	if(!scsi_inquiry_vpd(d,0xb2,lbp,sizeof(lbp),&actual)&&actual>=6U){
		b2_valid=true;
		lbpu=!!(lbp[5]&0x80U);
	}
	if(b2_valid&&!lbpu)return ENOTSUP;
	if(lbpu){
		if(!scsi_inquiry_vpd(d,0xb0,limits,sizeof(limits),&actual)&&actual>=32U){
			blocks=scsi_get_be32(limits+20);
			granularity=scsi_get_be32(limits+28);
			if(!blocks||!scsi_get_be32(limits+24))blocks=0;
		}
		if(!blocks){
			blocks=d->logical_blocks>UINT32_MAX?UINT32_MAX:
				(uint32_t)d->logical_blocks;
			granularity=1;
		}
		if(scsi_read_capacity_16_allowed(d)){
			scsi_put_be32(cap16+10,sizeof(capacity));
			if(!scsi_execute(d,cap16,sizeof(cap16),SCSI_DATA_FROM_DEVICE,
				capacity,sizeof(capacity),NULL)){
				d->lbpme=!!(capacity[14]&0x80U);
				if(d->lbpme)d->discard_zeroes=!!(capacity[14]&0x40U);
			}
		}
	}else{
		r=scsi_execute_crypt_flags(d,cdb,sizeof(cdb),SCSI_DATA_FROM_DEVICE,
			supported,sizeof(supported),NULL,NULL,NULL,true,&actual);
		if(!r&&actual>=2U)report=(supported[1]&3U)==3U;
		if(!report)return ENOTSUP;
		blocks=d->logical_blocks>UINT32_MAX?UINT32_MAX:(uint32_t)d->logical_blocks;
		granularity=1;
	}
	d->discard_supported=true;
	d->discard_max_blocks=blocks;
	d->discard_granularity=granularity?granularity:1U;
	return 0;
}

int scsi_unmap(scsi_device*d,uint64_t lba,uint32_t blocks){
	uint8_t cdb[10]={SCSI_OP_UNMAP},parameter[24]={0};
	uint8_t sense[SCSI_SENSE_SIZE];
	uint32_t maximum;
	int r;
	if(unlikely(!d||!d->discard_supported||!blocks))RET(ENOTSUP);
	if(unlikely(lba>d->logical_blocks||blocks>d->logical_blocks-lba))RET(EIO);
	cdb[8]=sizeof(parameter);
	maximum=d->discard_max_blocks?:blocks;
	while(blocks){
		uint32_t chunk=MIN(blocks,maximum);
		if(chunk<blocks&&d->discard_granularity)
			chunk-=chunk%d->discard_granularity;
		if(!chunk)RET(EINVAL);
		scsi_put_be16(parameter+0,22);
		scsi_put_be16(parameter+2,16);
		scsi_put_be64(parameter+8,lba);
		scsi_put_be32(parameter+16,chunk);
		r=scsi_execute(d,cdb,sizeof(cdb),SCSI_DATA_TO_DEVICE,parameter,sizeof(parameter),sense);
		if(r){
			log_debug("UNMAP lba=%llu blocks=%u failed %d sense=%02x%02x%02x%02x",
				(unsigned long long)lba,chunk,r,sense[0],sense[1],sense[2],sense[3]);
			return r;
		}
		lba+=chunk,blocks-=chunk;
	}
	return 0;
}
