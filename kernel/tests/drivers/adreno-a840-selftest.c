/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/gpu/adreno/platform.h"
#include<libfdt.h>
#include<kernel/tests/selftest.h>

extern const uint8_t _binary_adreno_sm8850_dtb_start[];
static unsigned passed,failed;
static void check(bool good,const char*name){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",name);
}
static int adreno_a840_selftest(void){
	fdt tree=malloc(8192U);
	passed=failed=0;
	if(!tree)return ENOMEM;
	if(fdt_open_into(_binary_adreno_sm8850_dtb_start,tree,8192U)){
		free(tree);return EINVAL;
	}
	const adreno_info*info=adreno_info_lookup(0x44050a01U);
	const adreno_info*a830=adreno_info_lookup(0x44050001U);
	check(info&&a830&&info->backend==a830->backend&&info->family==ADRENO_8XX_GEN2&&
		info->gmu_chipid==0x8020100U&&info->rscc_sleep==BIT(30),
		"A840 catalog selects shared gen8 execution with gen2 GMU identity and RSC mask");
	check(info&&info==adreno_info_match("qcom,adreno-44050a01")&&
		!strcmp(info->firmware[ADRENO_FW_GMU],"gen80200_gmu.bin")&&
		!strcmp(info->firmware[ADRENO_FW_SQE],"gen80200_sqe.fw")&&
		!strcmp(info->firmware[ADRENO_FW_AQE],"gen80200_aqe.fw")&&
		!adreno_gen8_config_valid(info),"A840 firmware names and register data belong to gen80200");
	check(!adreno_info_lookup(0x44050a00U)&&!adreno_info_lookup(0x44050a02U),
		"unknown A840 revisions are rejected before power or MMIO");
	of_node gpu={.fdt=&tree,.node=fdt_path_offset(tree,"/gpu@3d00000")};
	adreno_dt_binding binding={0};
	int error=adreno_dt_parse(&gpu,&binding);
	check(!error&&binding.info==info&&binding.downstream&&
		of_is_compatible(&gpu,"qcom,kgsl-3d0")&&binding.rscc.address==0x3d50000U&&
		binding.gmu_regs.size==0x68000U,"decode SM8850 two-cell GPU and GMU resource windows");
	if(error)goto out;
	check(!adreno_dt_gmu_check(&binding.gmu),"SM8850 GMU validates its gen8.2 GPU owner");
	static const char downstream_compat[]="qcom,adreno-gpu-gen8-2-1\0qcom,kgsl-3d0";
	error=fdt_setprop_string(tree,gpu.node,"compatible","qcom,kgsl-3d0");
	if(!error)error=adreno_dt_parse(&gpu,&binding);
	check(!error&&binding.downstream&&binding.info==info,
		"generic qcom,kgsl-3d0 compatible remains a downstream GPU fallback");
	error=fdt_setprop(tree,gpu.node,"compatible",downstream_compat,sizeof(downstream_compat));
	if(!error)error=adreno_dt_parse(&gpu,&binding);
	check(!error&&binding.downstream&&binding.info==info,
		"restore the captured SM8850 downstream compatible list");
	int orphan_node=fdt_add_subnode(tree,0,"orphan-gmu");
	of_node orphan={.fdt=&tree,.node=orphan_node};
	check(orphan_node>=0&&!fdt_setprop_string(tree,orphan_node,"compatible","qcom,adreno-gmu")&&
		adreno_dt_gmu_check(&orphan)==ENODEV,
		"an unpaired GMU reports an unsupported device");
	gpu.node=fdt_path_offset(tree,"/gpu@3d00000");
	error=adreno_dt_parse(&gpu,&binding);
	check(!error,"refresh the SM8850 binding after changing the fixture tree");
	if(error)goto out;
	const driver*drv=driver_find_by_node(tree,gpu.node,NULL);
	check(drv&&!strcmp(drv->id,"adreno"),"SM8850 GPU matches the Adreno platform driver");
	adreno_dt_level levels[31];
	unsigned count=0;
	check(!adreno_dt_levels(&binding.gmu,false,0,0,levels,ARRAY_SIZE(levels),&count)&&
		count==2U&&levels[0].khz==475000U&&levels[0].level==56U&&levels[1].khz==700000U,
		"SM8850 GMU rates and RPMh levels come from its paired DT table");
	check(!adreno_dt_levels(&gpu,true,221U,0,levels,ARRAY_SIZE(levels),&count)&&
		count==17U&&levels[0].khz==160000U&&levels[16].khz==1050000U&&
		levels[16].level==416U&&levels[16].bandwidth==20832031U,
		"SM8850 admits all seventeen GX rates with their DT bandwidth indices");
	uint32_t bandwidth[16];
	unsigned votes=0;
	check(count==17U&&!adreno_gen8_bandwidths(levels,count,bandwidth,ARRAY_SIZE(bandwidth),&votes)&&
		votes==7U&&!bandwidth[0]&&bandwidth[1]==2136718U&&bandwidth[6]==20832031U,
		"seventeen GX rates share six distinct nonzero bandwidth votes");
	check(adreno_gen8_bandwidths(levels,count,bandwidth,6U,&votes)==E2BIG,
		"a short bandwidth table rejects excess distinct votes");
	device dev={.of=gpu};
	of_node sources[2];
	check(!adreno_dt_iommu_sources(&dev,sources,ARRAY_SIZE(sources),&count)&&count==2U,
		"SM8850 wrapper supplies user and LPAC IOMMU contexts");
	check(fdt_stringlist_count(tree,binding.gmu.node,"clock-names")==5&&
		fdt_stringlist_search(tree,binding.gmu.node,"clock-names","axi_clk")<0,
		"SM8850 declares five GMU clocks without the A830 AXI clock");
	int node=binding.gmu.node;
	check(!fdt_setprop_string(tree,node,"compatible","qcom,adreno-gmu-840.1"),"set native GMU fixture");
	node=fdt_path_offset(tree,"/gmu@3d37000");
	fdt_setprop_u32(tree,node,"phandle",99U);
	node=fdt_path_offset(tree,"/gpu@3d00000");
	fdt_setprop_u32(tree,node,"qcom,gmu",99U);
	node=fdt_path_offset(tree,"/gpu@3d00000");
	fdt_setprop_string(tree,node,"compatible","qcom,adreno-44050a01");
	gpu.node=fdt_path_offset(tree,"/gpu@3d00000");
	check(!adreno_dt_parse(&gpu,&binding)&&!binding.downstream&&binding.info==info&&
		binding.rscc.address==0x3d50000U,"native A840 binding selects the same gen8 backend");
out:
	free(tree);
	log_info("Adreno A840 self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_a840,"adreno-a840","Adreno A840 binding and catalog",adreno_a840_selftest,SELFTEST_DEFAULT);
