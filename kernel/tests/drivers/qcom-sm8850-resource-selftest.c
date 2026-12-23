/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-sm8850-resources-test"
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>
#include<stdio.h>

static unsigned passed,failed;
static bool check(bool condition,const char*what){
	if(condition)passed++;
	else{failed++;log_error("FAIL: %s",what);}
	return condition;
}

static bool load_error(const void*tree,size_t size,int expected){
	qcom_gcc_loaded_profile*profile=NULL;
	int r=qcom_gcc_profile_load(tree,size,"qcom,canoe-gpucc",&profile);
	bool result=r==expected&&!profile;
	qcom_gcc_profile_free(profile);
	return result;
}

static int data_test(void){
	const qcom_gcc_profile_group*group=&qcom_gcc_kaanapali_gpu_profiles;
	size_t size=group->dtb_end-group->dtb_begin,capacity=size+4096U;
	void*tree=malloc(capacity);
	qcom_gcc_loaded_profile*profile=NULL;
	if(!check(tree!=NULL,"allocate malformed clock data fixtures"))return ENOMEM;
	check(load_error(group->dtb_begin,sizeof(struct fdt_header)-1U,EINVAL),"reject truncated clock data");
	check(qcom_gcc_profile_load(group->dtb_begin,size,"absent",&profile)==ENODEV&&!profile,
		"report a missing data profile without allocating it");
#define RESET() do{if(!check(!fdt_open_into(group->dtb_begin,tree,capacity),"copy clock data"))goto done;}while(0)
	RESET();
	int node=fdt_path_offset(tree,"/gpucc");
	check(!fdt_setprop_u32(tree,node,"rates",1)&&load_error(tree,capacity,EINVAL),
		"reject partial rate rows");
	RESET();
	node=fdt_path_offset(tree,"/gpucc/clocks/ahb");
	check(!fdt_setprop_u32(tree,node,"id",512)&&load_error(tree,capacity,ERANGE),
		"bound sparse clock IDs before allocation");
	RESET();
	node=fdt_path_offset(tree,"/gpucc/clocks/pll0");
	check(!fdt_setprop_u32(tree,node,"shift",256)&&load_error(tree,capacity,ERANGE),
		"reject narrowing a hardware field");
	RESET();
	node=fdt_path_offset(tree,"/gpucc/clocks/cxo");
	check(!fdt_setprop_u32(tree,node,"id",0)&&load_error(tree,capacity,EEXIST),
		"reject duplicate exported clock IDs");
	RESET();
	node=fdt_path_offset(tree,"/gpucc/domains/smmu");
	check(!fdt_setprop_u32(tree,node,"parent",99)&&load_error(tree,capacity,ERANGE),
		"reject an out-of-range domain parent");
	RESET();
	if(check(!qcom_gcc_profile_load(tree,capacity,"qcom,canoe-gpucc",&profile),
		"load names into owned profile data")){
		const qcom_gcc_profile*p=&profile->profile;
		const char*parent=NULL,*domain_supply=NULL;
		for(unsigned i=0;i<p->num_parents;i++)if(p->parents[i].name){parent=p->parents[i].name;break;}
		for(unsigned i=0;i<p->num_gdscs;i++)if(p->gdscs[i].supply){domain_supply=p->gdscs[i].supply;break;}
		const char*names[]={p->compatible,parent,
			profile->num_supplies?profile->supplies[0].name:NULL,
			p->num_clocks?p->clocks[0].name:NULL,
			p->num_gdscs?p->gdscs[0].name:NULL,domain_supply};
		char saved[ARRAY_SIZE(names)][64];
		bool captured=true;
		for(unsigned i=0;i<ARRAY_SIZE(names);i++)
			if(!names[i]||strlcpy(saved[i],names[i],sizeof(saved[i]))>=sizeof(saved[i]))captured=false;
		check(captured,"load names for each profile descriptor");
		memzero(tree,capacity);
		if(captured){
			bool retained=true;
			for(unsigned i=0;i<ARRAY_SIZE(names);i++)if(strcmp(names[i],saved[i]))retained=false;
			check(retained,"keep profile names valid after the input tree is overwritten");
		}
	}
	qcom_gcc_profile_free(profile);
	profile=NULL;
done:
	free(tree);
	return failed?EIO:0;
#undef RESET
}

