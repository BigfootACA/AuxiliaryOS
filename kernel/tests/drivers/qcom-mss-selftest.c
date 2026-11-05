/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SDM845 modem boot-state-machine self test. */

#include"../../drivers/remoteproc/qcom-q6v5-mss/qcom-q6v5-mss.h"
#include<kernel/tests/selftest.h>
#include<stdlib.h>

static int mss_page_window_test(const qcom_mss_desc*desc){
	qcom_mss*mss=calloc(1,sizeof(*mss));
	int r=EIO;
	if(!mss)return ENOMEM;
	mss->desc=desc;
	mss->qdsp6=(uint8_t*)(uintptr_t)0x04080000U;
	mss->rmb=(uint8_t*)(uintptr_t)0x04180000U;
	mss->qdsp6_size=desc->downstream?0x100U:0x408U;
	mss->rmb_size=desc->downstream?0x20U:0x48U;
	if(mss_validate_mmio(mss))goto out;
	mss->qdsp6_size=0x100U;
	mss->qdsp6=(uint8_t*)(uintptr_t)(PAGE_SIZE-0x400U);
	if(mss_validate_mmio(mss)!=ERANGE)goto out;
	mss->qdsp6=(uint8_t*)(uintptr_t)0x04080000U;
	mss->rmb_size=0x20U;
	mss->rmb=(uint8_t*)(uintptr_t)(PAGE_SIZE-0x40U);
	if(mss_validate_mmio(mss)!=ERANGE)goto out;
	r=0;
out:
	free(mss);
	return r;
}

static int mss_downstream_window_test(const qcom_mss_desc*desc){
	uint32_t qdsp[(QDSP6SS_BOOT_CMD+sizeof(uint32_t))/sizeof(uint32_t)]={0};
	uint32_t rmb[(RMB_MBA_MSS_STATUS+sizeof(uint32_t))/sizeof(uint32_t)]={0};
	qcom_mss*mss=calloc(1,sizeof(*mss));
	int r=EIO;
	if(!mss)return ENOMEM;
	mss->desc=desc;
	mss->qdsp6=(uint8_t*)qdsp;
	mss->qdsp6_size=sizeof(qdsp);
	mss->rmb=(uint8_t*)rmb;
	mss->rmb_size=sizeof(rmb);
	qdsp[QDSP6SS_SLEEP/sizeof(uint32_t)]=0x12345678U;
	qdsp[QDSP6SS_BOOT_CORE_START/sizeof(uint32_t)]=0xfeedfaceU;
	qdsp[QDSP6SS_BOOT_CMD/sizeof(uint32_t)]=0xfeedfaceU;
	rmb[RMB_MBA_MSS_STATUS/sizeof(uint32_t)]=BIT(0);
	rmb[RMB_PBL_STATUS_REG/sizeof(uint32_t)]=RMB_PBL_SUCCESS;
	if(desc->rmb_size!=mss->rmb_size||mss_validate_mmio(mss))goto out;
	if(mss_boot_fsm(mss))goto out;
	if(qdsp[QDSP6SS_SLEEP/sizeof(uint32_t)]!=(0x12345678U|Q6SS_CBCR_CLKEN)||
	   qdsp[QDSP6SS_BOOT_CORE_START/sizeof(uint32_t)]!=1U||
	   qdsp[QDSP6SS_BOOT_CMD/sizeof(uint32_t)]!=1U)goto out;
	r=0;
out:
	free(mss);
	return r;
}

