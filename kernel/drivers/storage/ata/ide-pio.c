/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PCI legacy IDE/PATA PIO frontend for the shared SCSI and block layers. */

#define TAG "ide-pio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/storage/scsi.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"../scsi/scsi-internal.h"
#include"ide-pio.h"

#define PCI_CLASS_STORAGE_IDE 0x010100U
#define IDE_PIO_TIMEOUT_MS 5000U
#define IDE_PIO_SECTORS_PER_COMMAND 256U
#define IDE_PIO_IDENTIFY_WORDS 256U

static uint8_t ide_read_status(const ide_pio_channel*c){
	return mmio_read8(c->command+IDE_REG_STATUS);
}

static void ide_select(const ide_pio_channel*c,unsigned drive,uint64_t lba){
	mmio_write8(c->command+IDE_REG_DEVICE,(uint8_t)(0xe0U|(drive<<4)|((lba>>24)&0x0fU)));
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
}

static int ide_wait_status(
	const ide_pio_channel*c,uint8_t set,uint8_t clear,unsigned timeout
){
	uint64_t deadline=timer_read_milliseconds()+timeout;
	unsigned spins=10000000;
	for(;;){
		uint8_t status=ide_read_status(c);
		if((status&set)==set&&!(status&clear))return 0;
		if(status&IDE_STATUS_ERR)return EIO;
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		}else if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
}

static int ide_wait_idle(const ide_pio_channel*c){
	return ide_wait_status(c,0,IDE_STATUS_BSY|IDE_STATUS_DRQ,IDE_PIO_TIMEOUT_MS);
}

static int ide_wait_not_busy(const ide_pio_channel*c){
	return ide_wait_status(c,0,IDE_STATUS_BSY,IDE_PIO_TIMEOUT_MS);
}

static int ide_wait_drq(const ide_pio_channel*c){
	return ide_wait_status(c,IDE_STATUS_DRQ,IDE_STATUS_BSY,IDE_PIO_TIMEOUT_MS);
}

static void ide_select_packet(const ide_pio_channel*c,unsigned drive){
	mmio_write8(c->command+IDE_REG_DEVICE,(uint8_t)(0xa0U|(drive<<4)));
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
	(void)mmio_read8(c->control+IDE_REG_ALT_STATUS);
}

static void ide_parse_string(char*out,size_t size,const uint16_t*words,size_t count){
	size_t n=MIN(size-1,count*2),end;
	for(size_t i=0;i<n;i++){
		uint16_t word=words[i/2];
		out[i]=(char)(i&1?word:word>>8);
	}
	end=n;
	while(end&&out[end-1]==' ')end--;
	out[end]=0;
}

static int ide_parse_identify(ide_pio_disk*d,const uint16_t*id){
	uint16_t word83,word106;
	uint64_t sectors;
	uint32_t sector_size=512;
	bool valid83;
	if(unlikely(!d||!id))RET(EINVAL);
	word83=id[83],word106=id[106];
	valid83=(word83&0xc000U)==0x4000U;
	d->lba48=valid83&&!!(word83&BIT(10));
	d->flush=valid83&&!!(word83&BIT(12));
	d->flush_ext=valid83&&!!(word83&BIT(13));
	d->removable=!!(id[0]&BIT(7));
	if(d->lba48)sectors=(uint64_t)id[100]|((uint64_t)id[101]<<16)|
		((uint64_t)id[102]<<32)|((uint64_t)id[103]<<48);
	else sectors=(uint32_t)id[60]|((uint32_t)id[61]<<16);
	if(unlikely(d->lba48&&sectors>IDE_ATA_LBA48_MAX+1))RET(EOVERFLOW);
	if((word106&0xc000U)==0x4000U&&(word106&BIT(12))){
		uint32_t words=(uint32_t)id[117]|((uint32_t)id[118]<<16);
		if(unlikely(words>UINT32_MAX/2))RET(EOVERFLOW);
		sector_size=words*2;
	}
	if(unlikely(!sectors||sector_size<BLOCK_SECTOR_SIZE||sector_size%BLOCK_SECTOR_SIZE))RET(EINVAL);
	d->sectors=sectors,d->sector_size=sector_size;
	ide_parse_string(d->serial,sizeof(d->serial),id+10,10);
	ide_parse_string(d->revision,sizeof(d->revision),id+23,4);
	ide_parse_string(d->model,sizeof(d->model),id+27,20);
	return 0;
}

