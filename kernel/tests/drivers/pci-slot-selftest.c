/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "pci-slot-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/pci/pci-internal.h"

struct slot_test{
	pci_host_bridge host;
	uint32_t config[3][64];
	bool probing[3];
	unsigned child_slots;
};

static int slot_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned off,unsigned size,uint32_t*value){
	struct slot_test*t=host->sysdata;
	unsigned index=bus?1+PCI_FUNC(devfn):0;
	*value=UINT32_MAX;
	if(bus==1)t->child_slots|=1U<<PCI_SLOT(devfn);
	if(bus>1||index>2||(!bus&&devfn)||off>=256)return 0;
	if(t->probing[index]&&off==PCI_BASE_ADDRESS_0)*value=bus?0xffe00000U:0xfffff000U;
	else *value=t->config[index][off/4]>>(8*(off&3));
	if(size<4)*value&=(1U<<(size*8))-1;
	return 0;
}

static int slot_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned off,unsigned size,uint32_t value){
	struct slot_test*t=host->sysdata;
	unsigned index=bus?1+PCI_FUNC(devfn):0;
	uint32_t mask=size==4?UINT32_MAX:((1U<<(size*8))-1)<<(8*(off&3));
	if(bus>1||index>2||off>=256)return EINVAL;
	if(off==PCI_BASE_ADDRESS_0){
		t->probing[index]=value==UINT32_MAX;
		if(t->probing[index])return 0;
	}
	if(off>=0x14&&off<(!bus?0x18:0x28))return 0;
	t->config[index][off/4]=(t->config[index][off/4]&~mask)|((value<<(8*(off&3)))&mask);
	return 0;
}

static int slot_case(unsigned type,bool pcie){
	struct slot_test*t=zalloc(sizeof(*t));
	unsigned expected=pcie&&(type==4||type==6)?3:65;
	int r=ENOMEM;
	if(!t)return r;
	t->host=(pci_host_bridge){.sysdata=t,.bus_end=1,.window_count=1,
		.ops={.read=slot_read,.write=slot_write},.domain={.number=0xffe0},
		.windows={{.bus_start=0x10000000,.cpu_start=0x10000000,.size=61U<<20,.flags=PCI_RESOURCE_MEM}}};
	t->host.domain.host=&t->host;
	t->config[0][0]=0x011c17cb;
	t->config[0][1]=pcie?PCI_STATUS_CAP_LIST<<16:0;
	t->config[0][2]=0x06040000;
	t->config[0][3]=PCI_HEADER_TYPE_BRIDGE<<16;
	t->config[0][0x18/4]=0x10100;
	t->config[0][0x34/4]=0x80;
	t->config[0][0x80/4]=PCI_CAP_ID_EXP|(type<<20);
	for(unsigned i=1;i<3;i++){
		t->config[i][0]=0x110e17cb;
		t->config[i][2]=0xff000000;
		t->config[i][3]=PCI_HEADER_TYPE_MULTI<<16;
	}
	if((r=pci_scan_host(&t->host)))goto out;
	if(t->host.device_count!=expected||t->child_slots!=(expected==3?1:UINT32_MAX)){r=EIO;goto out;}
	if(expected==3){
		if((r=pci_assign_resources(&t->host)))goto out;
		for(pci_bus*b=t->host.domain.buses;b;b=b->next)
			for(pci_dev*d=b->devices;d;d=d->next)
				if(!d->resource[0].assigned){r=EIO;goto out;}
	}
out:
	{
		int cleanup=pci_scan_cleanup(&t->host);
		if(cleanup)return cleanup;
	}
	free(t);
	return r;
}

static int pci_slot_selftest(void){
	int r;
	if((r=slot_case(4,true))||(r=slot_case(6,true))||
		(r=slot_case(5,true))||(r=slot_case(0,false)))return r;
	log_debug("PCIe single-slot scan, multifunction and BAR allocation passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(pci_slot,"pci-slot","PCIe link slot enumeration",pci_slot_selftest,SELFTEST_DEFAULT);