static int fixture_tree(fdt tree){
	int node;
	fdt32_t input_clocks[]={cpu_to_fdt32(3),0,cpu_to_fdt32(3),cpu_to_fdt32(1),
		cpu_to_fdt32(3),cpu_to_fdt32(2)};
	if(fdt_create_empty_tree(tree,4096))return EINVAL;
	node=fdt_add_subnode(tree,0,"clock-inputs");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",3)||
		fdt_setprop_u32(tree,node,"#clock-cells",1))return EINVAL;
	node=fdt_add_subnode(tree,0,"gpucc");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)||
		fdt_setprop_u32(tree,node,"#clock-cells",1)||
		fdt_setprop_u32(tree,node,"#reset-cells",1)||
		fdt_setprop_u32(tree,node,"#power-domain-cells",1)||
		fdt_setprop(tree,node,"clocks",input_clocks,sizeof(input_clocks)))return EINVAL;
	node=fdt_add_subnode(tree,0,"gx");
	fdt32_t parent[]={cpu_to_fdt32(1),0};
	if(node<0||fdt_setprop_u32(tree,node,"phandle",2)||
		fdt_setprop_u32(tree,node,"#power-domain-cells",1)||
		fdt_setprop(tree,node,"power-domains",parent,sizeof(parent)))return EINVAL;
	node=fdt_add_subnode(tree,0,"consumer");
	fdt32_t clocks[]={cpu_to_fdt32(1),cpu_to_fdt32(11)};
	fdt32_t domains[]={cpu_to_fdt32(1),cpu_to_fdt32(1),cpu_to_fdt32(1),cpu_to_fdt32(2),cpu_to_fdt32(2),0};
	if(node<0||fdt_setprop(tree,node,"clocks",clocks,sizeof(clocks))||
		fdt_setprop(tree,node,"power-domains",domains,sizeof(domains)))return EINVAL;
	return 0;
}

typedef struct qcom_resource_fixture{
	device dev[2],consumer;
	device_mem resource[2];
	const driver*controller[2];
	power_domain_handle*domains[3];
	clk*clock;
	device input_device;
	clk_provider input_provider;
	clk_fixed_rate input_fixed[3];
	clk_hw*input_hws[3];
	fdt tree;
	unsigned input_count;
	bool published[2],probed[2],input_registered,active;
}qcom_resource_fixture;

static qcom_resource_fixture provider_fixture;

/* Model hardware status and command completion only through the GCC read hook. */
static int provider_bank_read(void*context,uint32_t reg,uint32_t*value){
	qcom_resource_fixture*fixture=context;
	qcom_gcc_data*data;
	uint8_t*base;
	if(!fixture||!value||(data=fixture->dev[0].data)==NULL||!data->profile||
		!fixture->resource[0].base)return EINVAL;
	base=(uint8_t*)(uintptr_t)fixture->resource[0].base;
	*value=mmio_read32(base+reg);
	for(unsigned id=0;id<data->profile->num_clocks;id++){
		const qcom_gcc_clock_desc*desc=&data->profile->clocks[id];
		if(!desc->name||desc->reg!=reg)continue;
		/* The PLL reports LOCK_DET in its mode register after RUN. */
		if(desc->type==QCOM_CLK_PLL){
			const qcom_pll_layout*layout=qcom_pll_layout_for(desc->shift);
			if(layout&&(!layout->opmode||
				(mmio_read32(base+reg+layout->opmode)&QCOM_PLL_RUN)))
				*value|=QCOM_PLL_LOCK_DET;
		}
		/* The real RCG command register clears UPDATE after hardware accepts it. */
		if(qcom_is_rcg(desc->type)&&(*value&QCOM_RCG_CMD_UPDATE)){
			*value&=~QCOM_RCG_CMD_UPDATE;
			mmio_write32(base+reg,*value);
		}
	}
	return 0;
}

static clk_hw*input_provider_xlate(clk_provider*provider,const uint32_t*args,unsigned count){
	qcom_resource_fixture*fixture=container_of(provider,qcom_resource_fixture,input_provider);
	qcom_gcc_data*data=fixture->dev[0].data;
	if(data&&data->banks&&!data->banks[0].read){
		data->banks[0].read=provider_bank_read;
		data->banks[0].context=fixture;
	}
	return clk_provider_simple_xlate(provider,args,count);
}

