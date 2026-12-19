/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-dispcc-test"
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>

static const struct dispcc_clock_check{
	unsigned eliza,sm8750;
	const char*name;
	uint32_t reg;
}clock_checks[]={
	{9,6,"disp_cc_mdss_ahb_clk",0x80b0},
	{11,8,"disp_cc_mdss_byte0_clk",0x8034},
	{12,9,"disp_cc_mdss_byte0_clk_src",0x8180},
	{14,11,"disp_cc_mdss_byte0_intf_clk",0x8038},
	{63,60,"disp_cc_mdss_esc0_clk",0x8044},
	{76,65,"disp_cc_mdss_mdp_clk",0x8010},
	{77,66,"disp_cc_mdss_mdp_clk_src",0x8150},
	{79,68,"disp_cc_mdss_mdp_lut_clk",0x8020},
	{81,70,"disp_cc_mdss_pclk0_clk",0x8004},
	{82,71,"disp_cc_mdss_pclk0_clk_src",0x8108},
	{90,79,"disp_cc_mdss_vsync_clk",0x8030},
	{97,89,"disp_cc_xo_clk_src",0xe044},
};

static const char*const input_names[]={
	"dispcc-test-tcxo","dispcc-test-tcxo-ao","dispcc-test-iface","dispcc-test-sleep",
	"dsi0_phy_pll_out_byteclk","dsi0_phy_pll_out_dsiclk",
	"dsi1_phy_pll_out_byteclk","dsi1_phy_pll_out_dsiclk",
	"dispcc-test-dp0-link","dispcc-test-dp0-vco","dispcc-test-dp1-link","dispcc-test-dp1-vco",
	"dispcc-test-dp2-link","dispcc-test-dp2-vco","dispcc-test-dp3-link","dispcc-test-dp3-vco",
	"dispcc-test-hdmi-link",
};

struct dispcc_fixture{
	uint8_t storage[2048];
	fdt tree;
	device supplier,consumer;
	device_mem resource;
	clk_provider provider;
	clk_fixed_rate fixed[ARRAY_SIZE(input_names)];
	clk_hw*hws[ARRAY_SIZE(input_names)];
	device*controller;
	uint32_t regs[0x20000/sizeof(uint32_t)];
};

/* The scratch bank completes an RCG configuration update as the hardware does. */
static int dispcc_bank_read(void*context,uint32_t reg,uint32_t*value){
	struct dispcc_fixture*f=context;
	qcom_gcc_data*data=f->controller->data;
	for(unsigned id=0;id<data->profile->num_clocks;id++){
		const qcom_gcc_clock_desc*desc=&data->profile->clocks[id];
		if(desc->name&&qcom_is_rcg(desc->type)&&desc->reg==reg)
			f->regs[reg/4]&=~QCOM_RCG_CMD_UPDATE;
	}
	*value=f->regs[reg/4];
	return 0;
}

/* Inputs resolve during probe before any root is parked: attach the bank model then. */
static clk_hw*dispcc_input_xlate(clk_provider*provider,const uint32_t*args,unsigned count){
	struct dispcc_fixture*f=container_of(provider,struct dispcc_fixture,provider);
	qcom_gcc_data*data=f->controller?f->controller->data:NULL;
	if(data&&data->profile&&data->banks&&!data->banks[0].read){
		data->banks[0].read=dispcc_bank_read;
		data->banks[0].context=f;
	}
	return clk_provider_simple_xlate(provider,args,count);
}

static bool dispcc_tree(struct dispcc_fixture*f,const char*compatible,bool eliza,bool downstream){
	static const char names[]="bi_tcxo\0bi_tcxo_ao\0sleep_clk\0iface";
	fdt32_t reg[]={cpu_to_fdt32(0xaf00000),cpu_to_fdt32(sizeof(f->regs))};
	fdt32_t clocks[2*ARRAY_SIZE(input_names)],consumers[2*ARRAY_SIZE(clock_checks)];
	fdt32_t resets[]={cpu_to_fdt32(1),0,cpu_to_fdt32(1),cpu_to_fdt32(1),cpu_to_fdt32(1),cpu_to_fdt32(2)};
	unsigned num_clocks=downstream?4:eliza?17:16;
	int node;

	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage))||
	   fdt_setprop_u32(f->tree,0,"#address-cells",1)||fdt_setprop_u32(f->tree,0,"#size-cells",1))return false;
	if((node=fdt_add_subnode(f->tree,0,"clock-inputs"))<0||
	   fdt_setprop_u32(f->tree,node,"phandle",2)||fdt_setprop_u32(f->tree,node,"#clock-cells",1))return false;
	if((node=fdt_add_subnode(f->tree,0,"clock-controller@af00000"))<0||
	   fdt_setprop_string(f->tree,node,"compatible",compatible)||
	   fdt_setprop(f->tree,node,"reg",reg,sizeof(reg))||
	   fdt_setprop_u32(f->tree,node,"phandle",1)||fdt_setprop_u32(f->tree,node,"#clock-cells",1)||
	   fdt_setprop_u32(f->tree,node,"#reset-cells",1)||fdt_setprop_u32(f->tree,node,"#power-domain-cells",1))return false;
	for(unsigned i=0;i<num_clocks;i++){
		clocks[2*i]=cpu_to_fdt32(2);
		clocks[2*i+1]=cpu_to_fdt32(downstream&&i==2?3:downstream&&i==3?2:i);
	}
	if(fdt_setprop(f->tree,node,"clocks",clocks,2*num_clocks*sizeof(*clocks)))return false;
	if(downstream&&(fdt_appendprop_string(f->tree,node,"compatible","syscon")||
	   fdt_setprop(f->tree,node,"clock-names",names,sizeof(names))))return false;
	for(unsigned i=0;i<ARRAY_SIZE(clock_checks);i++){
		consumers[2*i]=cpu_to_fdt32(1);
		consumers[2*i+1]=cpu_to_fdt32(eliza?clock_checks[i].eliza:clock_checks[i].sm8750);
	}
	if((node=fdt_add_subnode(f->tree,0,"display-consumer"))<0||
	   fdt_setprop(f->tree,node,"clocks",consumers,sizeof(consumers))||
	   fdt_setprop(f->tree,node,"resets",resets,sizeof(resets))||
	   fdt_setprop(f->tree,node,"power-domains",resets,4*sizeof(*resets)))return false;
	f->consumer.status=DEVICE_STARTED;
	f->consumer.of=(of_node){.fdt=&f->tree,.node=node};
	return true;
}