static int ide_identify(ide_pio_disk*d){
	ide_pio_channel*c=&d->controller->channels[d->channel];
	uint16_t identify[IDE_PIO_IDENTIFY_WORDS];
	uint8_t status;
	int r;
	ide_select(c,d->drive,0);
	mmio_write8(c->command+IDE_REG_SECTOR_COUNT,0);
	mmio_write8(c->command+IDE_REG_LBA_LOW,0);
	mmio_write8(c->command+IDE_REG_LBA_MID,0);
	mmio_write8(c->command+IDE_REG_LBA_HIGH,0);
	mmio_write8(c->command+IDE_REG_COMMAND,IDE_CMD_IDENTIFY);
	status=ide_read_status(c);
	if(!status||status==0xffU)return ENODEV;
	if((r=ide_wait_not_busy(c))==0){
		if(!(ide_read_status(c)&IDE_STATUS_DRQ))return EIO;
		for(unsigned i=0;i<IDE_PIO_IDENTIFY_WORDS;i++)identify[i]=mmio_read16(c->command+IDE_REG_DATA);
		return ide_parse_identify(d,identify);
	}
	return r;
}

static int ide_identify_packet(ide_pio_disk*d){
	ide_pio_channel*c=&d->controller->channels[d->channel];
	uint16_t identify[IDE_PIO_IDENTIFY_WORDS];
	uint8_t status;
	int r;
	ide_select_packet(c,d->drive);
	mmio_write8(c->command+IDE_REG_SECTOR_COUNT,0);
	mmio_write8(c->command+IDE_REG_LBA_LOW,0);
	mmio_write8(c->command+IDE_REG_LBA_MID,0);
	mmio_write8(c->command+IDE_REG_LBA_HIGH,0);
	mmio_write8(c->command+IDE_REG_COMMAND,IDE_CMD_IDENTIFY_PACKET);
	status=ide_read_status(c);
	if(!status||status==0xffU)return ENODEV;
	if((r=ide_wait_not_busy(c))!=0)return r;
	if(!(ide_read_status(c)&IDE_STATUS_DRQ))return EIO;
	for(unsigned i=0;i<IDE_PIO_IDENTIFY_WORDS;i++)identify[i]=mmio_read16(c->command+IDE_REG_DATA);
	ide_parse_string(d->serial,sizeof(d->serial),identify+10,10);
	ide_parse_string(d->revision,sizeof(d->revision),identify+23,4);
	ide_parse_string(d->model,sizeof(d->model),identify+27,20);
	if((identify[0]&3U)>1U)RET(ENOTSUP);
	d->atapi=true,d->packet_size=(identify[0]&3U)?16U:12U,d->sector_size=2048U;
	return 0;
}