static int mss_mmio_test(qcom_mss*mss){
	const driver*drv=driver_find_by_id("qcom-q6v5-mss");
	const uint32_t offsets[]={RMB_MBA_IMAGE_REG,RMB_PBL_STATUS_REG,
		RMB_MBA_COMMAND_REG,RMB_MBA_STATUS_REG,RMB_PMI_META_DATA_REG,
		RMB_PMI_CODE_START_REG,RMB_PMI_CODE_LENGTH_REG};
	const qcom_mss_desc*saved_desc=mss->desc;
	size_t saved_size=mss->rmb_size;
	uint32_t versions=0;
	bool downstream=false;
	int r=EIO;
	if(!drv||!drv->of)goto out;
	for(const of_match*match=drv->of;match->compatible;match++){
		const qcom_mss_desc*desc=match->data;
		size_t last=RMB_PMI_CODE_LENGTH_REG;
		if(!desc)goto out;
		if(desc->version==MSS_SDM845&&mss_page_window_test(desc))goto out;
		versions|=(uint32_t)BIT(desc->version);
		downstream|=desc->downstream;
		if(desc->downstream&&desc->version==MSS_SDM845)
			last=RMB_MBA_MSS_STATUS;
		else if(desc->downstream)last=RMB_PMI_CODE_LENGTH_REG;
		else if(desc->version==MSS_SDM845||desc->version==MSS_SC7180||
		   desc->version==MSS_SC7280)last=RMB_MBA_MSS_STATUS;
		if(desc->has_alt_reset&&!desc->downstream)last=RMB_MBA_ALT_RESET;
		mss->desc=desc,mss->rmb_size=last+sizeof(uint32_t);
		if(desc->rmb_size!=mss->rmb_size||mss_validate_mmio(mss))goto out;
		for(size_t index=0;index<ARRAY_SIZE(offsets);index++)
			if(offsets[index]+sizeof(uint32_t)>mss->rmb_size)goto out;
		if((desc->version==MSS_SDM845||desc->version==MSS_SC7180||
		    desc->version==MSS_SC7280)&&RMB_MBA_MSS_STATUS+4U>mss->rmb_size)goto out;
		if(desc->has_alt_reset&&!desc->downstream&&
		   RMB_MBA_ALT_RESET+4U>mss->rmb_size)goto out;
		if(desc->version==MSS_MSM8916){
			mss->rmb_size=0x40;
			if(mss_validate_mmio(mss))goto out;
		}
		if(desc->downstream&&mss_downstream_window_test(desc))goto out;
	}
	if(versions!=(uint32_t)(BIT(MSS_SDM845+1U)-1U)||!downstream)goto out;
	r=0;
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
	uint32_t mba_reg[]={0,cpu_to_fdt32(0x8dc00000),0,cpu_to_fdt32(0x100000)};
	uint32_t mpss_ranges[]={0,cpu_to_fdt32(0x90000000),0,cpu_to_fdt32(0x1000000)};
	uint32_t regions[]={cpu_to_fdt32(1),cpu_to_fdt32(2)};
	int reserved,mba,mpss,proc,child,r=EIO;
	for(unsigned binding=0;binding<4;binding++){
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
		if(binding&2U){
			mba=fdt_path_offset(tree,"/reserved-memory/mba");
			if(fdt_delprop(tree,mba,"size")||
			   fdt_setprop(tree,mba,"reg",mba_reg,sizeof(mba_reg)))goto out;
		}else{
			mpss=fdt_path_offset(tree,"/reserved-memory/mpss");
			if(fdt_delprop(tree,mpss,"reg")||
			   fdt_setprop_u64(tree,mpss,"size",0x100000)||
			   fdt_setprop(tree,mpss,"alloc-ranges",mpss_ranges,sizeof(mpss_ranges)))goto out;
		}
		proc=fdt_add_subnode(tree,0,"remoteproc");
		if(proc<0)goto out;
		if(binding&1U){
			child=fdt_add_subnode(tree,proc,"mba");
			if(child<0||fdt_setprop_u32(tree,child,"memory-region",1))goto out;
			child=fdt_add_subnode(tree,proc,"mpss");
			if(child<0||fdt_setprop_u32(tree,child,"memory-region",2))goto out;
		}else if(fdt_setprop(tree,proc,"memory-region",regions,sizeof(regions)))goto out;
		dev.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/remoteproc")};
		if(!(binding&2U)){
			if(mss_init_memory_regions(&mss)!=ENOENT)goto out;
			mba=fdt_path_offset(tree,"/reserved-memory/mba");
			mpss=fdt_path_offset(tree,"/reserved-memory/mpss");
			if(!fdt_set_reserved_alloc(tree,mba,0x8dc00000,0x100000)||
			   !fdt_set_reserved_alloc(tree,mpss,0x90000000,0x100000))goto out;
		}
		if(mss_init_memory_regions(&mss)||mss.mba_phys!=0x8dc00000||
		   mss.mba_size!=0x100000||mss.mpss_phys!=0x90000000||
		   mss.mpss_size!=0x100000||mss.mdata_size)goto out;
		fdt_clear_reserved_allocs(tree);
		if(mss_init_memory_regions(&mss)!=((binding&2U)?0:ENOENT))goto out;
	}
	r=0;
out:
	fdt_clear_reserved_allocs(tree);
	return r;
}

static int qcom_mss_selftest(void){
	uint32_t qdsp[(QDSP6SS_BOOT_CMD+sizeof(uint32_t))/sizeof(uint32_t)]={0};
	uint32_t rmb[MSS_RMB_ALT_RESET_SIZE/sizeof(uint32_t)]={0};
	qcom_mss*mss=calloc(1,sizeof(*mss));
	const qcom_mss_desc desc={
		.version=MSS_SDM845,
		.rmb_size=MSS_RMB_ALT_RESET_SIZE,
		.has_alt_reset=true,
	};
	int r;
	if(!mss)return ENOMEM;
	mss->desc=&desc;
	mss->qdsp6=(uint8_t*)qdsp;
	mss->qdsp6_size=sizeof(qdsp);
	mss->rmb=(uint8_t*)rmb;
	mss->rmb_size=sizeof(rmb);
	if((r=mss_memory_test())){
		log_error("MSS memory-region binding self test failed");
		goto out;
	}
	if((r=mss_mmio_test(mss))){
		log_error("MSS descriptor MMIO bounds self test failed");
		goto out;
	}
	rmb[RMB_MBA_MSS_STATUS/sizeof(uint32_t)]=BIT(0);
	rmb[RMB_PBL_STATUS_REG/sizeof(uint32_t)]=RMB_PBL_SUCCESS;
	if((r=mss_boot_fsm(mss))!=0)goto out;
	if(!(qdsp[QDSP6SS_SLEEP/sizeof(uint32_t)]&Q6SS_CBCR_CLKEN)){
		r=EIO;
		goto out;
	}
	if(qdsp[QDSP6SS_BOOT_CORE_START/sizeof(uint32_t)]!=1U){
		r=EIO;
		goto out;
	}
	if(qdsp[QDSP6SS_BOOT_CMD/sizeof(uint32_t)]!=1U){
		r=EIO;
		goto out;
	}
	r=0;
out:
	free(mss);
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_mss,"qcom-mss","Qualcomm SDM845 MSS boot FSM self test",qcom_mss_selftest,SELFTEST_DEFAULT);
