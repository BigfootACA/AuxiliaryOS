// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-pcie-config-test"
#include<kernel/tests/selftest.h>
#include<kernel/mm/memory.h>

typedef struct qcom_config_test{
	qcom_pcie pcie;
	qcom_pcie_cfg cfg;
	device dev;
	device_mem mem[5];
	uint32_t regs[5][1024];
	uint8_t*config;
	char blob[512];
	fdt tree;
}qcom_config_test;

typedef struct qcom_config_case{
	bool downstream,ecam;
	uint64_t base,size;
}qcom_config_case;

static int qcom_config_setup(qcom_config_test*t,const qcom_config_case*c){
	static const char upstream_names[]="parf\0dbi\0atu\0config\0phy";
	static const char downstream_names[]="parf\0dm_core\0iatu\0conf\0phy";
	memzero(&t->pcie,sizeof(t->pcie));
	memzero(t->regs,sizeof(t->regs));
	memzero(t->config,3U*ECAM_BUS_SIZE);
	t->tree=t->blob;
	if(fdt_create_empty_tree(t->blob,sizeof(t->blob)))return EINVAL;
	if(fdt_setprop(t->tree,0,"reg-names",c->downstream?downstream_names:upstream_names,
		c->downstream?sizeof(downstream_names):sizeof(upstream_names)))return EINVAL;
	for(unsigned i=0;i<ARRAYLEN(t->mem);i++){
		t->mem[i]=(device_mem){.base=(uintn_t)t->regs[i],.real=0x34000000U+i*0x1000U,
			.length=sizeof(t->regs[i]),.next=i+1<ARRAYLEN(t->mem)?&t->mem[i+1]:NULL};
	}
	t->mem[3].base=(uintn_t)t->config;
	t->mem[3].real=c->base,t->mem[3].length=c->size;
	t->dev.res=t->mem;
	t->dev.of=(of_node){.fdt=&t->tree,.node=0};
	t->cfg=(qcom_pcie_cfg){.ip=QCOM_PCIE_1_21_0,.downstream_binding=c->downstream};
	t->pcie.dev=&t->dev,t->pcie.cfg=&t->cfg;
	t->pcie.host.sysdata=&t->pcie,t->pcie.host.bus_end=255;
	t->pcie.host.windows[0]=(struct pci_window){.cpu_start=UINT64_C(0x4a0000000),
		.bus_start=0x60000000,.size=0x100000,.flags=PCI_RESOURCE_MEM};
	t->pcie.host.window_count=1;
	t->pcie.atu_region_count=4,t->pcie.atu_region_align=4096;
	t->pcie.atu_region_limit=UINT32_MAX,t->pcie.atu_unrolled=true;
	spinlock_init(&t->pcie.config_lock);
	mmio_write32(t->regs[1],0x010e17cb);
	mmio_write16((uint8_t*)t->regs[1]+PCI_STATUS,PCI_STATUS_CAP_LIST);
	mmio_write8((uint8_t*)t->regs[1]+PCI_CAPABILITY_LIST,0x40);
	mmio_write16((uint8_t*)t->regs[1]+0x40,PCI_CAP_ID_EXP);
	mmio_write16((uint8_t*)t->regs[1]+0x40+PCI_EXP_LNKSTA,PCI_EXP_LNKSTA_DLLLA);
	mmio_write32(t->config,UINT32_MAX);
	return 0;
}