static int ide_wait_packet_phase(const ide_pio_channel*c,bool*data_phase){
	uint64_t deadline=timer_read_milliseconds()+IDE_PIO_TIMEOUT_MS;
	unsigned spins=10000000;
	for(;;){
		uint8_t status=ide_read_status(c);
		if(status&IDE_STATUS_ERR)RET(EIO);
		if(status&IDE_STATUS_DRQ){
			if(data_phase)*data_phase=true;
			return 0;
		}
		if(!(status&IDE_STATUS_BSY)){
			if(data_phase)*data_phase=false;
			return 0;
		}
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
}

static int ide_atapi_packet(
	ide_pio_disk*d,const uint8_t*cdb,unsigned cdb_len,
	scsi_data_direction direction,void*data,size_t data_len
){
	ide_pio_channel*c;
	uint8_t packet[SCSI_MAX_CDB_SIZE]={0};
	uint8_t*bytes=data;
	size_t done=0;
	unsigned packet_bytes,overrun=0;
	bool data_phase;
	int r;
	if(unlikely(!d||!d->atapi||!cdb||
		!cdb_len||cdb_len>d->packet_size||
		(data_len&&!data)||(!data_len&&direction!=SCSI_DATA_NONE)))RET(EINVAL);
	packet_bytes=d->packet_size?d->packet_size:12U;
	memcpy(packet,cdb,cdb_len);
	c=&d->controller->channels[d->channel];
	if((r=ide_wait_idle(c))!=0)return r;
	ide_select_packet(c,d->drive);
	mmio_write8(c->command+IDE_REG_FEATURES,0);
	mmio_write8(c->command+IDE_REG_SECTOR_COUNT,0);
	mmio_write8(c->command+IDE_REG_LBA_LOW,0);
	mmio_write8(c->command+IDE_REG_LBA_MID,0xfeU);
	mmio_write8(c->command+IDE_REG_LBA_HIGH,0xffU);
	mmio_write8(c->command+IDE_REG_COMMAND,IDE_CMD_PACKET);
	if((r=ide_wait_packet_phase(c,&data_phase))!=0)return r;
	if(!data_phase)RET(EIO);
	for(unsigned i=0;i<packet_bytes;i+=2){
		uint16_t word;
		memcpy(&word,packet+i,sizeof(word));
		mmio_write16(c->command+IDE_REG_DATA,word);
	}
	for(;;){
		uint16_t phase_bytes;
		if((r=ide_wait_packet_phase(c,&data_phase))!=0)return r;
		if(!data_phase)break;
		phase_bytes=(uint16_t)mmio_read8(c->command+IDE_REG_LBA_MID)|
			((uint16_t)mmio_read8(c->command+IDE_REG_LBA_HIGH)<<8);
		if(!phase_bytes)RET(EIO);
		if(direction==SCSI_DATA_FROM_DEVICE){
			for(unsigned i=0;i<phase_bytes;i+=2){
				uint16_t word=mmio_read16(c->command+IDE_REG_DATA);
				if(done<data_len){
					size_t take=MIN((size_t)2,data_len-done);
					memcpy(bytes+done,&word,take),done+=take;
				}else overrun=1;
			}
		}else if(direction==SCSI_DATA_TO_DEVICE){
			for(unsigned i=0;i<phase_bytes;i+=2){
				uint16_t word=0;
				size_t take=done<data_len?MIN((size_t)2,data_len-done):0;
				if(take)memcpy(&word,bytes+done,take),done+=take;
				else overrun=1;
				mmio_write16(c->command+IDE_REG_DATA,word);
			}
		}else{
			for(unsigned i=0;i<phase_bytes;i+=2)(void)mmio_read16(c->command+IDE_REG_DATA);
			overrun=1;
		}
	}
	if(overrun||(direction==SCSI_DATA_TO_DEVICE&&done!=data_len))RET(EIO);
	return ide_read_status(c)&(IDE_STATUS_ERR|IDE_STATUS_DF)?EIO:0;
}

static int ide_pio_transfer(
	ide_pio_disk*d,uint64_t lba,uint16_t count,void*data,bool write
){
	ide_pio_channel*c;
	uint8_t command;
	uint8_t*bytes=data;
	size_t words;
	int r;
	if(unlikely(!d||!d->online||!data||!count||lba>d->sectors||count>d->sectors-lba))RET(EINVAL);
	if(unlikely(d->sector_size%2||count>IDE_PIO_SECTORS_PER_COMMAND))RET(EINVAL);
	c=&d->controller->channels[d->channel];
	if((r=ide_wait_idle(c))!=0)return r;
	ide_select(c,d->drive,lba);
	if(d->lba48){
		mmio_write8(c->command+IDE_REG_SECTOR_COUNT,(uint8_t)(count>>8));
		mmio_write8(c->command+IDE_REG_LBA_LOW,(uint8_t)(lba>>24));
		mmio_write8(c->command+IDE_REG_LBA_MID,(uint8_t)(lba>>32));
		mmio_write8(c->command+IDE_REG_LBA_HIGH,(uint8_t)(lba>>40));
		command=write?IDE_CMD_WRITE_PIO_EXT:IDE_CMD_READ_PIO_EXT;
	}else{
		if(unlikely(lba>0x0fffffff||count>IDE_PIO_SECTORS_PER_COMMAND))RET(EOVERFLOW);
		command=write?IDE_CMD_WRITE_PIO:IDE_CMD_READ_PIO;
	}
	mmio_write8(c->command+IDE_REG_SECTOR_COUNT,(uint8_t)count);
	mmio_write8(c->command+IDE_REG_LBA_LOW,(uint8_t)lba);
	mmio_write8(c->command+IDE_REG_LBA_MID,(uint8_t)(lba>>8));
	mmio_write8(c->command+IDE_REG_LBA_HIGH,(uint8_t)(lba>>16));
	mmio_write8(c->command+IDE_REG_COMMAND,command);
	words=d->sector_size/2;
	for(unsigned sector=0;sector<count;sector++){
		if((r=ide_wait_drq(c))!=0)return r;
		if(write){
			for(size_t i=0;i<words;i++){
				uint16_t word;
				memcpy(&word,bytes+i*2,sizeof(word));
				mmio_write16(c->command+IDE_REG_DATA,word);
			}
		}else for(size_t i=0;i<words;i++){
			uint16_t word=mmio_read16(c->command+IDE_REG_DATA);
			memcpy(bytes+i*2,&word,sizeof(word));
		}
		bytes+=d->sector_size;
	}
	if((r=ide_wait_idle(c))!=0)return r;
	return ide_read_status(c)&(IDE_STATUS_ERR|IDE_STATUS_DF)?EIO:0;
}

static int ide_flush(ide_pio_disk*d){
	ide_pio_channel*c;
	uint8_t command;
	int r;
	if(unlikely(!d||!d->online))RET(ENODEV);
	if(d->flush_ext)command=IDE_CMD_FLUSH_EXT;
	else if(d->flush)command=IDE_CMD_FLUSH;
	else RET(ENOTSUP);
	c=&d->controller->channels[d->channel];
	if((r=ide_wait_idle(c))!=0)return r;
	ide_select(c,d->drive,0);
	mmio_write8(c->command+IDE_REG_COMMAND,command);
	return ide_wait_idle(c);
}

static void ide_inquiry_field(uint8_t*out,size_t length,const char*value){
	memset(out,' ',length);
	if(value)memcpy(out,value,MIN(length,strlen(value)));
}

static int ide_inquiry(ide_pio_disk*d,scsi_command*cmd){
	uint8_t response[36]={0};
	if(unlikely(!cmd->data||cmd->direction!=SCSI_DATA_FROM_DEVICE||cmd->data_len<5||(cmd->cdb[1]&1)))RET(EINVAL);
	memzero(cmd->data,cmd->data_len);
	response[0]=SCSI_TYPE_DISK,response[1]=d->removable?0x80U:0;
	response[2]=6,response[3]=2,response[4]=31;
	ide_inquiry_field(response+8,8,"ATA");
	ide_inquiry_field(response+16,16,d->model);
	ide_inquiry_field(response+32,4,d->revision);
	memcpy(cmd->data,response,MIN(cmd->data_len,sizeof(response)));
	cmd->resid=0;
	return 0;
}

static int ide_capacity(ide_pio_disk*d,scsi_command*cmd,bool sixteen){
	uint8_t*out=cmd->data;
	uint64_t last=d->sectors-1;
	if(unlikely(cmd->direction!=SCSI_DATA_FROM_DEVICE||cmd->data_len<(sixteen?12:8)))RET(EINVAL);
	memzero(out,cmd->data_len);
	if(sixteen){
		scsi_put_be64(out,last);
		scsi_put_be32(out+8,d->sector_size);
	}else{
		scsi_put_be32(out,last>UINT32_MAX?UINT32_MAX:(uint32_t)last);
		scsi_put_be32(out+4,d->sector_size);
	}
	cmd->resid=0;
	return 0;
}

static int ide_rw(ide_pio_disk*d,scsi_command*cmd,bool sixteen,bool write){
	uint64_t lba=sixteen?scsi_get_be64(cmd->cdb+2):scsi_get_be32(cmd->cdb+2);
	uint32_t blocks=sixteen?scsi_get_be32(cmd->cdb+10):scsi_get_be16(cmd->cdb+7);
	uint32_t done=0;
	size_t bytes;
	bool fua=write&&!!(cmd->cdb[1]&SCSI_RW_FUA);
	int r;
	if(!blocks){
		if(unlikely(cmd->data_len||cmd->direction!=(write?SCSI_DATA_TO_DEVICE:SCSI_DATA_FROM_DEVICE)))RET(EIO);
		cmd->resid=0;
		return 0;
	}
	if(unlikely(blocks>SIZE_MAX/d->sector_size))RET(EOVERFLOW);
	bytes=(size_t)blocks*d->sector_size;
	if(unlikely(lba>d->sectors||blocks>d->sectors-lba||cmd->data_len!=bytes||cmd->direction!=(write?SCSI_DATA_TO_DEVICE:SCSI_DATA_FROM_DEVICE)))RET(EIO);
	while(done<blocks){
		uint16_t chunk=(uint16_t)MIN(blocks-done,IDE_PIO_SECTORS_PER_COMMAND);
		if((r=ide_pio_transfer(d,lba+done,chunk,(uint8_t*)cmd->data+(size_t)done*d->sector_size,write))!=0)return r;
		done+=chunk;
	}
	if(fua&&ide_flush(d)!=0)RET(EIO);
	cmd->resid=0;
	return 0;
}

static int ide_scsi_queue(scsi_command*cmd){
	ide_pio_controller*controller;
	ide_pio_disk*d;
	uint8_t*out;
	int r;
	if(unlikely(!cmd||!cmd->device||!cmd->device->host))RET(EINVAL);
	controller=cmd->device->host->hostdata;
	if(unlikely(!controller||cmd->device->target>=IDE_CHANNEL_COUNT*IDE_DRIVE_COUNT||cmd->device->lun))RET(ENODEV);
	d=&controller->disks[cmd->device->target];
	if(unlikely(!d->online))RET(ENODEV);
	if(d->atapi){
		switch(cmd->cdb[0]){
			case SCSI_OP_WRITE_10:
			case SCSI_OP_WRITE_16:
				RET(EROFS);
			case SCSI_OP_TEST_UNIT_READY:
			case SCSI_OP_REQUEST_SENSE:
			case SCSI_OP_INQUIRY:
			case SCSI_OP_READ_CAPACITY_10:
			case SCSI_OP_READ_10:
			case SCSI_OP_READ_12:
			case SCSI_OP_READ_16:
			case SCSI_OP_MODE_SENSE_6:
			case SCSI_OP_START_STOP_UNIT:
			case SCSI_OP_PREVENT_ALLOW:
			case SCSI_OP_READ_TOC:
			case SCSI_OP_GET_CONFIGURATION:
			case SCSI_OP_SERVICE_ACTION_IN:
			case SCSI_OP_SYNCHRONIZE_CACHE:
				r=ide_atapi_packet(
					d,cmd->cdb,cmd->cdb_len,cmd->direction,cmd->data,cmd->data_len
				);
				if(r)RET(r);
				cmd->resid=0;
				return 0;
			default:RET(ENOTSUP);
		}
	}
	switch(cmd->cdb[0]){
		case SCSI_OP_TEST_UNIT_READY:
			return cmd->direction==SCSI_DATA_NONE?0:EINVAL;
		case SCSI_OP_REQUEST_SENSE:
			if(cmd->direction!=SCSI_DATA_FROM_DEVICE||cmd->data_len<18)RET(EINVAL);
			out=cmd->data,memzero(out,cmd->data_len),out[0]=0x70,out[7]=10;
			cmd->resid=0;
			return 0;
		case SCSI_OP_INQUIRY:return ide_inquiry(d,cmd);
		case SCSI_OP_READ_CAPACITY_10:return ide_capacity(d,cmd,false);
		case SCSI_OP_SERVICE_ACTION_IN:
			if((cmd->cdb[1]&0x1f)!=SCSI_SAI_READ_CAPACITY_16)RET(ENOTSUP);
			return ide_capacity(d,cmd,true);
		case SCSI_OP_READ_10:return ide_rw(d,cmd,false,false);
		case SCSI_OP_WRITE_10:return ide_rw(d,cmd,false,true);
		case SCSI_OP_READ_16:return ide_rw(d,cmd,true,false);
		case SCSI_OP_WRITE_16:return ide_rw(d,cmd,true,true);
		case SCSI_OP_SYNCHRONIZE_CACHE:
			if(cmd->direction!=SCSI_DATA_NONE)RET(EINVAL);
			return ide_flush(d);
		default:RET(ENOTSUP);
	}
}

static const scsi_host_template ide_scsi_template={
	.name="ide-pio",
	.queuecommand=ide_scsi_queue,
};

static int ide_channel_init(
	ide_pio_controller*controller,unsigned channel,unsigned command_bar,unsigned control_bar
){
	ide_pio_channel*c=&controller->channels[channel];
	if(unlikely(!(controller->pdev->resource[command_bar].flags&PCI_RESOURCE_IO)||
		!(controller->pdev->resource[control_bar].flags&PCI_RESOURCE_IO)||
		pci_resource_len(controller->pdev,command_bar)<8||pci_resource_len(controller->pdev,control_bar)<2))return ENODEV;
	c->command=pci_iomap(controller->pdev,command_bar);
	c->control=pci_iomap(controller->pdev,control_bar);
	if(!c->command||!c->control)return EFAULT;
	c->available=true;
	return 0;
}

static int ide_probe_disks(ide_pio_controller*controller){
	unsigned online=0;
	for(unsigned channel=0;channel<IDE_CHANNEL_COUNT;channel++){
		if(!controller->channels[channel].available)continue;
		for(unsigned drive=0;drive<IDE_DRIVE_COUNT;drive++){
			ide_pio_disk*d=&controller->disks[channel*IDE_DRIVE_COUNT+drive];
			d->controller=controller,d->channel=channel,d->drive=drive;
			if(ide_identify(d)!=0&&ide_identify_packet(d)!=0)continue;
			d->online=true,online++;
			log_info("%s channel %u drive %u: %s (%llu sectors)",controller->pdev->name,channel,drive,d->model,(unsigned long long)d->sectors);
		}
	}
	return online?0:ENODEV;
}

static int ide_probe(pci_dev*pdev,const struct pci_device_id*id){
	ide_pio_controller*controller;
	unsigned disks=0;
	int r;
	(void)id;
	if(unlikely(!pdev||!(controller=zalloc(sizeof(*controller)))))RET(ENOMEM);
	controller->pdev=pdev;
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if(ide_channel_init(controller,0,IDE_PRIMARY_COMMAND_BAR,IDE_PRIMARY_CONTROL_BAR)==0)disks++;
	if(ide_channel_init(controller,1,IDE_SECONDARY_COMMAND_BAR,IDE_SECONDARY_CONTROL_BAR)==0)disks++;
	if(!disks){
		r=ENODEV;
		goto disable;
	}
	if(unlikely(!(controller->host=scsi_host_alloc(&ide_scsi_template,0)))){
		r=ENOMEM;
		goto disable;
	}
	controller->host->hostdata=controller,controller->host->max_id=IDE_CHANNEL_COUNT*IDE_DRIVE_COUNT;
	controller->host->max_lun=1,controller->host->max_sectors=IDE_PIO_SECTORS_PER_COMMAND;
	if((r=scsi_add_host(controller->host,pci_dma_device(pdev)))!=0)goto free_host;
	pci_set_drvdata(pdev,controller);
	if((r=ide_probe_disks(controller))!=0)goto remove_host;
	if((r=scsi_scan_host(controller->host))!=0&&r!=ENODEV)log_warn("%s SCSI scan failed: %s",pdev->name,strerror(r));
	if(!controller->host->device_count){
		r=ENODEV;
		goto remove_host;
	}
	log_info("%s: legacy IDE PIO controller with %u disk(s)",pdev->name,controller->host->device_count);
	return 0;
remove_host:
	pci_set_drvdata(pdev,NULL);
	(void)scsi_remove_host(controller->host);
free_host:
	scsi_host_free(controller->host);
disable:
	pci_clear_master(pdev),pci_disable_device(pdev);
fail:
	free(controller);
	return r;
}

static int ide_quiesce(pci_dev*pdev){
	ide_pio_controller*controller=pci_get_drvdata(pdev);
	return controller?scsi_remove_host(controller->host):0;
}

static void ide_remove(pci_dev*pdev){
	ide_pio_controller*controller=pci_get_drvdata(pdev);
	if(!controller)return;
	pci_set_drvdata(pdev,NULL);
	scsi_host_free(controller->host);
	pci_clear_master(pdev),pci_disable_device(pdev);
	free(controller);
}

static const struct pci_device_id ide_pio_ids[]={
	{.vendor=0x8086,.device=0x7010,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=0x8086,.device=0x7111,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=0x8086,.device=0x7199,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=0x8086,.device=0x7601,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=0x8086,.device=0x84ca,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=PCI_CLASS_STORAGE_IDE,
		.class_mask=0xffff00U,
	},
	{},
};

static pci_driver ide_pio_driver={
	.name="ide-pio",
	.id_table=ide_pio_ids,
	.probe=ide_probe,
	.quiesce=ide_quiesce,
	.remove=ide_remove,
};

REGISTER_PCI_DRIVER(ide_pio_driver);
