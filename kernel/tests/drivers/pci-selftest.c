/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI mock configuration-space self tests
 */

#define TAG "pci-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/pci/pci.h>
#include<kernel/mm/numa.h>
#include"../../drivers/pci/pci-internal.h"
#include"../../drivers/pci/brcmstb/brcmstb-pcie.h"
#include "pci-selftest.h"

#define TEST_PCIIOC_CONTROLLER ('P'<<24|'C'<<16|'I'<<8)

struct mock_pci{
	uint8_t config[PCI_CFG_SPACE_EXP_SIZE];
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
		if(m->probing[bar]){
			*value=m->bar_mask[bar];
			return 0;
		}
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
		if(value==UINT32_MAX){
			m->probing[bar]=true;
			return 0;
		}
		m->probing[bar]=false;
	}
	memcpy(m->config+where,&value,size);
	return 0;
}

static void mock_dword(struct mock_pci*m,unsigned where,uint32_t value){
	memcpy(m->config+where,&value,sizeof(value));
}

static struct mock_pci mock;

static __attribute__((noinline)) void test_numa_path(int*failed){
	pci_domain domain={.number=0};
	pci_bus root={.domain=&domain,.number=0};
	pci_dev bridge={.bus=&root};
	pci_bus child={.domain=&domain,.parent=&root,.self=&bridge,.number=1};
	pci_dev endpoint={.bus=&child};
	static char path[PCI_NUMA_PATH_MAX];
	strlcpy(bridge.name,"0000:00:01.0",sizeof(bridge.name));
	strlcpy(endpoint.name,"0000:01:00.0",sizeof(endpoint.name));
	if(pci_numa_path_format(&endpoint,path,sizeof(path))||strcmp(path,
		"/devices/pci0000:00/0000:00:01.0/0000:01:00.0/numa_node")){
		log_error("FAIL: PCI numa_node keeps bridge hierarchy in its sysfs path");
		(*failed)++;
	}
	{
		/* Keep the deep hierarchy fixture out of the arm64 test stack. */
		static pci_bus buses[17];
		static pci_dev bridges[17];
		static pci_dev deep_endpoint;
		pci_bus*parent=&root;
		static char deep_path[PCI_NUMA_PATH_MAX];
		memset(buses,0,sizeof(buses));
		memset(bridges,0,sizeof(bridges));
		memset(&deep_endpoint,0,sizeof(deep_endpoint));
		memset(deep_path,0,sizeof(deep_path));
		for(unsigned i=0;i<ARRAY_SIZE(buses);i++){
			bridges[i].bus=parent;
			snprintf(bridges[i].name,sizeof(bridges[i].name),
				"0000:%02x:01.0",i);
			buses[i].domain=&domain;
			buses[i].parent=parent;
			buses[i].self=&bridges[i];
			buses[i].number=(uint8_t)(i+1U);
			parent=&buses[i];
		}
		deep_endpoint.bus=parent;
		strlcpy(deep_endpoint.name,"0000:11:00.0",sizeof(deep_endpoint.name));
		if(pci_numa_path_format(&deep_endpoint,deep_path,sizeof(deep_path))||
			!strstr(deep_path,"0000:11:00.0/numa_node")){
			log_error("FAIL: PCI numa_node rejects a Linux-sized deep bridge hierarchy");
			(*failed)++;
		}
	}
}

static void proc_bus_name(char*name,size_t len,const pci_bus*bus){
#ifdef __arm__
	if(bus->domain->number==0)
		snprintf(name,len,"%02x",bus->number);
	else
#endif
		snprintf(name,len,"%04x:%02x",bus->domain->number,bus->number);
}