static int qcom_pcie_config_selftest(void){
	static const qcom_config_case cases[]={
		{false,true,UINT64_C(0x480000000),0x10000000},
		{true,true,UINT64_C(0x480000000),0x10000000},
		{true,false,UINT64_C(0x480000000),4096},
		{false,false,UINT64_C(0x480100000),0x10000000},
	};
	qcom_config_test*t=zalloc(sizeof(*t));
	unsigned passed=0,failed=0;
	uint32_t value=0;
	int r;
	#define check(ok,what) do{if(ok)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)
	if(!t)return ENOMEM;
	if(!(t->config=zalloc(3U*ECAM_BUS_SIZE))){free(t);return ENOMEM;}
	for(unsigned i=0;i<ARRAYLEN(cases);i++){
		const qcom_config_case*c=&cases[i];
		unsigned stride=PCIE_ATU_UNROLL_STRIDE/4;
		unsigned memory=c->ecam?2U*stride:stride;
		if((r=qcom_config_setup(t,c))!=0){free(t->config),free(t);return r;}
		r=qcom_pcie_map_resources(&t->pcie);
		check(!r,"map upstream and downstream apertures of different sizes and alignments");
		if(r)continue;
		r=qcom_pcie_program_windows(&t->pcie);
		bool config=!c->ecam||
			(t->regs[2][PCIE_ATU_REGION_CTRL1/4]==PCIE_ATU_TYPE_CFG0&&
			 t->regs[2][stride+PCIE_ATU_REGION_CTRL1/4]==PCIE_ATU_TYPE_CFG1&&
			 (t->regs[2][PCIE_ATU_REGION_CTRL2/4]&PCIE_ATU_CFG_SHIFT_MODE)&&
			 (t->regs[2][stride+PCIE_ATU_REGION_CTRL2/4]&PCIE_ATU_CFG_SHIFT_MODE));
		check(!r&&config&&t->regs[2][memory+PCIE_ATU_LOWER_TARGET/4]==0x60000000,
			"keep configuration iATU regions separate from memory windows");
		r=qcom_pcie_config_read(&t->pcie.host,0,0,PCI_VENDOR_ID,4,&value);
		check(!r&&value==0x010e17cb,"read the root port through DBI despite a large aperture");
		if(r||value!=0x010e17cb)continue;
		r=qcom_pcie_config_write(&t->pcie.host,0,0,PCI_COMMAND,2,PCI_COMMAND_MEMORY);
		check(!r&&mmio_read16((uint8_t*)t->regs[1]+PCI_COMMAND)==PCI_COMMAND_MEMORY,
			"write root configuration through DBI");
		mmio_write32(t->config+(c->ecam?ECAM_BUS_SIZE:0),0x06231179);
		r=qcom_pcie_config_read(&t->pcie.host,1,0,0,4,&value);
		check(!r&&value==0x06231179&&t->regs[2][PCIE_ATU_REGION_CTRL1/4]==PCIE_ATU_TYPE_CFG0,
			"route a directly attached device through a Type 0 iATU window");
		r=qcom_pcie_config_read(&t->pcie.host,1,PCI_DEVFN(1,0),0,4,&value);
		check(r==ENODEV&&value==UINT32_MAX,"reject nonexistent slots on the immediate PCIe bus");
		mmio_write32(t->config+(c->ecam?2U*ECAM_BUS_SIZE+(PCI_DEVFN(3,1)<<12):0),0x02201179);
		r=qcom_pcie_config_read(&t->pcie.host,2,PCI_DEVFN(3,1),0,4,&value);
		unsigned region=c->ecam?stride:0;
		check(!r&&value==0x02201179&&t->regs[2][region+PCIE_ATU_REGION_CTRL1/4]==PCIE_ATU_TYPE_CFG1&&
			t->regs[2][region+PCIE_ATU_LOWER_TARGET/4]==(c->ecam?0:((2U<<24)|(3U<<19)|(1U<<16))),
			"route a switched function through a Type 1 iATU window");
	}
	if((r=qcom_config_setup(t,&cases[3]))!=0){free(t->config),free(t);return r;}
	t->cfg.ecam_window=true;
	unsigned stride=PCIE_ATU_UNROLL_STRIDE/4;
	t->regs[2][2U*stride+PCIE_ATU_LOWER_TARGET/4]=0x5a5a5a5a;
	r=qcom_pcie_map_resources(&t->pcie);
	check(!r&&!t->pcie.native_ecam&&!t->pcie.ecam_layout&&!t->pcie.host.ecam,
		"existing translated config resource overrides optional ECAM placement policy");
	if(!r)r=qcom_pcie_program_windows(&t->pcie);
	check(!r&&t->regs[2][stride+PCIE_ATU_REGION_CTRL1/4]==PCIE_ATU_TYPE_MEM&&
		t->regs[2][stride+PCIE_ATU_LOWER_TARGET/4]==0x60000000&&
		t->regs[2][2U*stride+PCIE_ATU_LOWER_TARGET/4]==0x5a5a5a5a,
		"translated config reserves region zero and programs its host memory window in region one");
	mmio_write32(t->config,0x02201179);
	if(!r)r=qcom_pcie_config_read(&t->pcie.host,2,PCI_DEVFN(3,1),0,4,&value);
	check(!r&&value==0x02201179&&t->regs[2][PCIE_ATU_REGION_CTRL1/4]==PCIE_ATU_TYPE_CFG1&&
		t->regs[2][stride+PCIE_ATU_LOWER_TARGET/4]==0x60000000&&
		t->regs[2][2U*stride+PCIE_ATU_LOWER_TARGET/4]==0x5a5a5a5a,
		"translated config access preserves the programmed memory region and unused ECAM region");
	if((r=qcom_config_setup(t,&cases[0]))!=0){free(t->config),free(t);return r;}
	t->cfg.ecam_window=true;
	t->mem[3].length=4096;
	t->pcie.host.bus_end=2;
	t->pcie.host.windows[0]=(struct pci_window){.cpu_start=UINT64_C(0x500000000),
		.bus_start=UINT64_C(0x500000000),.size=ECAM_WINDOW_RESERVED+ECAM_BUS_SIZE,
		.flags=PCI_RESOURCE_MEM};
	r=qcom_pcie_map_resources(&t->pcie);
	check(!r&&t->pcie.native_ecam&&t->pcie.ecam_layout&&
		t->pcie.host.ecam==UINT64_C(0x500000000)&&t->pcie.config_size==3U*ECAM_BUS_SIZE&&
		t->pcie.host.windows[0].cpu_start==UINT64_C(0x500000000)+ECAM_WINDOW_RESERVED&&
		t->pcie.host.windows[0].size==ECAM_BUS_SIZE,
		"placed ECAM remains native after reserving its derived window exactly once");
	if(t->pcie.atu_mapping){
		int cleanup=mm_unmap_virt(t->pcie.atu_mapping,t->pcie.atu_size);
		if(cleanup)return cleanup;
	}
	if(t->pcie.ecam_mapping){
		int cleanup=mm_unmap_virt(t->pcie.ecam_mapping,t->pcie.config_size);
		if(cleanup)return cleanup;
	}
	if((r=qcom_config_setup(t,&cases[3]))!=0){free(t->config),free(t);return r;}
	t->cfg.firmware_managed=true;
	t->dev.res=&t->mem[3];
	mmio_write32(t->config,0x010e17cb);
	r=qcom_pcie_map_resources(&t->pcie);
	if(!r)r=qcom_pcie_config_read(&t->pcie.host,0,0,0,4,&value);
	check(!r&&value==0x010e17cb&&t->pcie.native_ecam&&!t->pcie.ecam_layout&&
		t->pcie.host.ecam==cases[3].base,
		"firmware-managed ECAM retains its translated base without layout placement or new iATU setup");
	free(t->config),free(t);
	log_info("=== Qualcomm PCIe configuration self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pcie_config,"qcom-pcie-config","Qualcomm PCIe configuration routing",qcom_pcie_config_selftest,SELFTEST_DEFAULT);
