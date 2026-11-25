/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AHCI command-format self test
 */

#define TAG "ahci-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include"../../drivers/storage/ata/ahci-internal.h"

static void set_ata_string(uint16_t*words,size_t count,const char*value){
	for(size_t i=0;i<count;i++){
		uint8_t a=' ',b=' ';
		if(i*2<strlen(value))a=(uint8_t)value[i*2];
		if(i*2+1<strlen(value))b=(uint8_t)value[i*2+1];
		words[i]=((uint16_t)a<<8)|b;
	}
}

int ahci_selftest(void){
	uint8_t fis[64];
	uint8_t inquiry[5];
	uint8_t sector[512]={0};
	uint16_t identify[256];
	ahci_port port={0};
	ahci_hba*hba=NULL;
	scsi_host*host=NULL;
	scsi_device*device=NULL;
	scsi_command command={0};
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	log_debug("=== AHCI self test start ===");
	if(!(device=zalloc(sizeof(*device)))||
		!(host=zalloc(sizeof(*host)))){
		log_error("FAIL: allocate a synthetic SCSI disk and host");
		free(device),free(host);
		return ENOMEM;
	}
	device->host=host,command.device=device;
	ahci_build_fis(fis,ATA_CMD_WRITE_DMA_EXT,0x112233445566ULL,0x1234,true);
	check(
		fis[0]==0x27&&fis[1]==0x80&&fis[2]==ATA_CMD_WRITE_DMA_EXT&&fis[4]==0x66&&fis[5]==0x55&&fis[6]==0x44&&fis[8]==0x33&&
		fis[9]==0x22&&fis[10]==0x11&&fis[12]==0x34&&fis[13]==0x12,
		"build a 48-bit register FIS"
	);
	memzero(identify,sizeof(identify));
	identify[83]=BIT(14)|BIT(13)|BIT(12)|BIT(10);
	identify[100]=0x5678,identify[101]=0x1234;
	identify[106]=BIT(14)|BIT(12),identify[117]=2048;
	set_ata_string(identify+27,20,"BIGFOOT SATA DISK");
	set_ata_string(identify+23,4,"1.0");
	check(
		ahci_parse_identify(&port,identify)==0&&port.lba48&&port.flush&&port.flush_ext&&
		ahci_flush_command(&port)==ATA_CMD_FLUSH_EXT&&port.sectors==0x12345678&&port.sector_size==4096,
		"parse LBA48 capacity, sector size and extended flush"
	);
	check(!strcmp(port.model,"BIGFOOT SATA DISK")&&!strcmp(port.revision,"1.0"),"decode ATA identification strings");
	memzero(identify,sizeof(identify));
	identify[60]=0x1000,identify[83]=BIT(14)|BIT(12);
	check(
		ahci_parse_identify(&port,identify)==0&&!port.lba48&&port.flush&&!port.flush_ext&&ahci_flush_command(&port)==ATA_CMD_FLUSH,
		"select legacy flush from valid IDENTIFY capability bits"
	);
	hba=zalloc(sizeof(*hba));
	check(hba!=NULL,"allocate a synthetic HBA");
	if(hba){
		pci_dev pci={0};
		struct device dma_device={0};
		hba->ports[0]=port,hba->ports[0].hba=hba;
		pci.dev=&dma_device,hba->pdev=&pci,hba->dma_dev=pci_dma_device(&pci);
		check(ahci_port_dma_device(&hba->ports[0])==&dma_device,
			"use the PCI endpoint device for AHCI DMA");
		hba->dma_dev=NULL;
		check(!ahci_port_dma_device(&hba->ports[0]),
			"reject AHCI DMA when no endpoint device is available");
		hba->ports[0].online=true;
		host->hostdata=hba;
		command.cdb[0]=SCSI_OP_INQUIRY,command.cdb_len=6;
		command.direction=SCSI_DATA_FROM_DEVICE;
		command.data=inquiry,command.data_len=sizeof(inquiry),command.resid=sizeof(inquiry);
		check(ahci_scsi_queue(&command)==0&&command.resid==0&&inquiry[0]==SCSI_TYPE_DISK&&inquiry[4]==31,"serve the minimum five-byte SCSI INQUIRY");
		memzero(&command,sizeof(command)),command.device=device;
		command.cdb[0]=SCSI_OP_READ_10,command.cdb_len=10;
		command.direction=SCSI_DATA_FROM_DEVICE;
		check(ahci_scsi_queue(&command)==0&&command.resid==0,"complete a zero-block SCSI read without issuing ATA I/O");
		memzero(&command,sizeof(command)),command.device=device;
		command.cdb[0]=SCSI_OP_WRITE_10,command.cdb[1]=SCSI_RW_FUA;
		command.cdb_len=10,command.cdb[8]=1;
		command.direction=SCSI_DATA_TO_DEVICE;
		command.data=sector,command.data_len=sizeof(sector);
		hba->ports[0].flush=false,hba->ports[0].flush_ext=false;
		check(ahci_scsi_queue(&command)==ENOTSUP,"reject FUA writes when the device cannot flush its cache");
		free(hba);
	}
	free(device),free(host);
	memzero(identify,sizeof(identify));
	check(ahci_parse_identify(&port,identify)==EINVAL,"reject an empty IDENTIFY response");
	log_info("=== AHCI self test done: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ahci,"ahci","AHCI self test",ahci_selftest,SELFTEST_DEFAULT);