static int input_provider_prepare(qcom_resource_fixture*fixture){
	static const char*const names[]={"gpucc-test-tcxo","gpucc-test-tcxo-ao","gpucc-test-sleep"};
	fixture->input_device.status=DEVICE_STARTED;
	strcpy(fixture->input_device.id,"gpucc-test-inputs");
	for(unsigned i=0;i<ARRAY_SIZE(fixture->input_hws);i++){
		fixture->input_hws[i]=clk_fixed_rate_init(&fixture->input_fixed[i],names[i],19200000U+i);
		if(!fixture->input_hws[i])return ENOMEM;
		int r=clk_hw_register(fixture->input_hws[i]);
		if(r)return r;
		fixture->input_count++;
	}
	fixture->input_provider=(clk_provider){
		.dev=&fixture->input_device,.of_fdt=fixture->tree,
		.of_node=fdt_path_offset(fixture->tree,"/clock-inputs"),.of_node_valid=true,
		.clocks=fixture->input_hws,.num_clocks=ARRAY_SIZE(fixture->input_hws),
		.clock_cells=1,.xlate=input_provider_xlate,
	};
	int r=clk_provider_register(&fixture->input_provider);
	if(r)return r;
	fixture->input_registered=true;
	return 0;
}

static int provider_fixture_cleanup(qcom_resource_fixture*fixture){
	int r;
	if(fixture->clock){
		clk_disable_unprepare(fixture->clock);
		clk_put(fixture->clock);
		fixture->clock=NULL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(fixture->domains);i++)if(fixture->domains[i]){
		while(fixture->domains[i]->enable_count){
			r=power_domain_power_off(fixture->domains[i]);
			if(r)return r;
		}
		power_domain_put(fixture->domains[i]);
		fixture->domains[i]=NULL;
	}
	for(unsigned i=ARRAY_SIZE(fixture->dev);i>0;i--){
		unsigned index=i-1U;
		if(fixture->probed[index]){
			r=fixture->controller[index]->remove(&fixture->dev[index]);
			if(r)return r;
			fixture->probed[index]=false;
		}
		fixture->dev[index].status=DEVICE_STOPPED;
		if(fixture->published[index]){
			r=device_unregister(&fixture->dev[index]);
			if(r)return r;
			fixture->published[index]=false;
		}
		free(fixture->dev[index].data);
		fixture->dev[index].data=NULL;
		free((void*)(uintptr_t)fixture->resource[index].base);
		fixture->resource[index]=(device_mem){0};
	}
	if(fixture->input_registered){
		r=clk_provider_unregister(&fixture->input_provider);
		if(r)return r;
		fixture->input_registered=false;
	}
	while(fixture->input_count){
		r=clk_hw_unregister(fixture->input_hws[--fixture->input_count]);
		if(r)return r;
		fixture->input_hws[fixture->input_count]=NULL;
	}
	free(fixture->tree);
	fixture->tree=NULL;
	fixture->active=false;
	return 0;
}

static int provider_fixture_prepare(qcom_resource_fixture*fixture){
	int r;
	if(fixture->active&&(r=provider_fixture_cleanup(fixture))!=0)return r;
	memzero(fixture,sizeof(*fixture));
	fixture->active=true;
	return 0;
}

