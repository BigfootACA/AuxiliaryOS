/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI mock configuration-space self tests
 */

#define TAG "pci-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/log.h>
#include<kernel/pci.h>
#include"pci-internal.h"

struct mock_pci{
	uint8_t config[4096];
	uint32_t bar_mask[PCI_NUM_BARS];
	bool probing[PCI_NUM_BARS];
};

static int mock_read(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value
){
	struct mock_pci*m=host->sysdata;
	unsigned bar;
	if(bus!=host->bus_start||devfn||where+size>sizeof(m->config))RET(EIO);
	if(size==4&&where>=PCI_BASE_ADDRESS_0&&where<PCI_BASE_ADDRESS_0+24){
		bar=(where-PCI_BASE_ADDRESS_0)/4;
		if(m->probing[bar]){*value=m->bar_mask[bar];return 0;}
	}
	*value=0;
	memcpy(value,m->config+where,size);
	return 0;
}

static int mock_write(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value
){
	struct mock_pci*m=host->sysdata;
	unsigned bar;
	if(bus!=host->bus_start||devfn||where+size>sizeof(m->config))RET(EIO);
	if(size==4&&where>=PCI_BASE_ADDRESS_0&&where<PCI_BASE_ADDRESS_0+24){
		bar=(where-PCI_BASE_ADDRESS_0)/4;
		if(value==0xffffffffU){m->probing[bar]=true;return 0;}
		m->probing[bar]=false;
	}
	memcpy(m->config+where,&value,size);
	return 0;
}

static void mock_dword(struct mock_pci*m,unsigned where,uint32_t value){
	memcpy(m->config+where,&value,sizeof(value));
}

static struct mock_pci mock;

int pci_selftest(void){
	pci_host_bridge host={0};
	pci_bus bus={0};
	pci_dev dev={0};
	uint32_t value;
	int failed=0;
	memzero(&mock,sizeof(mock));
	host.ops.read=mock_read,host.ops.write=mock_write;
	host.sysdata=&mock,host.bus_start=0,host.bus_end=0;
	host.domain.host=&host,bus.domain=&host.domain,bus.number=0;
	dev.bus=&bus,dev.header_type=PCI_HEADER_TYPE_NORMAL;
	mock_dword(&mock,PCI_VENDOR_ID,0x56781234);
	if(pci_read_config_dword(&dev,PCI_VENDOR_ID,&value)!=0||value!=0x56781234){
		log_error("FAIL: mock dword configuration read");
		failed++;
	}
	if(pci_bus_read_config(&bus,0,1,2,&value)!=EINVAL){
		log_error("FAIL: unaligned configuration access rejected");
		failed++;
	}
	mock.bar_mask[0]=0xfffff000;
	if(pci_probe_bars(&dev)!=0||dev.resource[0].size!=0x1000||
		dev.resource[0].flags!=PCI_RESOURCE_MEM){
		log_error("FAIL: 32-bit memory BAR probing");
		failed++;
	}
	mock_dword(&mock,PCI_STATUS,PCI_STATUS_CAP_LIST);
	mock.config[PCI_CAPABILITY_LIST]=0x40;
	mock.config[0x40]=PCI_CAP_ID_MSI;
	if(pci_find_capability(&dev,PCI_CAP_ID_MSI)!=0x40){
		log_error("FAIL: conventional capability walking");
		failed++;
	}
	if(failed)log_error("PCI self-test: %d failures",failed);
	else log_info("PCI self-test: all checks passed");
	return failed?EIO:0;
}

void pci_run_selftest(void){(void)pci_selftest();}