static __attribute__((noinline)) void test_procfs(int*failed){
	pci_dev*dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,NULL);
	file*root=NULL,*config=NULL,*devices=NULL;
	char bus_name[8],entry[16],text[64];
	static char path[PCI_NUMA_PATH_MAX];
	uint8_t header[7];
	size_t size=0,reads=0;
	intn_t result=0;
	bool bus_found=false;
	if(!dev||!dev->bus||!dev->bus->domain)return;
	{
		char path[96],value[32]={0},expected[32];
		file*node=NULL;
		size_t done=0;
		static char numa_path[PCI_NUMA_PATH_MAX];
		if(pci_numa_path_format(dev,numa_path,sizeof(numa_path))||
			snprintf(path,sizeof(path),"/sys%s",numa_path)<0||
			file_open(NULL,&node,path,FILE_READ|FILE_WRITE)!=0||
			file_read(node,value,sizeof(value)-1,&done)!=0){
			log_error("FAIL: Linux PCI numa_node exposes a writable mode");
			(*failed)++;
			if(node)file_unref(node);
			node=NULL;
		}else{
			value[done]=0;
			snprintf(expected,sizeof(expected),"%d\n",
				(int)strtol(value,NULL,10));
			if(strcmp(value,expected)){
				log_error("FAIL: Linux PCI numa_node has a decimal value");
				(*failed)++;
			}
			file_unref(node);
		}
	}
	proc_bus_name(bus_name,sizeof(bus_name),dev->bus);
	snprintf(
		path,sizeof(path),"/proc/bus/pci/%s/%02x.%x",
		bus_name,PCI_SLOT(dev->devfn),PCI_FUNC(dev->devfn)
	);
	if(
		file_open(NULL,&config,path,FILE_READ)!=0||file_get_size(config,&size)!=0||size!=dev->cfg_size||
		(size!=PCI_CFG_SPACE_SIZE&&size!=PCI_CFG_SPACE_EXP_SIZE)||file_read(config,header,4,&reads)!=0||reads!=4||
		header[0]!=(uint8_t)dev->vendor||header[1]!=(uint8_t)(dev->vendor>>8)||
		header[2]!=(uint8_t)dev->device||header[3]!=(uint8_t)(dev->device>>8)
	){
		log_error("FAIL: Linux /proc/bus/pci configuration node");
		(*failed)++;
		goto out;
	}
	if(
		file_set_pos(config,1)!=0||file_read(config,header,sizeof(header),&reads)!=0||reads!=sizeof(header)||
		file_ioctl(config,TEST_PCIIOC_CONTROLLER,0,NULL,&result)!=0||result!=dev->bus->domain->number||
		file_set_pos(config,(off_t)size+1)!=EINVAL
	){
		log_error("FAIL: Linux PCI seek and controller ioctl ABI");
		(*failed)++;
	}
	if(file_open(NULL,&root,"/proc/bus/pci",FILE_READ)!=0){
		log_error("FAIL: open Linux PCI procfs root");
		(*failed)++;
	}else{
		if(!root->fs||!root->fs->drv||strcmp(root->fs->drv->name,"proc")!=0){
			log_error("FAIL: PCI entries belong to the unified proc filesystem");
			(*failed)++;
		}
		for(size_t i=0,pos=0;i<258&&file_readdir(root,&pos,entry,sizeof(entry))==0;i++)
			if(strcmp(entry,bus_name)==0){
				bus_found=true;
				break;
			}
		if(!bus_found){
			log_error("FAIL: Linux PCI architecture-specific bus directory name");
			(*failed)++;
		}
	}
	if(
		file_open(NULL,&devices,"/proc/bus/pci/devices",FILE_READ)!=0||
		file_read(devices,text,sizeof(text),&reads)!=0||!reads
	){
		log_error("FAIL: Linux /proc/bus/pci/devices listing");
		(*failed)++;
	}
	out:
	if(devices)file_unref(devices);
	if(config)file_unref(config);
	if(root)file_unref(root);
}