static bool dispcc_consumer_clocks(struct dispcc_fixture*f,bool eliza){
	bool ok=true;
	for(unsigned i=0;i<ARRAY_SIZE(clock_checks);i++){
		const struct dispcc_clock_check*expect=&clock_checks[i];
		clk*clock=clk_get_index(&f->consumer,i);
		const qcom_gcc_clock*actual=clock?qcom_clock(clock->hw):NULL;
		if(!actual||strcmp(actual->hw.name,expect->name)||actual->desc->reg!=expect->reg){
			log_error("FAIL: clock ID %u did not resolve to %s at %#x",
				eliza?expect->eliza:expect->sm8750,expect->name,expect->reg);
			ok=false;
		}
		if(clock)clk_put(clock);
	}
	return ok;
}

static bool dispcc_consumer_resets(struct dispcc_fixture*f){
	for(unsigned i=0;i<3;i++){
		unsigned reg=0x8000U+i*0x2000U;
		reset_control*reset=reset_control_get_index(&f->consumer,i);
		if(!reset)return false;
		bool ok=!reset_control_assert(reset)&&(f->regs[reg/4]&1U)&&
			!reset_control_deassert(reset)&&!(f->regs[reg/4]&1U);
		reset_control_put(reset);
		if(!ok)return false;
	}
	return true;
}

static bool dispcc_consumer_domains(struct dispcc_fixture*f){
	for(unsigned i=0;i<2;i++){
		power_domain_handle*handle=power_domain_get_index(&f->consumer,i);
		if(!handle)return false;
		const qcom_gcc_domain*domain=handle->domain->private;
		bool ok=domain&&handle->domain->id==i&&domain->desc->gdscr==0x9000U+i*0x2000U;
		power_domain_put(handle);
		if(!ok)return false;
	}
	return true;
}

static bool dispcc_parents(struct dispcc_fixture*f,qcom_gcc_data*data,bool eliza){
	/* Check TCXO, AO and sleep separately, and both outputs of each DSI PLL. */
	static const struct{unsigned eliza,sm8750,input,parent;} links[]={
		{12,9,0,0},{97,89,1,0},{95,87,3,0},
		{12,9,4,2},{82,71,5,1},{16,13,6,4},{84,73,7,3},
	};
	for(unsigned i=0;i<ARRAY_SIZE(links);i++){
		unsigned id=eliza?links[i].eliza:links[i].sm8750;
		clk_hw*parent=NULL;
		if(id>=data->profile->num_clocks||!data->hws[id]||
		   qcom_parent_get(&data->clocks[id],links[i].parent,&parent)||parent!=f->hws[links[i].input]){
			log_error("FAIL: input %s did not resolve for clock ID %u",input_names[links[i].input],id);
			return false;
		}
	}
	return true;
}

static bool dispcc_prepare_plls(struct dispcc_fixture*f,qcom_gcc_data*data,bool eliza){
	/* The scratch bank supplies the lock bit normally set by the hardware. */
	f->regs[0x2000/4]=QCOM_PLL_LOCK_DET;
	for(uint32_t id=eliza?0:83,last=id+3;id<last;id++){
		clk clock={.hw=qcom_gcc_xlate(&data->clock_provider,&id,1)};
		if(!clock.hw||clk_prepare(&clock))return false;
		clk_unprepare(&clock);
	}
	return f->regs[0x20/4]==(eliza?0x20485699U:0x19660387U)&&f->regs[0x1014/4]==0x4000U&&
		f->regs[0x201c/4]==(eliza?0x60000f6aU:0x60000f68U);
}

