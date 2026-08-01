/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * ATA command translation for the SCSI midlayer
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/scsi.h>
#include"../scsi/scsi-internal.h"
#include"ahci-internal.h"

static void inquiry_field(uint8_t*out,size_t length,const char*value){
	memset(out,' ',length);
	if(value)memcpy(out,value,MIN(length,strlen(value)));
}

static int ahci_inquiry(ahci_port*p,scsi_command*cmd){
	uint8_t response[36]={0};
	uint8_t*out=cmd->data;
	if(unlikely(!out||cmd->direction!=SCSI_DATA_FROM_DEVICE||cmd->data_len<5||
		(cmd->cdb[1]&1)))RET(EINVAL);
	memzero(out,cmd->data_len);
	response[0]=SCSI_TYPE_DISK,response[2]=6,response[3]=2,response[4]=31;
	inquiry_field(response+8,8,"ATA");
	inquiry_field(response+16,16,p->model);
	inquiry_field(response+32,4,p->revision);
	memcpy(out,response,MIN(cmd->data_len,sizeof(response)));
	cmd->resid=0;
	return 0;
}

static int ahci_capacity(ahci_port*p,scsi_command*cmd,bool sixteen){
	uint8_t*out=cmd->data;
	uint64_t last=p->sectors-1;
	if(unlikely(cmd->direction!=SCSI_DATA_FROM_DEVICE||
		cmd->data_len<(sixteen?12:8)))RET(EINVAL);
	memzero(out,cmd->data_len);
	if(sixteen){
		scsi_put_be64(out,last);
		scsi_put_be32(out+8,p->sector_size);
	}else{
		scsi_put_be32(out,last>UINT32_MAX?UINT32_MAX:(uint32_t)last);
		scsi_put_be32(out+4,p->sector_size);
	}
	cmd->resid=0;
	return 0;
}

static int ahci_rw(ahci_port*p,scsi_command*cmd,bool sixteen,bool write){
	uint64_t lba=sixteen?scsi_get_be64(cmd->cdb+2):scsi_get_be32(cmd->cdb+2);
	uint32_t blocks=sixteen?scsi_get_be32(cmd->cdb+10):scsi_get_be16(cmd->cdb+7);
	uint8_t ata,flush=0;
	size_t bytes;
	bool fua=write&&!!(cmd->cdb[1]&SCSI_RW_FUA);
	if(!blocks){
		if(unlikely(cmd->data_len||cmd->direction!=(write?
			SCSI_DATA_TO_DEVICE:SCSI_DATA_FROM_DEVICE)))RET(EIO);
		cmd->resid=0;
		return 0;
	}
	if(unlikely(blocks>UINT16_MAX||blocks>SIZE_MAX/p->sector_size))RET(EINVAL);
	bytes=(size_t)blocks*p->sector_size;
	if(unlikely(lba>p->sectors||blocks>p->sectors-lba||cmd->data_len!=bytes||
		cmd->direction!=(write?SCSI_DATA_TO_DEVICE:SCSI_DATA_FROM_DEVICE)))RET(EIO);
	if(fua&&unlikely(!(flush=ahci_flush_command(p))))RET(ENOTSUP);
	if(p->lba48){
		if(unlikely(lba>ATA_LBA48_MAX||blocks-1>ATA_LBA48_MAX-lba))RET(EOVERFLOW);
		ata=write?ATA_CMD_WRITE_DMA_EXT:ATA_CMD_READ_DMA_EXT;
	}
	else{
		if(unlikely(lba>0x0fffffff||blocks>256||lba+blocks-1>0x0fffffff))RET(EOVERFLOW);
		ata=write?ATA_CMD_WRITE_DMA:ATA_CMD_READ_DMA;
	}
	CHKRET(ahci_issue(p,ata,lba,(uint16_t)blocks,write,cmd->data,bytes));
	if(fua)CHKRET(ahci_issue(p,flush,0,0,false,NULL,0));
	cmd->resid=0;
	return 0;
}

uint8_t ahci_flush_command(const ahci_port*p){
	if(unlikely(!p))return 0;
	if(p->flush_ext)return ATA_CMD_FLUSH_EXT;
	if(p->flush)return ATA_CMD_FLUSH;
	return 0;
}

int ahci_scsi_queue(scsi_command*cmd){
	ahci_hba*hba;
	ahci_port*p;
	uint8_t*out;
	if(unlikely(!cmd||!cmd->device||!cmd->device->host))RET(EINVAL);
	hba=cmd->device->host->hostdata;
	if(unlikely(!hba||cmd->device->target>=AHCI_MAX_PORTS||cmd->device->lun))RET(ENODEV);
	p=&hba->ports[cmd->device->target];
	if(unlikely(!p->online))RET(ENODEV);
	switch(cmd->cdb[0]){
		case SCSI_OP_TEST_UNIT_READY:
			return cmd->direction==SCSI_DATA_NONE?0:EINVAL;
		case SCSI_OP_REQUEST_SENSE:
			if(cmd->direction!=SCSI_DATA_FROM_DEVICE||cmd->data_len<18)RET(EINVAL);
			out=cmd->data,memzero(out,cmd->data_len),out[0]=0x70,out[7]=10;
			cmd->resid=0;
			return 0;
		case SCSI_OP_INQUIRY:return ahci_inquiry(p,cmd);
		case SCSI_OP_READ_CAPACITY_10:return ahci_capacity(p,cmd,false);
		case SCSI_OP_SERVICE_ACTION_IN:
			if((cmd->cdb[1]&0x1f)!=SCSI_SAI_READ_CAPACITY_16)RET(ENOTSUP);
			return ahci_capacity(p,cmd,true);
		case SCSI_OP_READ_10:return ahci_rw(p,cmd,false,false);
		case SCSI_OP_WRITE_10:return ahci_rw(p,cmd,false,true);
		case SCSI_OP_READ_16:return ahci_rw(p,cmd,true,false);
		case SCSI_OP_WRITE_16:return ahci_rw(p,cmd,true,true);
		case SCSI_OP_SYNCHRONIZE_CACHE:
			uint8_t flush;
			if(cmd->direction!=SCSI_DATA_NONE)RET(EINVAL);
			if(unlikely(!(flush=ahci_flush_command(p))))RET(ENOTSUP);
			return ahci_issue(p,flush,0,0,false,NULL,0);
		default:RET(ENOTSUP);
	}
}