static int brcmstb_pcie_selftest(void){
	brcmstb_pcie pcie={0};
	void*address=NULL;
	int failed=0;
	pcie.mmio_size=0x9310;
	pcie.host.bus_start=0;
	pcie.host.bus_end=1;
	if(!(pcie.base=zalloc(pcie.mmio_size)))return ENOMEM;
	if(
		brcmstb_encode_inbound_size(1ULL<<12)!=0x1c||
		brcmstb_encode_inbound_size(1ULL<<15)!=0x1f||
		brcmstb_encode_inbound_size(1ULL<<16)!=1||
		brcmstb_encode_inbound_size(1ULL<<32)!=17||
		brcmstb_encode_inbound_size(3ULL<<30)!=0
	)failed++;
	if(
		brcmstb_config_address(&pcie,0,0,4092,4,&address)!=0||address!=pcie.base+4092||
		brcmstb_config_address(&pcie,0,1,0,4,&address)!=ENODEV||
		brcmstb_config_address(&pcie,0,0,3,2,&address)!=EINVAL||
		brcmstb_config_address(&pcie,2,0,0,4,&address)!=EINVAL||
		brcmstb_config_address(&pcie,1,0x10,4,4,&address)!=ENODEV
	)failed++;
	mmio_write32(pcie.base+PCIE_MISC_PCIE_STATUS,PCIE_STATUS_PHYLINKUP|PCIE_STATUS_DL_ACTIVE);
	if(
		brcmstb_config_address(&pcie,1,0x10,4,4,&address)!=0||address!=pcie.base+PCIE_EXT_CFG_DATA+4||
		mmio_read32(pcie.base+PCIE_EXT_CFG_INDEX)!=((1U<<20)|(0x10U<<12))
	)failed++;
	pcie.dma_size=3ULL<<30;
	if(
		brcmstb_program_inbound_window(&pcie)!=0||
		(mmio_read32(pcie.base+PCIE_MISC_RC_BAR1_CONFIG_LO+8)&PCIE_RC_BAR_SIZE_MASK)!=17||
		(mmio_read32(pcie.base+PCIE_MISC_MISC_CTRL)&PCIE_MISC_CTRL_SCB0_SIZE)!=(17U<<27)
	)failed++;
	free(pcie.base);
	return failed?EIO:0;
}

typedef struct test_pci_config_mode{
	unsigned bus_shift;
	unsigned config_size;
}test_pci_config_mode;

static int test_pci_config_address(
	const test_pci_config_mode*mode,uint8_t bus_start,uint8_t bus_end,
	uint64_t region_size,uintptr_t base,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,void**address
){
	uint64_t offset;
	if(unlikely(!mode||!address||bus<bus_start||bus>bus_end))RET(EINVAL);
	if(unlikely(
		(size!=1&&size!=2&&size!=4)||(where&(size-1))||
		where>=mode->config_size||size>mode->config_size-where
	))RET(EINVAL);
	offset=((uint64_t)(bus-bus_start)<<mode->bus_shift)|
		((uint64_t)devfn<<(mode->bus_shift-8))|where;
	if(unlikely(offset>region_size||size>region_size-offset))RET(EFAULT);
	*address=(void*)(base+(uintptr_t)offset);
	return 0;
}

static int pci_generic_host_mapping_selftest(void){
	const test_pci_config_mode cam={.bus_shift=16,.config_size=PCI_CFG_SPACE_SIZE};
	const test_pci_config_mode ecam={.bus_shift=20,.config_size=PCI_CFG_SPACE_EXP_SIZE};
	const uintptr_t base=0x10000000;
	void*address=NULL;
	uint64_t region_size=2ULL<<cam.bus_shift;
	if(
		test_pci_config_address(&cam,2,3,region_size,base,3,0x11,0xfc,4,&address)!=0||
		(uintptr_t)address!=base+(1U<<16)+(0x11U<<8)+0xfc||
		test_pci_config_address(&cam,2,3,region_size,base,2,0,0x100,1,&address)!=EINVAL||
		test_pci_config_address(&cam,2,3,region_size,base,2,0,3,2,&address)!=EINVAL||
		test_pci_config_address(&cam,2,3,region_size,base,4,0,0,4,&address)!=EINVAL
	)return EIO;
	region_size=2ULL<<ecam.bus_shift;
	if(
		test_pci_config_address(&ecam,2,3,region_size,base,3,0x11,0xabc,4,&address)!=0||
		(uintptr_t)address!=base+(1U<<20)+(0x11U<<12)+0xabc||
		test_pci_config_address(&ecam,2,3,region_size,base,2,0,0xffc,4,&address)!=0||
		test_pci_config_address(&ecam,2,3,region_size,base,2,0,0x1000,1,&address)!=EINVAL
	)return EIO;
	region_size=1ULL<<ecam.bus_shift;
	if(test_pci_config_address(&ecam,2,3,region_size,base,3,0,0,4,&address)!=EFAULT)return EIO;
	return 0;
}

