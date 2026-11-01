/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/gpu/adreno/platform.h"
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<libfdt.h>
#include<stdio.h>

static unsigned passed,failed;
static void check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}
static int cells(fdt tree,int node,const char*name,const uint32_t*values,unsigned count){
	fdt32_t data[8];
	if(count>ARRAY_SIZE(data))return -FDT_ERR_NOSPACE;
	for(unsigned i=0;i<count;i++)data[i]=cpu_to_fdt32(values[i]);
	return fdt_setprop(tree,node,name,data,count*4U);
}
static void fixture(bool downstream){
	fdt tree=malloc(4096U);
	int node,error=0;
	adreno_dt_binding binding;
	if(!tree){failed++;return;}
	#define F(x) do{if((error=(x))<0)goto out;}while(0)
	#define C(name,...) do{const uint32_t data[]={__VA_ARGS__};F(cells(tree,node,name,data,ARRAY_SIZE(data)));}while(0)
	#define S(name,value) F(fdt_setprop(tree,node,name,value,sizeof(value)))
	F(fdt_create_empty_tree(tree,4096U));node=0;
	C("#address-cells",1U);C("#size-cells",1U);
	F(node=fdt_add_subnode(tree,0,"gmu@3d6a000"));
	if(downstream){
		S("compatible","qcom,gen7-gmu");
		C("reg",0x3d68000U,0x37000U,0xb280000U,0x10000U);
		S("reg-names","gmu\0gmu_pdc");
		C("qcom,gmu-freq-table",220000000U,64U,550000000U,128U);
	}else{
		S("compatible","qcom,adreno-gmu-740.1\0qcom,adreno-gmu");
		C("reg",0x3d6a000U,0x35000U,0x3d50000U,0x10000U,0xb280000U,0x10000U);
		S("reg-names","gmu\0rscc\0gmu_pdc");
	}
	C("phandle",1U);
	F(node=fdt_add_subnode(tree,0,"gpu@3d00000"));
	if(downstream){
		S("compatible","qcom,adreno-gpu-gen7-2-1\0qcom,kgsl-3d0");
		C("qcom,chipid",0x43050a01U);
		C("reg",0x3d00000U,0x40000U,0x3d50000U,0x10000U);
		S("reg-names","kgsl_3d0_reg_memory\0rscc");
	}else{
		S("compatible","qcom,adreno-43050a01\0qcom,adreno");
		C("reg",0x3d00000U,0x40000U);S("reg-names","kgsl_3d0_reg_memory");
		C("qcom,gmu",1U);
	}
	of_node gpu={.fdt=&tree,.node=node};
	error=adreno_dt_parse(&gpu,&binding);
	check(!error&&binding.downstream==downstream&&
		binding.info->backend==&adreno_gen7_backend&&binding.rscc.address==0x3d50000U&&
		binding.pdc.address==0xb280000U&&!binding.pdc_seq.size&&
		!adreno_dt_gmu_check(&binding.gmu),"resolve A740 GPU, GMU and split RSCC in both bindings");
	if(error)goto out;
	if(downstream){
		adreno_dt_level levels[3];unsigned count=0;
		check(!adreno_dt_levels(&binding.gmu,false,0U,0U,levels,3U,&count)&&
			count==2U&&levels[0].khz==220000U&&levels[1].khz==550000U,
			"parse Gen7 downstream GMU frequency and ARC levels");
		S("reg-names","kgsl_3d0_reg_memory\0missing");
		check(adreno_dt_parse(&gpu,&binding)==ENOENT,"reject missing downstream RSCC before mapping");
	}
out:
	check(error>=0,"construct A740 device-tree fixtures");
	free(tree);
	#undef F
	#undef C
	#undef S
}
static int external(const char*path,bool downstream){
	file*source=NULL;
	void*data=NULL;
	size_t size=0;
	int error=file_open(NULL,&source,path,FILE_READ);
	if(error==ENOENT)return 0;
	if(error)return error;
	error=file_read_all(source,&data,&size);file_unref(source);
	if(error)return error;
	fdt tree=data;
	adreno_dt_binding binding;
	adreno_dt_level gx[15],cx[3];unsigned ng,nc;
	if(size<sizeof(struct fdt_header)||fdt_check_header(tree)||fdt_totalsize(tree)>size){error=EINVAL;goto out;}
	of_node gpu={.fdt=&tree,.node=fdt_node_offset_by_compatible(tree,-1,
		downstream?"qcom,kgsl-3d0":"qcom,adreno-43050a01")};
	if((error=adreno_dt_parse(&gpu,&binding))||
		(error=adreno_dt_gmu_check(&binding.gmu))||
		(error=adreno_dt_levels(&gpu,true,0U,3U,gx,ARRAY_SIZE(gx),&ng))||
		(error=adreno_dt_levels(&binding.gmu,false,0U,0U,cx,ARRAY_SIZE(cx),&nc)))goto out;
	if(!ng||nc!=2U||binding.rscc.address!=0x3d50000U||binding.pdc.address!=0xb280000U)error=EINVAL;
	if(!error)log_info("Adreno A740 external %s DT: %u GX, %u CX levels",downstream?"downstream":"mainline",ng,nc);
out:
	free(data);
	return error;
}
static uint64_t resource_clock_rate(clk_hw*hw,uint64_t parent){
	(void)hw;return parent;
}
static const clk_ops resource_clock_ops={.recalc_rate=resource_clock_rate};
static void resource_clocks(void){
	static adreno_platform gpu;
	static adreno_gmu_host host;
	static device consumer,provider_dev,gpu_dev;
	static device_mem windows[4];
	static uint32_t registers[4];
	static clk_hw hws[6],*slots[6];
	static clk_provider provider;
	static uint8_t storage[2048];
	static char labels[6][40];
	static fdt tree=storage;
	static const char names[]="gmu_clk\0cxo_clk\0axi_clk\0memnoc_clk\0ahb_clk\0hub_clk";
	fdt32_t clocks[12];
	unsigned registered=0;
	int node,error;
	if(fdt_create_empty_tree(tree,sizeof(storage))||
		fdt_add_subnode(tree,0,"consumer")<0||fdt_add_subnode(tree,0,"clocks")<0){
		check(false,"create GMU resource clock fixture");return;
	}
	node=fdt_path_offset(tree,"/clocks");
	if(fdt_setprop_u32(tree,node,"#clock-cells",1U)||fdt_setprop_u32(tree,node,"phandle",1U)){
		check(false,"describe the resource clock provider");return;
	}
	node=fdt_path_offset(tree,"/consumer");
	for(unsigned i=0;i<ARRAY_SIZE(hws);i++){
		clocks[2U*i]=cpu_to_fdt32(1U);
		clocks[2U*i+1U]=cpu_to_fdt32(i);
	}
	if(fdt_setprop(tree,node,"clocks",clocks,sizeof(clocks))||
		fdt_setprop(tree,node,"clock-names",names,sizeof(names))){
		check(false,"describe the resource clock consumer");return;
	}
	for(unsigned i=0;i<ARRAY_SIZE(hws);i++){
		snprintf(labels[i],sizeof(labels[i]),"adreno-resource-clock-%u",i);
		hws[i]=(clk_hw){.name=labels[i],.ops=&resource_clock_ops};
		error=clk_hw_register(&hws[i]);
		check(!error,"register a resource test clock");
		if(error)goto out;
		slots[i]=&hws[i];registered++;
	}
	provider_dev=(device){.id="adreno-resource-clock-model",.status=DEVICE_STARTED,
		.of={.fdt=&tree,.node=fdt_path_offset(tree,"/clocks")}};
	provider=(clk_provider){.dev=&provider_dev,.of_fdt=tree,.of_node=provider_dev.of.node,
		.of_node_valid=true,.clocks=slots,.num_clocks=ARRAY_SIZE(slots),.clock_cells=1U};
	error=clk_provider_register(&provider);
	check(!error,"register the resource clock provider");
	if(error)goto out;
	for(unsigned i=0;i<ARRAY_SIZE(windows);i++)
		windows[i]=(device_mem){.base=(uintptr_t)&registers[i],.length=sizeof(uint32_t)};
	windows[0].real=0x3d00000U,windows[0].next=&windows[1],windows[1].real=0x3d50000U;
	windows[2].real=0x3d69000U,windows[2].next=&windows[3],windows[3].real=0xb280000U;
	consumer=(device){.status=DEVICE_STARTED,.res=&windows[2],
		.of={.fdt=&tree,.node=fdt_path_offset(tree,"/consumer")}};
	gpu_dev=(device){.res=windows,.of={.fdt=&tree,.node=0}};
	host=(adreno_gmu_host){.dev=&consumer};
	gpu=(adreno_platform){.dev=&gpu_dev,.gmu=&host};
	gpu.config.info=adreno_info_lookup(0x43050a01U);
	gpu.binding=(adreno_dt_binding){.downstream=true,
		.gpu_regs={0x3d00000U,4U},.rscc={0x3d50000U,4U},
		.gmu_regs={0x3d69000U,4U},.pdc={0xb280000U,4U}};
	error=gpu.config.info->backend->platform->resources(&gpu);
	check(error&&gpu.clock_count==6U&&clk_get_count(&consumer)==6,
		"acquire all six downstream GMU clocks before requesting power supplies");
	for(unsigned i=0;i<ARRAY_SIZE(hws);i++)
		check(gpu.clocks[i]&&gpu.clocks[i]->hw==&hws[i],
			"resolve each downstream clock by its DT name");
	check(!adreno_resources_put(&gpu),"release partially acquired resources");
	for(unsigned i=0;i<ARRAY_SIZE(hws);i++)
		check(!gpu.clocks[i],"clear every acquired clock handle");
	check(!clk_provider_unregister(&provider),"release the resource clock provider");
out:
	while(registered){
		registered--;
		check(!clk_hw_unregister(&hws[registered]),"release a resource test clock");
	}
}
static void gpucc(void){
	const qcom_gcc_profile_group*group=&qcom_gcc_sm8550_gpu_profiles;
	const qcom_gcc_profile*profile=group->profiles[0];
	qcom_gcc_bank bank={.size=0xa000U};
	qcom_gcc_data data={.banks=&bank,.num_banks=1U,.profile=profile};
	device dev={.data=&data};
	clk_provider provider={.dev=&dev,.clock_cells=1U};
	static clk_hw hws[23],*slots[23];
	bank.base=zalloc(bank.size);
	if(!bank.base){failed++;return;}
	for(unsigned i=0;i<ARRAY_SIZE(slots);i++)slots[i]=profile->clocks[i].name?&hws[i]:NULL;
	data.hws=slots;
	check(!qcom_gcc_validate(&data),"validate SM8550 GPUCC register ranges and parent/rate topology");
	const unsigned mainline[]={0U,3U,5U,6U,11U,14U};
	for(unsigned i=0;i<ARRAY_SIZE(mainline);i++)
		check(qcom_gcc_xlate(&provider,mainline+i,1U)==slots[mainline[i]],"translate mainline GMU clock resources");
	data.binding=group->bindings;
	const unsigned downstream[]={0U,3U,5U,15U,18U};
	const unsigned internal[]={0U,3U,5U,11U,14U};
	for(unsigned i=0;i<ARRAY_SIZE(downstream);i++)
		check(qcom_gcc_xlate(&provider,downstream+i,1U)==slots[internal[i]],"translate downstream GMU and SMMU clocks");
	unsigned absent=1U;
	check(!qcom_gcc_xlate(&provider,&absent,1U),"reject a downstream ID absent from the consumer binding");
	qcom_gcc_clock clock={.owner=&data,.desc=&profile->clocks[6]};
	clock.hw.private=&clock;
	const clk_ops*ops=qcom_clock_ops(QCOM_CLK_BRANCH);
	check(!ops->enable(&clock.hw)&&(*(uint32_t*)(bank.base+0x900cU)&1U),"enable DEMET using the shared branch implementation");
	ops->disable(&clock.hw);
	check((*(uint32_t*)(bank.base+0x900cU)&1U)!=0,"retain DEMET after releasing the GMU clock set");
	free(bank.base);
}
typedef struct supply_state{unsigned enables,disables;}supply_state;
static int supply_enable(regulator_dev*rdev){
	((supply_state*)regulator_get_drvdata(rdev))->enables++;
	return 0;
}
static int supply_disable(regulator_dev*rdev){
	((supply_state*)regulator_get_drvdata(rdev))->disables++;
	return 0;
}
static void power_sequence(void){
	static const regulator_ops ops={.enable=supply_enable,.disable=supply_disable};
	static const adreno_exec_ops exec_ops={0};
	const regulator_desc desc[]={
		{.name="adreno-test-cx",.ops=&ops},
		{.name="adreno-test-gx",.ops=&ops},
	};
	supply_state states[2]={0};
	device providers[2]={0};
	regulator_dev*rdevs[2]={0};
	adreno_platform*gpu=zalloc(sizeof(*gpu));
	uint32_t*regs=zalloc(0x100000U);
	if(!gpu||!regs){failed++;goto out;}
	for(unsigned i=0;i<ARRAY_SIZE(rdevs);i++){
		regulator_config config={.dev=&providers[i],.driver_data=&states[i]};
		rdevs[i]=regulator_register(&desc[i],&config);
		if(!rdevs[i]){failed++;goto out;}
	}
	gpu->cx_reg=regulator_get(NULL,desc[0].name);
	gpu->gx_reg=regulator_get(NULL,desc[1].name);
	if(!gpu->cx_reg||!gpu->gx_reg){failed++;goto out;}
	gpu->config.info=adreno_info_lookup(0x43050a01U);
	gpu->config.ops=&exec_ops;
	gpu->config.mmio_count=1U;
	gpu->config.mmio[0]=(adreno_mmio){.base=(void*)regs,.size=0x100000U};
	gpu->exec.config=&gpu->config;
	const adreno_platform_ops*platform=gpu->config.info->backend->platform;
	check(platform->power(gpu,true)!=0&&states[0].enables==1U&&states[0].disables==1U&&
		!states[1].enables&&!gpu->cx_on&&!gpu->gx_on,
		"leave GX to GMU and unwind CX when the bootstrap clock is absent");
	check(!platform->reset(gpu)&&states[1].enables==1U&&states[1].disables==1U&&
		!gpu->gx_on&&!regs[0x43U],"recover powered GX through its regulator without a soft reset");
	regs[0x1f8d0U]=BIT(6);
	check(!platform->reset(gpu)&&states[1].enables==1U,
		"avoid toggling an already collapsed GX during recovery");
out:
	if(gpu){
		if(gpu->gx_reg)regulator_put(gpu->gx_reg);
		if(gpu->cx_reg)regulator_put(gpu->cx_reg);
	}
	for(unsigned i=0;i<ARRAY_SIZE(rdevs);i++)if(rdevs[i])regulator_unregister(rdevs[i]);
	free(regs);free(gpu);
}
static int selftest(void){
	passed=failed=0;
	fixture(false);fixture(true);
	gpucc();resource_clocks();
	power_sequence();
	check(!external("/tests/adreno-a740-mainline.dtb",false),"parse optional original mainline A740 DT");
	check(!external("/tests/adreno-a740-downstream.dtb",true),"parse optional original downstream A740 DT");
	const qcom_gcc_profile_group*group=&qcom_gcc_sm8550_gpu_profiles;
	const qcom_gcc_profile*profile=group->profiles[0];
	const qcom_gcc_binding*binding=group->bindings;
	check(profile->clocks[3].reg==0x913cU&&profile->clocks[14].reg==0x9148U&&
		profile->clocks[10].reg==0x9318U&&profile->gdscs[1].dummy_on&&
		binding->clock_ids[3]==3U&&binding->clock_ids[15]==11U&&binding->clock_ids[18]==14U&&
		binding->clock_ids[1]==UINT16_MAX,"map mainline and downstream GPUCC clocks without aliasing absent IDs");
	log_info("Adreno A740 DT self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_a740_dt,"adreno-a740-dt","Adreno A740 bindings",selftest,SELFTEST_DEFAULT);
