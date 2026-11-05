/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SDM845 modem boot-state-machine self test. */

#include"../../drivers/remoteproc/qcom-q6v5-mss/qcom-q6v5-mss.h"
#include<kernel/tests/selftest.h>

static int mss_mmio_test(qcom_mss*mss){
	qcom_mss_desc desc={.version=MSS_MSM8916};
	const qcom_mss_desc*saved_desc=mss->desc;
	size_t saved_size=mss->rmb_size;
	int r=EIO;
	mss->desc=&desc,mss->rmb_size=0x40;
	if(mss_validate_mmio(mss))goto out;
	mss->rmb_size=RMB_PMI_CODE_LENGTH_REG+sizeof(uint32_t)-1;
	if(mss_validate_mmio(mss)!=ERANGE)goto out;
	desc.version=MSS_SDM845;
	mss->rmb_size=0x40;
	if(mss_validate_mmio(mss)!=ERANGE)goto out;
	mss->rmb_size=RMB_MBA_MSS_STATUS+sizeof(uint32_t);
	if(mss_validate_mmio(mss))goto out;
	desc.has_alt_reset=true;
	if(mss_validate_mmio(mss)!=ERANGE)goto out;
	mss->rmb_size=RMB_MBA_ALT_RESET+sizeof(uint32_t);
	r=mss_validate_mmio(mss);
out:
	mss->desc=saved_desc,mss->rmb_size=saved_size;
	return r;
}

static int mss_memory_test(void){
	static uint8_t blob[4096];
	static qcom_mss mss;
	static device dev;
	fdt tree=blob;
	uint32_t ranges[]={0,cpu_to_fdt32(0x88000000),0,cpu_to_fdt32(0x8000000)};
	uint32_t reg[]={0,cpu_to_fdt32(0x90000000),0,cpu_to_fdt32(0x100000)};
	uint32_t regions[]={cpu_to_fdt32(1),cpu_to_fdt32(2)};
	int reserved,mba,mpss,proc,child,r=EIO;
	for(unsigned binding=0;binding<2;binding++){
		fdt_clear_reserved_allocs(tree);
		memzero(&mss,sizeof(mss));
		dev=(device){0};
		mss.dev=&dev;
		if(fdt_create_empty_tree(tree,sizeof(blob)))goto out;
		reserved=fdt_add_subnode(tree,0,"reserved-memory");
		if(reserved<0||fdt_setprop_u32(tree,reserved,"#address-cells",2)||
		   fdt_setprop_u32(tree,reserved,"#size-cells",2)||
		   fdt_setprop(tree,reserved,"ranges",NULL,0))goto out;
		mba=fdt_add_subnode(tree,reserved,"mba");
		if(mba<0||fdt_setprop_u32(tree,mba,"phandle",1)||
		   fdt_setprop_u64(tree,mba,"size",0x100000)||
		   fdt_setprop_u64(tree,mba,"alignment",0x100000)||
		   fdt_setprop(tree,mba,"alloc-ranges",ranges,sizeof(ranges)))goto out;
		mpss=fdt_add_subnode(tree,reserved,"mpss");
		if(mpss<0||fdt_setprop_u32(tree,mpss,"phandle",2)||
		   fdt_setprop(tree,mpss,"reg",reg,sizeof(reg)))goto out;
		proc=fdt_add_subnode(tree,0,"remoteproc");
		if(proc<0)goto out;
		if(binding){
			child=fdt_add_subnode(tree,proc,"mba");
			if(child<0||fdt_setprop_u32(tree,child,"memory-region",1))goto out;
			child=fdt_add_subnode(tree,proc,"mpss");
			if(child<0||fdt_setprop_u32(tree,child,"memory-region",2))goto out;
		}else if(fdt_setprop(tree,proc,"memory-region",regions,sizeof(regions)))goto out;
		dev.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/remoteproc")};
		if(mss_init_memory_regions(&mss)!=ENOENT)goto out;
		mba=fdt_path_offset(tree,"/reserved-memory/mba");
		if(!fdt_set_reserved_alloc(tree,mba,0x8dc00000,0x100000))goto out;
		if(mss_init_memory_regions(&mss)||mss.mba_phys!=0x8dc00000||
		   mss.mba_size!=0x100000||mss.mpss_phys!=0x90000000||
		   mss.mpss_size!=0x100000||mss.mdata_size)goto out;
		fdt_clear_reserved_allocs(tree);
		if(mss_init_memory_regions(&mss)!=ENOENT)goto out;
	}
	r=0;
out:
	fdt_clear_reserved_allocs(tree);
	return r;
}

static int qcom_mss_selftest(void){
	uint32_t qdsp[(QDSP6SS_BOOT_CMD+sizeof(uint32_t))/sizeof(uint32_t)]={0};
	uint32_t rmb[(RMB_MBA_MSS_STATUS+sizeof(uint32_t))/sizeof(uint32_t)]={0};
	const qcom_mss_desc desc={
		.version=MSS_SDM845,
		.downstream=true,
	};
	qcom_mss mss={
		.desc=&desc,
		.qdsp6=(uint8_t*)qdsp,
		.qdsp6_size=sizeof(qdsp),
		.rmb=(uint8_t*)rmb,
		.rmb_size=sizeof(rmb),
	};
	int r;
	if((r=mss_memory_test()))return r;
	if((r=mss_mmio_test(&mss)))return r;
	rmb[RMB_MBA_MSS_STATUS/sizeof(uint32_t)]=BIT(0);
	rmb[RMB_PBL_STATUS_REG/sizeof(uint32_t)]=RMB_PBL_SUCCESS;
	if((r=mss_boot_fsm(&mss))!=0)return r;
	if(!(qdsp[QDSP6SS_SLEEP/sizeof(uint32_t)]&Q6SS_CBCR_CLKEN))return EIO;
	if(qdsp[QDSP6SS_BOOT_CORE_START/sizeof(uint32_t)]!=1U)return EIO;
	if(qdsp[QDSP6SS_BOOT_CMD/sizeof(uint32_t)]!=1U)return EIO;
	return 0;
}

REGISTER_DRIVER_SELFTEST(qcom_mss,"qcom-mss","Qualcomm SDM845 MSS boot FSM self test",qcom_mss_selftest,SELFTEST_DEFAULT);