static int provider_test(void){
	qcom_resource_fixture*fixture=&provider_fixture;
	device*dev=fixture->dev,*consumer=&fixture->consumer;
	device_mem*resource=fixture->resource;
	const driver**controller=fixture->controller;
	bool*published=fixture->published,*probed=fixture->probed;
	power_domain_handle**domains=fixture->domains;
	int r=provider_fixture_prepare(fixture);
	bool retention_test=false;
	if(!check(!r,"retain an earlier fixture until its cleanup completes"))return r;
	fixture->tree=zalloc(4096);
	consumer->status=DEVICE_STARTED;
	if(!check(fixture->tree&&!fixture_tree(fixture->tree),"describe the exact GPU domain phandles"))goto cleanup;
	for(unsigned i=0;i<2;i++){
		of_match*match=NULL;
		const char*compatible=i?"qcom,canoe-gx_clkctl":"qcom,canoe-gpucc";
		controller[i]=driver_find_by_compatible(compatible,strlen(compatible),&match);
		if(!check(controller[i]&&match,"match GPUCC and the separate GX controller"))goto cleanup;
		snprintf(dev[i].id,sizeof(dev[i].id),"gpucc-resource-model-%u",i);
		dev[i].driver=controller[i];
		dev[i].status=DEVICE_STARTED;
		dev[i].of=(of_node){.fdt=&fixture->tree,.node=fdt_path_offset(fixture->tree,i?"/gx":"/gpucc"),.match=match};
		dev[i].data=zalloc(controller[i]->data_size);
		resource[i].length=i?8U:0x9800U;
		resource[i].base=(uintptr_t)zalloc(resource[i].length);
		dev[i].res=&resource[i];
		spinlock_init(&dev[i].lock);
		if(!check(dev[i].data&&resource[i].base,"allocate the captured register-window sizes"))goto cleanup;
		if(!check(!device_register(drv_system,&dev[i]),"publish the supplier for phandle lookup"))goto cleanup;
		published[i]=true;
	}
	if(!check(!input_provider_prepare(fixture),"register clock inputs for the GPUCC bank model"))goto cleanup;
	for(unsigned i=0;i<2;i++){
		if(!i){
			resource[i].length=0x9000U;
			check(controller[i]->probe(&dev[i])==ERANGE&&
				!((qcom_gcc_data*)dev[i].data)->owned_profile,
				"release parsed data after a short-window probe failure");
			resource[i].length=0x9800U;
			const qcom_pll_layout*pll=qcom_pll_layout_for(QCOM_PLL_TYPE_TAYCAN_ELU);
			if(!check(pll!=NULL,"find the firmware PLL register layout"))goto cleanup;
			mmio_write32((void*)(uintptr_t)(resource[i].base+pll->l),0x440031U);
			mmio_write32((void*)(uintptr_t)(resource[i].base+pll->alpha),0x7aaaU);
			mmio_write32((void*)(uintptr_t)(resource[i].base+pll->user),0x408U);
			mmio_write32((void*)(uintptr_t)(resource[i].base+0x9094U),QCOM_GDSC_POWER_ON);
			mmio_write32((void*)(uintptr_t)(resource[i].base+0x7010U),0x12345678U);
		}
		if(!check(!controller[i]->probe(&dev[i]),"probe the actual clock and power-domain driver"))goto cleanup;
		probed[i]=true;
	}
	qcom_gcc_data*data=dev[0].data;
	check(data->banks[0].read==provider_bank_read,"attach the PLL and RCG model to the GCC bank");
	check(data->profile->num_clocks==21&&data->profile->num_resets==7&&data->profile->num_gdscs==3,
		"publish the downstream GPUCC ID spaces");
	check(data->domains[1].domain.parent==&data->domains[0].domain&&
		data->domains[2].domain.parent==&data->domains[0].domain&&
		((qcom_gcc_data*)dev[1].data)->domains[0].domain.parent==&data->domains[0].domain,
		"share CX across SMMU, GMU and the separate GX provider");
	uint32_t before=mmio_read32((void*)(uintptr_t)(resource[0].base+0x9080U));
	check(!data->domains[1].domain.ops->power_on(&data->domains[1].domain)&&
		!data->domains[1].domain.ops->power_off(&data->domains[1].domain)&&
		mmio_read32((void*)(uintptr_t)(resource[0].base+0x9080U))==before,
		"logical CX votes do not independently switch the shared GDSC");
	check(mmio_read32((void*)(uintptr_t)(resource[0].base+0x7010U))==0x12345678U,
		"preserve an unrelated register while probing GPUCC");
	const uint32_t keepalive[]={0x93a4U,0x9008U,0x93e8U,0x9004U,0x90ccU};
	for(unsigned i=0;i<ARRAY_SIZE(keepalive);i++)
		check(mmio_read32((void*)(uintptr_t)(resource[0].base+keepalive[i]))&BIT(0),"apply a vendor always-on gate");
	uint64_t rate=clk_hw_get_rate(data->hws[20]);
	check(rate>474999000U&&rate<475001000U,"decode the 950 MHz PLL and divide-by-two output");
	uint64_t rounded=0;
	check(!qcom_hw_round_rate(data->hws[10],475000000U,&rounded)&&qcom_rate_error(rounded,475000000U)<1000U,
		"round the actual GMU boot OPP through the shared PLL engine");
	check(!qcom_hw_round_rate(data->hws[10],700000000U,&rounded)&&qcom_rate_error(rounded,700000000U)<1000U,
		"round the second GMU OPP through the shared PLL engine");
	consumer->of=(of_node){.fdt=&fixture->tree,.node=fdt_path_offset(fixture->tree,"/consumer")};
	fixture->clock=clk_get_index(consumer,0);
	check(fixture->clock&&fixture->clock->hw==data->hws[11]&&!clk_prepare_enable(fixture->clock),"enable the SMMU vote clock by its vendor ID");
	if(fixture->clock){clk_disable_unprepare(fixture->clock);clk_put(fixture->clock);fixture->clock=NULL;}
	for(unsigned i=0;i<ARRAY_SIZE(fixture->domains);i++)
		check((domains[i]=power_domain_get_index(consumer,i))!=NULL,"resolve every GMU/SMMU domain phandle");
	if(domains[0]&&domains[1]){
		check(!power_domain_power_on(domains[0])&&!power_domain_power_on(domains[1]),"take SMMU and GMU CX votes");
		check(data->domains[0].domain.use_count>=2U,"retain both references on the physical CX domain");
		check(!power_domain_power_off(domains[0])&&data->domains[0].domain.use_count>=1U,
			"keep CX alive after only the SMMU vote is released");
	}
	retention_test=true;
cleanup:
	if(retention_test&&published[0]){
		dev[0].remove_running=true;
		r=provider_fixture_cleanup(fixture);
		check(r==EBUSY&&fixture->active&&fixture->published[0]&&
			!fixture->probed[0]&&fixture->tree&&
			fixture->dev[0].of.fdt==&fixture->tree&&
			device_find_by_id(fixture->dev[0].id)==&fixture->dev[0],
			"retain provider registrations and FDT after busy cleanup");
		check(provider_fixture_prepare(fixture)==EBUSY&&fixture->active&&
			fixture->tree&&fixture->dev[0].of.fdt==&fixture->tree,
			"refuse reentry while a registered fixture is still busy");
		dev[0].remove_running=false;
		r=provider_fixture_cleanup(fixture);
		check(!r&&!fixture->active&&!fixture->tree,
			"retry cleanup after the busy provider becomes removable");
	}else{
		r=provider_fixture_cleanup(fixture);
		check(!r,"remove providers and release all fixture state");
	}
	return failed?EIO:r;
}