static int pci_selftest(void){
	pci_host_bridge host={0};
	pci_bus bus={0};
	pci_dev dev={0};
	uint32_t value;
	uint8_t bytes[9],written[9];
	size_t done;
	int failed=0;
	memzero(&mock,sizeof(mock));
	test_numa_path(&failed);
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
	dev.cfg_size=PCI_CFG_SPACE_EXP_SIZE;
	for(unsigned i=0;i<sizeof(bytes);i++)mock.config[0x101+i]=(uint8_t)(0xa0+i);
	memzero(bytes,sizeof(bytes));
	if(pci_user_config_read(&dev,0x101,bytes,sizeof(bytes),&done)!=0||done!=sizeof(bytes)){
		log_error("FAIL: procfs arbitrary-offset configuration read");
		failed++;
	}else for(unsigned i=0;i<sizeof(bytes);i++)if(bytes[i]!=(uint8_t)(0xa0+i)){
		log_error("FAIL: procfs configuration read contents");
		failed++;
		break;
	}
	for(unsigned i=0;i<sizeof(written);i++)written[i]=(uint8_t)(0x30+i);
	if(
		pci_user_config_write(&dev,0x101,written,sizeof(written),&done)!=0||done!=sizeof(written)||
		memcmp(mock.config+0x101,written,sizeof(written))!=0
	){
		log_error("FAIL: procfs arbitrary-offset configuration write");
		failed++;
	}
	if(
		pci_user_config_read(&dev,4094,bytes,4,&done)!=0||done!=2||
		pci_user_config_write(&dev,4094,written,4,&done)!=0||done!=2||memcmp(mock.config+4094,written,2)!=0||
		pci_user_config_write(&dev,4096,written,1,&done)!=0||done!=0
	){
		log_error("FAIL: procfs 4096-byte configuration boundary");
		failed++;
	}
	dev.cfg_size=PCI_CFG_SPACE_SIZE;
	if(
		pci_user_config_read(&dev,254,bytes,4,&done)!=0||done!=2||
		pci_user_config_write(&dev,254,written,4,&done)!=0||done!=2||memcmp(mock.config+254,written,2)!=0||
		pci_user_config_read(&dev,256,bytes,1,&done)!=0||done!=0
	){
		log_error("FAIL: procfs 256-byte configuration boundary");
		failed++;
	}
	mock.bar_mask[0]=0xfffff000;
	if(pci_probe_bars(&dev)!=0||dev.resource[0].size!=0x1000||dev.resource[0].flags!=PCI_RESOURCE_MEM){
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
	test_procfs(&failed);
	if(pci_generic_host_mapping_selftest()!=0){
		log_error("FAIL: generic PCI CAM/ECAM address mapping");
		failed++;
	}
	if(brcmstb_pcie_selftest()!=0){
		log_error("FAIL: BCM2711 PCIe controller logic");
		failed++;
	}
	if (pci_rrs_selftest() != 0) {
		log_error("FAIL: PCI RRS visibility and vendor retry");
		failed++;
	}
	if (pci_link_selftest() != 0) {
		log_error("FAIL: PCI secondary link readiness");
		failed++;
	}
	if (pci_late_endpoints_selftest() != 0) {
		log_error("FAIL: PCI late endpoint discovery");
		failed++;
	}
	if(failed)log_error("PCI self-test: %d failures",failed);
	else log_info("PCI self-test: all checks passed");
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	pci,"pci","PCI self test",pci_selftest,
	SELFTEST_DEFAULT
);
