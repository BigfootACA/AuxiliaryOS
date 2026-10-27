/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "pci-acpi"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-boot.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include"acpi.h"

struct x86_ecam{
	pci_host_bridge host;
	uint8_t*base;
	size_t size;
};

static int config_address(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,void**out){
	struct x86_ecam*ecam=host->sysdata;
	if(bus<host->bus_start||bus>host->bus_end||(size!=1&&size!=2&&size!=4)||
		where>=4096||size>4096-where||where&(size-1))return EINVAL;
	*out=ecam->base+((size_t)(bus-host->bus_start)<<20)+((size_t)devfn<<12)+where;
	return 0;
}

static int config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value){
	void*address;
	CHKRET(config_address(host,bus,devfn,where,size,&address));
	if(size==1)*value=mmio_read8(address);
	else if(size==2)*value=mmio_read16(address);
	else *value=mmio_read32(address);
	return 0;
}

static int config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value){
	void*address;
	CHKRET(config_address(host,bus,devfn,where,size,&address));
	if(size==1)mmio_write8(address,value);
	else if(size==2)mmio_write16(address,value);
	else mmio_write32(address,value);
	return 0;
}

static int map_resource(pci_host_bridge*host,struct pci_resource*res){
	struct x86_ecam*ecam=host->sysdata;
	uint64_t base=res->bus_addr;
	if(!res->size||(res->size&(res->size-1))||base&(res->size-1)||res->size-1>UINT64_MAX-base)return EINVAL;
	uint64_t end=base+res->size-1;
	if(res->flags&PCI_RESOURCE_IO)return ENOTSUP;
	if(base<PAGE_SIZE||end>PHY_ADDR_MAX||end>=VIRT_MEMORY_SIZE)return ERANGE;
	if(base<host->ecam+ecam->size&&host->ecam<=end)return EBUSY;
	/* APIC, MSI and platform registers occupy this fixed x86 aperture. */
	if(base<SIZE_4GB&&end>=0xfec00000)return EBUSY;
	memory_map item;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++){
		if(item.type==MEM_MMIO)continue;
		if(base<item.base+item.size&&item.base<=end)return EBUSY;
	}
	res->virt=(void*)mm_map_kernel_phy_mem(base,res->size,MEM_MMIO,(memory_map_flags){.num=MEM_FLAG_RW});
	if(!res->virt)return ENOMEM;
	res->cpu_addr=base;
	return 0;
}

static int map_irq(pci_dev*dev){(void)dev;return -1;}

static void x86_pci_init(void){
	size_t size;
	uint64_t phys=acpi_boot_find_table("MCFG",&size);
	if(!phys||size<60){log_warn("no PCI ECAM description");return;}
	uint8_t*table=(void*)mm_map_kernel_phy_mem(phys,size,MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_RO});
	if(!table)return;
	for(size_t off=44;off+16<=size;off+=16){
		uint8_t*p=table+off;
		uint64_t base=acpi_le64(p);
		uint16_t segment=acpi_le16(p+8);
		unsigned start=p[10],end=p[11];
		if(start>end||base&((1<<20)-1)||!base||segment||
			base>PHY_ADDR_MAX-((uint64_t)(end+1)<<20)){
			log_warn("unsupported MCFG segment %u",segment);
			continue;
		}
		struct x86_ecam*ecam=zalloc(sizeof(*ecam));
		if(!ecam)return;
		ecam->size=(size_t)(end-start+1)<<20;
		ecam->host=(pci_host_bridge){
			.ops={.read=config_read,.write=config_write,.map_resource=map_resource,.map_irq=map_irq},
			.sysdata=ecam,.domain={.number=segment},.bus_start=start,.bus_end=end,
			.cfg_size=4096,.ecam=base+((uint64_t)start<<20),.of_node=-1,.preserve_config=true,
		};
		ecam->base=(void*)mm_map_kernel_phy_mem(ecam->host.ecam,ecam->size,MEM_MMIO,(memory_map_flags){.num=MEM_FLAG_RW});
		if(!ecam->base){free(ecam);continue;}
		extern const struct pci_msi_ops x86_msi_ops;
		int error=pci_msi_host_register(&ecam->host,&x86_msi_ops,NULL);
		if(!error)error=pci_register_host_bridge(&ecam->host);
		if(error)log_warn("PCI host initialization failed: %d",error);
		/* The host and interrupt controller retain permanent boot ownership. */
		break;
	}
}
REGISTER_TASK_INIT(x86_pci_init);