static int qcom_sm8850_resources_selftest(void){
	passed=failed=0;
	check(driver_find_by_compatible("qcom,canoe-spmi-pmic-arb",sizeof("qcom,canoe-spmi-pmic-arb")-1U,NULL)!=NULL,
		"match the USB repeater's downstream SPMI parent");
	check(driver_find_by_compatible("qcom,kaanapali-spmi-pmic-arb",sizeof("qcom,kaanapali-spmi-pmic-arb")-1U,NULL)!=NULL,
		"match the mainline SPMI arbiter");
	const qcom_gcc_profile*profile=qcom_gcc_find_profile(&qcom_gcc_kaanapali_profiles,"qcom,kaanapali-gcc");
	if(check(profile!=NULL,"find the UFS clock profile")){
		const unsigned roots[]={149U,159U};
		qcom_gcc_data data={.profile=profile};
		for(unsigned i=0;i<ARRAY_SIZE(roots);i++){
			qcom_gcc_clock root={.owner=&data,.desc=&profile->clocks[roots[i]]};
			root.hw=(clk_hw){.ops=qcom_clock_ops(root.desc->type),.private=&root};
			uint64_t parent_rate=806000000U;
			check(root.hw.ops->round_rate(&root.hw,403000000U,&parent_rate)==403000000U&&parent_rate==806000000U,
				"accept the firmware UFS ICE/UniPro rate through table ops");
		}
	}
	int r=data_test();
	if(!r)r=provider_test();
	log_info("SM8850 resource self test: %u passed, %u failed",passed,failed);
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(qcom_sm8850_resources,"qcom-sm8850-resources",
	"SM8850 GPUCC and PMIC suppliers",qcom_sm8850_resources_selftest,SELFTEST_DEFAULT);