static const qcom_gcc_profile*dispcc_fixture_run(const char*compatible,bool eliza,bool downstream,
						unsigned*passed,unsigned*failed){
	struct dispcc_fixture*f=zalloc(sizeof(*f));
	const qcom_gcc_profile*profile=NULL;
	const driver*drv;
	of_match*match=NULL;
	device*dev=NULL;
	uint64_t base=0,size=0;
	unsigned n=0,num_inputs=downstream?8:eliza?17:16;
	int node,r=ENOMEM;
	bool registered=false;
#define check(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s: %s",compatible,w);}}while(0)
	if(!f)goto out;
	r=EINVAL;
	if(!dispcc_tree(f,compatible,eliza,downstream)||
	   (node=fdt_path_offset(f->tree,"/clock-controller@af00000"))<0||
	   !fdt_get_reg(f->tree,node,0,&base,&size)||base!=0xaf00000||size!=sizeof(f->regs))goto out;
	r=ENODEV;
	if(!(drv=driver_find_by_node(f->tree,node,&match))||!match||strcmp(drv->id,"qcom-gcc"))goto out;
	for(;n<num_inputs;n++){
		clk_hw*hw=clk_fixed_rate_init(&f->fixed[n],input_names[n],n==3?32000:19200000+n);
		if(!hw||(r=clk_hw_register(hw)))goto out;
		f->hws[n]=hw;
	}
	f->supplier.status=DEVICE_STARTED;
	strcpy(f->supplier.id,"dispcc-test-inputs");
	f->provider=(clk_provider){.dev=&f->supplier,.of_fdt=f->tree,
		.of_node=fdt_path_offset(f->tree,"/clock-inputs"),.of_node_valid=true,
		.clocks=f->hws,.num_clocks=n,.clock_cells=1,.xlate=dispcc_input_xlate};
	if((r=clk_provider_register(&f->provider)))goto out;
	r=ENOMEM;
	if(!(dev=device_create_by_driver(drv)))goto out;
	strcpy(dev->id,"dispcc-test-controller");
	f->controller=dev;
	dev->of=(of_node){.fdt=&f->tree,.node=node,.match=match};
	f->resource=(device_mem){.base=(uintptr_t)f->regs,.length=size};
	dev->res=&f->resource;
	f->regs[0xf000/4]=BIT(8);
	if((r=device_register(drv_system,dev)))goto out;
	registered=true;
	if((r=driver_call_probe(dev)))goto out;
	qcom_gcc_data*data=dev->data;
	profile=data->profile;
	check(dispcc_consumer_clocks(f,eliza),"translate the display consumer clock IDs");
	check(dispcc_parents(f,data,eliza),"resolve positional or named clock parents");
	check(dispcc_consumer_resets(f),"resolve resets 0 through 2 to the display registers");
	check(dispcc_consumer_domains(f),"resolve GDSCs 0 and 1 to their display registers");
	check(f->regs[0xf000/4]==(BIT(8)|BIT(4))&&(f->regs[0xe07c/4]&1U)&&(f->regs[0xe05c/4]&1U)&&
		(f->regs[0xc00c/4]&1U)&&(f->regs[0xc008/4]&1U),"initialize the MDP gate and always-on branches");
	check(dispcc_prepare_plls(f,data,eliza),"program PLL0/1 and PLL2 on prepare");
out:
	if(r)log_error("%s fixture setup: %s",compatible,strerror(r));
	check(!r&&profile,"probe the DISPCC from its DT binding");
	if(registered&&(r=device_unregister(dev))){
		check(false,"unregister the DISPCC");
		return NULL;
	}
	if(dev){
		free(dev->data);
		free(dev);
	}
	if(f){
		if(f->provider.registered&&clk_provider_unregister(&f->provider)){
			check(false,"unregister the input provider");
			return NULL;
		}
		while(n)if(clk_hw_unregister(f->hws[--n])){
			check(false,"unregister an input clock");
			return NULL;
		}
		free(f);
	}
	return profile;
#undef check
}

static int qcom_dispcc_selftest(void){
	unsigned passed=0,failed=0;
	const qcom_gcc_profile*eliza=dispcc_fixture_run("qcom,eliza-dispcc",true,false,&passed,&failed);
	const qcom_gcc_profile*kera=dispcc_fixture_run("qcom,kera-dispcc",true,true,&passed,&failed);
	const qcom_gcc_profile*sm8750=dispcc_fixture_run("qcom,sm8750-dispcc",false,false,&passed,&failed);
	const qcom_gcc_profile*sun=dispcc_fixture_run("qcom,sun-dispcc",false,true,&passed,&failed);
	if(eliza&&eliza==kera&&sm8750&&sm8750==sun&&eliza!=sm8750)passed++;
	else{
		log_error("FAIL: each SoC's two bindings must share the same hardware profile");
		failed++;
	}
	log_info("self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

/* The named input fixture uses the same global clock names as the DSI PHYs. */
REGISTER_DRIVER_SELFTEST(qcom_dispcc,"qcom-dispcc","Qualcomm display clock binding self test",qcom_dispcc_selftest,SELFTEST_EXPLICIT);
