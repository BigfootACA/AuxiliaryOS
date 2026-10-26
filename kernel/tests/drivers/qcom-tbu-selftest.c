/* SPDX-License-Identifier: GPL-2.0-only */

#include"../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include"../../drivers/soc/iommu/qcom-tbu.h"
#include"../../drivers/soc/iommu/qcom-qtb500.h"
#include<kernel/tests/selftest.h>

typedef struct tbu_fixture{
	fdt tree;
	uint64_t tree_data[512],registers[512];
	uint32_t smmu_registers[4096];
	arm_smmu_hw hw;
	arm_smmu_profile profile;
	driver smmu_driver;
	device parent,dev;
	device_mem memory;
}tbu_fixture;

static int tbu_case(bool qtb,bool no_halt){
	static const char qtb_compat[]="qcom,qsmmuv500-tbu\0qcom,qtb500";
	tbu_fixture*t=zalloc(sizeof(*t));
	const driver*drv=NULL;
	bool probed=false;
	int parent,node,error=EIO,cleanup;
	uint64_t phys,expected=UINT64_C(0x8b8000078),reserved=BIT(40)|BIT(12);
	iommu_fwspec spec={.args_count=1U,.args={0x1405U}};
	if(!t)return ENOMEM;
	t->tree=t->tree_data;
	t->smmu_driver=(driver){.id="arm-smmu"};
	t->profile=(arm_smmu_profile){.version=ARM_SMMU_V2,.qcom=true,.mmu500=true};
	if(fdt_create_empty_tree(t->tree,sizeof(t->tree_data)))goto out;
	if(fdt_add_subnode(t->tree,0,"smmu")<0||
		fdt_add_subnode(t->tree,fdt_path_offset(t->tree,"/smmu"),"tbu")<0)goto out;
	parent=fdt_path_offset(t->tree,"/smmu");
	if(fdt_setprop_string(t->tree,parent,"compatible","qcom,smmu-500"))goto out;
	node=fdt_path_offset(t->tree,"/smmu/tbu");
	if(qtb){
		if(fdt_setprop(t->tree,node,"compatible",qtb_compat,sizeof(qtb_compat)))goto out;
	}else if(fdt_setprop_string(t->tree,node,"compatible","qcom,qsmmuv500-tbu"))goto out;
	node=fdt_path_offset(t->tree,"/smmu/tbu");
	fdt32_t range[]={cpu_to_fdt32(0x1400U),cpu_to_fdt32(0x400U)};
	if(fdt_setprop(t->tree,node,"qcom,stream-id-range",range,sizeof(range)))goto out;
	node=fdt_path_offset(t->tree,"/smmu/tbu");
	if(no_halt&&fdt_setprop(t->tree,node,"qcom,no-qtb-atos-halt",NULL,0))goto out;
	t->parent.of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/smmu")};
	t->dev.of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/smmu/tbu")};
	t->parent.driver=&t->smmu_driver,t->parent.data=&t->hw,t->parent.status=DEVICE_STARTED;
	strlcpy(t->parent.id,"tbu-parent-fixture",sizeof(t->parent.id));
	strlcpy(t->dev.id,"tbu-fixture",sizeof(t->dev.id));
	t->dev.parent=&t->parent,t->dev.status=DEVICE_PROBING;
	t->hw=(arm_smmu_hw){.dev=&t->parent,.profile=&t->profile,.configured=true,
		.base=(uint8_t*)t->smmu_registers,.size=sizeof(t->smmu_registers),
		.pgshift=12U,.numpage=2U,.num_context_banks=2U};
	t->memory=(device_mem){.base=(uintptr_t)t->registers,.length=sizeof(t->registers)};
	t->dev.res=&t->memory;
	const char*compatible=qtb?"qcom,qtb500":"qcom,qsmmuv500-tbu";
	drv=driver_find_by_compatible(compatible,strlen(compatible),&t->dev.of.match);
	if(!drv||!drv->probe||!drv->remove)goto out;
	t->dev.driver=drv;
	if(!(t->dev.data=zalloc(drv->data_size)))goto out;
	if(qcom_tbu_ready(&t->hw,&spec,1U)!=EPROBE_DEFER)goto out;
	spec.args[0]=0x2000U;
	if(qcom_tbu_ready(&t->hw,&spec,1U))goto out;
	spec.args[0]=0x1405U;
	if(qtb){
		if(drv->probe(&t->dev)!=EINVAL)goto out;
		if(fdt_setprop_u32(t->tree,t->dev.of.node,"qcom,num-qtb-ports",2U))goto out;
		t->parent.of.node=fdt_path_offset(t->tree,"/smmu");
		t->dev.of.node=fdt_path_offset(t->tree,"/smmu/tbu");
		t->memory.length=0xc20U;
		if(drv->probe(&t->dev)!=ERANGE)goto out;
		t->memory.length=sizeof(t->registers);
	}
	if(drv->probe(&t->dev))goto out;
	probed=true;
	t->dev.status=DEVICE_STARTED;
	if(qcom_tbu_ready(&t->hw,&spec,1U)||!qcom_tbu_smmu_busy(&t->hw))goto out;
	arm_smmu_domain domain={.hw=&t->hw,.attach_refs=1U,.context_bank=1U};
	uint32_t cb=smmu_context_base(&t->hw,1U),sctlr=0x12300e7U;
	smmu_write(&t->hw,cb+SMMU_CB_SCTLR,sctlr);
	smmu_write(&t->hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
	uint8_t*regs=(uint8_t*)t->registers;
	mmio_write64(regs+(qtb?QTB500_FENCEREQ:0U),reserved);
	mmio_write64(regs+(qtb?QTB500_FENCEACK:0x20U),no_halt?0U:qtb?1U:2U);
	mmio_write64(regs+(qtb?QTB500_STATUS:0x20U),qtb?1U:2U);
	mmio_write64(regs+(qtb?QTB500_OUTFLD0:0x28U),qtb?expected<<12:expected&~UINT64_C(0xfff));
	if(qcom_tbu_iova_to_phys(&domain,0x1405U,0x12345078U,&phys)||phys!=expected||
		smmu_read(&t->hw,cb+SMMU_CB_SCTLR)!=sctlr||
		smmu_read(&t->hw,cb+SMMU_CB_RESUME)!=1U||
		mmio_read64(regs+(qtb?QTB500_FENCEREQ:0U))!=reserved||
		mmio_read64(regs+(qtb?QTB500_TRIGGER:0x18U)))goto out;
	if(qtb&&(mmio_read64(regs+QTB500_INFLD0)!=5U||
		mmio_read64(regs+QTB500_INFLD1)!=0x2408U||
		mmio_read64(regs+QTB500_INFLD2)!=0x12345078U))goto out;
	mmio_write64(regs+(qtb?QTB500_OUTFLD0:0x28U),1U);
	if(qcom_tbu_iova_to_phys(&domain,0x1405U,0x4000U,&phys)!=EFAULT||phys||
		smmu_read(&t->hw,cb+SMMU_CB_SCTLR)!=sctlr||
		mmio_read64(regs+(qtb?QTB500_FENCEREQ:0U))!=reserved)goto out;
	mmio_write64(regs+(qtb?QTB500_OUTFLD0:0x28U),0U);
	mmio_write64(regs+(qtb?QTB500_STATUS:0x20U),qtb?0U:3U);
	if(qcom_tbu_iova_to_phys(&domain,0x1405U,0x4000U,&phys)!=ETIMEDOUT||
		smmu_read(&t->hw,cb+SMMU_CB_SCTLR)!=sctlr||
		mmio_read64(regs+(qtb?QTB500_FENCEREQ:0U))!=reserved||
		mmio_read64(regs+(qtb?QTB500_TRIGGER:0x18U)))goto out;
	if(!no_halt){
		mmio_write64(regs+(qtb?QTB500_FENCEACK:0x20U),0U);
		if(qcom_tbu_iova_to_phys(&domain,0x1405U,0x4000U,&phys)!=ETIMEDOUT||
			mmio_read64(regs+(qtb?QTB500_FENCEREQ:0U))!=reserved)goto out;
	}
	if(qcom_tbu_iova_to_phys(&domain,0x2000U,0x4000U,&phys)!=ENODEV)goto out;
	error=0;
out:
	if(probed){
		cleanup=drv->remove(&t->dev);
		if(cleanup)return cleanup;
		if(qcom_tbu_smmu_busy(&t->hw))error=EIO;
	}
	free(t->dev.data);
	free(t);
	return error;
}

static int qcom_tbu_selftest(void){
	unsigned passed=0,failed=0;
	for(unsigned i=0;i<3U;i++){
		int error=tbu_case(i!=0U,i==2U);
		if(error){failed++;log_error("FAIL: TBU protocol case %u error %d",i,error);}
		else passed++;
	}
	log_info("Qualcomm TBU self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_tbu,"qcom-tbu","Qualcomm TBU hardware translation",
	qcom_tbu_selftest,SELFTEST_DEFAULT);
