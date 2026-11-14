// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-femto-test"
#include"../../drivers/soc/phy/qcom/qcom-snps-femto.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/mm/mmio.h>

#define TEST_TREE_SIZE 16384
#define TEST_MAIN_BASE 0x88e3000U
#define TEST_MAIN_SIZE 0x11cU
#define TEST_VENDOR_BASE 0x1613000U
#define TEST_VENDOR_SIZE 0x120U
#define TEST_MIN_BASE 0x162b000U
#define TEST_MIN_SIZE 0x114U
#define TEST_EUD_BASE 0x162a000U
#define TEST_EUD_SIZE 0x1000U

#define CLK_MAIN_REF_PH  0x71000001U
#define CLK_MAIN_CFG_PH  0x71000002U
#define CLK_VENDOR_SRC_PH 0x71000003U
#define CLK_VENDOR_REF_PH 0x71000004U
#define CLK_VENDOR_CFG_PH 0x71000005U
#define CLK_DEFERRED_PH  0x71000006U
#define RESET_PH         0x71000010U
#define REG_PH(i)        (0x71000020U+(i))

enum{
	SUP_MAIN_PLL,SUP_MAIN_33,SUP_MAIN_18,
	SUP_VENDOR_VDD,SUP_VENDOR_33,SUP_VENDOR_18,
	SUP_COUNT,
};

enum{
	CLK_MAIN_REF,CLK_MAIN_CFG,
	CLK_VENDOR_SRC,CLK_VENDOR_REF,CLK_VENDOR_CFG,
	CLK_COUNT,
};

static const char*const clk_names[]={
	"qcom-femto-test-main-ref","qcom-femto-test-main-cfg",
	"qcom-femto-test-vendor-src","qcom-femto-test-vendor-ref",
	"qcom-femto-test-vendor-cfg",
};

static const char*const supply_names[]={
	"qcom-femto-test-vdda-pll","qcom-femto-test-main-vdda33",
	"qcom-femto-test-main-vdda18","qcom-femto-test-vdd",
	"qcom-femto-test-vendor-vdda33","qcom-femto-test-vendor-vdda18",
};

static const char*const clock_paths[]={
	"/clock-controller@1000","/clock-controller@1100",
	"/clock-controller@1200","/clock-controller@1300",
	"/clock-controller@1400",
};

static const char*const supply_paths[]={
	"/regulator@3000","/regulator@3100","/regulator@3200",
	"/regulator@3300","/regulator@3400","/regulator@3500",
};

typedef struct femto_test{
	fdt tree;
	uint8_t blob[TEST_TREE_SIZE];
	uint32_t main_regs[TEST_MAIN_SIZE/sizeof(uint32_t)];
	uint32_t vendor_regs[TEST_VENDOR_SIZE/sizeof(uint32_t)];
	uint32_t min_regs[TEST_MIN_SIZE/sizeof(uint32_t)];
	uint32_t eud_reg;
	device_mem main_mem,vendor_mem,eud_mem,min_mem;
	device main_dev,vendor_dev,min_dev;
	int main_node,vendor_node,min_node,deferred_node;
	clk_fixed_rate clk_fixed[CLK_COUNT];
	clk_hw*clk_hw_list[CLK_COUNT];
	clk_provider clk_provider[CLK_COUNT];
	device clk_dev[CLK_COUNT];
	int clk_node[CLK_COUNT];
	bool clk_hw_registered[CLK_COUNT];
	regulator_dev*rdev[SUP_COUNT];
	regulator_desc rdesc[SUP_COUNT];
	device reg_dev[SUP_COUNT];
	of_node reg_of[SUP_COUNT];
	device reset_dev;
	reset_controller reset_controller;
	int reset_node;
	unsigned passed,failed;
}femto_test;

typedef struct femto_order{
	uint8_t event[32];
	unsigned count;
}femto_order;

enum femto_event{
	EV_RAIL0=1,EV_RAIL1,EV_RAIL2,EV_SRC,EV_REF,EV_CFG,
	EV_ASSERT,EV_DEASSERT,
	EV_RESET_OFF=20,EV_CFG_OFF,EV_REF_OFF,EV_SRC_OFF,
	EV_RAIL2_OFF,EV_RAIL1_OFF,EV_RAIL0_OFF,
};

typedef struct femto_clk_state{
	unsigned enables,disables;
	int fail;
	femto_order*order;
	uint8_t enable_event,disable_event;
}femto_clk_state;

typedef struct femto_reg_state{
	unsigned enables,disables;
	int fail;
	femto_order*order;
	uint8_t enable_event,disable_event;
}femto_reg_state;

typedef struct femto_reset_state{
	unsigned asserts,deasserts;
	int fail_assert,fail_deassert;
	femto_order*order;
}femto_reset_state;

static femto_reset_state reset_state;

static void order_add(femto_order*order,uint8_t event){
	if(order&&order->count<ARRAYLEN(order->event))
		order->event[order->count++]=event;
}

static int femto_clk_enable(clk_hw*hw){
	femto_clk_state*state=hw?hw->private:NULL;
	if(!state)return EINVAL;
	if(state->fail)return state->fail;
	state->enables++;
	order_add(state->order,state->enable_event);
	return 0;
}

static void femto_clk_disable(clk_hw*hw){
	femto_clk_state*state=hw?hw->private:NULL;
	if(state){
		state->disables++;
		order_add(state->order,state->disable_event);
	}
}

static const clk_ops femto_clk_ops={
	.enable=femto_clk_enable,
	.disable=femto_clk_disable,
};

static int femto_reg_enable(regulator_dev*rdev){
	femto_reg_state*state=regulator_get_drvdata(rdev);
	if(!state)return EINVAL;
	if(state->fail)return state->fail;
	state->enables++;
	order_add(state->order,state->enable_event);
	return 0;
}

static int femto_reg_disable(regulator_dev*rdev){
	femto_reg_state*state=regulator_get_drvdata(rdev);
	if(!state)return EINVAL;
	state->disables++;
	order_add(state->order,state->disable_event);
	return 0;
}

static const regulator_ops femto_reg_ops={
	.enable=femto_reg_enable,
	.disable=femto_reg_disable,
};

static int femto_reset_assert(reset_controller*controller,uint32_t id){
	femto_reset_state*state=controller?controller->private:NULL;
	(void)id;
	if(!state)return EINVAL;
	if(state->fail_assert)return state->fail_assert;
	state->asserts++;
	order_add(state->order,state->asserts==1?EV_ASSERT:EV_RESET_OFF);
	return 0;
}

static int femto_reset_deassert(reset_controller*controller,uint32_t id){
	femto_reset_state*state=controller?controller->private:NULL;
	(void)id;
	if(!state)return EINVAL;
	if(state->fail_deassert)return state->fail_deassert;
	state->deasserts++;
	order_add(state->order,EV_DEASSERT);
	return 0;
}

static const reset_controller_ops femto_reset_ops={
	.assert_reset=femto_reset_assert,
	.deassert_reset=femto_reset_deassert,
};

static void check(femto_test*test,bool ok,const char*message){
	if(ok)test->passed++;
	else{
		test->failed++;
		log_error("FAIL: %s",message);
	}
}

static int set_u32(fdt tree,int node,const char*name,uint32_t value){
	return fdt_setprop_u32(tree,node,name,value);
}

static int add_provider_node(
	femto_test*test,const char*path,uint32_t phandle,const char*cells
){
	int node=fdt_add_subnode(test->tree,0,path);
	if(node<0)return node;
	if(set_u32(test->tree,node,"phandle",phandle)||
	   set_u32(test->tree,node,cells,0))return -FDT_ERR_NOSPACE;
	return node;
}

static int add_clock_provider(
	femto_test*test,const char*path,uint32_t phandle
){
	return add_provider_node(test,path[0]=='/'?path+1:path,
		phandle,"#clock-cells");
}

static int add_supply_provider(
	femto_test*test,unsigned index,uint32_t phandle
){
	test->reg_of[index].fdt=&test->tree;
	test->reg_of[index].node=fdt_add_subnode(
		test->tree,0,supply_paths[index][0]=='/'?
		supply_paths[index]+1:supply_paths[index]);
	if(test->reg_of[index].node<0)return test->reg_of[index].node;
	return set_u32(test->tree,test->reg_of[index].node,"phandle",phandle);
}

static int set_supply(
	fdt tree,int node,const char*name,unsigned index
){
	uint32_t phandle=cpu_to_fdt32(REG_PH(index));
	return fdt_setprop(tree,node,name,&phandle,sizeof(phandle));
}

static int set_tuning_defaults(femto_test*test,int node){
	for(unsigned i=0;sc7280_snps_7nm_phy[i].prop_name;i++){
		const struct override_param_map*map=&sc7280_snps_7nm_phy[i];
		int32_t value=map->param_table[map->table_size/2].value;
		if(fdt_setprop_u32(test->tree,node,map->prop_name,(uint32_t)value))
			return -FDT_ERR_NOSPACE;
	}
	return 0;
}

static int set_override_defaults(femto_test*test,int node){
	const uint32_t seq[]={
		cpu_to_fdt32(0xa6),cpu_to_fdt32(0x6c),
		cpu_to_fdt32(0x85),cpu_to_fdt32(0x70),
		cpu_to_fdt32(0x16),cpu_to_fdt32(0x74),
	};
	return fdt_setprop(test->tree,node,"qcom,param-override-seq",
		seq,sizeof(seq));
}

static int add_fixture(femto_test*test){
	static const char main_clock_names[]="ref\0cfg_ahb";
	static const char vendor_clock_names[]=
		"ref_clk_src\0ref_clk\0cfg_ahb_clk";
	static const char vendor_reg_names[]=
		"hsusb_phy_base\0eud_enable_reg";
	static const char min_reg_names[]="hsusb_phy_base";
	uint32_t clocks[3],reset[2];
	uint32_t vendor_reg[]={
		cpu_to_fdt32(TEST_VENDOR_BASE),cpu_to_fdt32(TEST_VENDOR_SIZE),
		cpu_to_fdt32(TEST_EUD_BASE),cpu_to_fdt32(TEST_EUD_SIZE),
	};
	uint32_t min_reg[]={
		cpu_to_fdt32(TEST_MIN_BASE),cpu_to_fdt32(TEST_MIN_SIZE),
	};
	int node,r;
	test->tree=test->blob;
	if(fdt_create_empty_tree(test->blob,sizeof(test->blob)))return EIO;
	if(set_u32(test->tree,0,"#address-cells",1)||
	   set_u32(test->tree,0,"#size-cells",1))return EIO;
	if((test->clk_node[CLK_MAIN_REF]=add_clock_provider(
		test,clock_paths[CLK_MAIN_REF],CLK_MAIN_REF_PH))<0||
	   (test->clk_node[CLK_MAIN_CFG]=add_clock_provider(
		test,clock_paths[CLK_MAIN_CFG],CLK_MAIN_CFG_PH))<0||
	   (test->clk_node[CLK_VENDOR_SRC]=add_clock_provider(
		test,clock_paths[CLK_VENDOR_SRC],CLK_VENDOR_SRC_PH))<0||
	   (test->clk_node[CLK_VENDOR_REF]=add_clock_provider(
		test,clock_paths[CLK_VENDOR_REF],CLK_VENDOR_REF_PH))<0||
	   (test->clk_node[CLK_VENDOR_CFG]=add_clock_provider(
		test,clock_paths[CLK_VENDOR_CFG],CLK_VENDOR_CFG_PH))<0)
		return EIO;
	test->deferred_node=add_clock_provider(
		test,"clock-controller@1600",CLK_DEFERRED_PH);
	if(test->deferred_node<0)return EIO;
	if((test->reset_node=fdt_add_subnode(
		test->tree,0,"reset-controller@5000"))<0||
	   set_u32(test->tree,test->reset_node,"phandle",RESET_PH)||
	   set_u32(test->tree,test->reset_node,"#reset-cells",1))return EIO;
	for(unsigned i=0;i<SUP_COUNT;i++)
		if(add_supply_provider(test,i,REG_PH(i))<0)return EIO;
	if((test->main_node=fdt_add_subnode(test->tree,0,"usb@88e3000"))<0)
		return EIO;
	node=test->main_node;
	{
		uint32_t reg[]={
			cpu_to_fdt32(TEST_MAIN_BASE),cpu_to_fdt32(TEST_MAIN_SIZE),
		};
		if(fdt_setprop(test->tree,node,"reg",reg,sizeof(reg)))return EIO;
	}
	clocks[0]=cpu_to_fdt32(CLK_MAIN_REF_PH);
	clocks[1]=cpu_to_fdt32(CLK_MAIN_CFG_PH);
	reset[0]=cpu_to_fdt32(RESET_PH);
	reset[1]=cpu_to_fdt32(0);
	if(fdt_setprop(test->tree,node,"clocks",clocks,2*sizeof(uint32_t))||
	   fdt_setprop(test->tree,node,"clock-names",main_clock_names,
		sizeof(main_clock_names))||
	   fdt_setprop(test->tree,node,"resets",reset,sizeof(reset))||
	   set_supply(test->tree,node,"vdda-pll-supply",SUP_MAIN_PLL)||
	   set_supply(test->tree,node,"vdda33-supply",SUP_MAIN_33)||
	   set_supply(test->tree,node,"vdda18-supply",SUP_MAIN_18)||
	   set_tuning_defaults(test,node))return EIO;
	if((test->vendor_node=fdt_add_subnode(test->tree,0,"usb@1613000"))<0)
		return EIO;
	node=test->vendor_node;
	clocks[0]=cpu_to_fdt32(CLK_VENDOR_SRC_PH);
	clocks[1]=cpu_to_fdt32(CLK_VENDOR_REF_PH);
	clocks[2]=cpu_to_fdt32(CLK_VENDOR_CFG_PH);
	if(fdt_setprop(test->tree,node,"compatible",
		"qcom,usb-hsphy-snps-femto",
		sizeof("qcom,usb-hsphy-snps-femto"))||
	   fdt_setprop(test->tree,node,"reg",vendor_reg,sizeof(vendor_reg))||
	   fdt_setprop(test->tree,node,"reg-names",vendor_reg_names,
		sizeof(vendor_reg_names))||
	   fdt_setprop(test->tree,node,"clocks",clocks,sizeof(clocks))||
	   fdt_setprop(test->tree,node,"clock-names",vendor_clock_names,
		sizeof(vendor_clock_names))||
	   fdt_setprop(test->tree,node,"resets",reset,sizeof(reset))||
	   fdt_setprop_string(test->tree,node,"reset-names","phy_reset")||
	   fdt_setprop_string(test->tree,node,"phy_type","utmi")||
	   set_supply(test->tree,node,"vdd-supply",SUP_VENDOR_VDD)||
	   set_supply(test->tree,node,"vdda33-supply",SUP_VENDOR_33)||
	   set_supply(test->tree,node,"vdda18-supply",SUP_VENDOR_18)||
	   set_override_defaults(test,node))return EIO;
	{
		uint32_t levels[]={
			cpu_to_fdt32(0),cpu_to_fdt32(880000),
			cpu_to_fdt32(880000),
		};
		if(fdt_setprop(test->tree,node,"qcom,vdd-voltage-level",
			levels,sizeof(levels)))return EIO;
	}
	if((test->min_node=fdt_add_subnode(test->tree,0,"usb@162b000"))<0)
		return EIO;
	node=test->min_node;
	clocks[0]=cpu_to_fdt32(CLK_VENDOR_SRC_PH);
	if(fdt_setprop_string(test->tree,node,"compatible",
		"qcom,usb-hsphy-snps-femto")||
	   fdt_setprop(test->tree,node,"reg",min_reg,sizeof(min_reg))||
	   fdt_setprop(test->tree,node,"reg-names",min_reg_names,
		sizeof(min_reg_names))||
	   fdt_setprop(test->tree,node,"clocks",clocks,sizeof(clocks[0]))||
	   fdt_setprop_string(test->tree,node,"clock-names","ref_clk_src")||
	   fdt_setprop(test->tree,node,"resets",reset,sizeof(reset))||
	   fdt_setprop_string(test->tree,node,"reset-names","phy_reset")||
	   set_supply(test->tree,node,"vdd-supply",SUP_VENDOR_VDD)||
	   set_supply(test->tree,node,"vdda33-supply",SUP_VENDOR_33)||
	   set_supply(test->tree,node,"vdda18-supply",SUP_VENDOR_18))return EIO;
	test->main_mem=(device_mem){
		.base=(uintptr_t)test->main_regs,.real=TEST_MAIN_BASE,
		.length=TEST_MAIN_SIZE,
	};
	test->eud_mem=(device_mem){
		.base=(uintptr_t)&test->eud_reg,.real=TEST_EUD_BASE,
		.length=TEST_EUD_SIZE,
	};
	test->vendor_mem=(device_mem){
		.next=&test->eud_mem,.base=(uintptr_t)test->vendor_regs,
		.real=TEST_VENDOR_BASE,.length=TEST_VENDOR_SIZE,
	};
	test->min_mem=(device_mem){
		.base=(uintptr_t)test->min_regs,.real=TEST_MIN_BASE,
		.length=TEST_MIN_SIZE,
	};
	test->main_dev.of.fdt=&test->tree;
	test->main_dev.of.node=test->main_node;
	test->main_dev.res=&test->main_mem;
	test->vendor_dev.of.fdt=&test->tree;
	test->vendor_dev.of.node=test->vendor_node;
	test->vendor_dev.res=&test->vendor_mem;
	test->min_dev.of.fdt=&test->tree;
	test->min_dev.of.node=test->min_node;
	test->min_dev.res=&test->min_mem;
	for(unsigned i=0;i<CLK_COUNT;i++)
		test->clk_node[i]=of_path_offset(test->tree,clock_paths[i]);
	for(unsigned i=0;i<SUP_COUNT;i++)
		test->reg_of[i].node=of_path_offset(test->tree,supply_paths[i]);
	test->reset_node=of_path_offset(test->tree,"/reset-controller@5000");
	test->main_node=of_path_offset(test->tree,"/usb@88e3000");
	test->vendor_node=of_path_offset(test->tree,"/usb@1613000");
	test->min_node=of_path_offset(test->tree,"/usb@162b000");
	if(test->reset_node<0||test->main_node<0||
	   test->vendor_node<0||test->min_node<0){
		log_error("femto fixture: node refresh %d/%d/%d/%d",
			test->reset_node,test->main_node,
			test->vendor_node,test->min_node);
		return EIO;
	}
	test->main_dev.of.node=test->main_node;
	test->vendor_dev.of.node=test->vendor_node;
	test->min_dev.of.node=test->min_node;
	test->reset_dev.status=DEVICE_STARTED;
	test->reset_controller=(reset_controller){
		.dev=&test->reset_dev,.ops=&femto_reset_ops,.count=1,
		.private=&reset_state,.of_fdt=test->tree,
		.of_node=test->reset_node,.of_node_valid=true,
	};
	if((r=reset_controller_register(&test->reset_controller))!=0)return r;
	return 0;
}

static int register_providers(femto_test*test){
	for(unsigned i=0;i<CLK_COUNT;i++){
		test->clk_hw_list[i]=clk_fixed_rate_init(
			&test->clk_fixed[i],clk_names[i],19200000);
		if(!test->clk_hw_list[i]){
			log_error("femto fixed clock %u init failed",i);
			return EIO;
		}
		if(clk_hw_register(test->clk_hw_list[i])){
			log_error("femto clock %u registration failed: %d",i,errno);
			return EIO;
		}
		test->clk_hw_registered[i]=true;
		test->clk_dev[i].status=DEVICE_STARTED;
		strlcpy(test->clk_dev[i].id,clk_names[i],sizeof(test->clk_dev[i].id));
		test->clk_provider[i]=(clk_provider){
			.dev=&test->clk_dev[i],
			.of_fdt=test->tree,
			.of_node=test->clk_node[i],
			.clocks=&test->clk_hw_list[i],
			.num_clocks=1,
			.clock_cells=0,
			.of_node_valid=true,
		};
		if(clk_provider_register(&test->clk_provider[i])){
			log_error("femto clock provider %u registration failed: %d",
				i,errno);
			log_error("femto clock provider nodes: %d, previous: %d",
				test->clk_node[i],i?test->clk_node[i-1]:-1);
			return EIO;
		}
	}
	for(unsigned i=0;i<SUP_COUNT;i++){
		test->rdesc[i]=(regulator_desc){
			.name=supply_names[i],.n_voltages=1,
			.fixed_uV=1800000+i*1000,
		};
		test->reg_dev[i].status=DEVICE_STARTED;
		regulator_config config={
			.dev=&test->reg_dev[i],.of_node=&test->reg_of[i],
		};
		if(!(test->rdev[i]=regulator_register(
			&test->rdesc[i],&config))){
			log_error("femto supply %u registration failed: %d",i,errno);
			return EIO;
		}
	}
	return 0;
}

static void cleanup_providers(femto_test*test){
	for(unsigned i=0;i<SUP_COUNT;i++)
		if(test->rdev[i]){
			(void)regulator_unregister(test->rdev[i]);
			test->rdev[i]=NULL;
		}
	for(unsigned i=CLK_COUNT;i;i--)
		if(test->clk_provider[i-1].registered)
			(void)clk_provider_unregister(&test->clk_provider[i-1]);
	for(unsigned i=CLK_COUNT;i;i--)
		if(test->clk_hw_registered[i-1])
			(void)clk_hw_unregister(test->clk_hw_list[i-1]);
	if(test->reset_controller.registered)
		(void)reset_controller_unregister(&test->reset_controller);
}

static const qcom_snps_femto_variant*match_variant(const char*compatible){
	of_match*match=NULL;
	const driver*driver=driver_find_by_compatible(
		compatible,(int)strlen(compatible),&match);
	return driver&&match?match->data:NULL;
}

static void test_matches(femto_test*test){
	static const struct{
		const char*compatible;
		const char*fallback;
		unsigned instances;
		bool vendor;
		bool seven_nm;
		bool matched_specific;
	}chains[]={
		{"qcom,sc7280-usb-hs-phy","qcom,usb-snps-hs-7nm-phy",2,false,true,false},
		{"qcom,sc8180x-usb-hs-phy","qcom,usb-snps-hs-7nm-phy",4,false,true,false},
		{"qcom,sc8280xp-usb-hs-phy","qcom,usb-snps-hs-5nm-phy",6,false,false,false},
		{"qcom,sm8150-usb-hs-phy","qcom,usb-snps-hs-7nm-phy",2,false,false,true},
		{"qcom,sm8250-usb-hs-phy","qcom,usb-snps-hs-7nm-phy",2,false,true,false},
		{"qcom,sm8350-usb-hs-phy","qcom,usb-snps-hs-7nm-phy",1,false,true,false},
		{"qcom,sm8250-usb-hs-phy","qcom,usb-snps-hs-7nm-phy",1,false,true,false},
		{"qcom,sm8450-usb-hs-phy","qcom,usb-snps-hs-7nm-phy",1,false,true,false},
	};
	of_match*generic7=NULL,*five_nm=NULL,*femto=NULL,*vendor=NULL;
	const driver*femto_driver=driver_find_by_compatible(
		"qcom,usb-snps-hs-7nm-phy",
		sizeof("qcom,usb-snps-hs-7nm-phy")-1,&generic7);
	check(test,femto_driver&&driver_find_by_compatible(
		"qcom,usb-snps-hs-5nm-phy",
		sizeof("qcom,usb-snps-hs-5nm-phy")-1,&five_nm)==femto_driver&&
		driver_find_by_compatible(
		"qcom,usb-snps-femto-v2-phy",
		sizeof("qcom,usb-snps-femto-v2-phy")-1,&femto)==femto_driver&&
		driver_find_by_compatible(
		"qcom,usb-hsphy-snps-femto",
		sizeof("qcom,usb-hsphy-snps-femto")-1,&vendor)==femto_driver,
		"bind the generic mainline and separate vendor femto compatibles");
	check(test,generic7&&five_nm&&femto&&vendor,
		"return match data for every femto binding variant");
	check(test,generic7&&
		((const qcom_snps_femto_variant*)generic7->data)->tuning_map&&
		!((const qcom_snps_femto_variant*)generic7->data)->vendor,
		"select the SC7280 tuning map for the generic 7nm variant");
	check(test,five_nm&&femto&&
		!((const qcom_snps_femto_variant*)five_nm->data)->tuning_map&&
		!((const qcom_snps_femto_variant*)femto->data)->tuning_map,
		"leave mainline 5nm and femto-v2 variants untuned");
	check(test,vendor&&vendor->data!=generic7->data&&
		((const qcom_snps_femto_variant*)vendor->data)->vendor,
		"keep the vendor binding separate from mainline femto-v2");
	for(unsigned i=0;i<ARRAYLEN(chains);i++){
		const qcom_snps_femto_variant*variant=
			match_variant(chains[i].fallback);
		of_match*specific_match=NULL;
		const driver*specific_driver=driver_find_by_compatible(
			chains[i].compatible,(int)strlen(chains[i].compatible),
			&specific_match);
		check(test,variant&&!variant->vendor&&
			(!!variant->tuning_map==
			!strcmp(chains[i].fallback,
				"qcom,usb-snps-hs-7nm-phy")),
			"map every real femto fallback chain");
		check(test,(specific_driver==femto_driver)==
			chains[i].matched_specific,
			"avoid redundant per-SoC femto compatibility entries");
		if(chains[i].matched_specific)
			check(test,specific_match&&
				(!!((const qcom_snps_femto_variant*)
					specific_match->data)->tuning_map==
				chains[i].seven_nm),
				"select the documented tuning for an explicit SoC match");
		if(i==0)
			check(test,chains[i].instances==2,
				"cover both Kodiak PHY instances");
		if(i==1)
			check(test,chains[i].instances==4,
				"cover all four SC8180X PHY instances");
		if(i==2)
			check(test,chains[i].instances==6,
				"cover all six SC8280XP PHY instances");
		if(i==3)
			check(test,chains[i].instances==2,
				"cover both SM8150 PHY instances");
		if(i==5||i==6)
			check(test,chains[i].instances==1,
				"cover both SM8350 PHY chains");
	}
}

static void clear_tuning_props(femto_test*test,int node){
	for(unsigned i=0;sc7280_snps_7nm_phy[i].prop_name;i++)
		(void)fdt_delprop(test->tree,node,
			sc7280_snps_7nm_phy[i].prop_name);
}

static void test_tuning(femto_test*test){
	uint32_t unsupported[]={0,0};
	qcom_snps_hsphy hsphy={
		.dev=&test->main_dev,.tuning_map=sc7280_snps_7nm_phy,
	};
	bool all_ok=true;
	unsupported[0]=cpu_to_fdt32(1);
	unsupported[1]=cpu_to_fdt32(1);
	for(unsigned i=0;sc7280_snps_7nm_phy[i].prop_name;i++){
		const struct override_param_map*map=&sc7280_snps_7nm_phy[i];
		unsigned shift=(unsigned)__builtin_ctz((unsigned)map->param_mask);
		for(unsigned j=0;j<map->table_size;j++){
			const struct override_param*param=&map->param_table[j];
			clear_tuning_props(test,test->main_node);
			if(fdt_setprop_u32(test->tree,test->main_node,
				map->prop_name,(uint32_t)param->value)||
			   qcom_snps_read_tuning(&hsphy)!=0||
			   !hsphy.tuning[i].need_update||
			   hsphy.tuning[i].offset!=map->reg_offset||
			   hsphy.tuning[i].mask!=map->param_mask||
			   hsphy.tuning[i].value!=
				(uint8_t)(param->reg_val<<shift))all_ok=false;
		}
		clear_tuning_props(test,test->main_node);
		if(fdt_setprop_u32(test->tree,test->main_node,map->prop_name,
			(uint32_t)(map->param_table[map->table_size-1].value+1))||
		   qcom_snps_read_tuning(&hsphy)!=EINVAL)all_ok=false;
		if(fdt_setprop(test->tree,test->main_node,map->prop_name,
			unsupported,sizeof(unsupported))||
		   qcom_snps_read_tuning(&hsphy)!=EINVAL)all_ok=false;
	}
	check(test,all_ok,
		"decode every SC7280 tuning value, mask and reject malformed values");
	if(set_tuning_defaults(test,test->main_node))test->failed++;
}

static void test_overrides(femto_test*test){
	static uint32_t too_many[2*(QCOM_SNPS_FEMTO_MAX_OVERRIDES+1)];
	qcom_snps_hsphy hsphy={
		.dev=&test->vendor_dev,.base=(uint8_t*)test->vendor_regs,
		.length=TEST_VENDOR_SIZE,
	};
	uint32_t malformed[]={
		cpu_to_fdt32(0x11),cpu_to_fdt32(0x6c),cpu_to_fdt32(0x22),
	};
	uint32_t unaligned[]={
		cpu_to_fdt32(0x11),cpu_to_fdt32(0x6d),
	};
	uint32_t last_word[]={
		cpu_to_fdt32(0x11),cpu_to_fdt32(TEST_VENDOR_SIZE-sizeof(uint32_t)),
	};
	uint32_t out_of_range[]={
		cpu_to_fdt32(0x11),cpu_to_fdt32(TEST_VENDOR_SIZE),
	};
	bool ok;
	if(set_override_defaults(test,test->vendor_node))return;
	ok=qcom_snps_read_overrides(&hsphy)==0&&hsphy.override_count==3&&
		hsphy.overrides[0].value==0xa6&&hsphy.overrides[0].offset==0x6c&&
		hsphy.overrides[1].value==0x85&&hsphy.overrides[1].offset==0x70&&
		hsphy.overrides[2].value==0x16&&hsphy.overrides[2].offset==0x74;
	check(test,ok,"parse vendor value/offset override pairs in order");
	ok=fdt_setprop(test->tree,test->vendor_node,
		"qcom,param-override-seq",malformed,sizeof(malformed))==0&&
		qcom_snps_read_overrides(&hsphy)==EINVAL;
	ok=ok&&fdt_setprop(test->tree,test->vendor_node,
		"qcom,param-override-seq",unaligned,sizeof(unaligned))==0&&
		qcom_snps_read_overrides(&hsphy)==EINVAL;
	ok=ok&&fdt_setprop(test->tree,test->vendor_node,
		"qcom,param-override-seq",out_of_range,sizeof(out_of_range))==0&&
		qcom_snps_read_overrides(&hsphy)==EINVAL;
	ok=ok&&fdt_setprop(test->tree,test->vendor_node,
		"qcom,param-override-seq",NULL,0)==0&&
		qcom_snps_read_overrides(&hsphy)==EINVAL;
	check(test,ok,
		"reject odd, empty, unaligned and out-of-range override pairs");
	for(unsigned i=0;i<ARRAYLEN(too_many);i+=2){
		too_many[i]=cpu_to_fdt32(0x11);
		too_many[i+1]=cpu_to_fdt32(0x6c);
	}
	ok=fdt_setprop(test->tree,test->vendor_node,
		"qcom,param-override-seq",too_many,sizeof(too_many))==0&&
		qcom_snps_read_overrides(&hsphy)==EINVAL;
	check(test,ok,"reject an oversized override sequence");
	if(fdt_setprop(test->tree,test->vendor_node,
		"qcom,param-override-seq",last_word,sizeof(last_word))==0)
		check(test,qcom_snps_read_overrides(&hsphy)==0&&
			hsphy.override_count==1&&
			hsphy.overrides[0].offset==TEST_VENDOR_SIZE-sizeof(uint32_t),
			"accept the final aligned word in the mapped PHY window");
	else test->failed++;
	if(set_override_defaults(test,test->vendor_node))test->failed++;
}

static bool parse_main_ok(femto_test*test){
	const qcom_snps_femto_variant*variant=
		match_variant("qcom,usb-snps-hs-7nm-phy");
	qcom_snps_hsphy hsphy={0};
	bool ok;
	if(!variant)return false;
	hsphy=(qcom_snps_hsphy){
		.dev=&test->main_dev,.variant=variant,
		.tuning_map=variant->tuning_map,
	};
	ok=qcom_snps_hsphy_parse_resources(&hsphy)==0&&
		hsphy.base==(uint8_t*)test->main_regs&&
		hsphy.length==TEST_MAIN_SIZE&&hsphy.ref_clk&&
		hsphy.cfg_ahb_clk&&!hsphy.ref_clk_src&&!hsphy.eud_enable&&
		hsphy.reset&&hsphy.vregs[0]&&hsphy.vregs[1]&&hsphy.vregs[2]&&
		regulator_get_voltage(hsphy.vregs[0])==1800000&&
		regulator_get_voltage(hsphy.vregs[1])==1801000&&
		regulator_get_voltage(hsphy.vregs[2])==1802000;
	qcom_snps_put_resources(&hsphy);
	ok=ok&&!hsphy.ref_clk&&!hsphy.cfg_ahb_clk&&!hsphy.reset&&
		!hsphy.vregs[0]&&!hsphy.vregs[1]&&!hsphy.vregs[2];
	return ok;
}

static bool parse_vendor_ok(femto_test*test){
	const qcom_snps_femto_variant*variant=
		match_variant("qcom,usb-hsphy-snps-femto");
	qcom_snps_hsphy hsphy={0};
	bool ok;
	if(!variant)return false;
	hsphy=(qcom_snps_hsphy){.dev=&test->vendor_dev,.variant=variant};
	ok=qcom_snps_hsphy_parse_resources(&hsphy)==0&&
		hsphy.base==(uint8_t*)test->vendor_regs&&
		hsphy.length==TEST_VENDOR_SIZE&&hsphy.ref_clk_src&&
		hsphy.ref_clk&&hsphy.cfg_ahb_clk&&hsphy.reset&&
		hsphy.eud_enable==&test->eud_mem&&hsphy.override_count==3&&
		regulator_get_voltage(hsphy.vregs[0])==1803000&&
		regulator_get_voltage(hsphy.vregs[1])==1804000&&
		regulator_get_voltage(hsphy.vregs[2])==1805000;
	qcom_snps_put_resources(&hsphy);
	return ok;
}

static bool parse_min_ok(femto_test*test){
	const qcom_snps_femto_variant*variant=
		match_variant("qcom,usb-hsphy-snps-femto");
	qcom_snps_hsphy hsphy={0};
	bool ok;
	if(!variant)return false;
	hsphy=(qcom_snps_hsphy){.dev=&test->min_dev,.variant=variant};
	ok=qcom_snps_hsphy_parse_resources(&hsphy)==0&&
		hsphy.base==(uint8_t*)test->min_regs&&
		hsphy.ref_clk_src&&!hsphy.ref_clk&&!hsphy.cfg_ahb_clk&&
		!hsphy.eud_enable&&!hsphy.override_count&&hsphy.reset;
	qcom_snps_put_resources(&hsphy);
	return ok;
}

static void test_resources(femto_test*test){
	static const char vendor_reg_names[]=
		"hsusb_phy_base\0eud_enable_reg";
	const qcom_snps_femto_variant*variant=
		match_variant("qcom,usb-hsphy-snps-femto");
	uint32_t clocks[3];
	qcom_snps_hsphy hsphy={0};
	check(test,parse_main_ok(test),
		"parse mainline ref, optional cfg_ahb, unnamed reset and supplies");
	check(test,parse_vendor_ok(test),
		"parse vendor names, EUD window and value/offset overrides");
	check(test,parse_min_ok(test),
		"allow absent optional vendor clocks and EUD resources");
	if(!variant)return;
	test->main_mem.length=USB2_PHY_USB_PHY_REFCLK_CTRL+3;
	hsphy=(qcom_snps_hsphy){
		.dev=&test->main_dev,.variant=match_variant(
			"qcom,usb-snps-hs-7nm-phy"),
	};
	check(test,qcom_snps_hsphy_parse_resources(&hsphy)==EINVAL&&!hsphy.base,
		"reject a mainline PHY window shorter than the register layout");
	test->main_mem.length=TEST_MAIN_SIZE;
	hsphy=(qcom_snps_hsphy){.dev=&test->vendor_dev,.variant=variant};
	check(test,fdt_setprop_string(test->tree,test->vendor_node,"reg-names",
		"eud_enable_reg")==0&&
		qcom_snps_hsphy_parse_resources(&hsphy)==EINVAL&&!hsphy.base,
		"require the vendor hsusb_phy_base named resource");
	if(fdt_setprop(test->tree,test->vendor_node,"reg-names",
		vendor_reg_names,sizeof(vendor_reg_names)))test->failed++;
	test->eud_mem.length=sizeof(uint16_t);
	hsphy=(qcom_snps_hsphy){.dev=&test->vendor_dev,.variant=variant};
	check(test,qcom_snps_hsphy_parse_resources(&hsphy)==EINVAL,
		"reject a vendor EUD window shorter than one register");
	test->eud_mem.length=TEST_EUD_SIZE;
	clocks[0]=cpu_to_fdt32(CLK_VENDOR_SRC_PH);
	clocks[1]=cpu_to_fdt32(CLK_DEFERRED_PH);
	clocks[2]=cpu_to_fdt32(CLK_VENDOR_CFG_PH);
	if(fdt_setprop(test->tree,test->vendor_node,"clocks",clocks,
		sizeof(clocks)))test->failed++;
	hsphy=(qcom_snps_hsphy){.dev=&test->vendor_dev,.variant=variant};
	check(test,qcom_snps_hsphy_parse_resources(&hsphy)==EPROBE_DEFER&&
		!hsphy.ref_clk_src&&!hsphy.ref_clk,
		"defer when the optional vendor ref clock provider is not ready");
	clocks[0]=cpu_to_fdt32(CLK_DEFERRED_PH);
	clocks[1]=cpu_to_fdt32(CLK_VENDOR_REF_PH);
	if(fdt_setprop(test->tree,test->vendor_node,"clocks",clocks,
		sizeof(clocks)))test->failed++;
	hsphy=(qcom_snps_hsphy){.dev=&test->vendor_dev,.variant=variant};
	check(test,qcom_snps_hsphy_parse_resources(&hsphy)==EPROBE_DEFER&&
		!hsphy.ref_clk_src,
		"defer when the required vendor source clock is not ready");
	clocks[0]=cpu_to_fdt32(CLK_VENDOR_SRC_PH);
	clocks[1]=cpu_to_fdt32(CLK_VENDOR_REF_PH);
	if(fdt_setprop(test->tree,test->vendor_node,"clocks",clocks,
		sizeof(clocks)))test->failed++;
	check(test,parse_vendor_ok(test),
		"restore a complete vendor resource description after deferral");
}

static void reset_lifecycle(
	femto_clk_state clocks[3],femto_reg_state regs[3],femto_order*order
){
	memzero(order,sizeof(*order));
	for(unsigned i=0;i<3;i++){
		clocks[i].enables=0;
		clocks[i].disables=0;
		clocks[i].fail=0;
		clocks[i].order=order;
		regs[i].enables=0;
		regs[i].disables=0;
		regs[i].fail=0;
		regs[i].order=order;
	}
	reset_state.asserts=0;
	reset_state.deasserts=0;
	reset_state.fail_assert=0;
	reset_state.fail_deassert=0;
	reset_state.order=order;
}

static void test_lifecycle(femto_test*test){
	static const char*const rail_names[]={
		"qcom-femto-life-vdd","qcom-femto-life-vdda33",
		"qcom-femto-life-vdda18",
	};
	static const uint8_t clk_enable_events[]={EV_SRC,EV_REF,EV_CFG};
	static const uint8_t clk_disable_events[]={EV_SRC_OFF,EV_REF_OFF,EV_CFG_OFF};
	static const uint8_t reg_enable_events[]={EV_RAIL0,EV_RAIL1,EV_RAIL2};
	static const uint8_t reg_disable_events[]={
		EV_RAIL0_OFF,EV_RAIL1_OFF,EV_RAIL2_OFF,
	};
	static const uint8_t init_events[]={
		EV_RAIL0,EV_RAIL1,EV_RAIL2,EV_SRC,EV_REF,EV_CFG,
		EV_ASSERT,EV_DEASSERT,
	};
	static const uint8_t exit_events[]={
		EV_RESET_OFF,EV_CFG_OFF,EV_REF_OFF,EV_SRC_OFF,
		EV_RAIL2_OFF,EV_RAIL1_OFF,EV_RAIL0_OFF,
	};
	const qcom_snps_femto_variant*vendor=
		match_variant("qcom,usb-hsphy-snps-femto");
	const qcom_snps_femto_variant*main=
		match_variant("qcom,usb-snps-hs-5nm-phy");
	regulator_desc desc[3]={0};
	regulator_config config[3]={0};
	regulator_dev*rdev[3]={0};
	regulator*rails[3]={0};
	device reg_dev={0};
	femto_reg_state regs[3]={0};
	femto_clk_state clocks[3]={0};
	clk_hw hw[3]={0};
	clk clk[3]={0};
	reset_control*control;
	femto_order order={0};
	qcom_snps_hsphy hsphy={0};
	unsigned pass_before=test->passed,fail_before=test->failed;
	if(!vendor||!main){
		test->failed++;
		return;
	}
	for(unsigned i=0;i<3;i++){
		clocks[i].enable_event=clk_enable_events[i];
		clocks[i].disable_event=clk_disable_events[i];
		hw[i]=(clk_hw){
			.name=rail_names[i],.ops=&femto_clk_ops,
			.private=&clocks[i],
		};
		clk[i].hw=&hw[i];
		regs[i].enable_event=reg_enable_events[i];
		regs[i].disable_event=reg_disable_events[i];
		desc[i]=(regulator_desc){
			.name=rail_names[i],.ops=&femto_reg_ops,.n_voltages=1,
			.fixed_uV=1800000+i*1000,
		};
		config[i]=(regulator_config){
			.dev=&reg_dev,.driver_data=&regs[i],
		};
		rdev[i]=regulator_register(&desc[i],&config[i]);
		rails[i]=rdev[i]?regulator_get(NULL,rail_names[i]):NULL;
	}
	control=reset_control_get_from_provider(
		&test->vendor_dev,&test->reset_dev,0);
	check(test,rdev[0]&&rdev[1]&&rdev[2]&&rails[0]&&rails[1]&&rails[2]&&
		control,"register the femto lifecycle resources");
	if(!control)goto out;
	hsphy=(qcom_snps_hsphy){
		.dev=&test->vendor_dev,.variant=vendor,
		.base=(uint8_t*)test->vendor_regs,.length=TEST_VENDOR_SIZE,
		.ref_clk_src=&clk[0],.ref_clk=&clk[1],.cfg_ahb_clk=&clk[2],
		.reset=control,.vregs={rails[0],rails[1],rails[2]},
		.override_count=1,
		.overrides={{.value=0xdeadbeef,.offset=0x6c}},
		.tuning={{.offset=0x70,.value=0x5,.mask=0xf,.need_update=true}},
		.lane={.dev=&test->vendor_dev,.private=&hsphy},
	};
	reset_lifecycle(clocks,regs,&order);
	memzero(test->vendor_regs,sizeof(test->vendor_regs));
	check(test,qcom_snps_hsphy_init(&hsphy.lane)==0&&hsphy.initialized,
		"initialize the vendor femto PHY");
	check(test,order.count==ARRAYLEN(init_events)&&
		!memcmp(order.event,init_events,sizeof(init_events))&&
		regs[0].enables==1&&regs[1].enables==1&&regs[2].enables==1&&
		clocks[0].enables==1&&clocks[1].enables==1&&clocks[2].enables==1&&
		reset_state.asserts==1&&reset_state.deasserts==1,
		"enable rails, source/reference/configuration clocks and reset in order");
	check(test,mmio_read32(hsphy.base+0x6c)==0xdeadbeef&&
		(mmio_read32(hsphy.base+0x70)&0xf)==0x5,
		"apply vendor override pairs and mainline tuning masks");
	qcom_snps_hsphy_exit(&hsphy.lane);
	check(test,!hsphy.initialized&&order.count==
		ARRAYLEN(init_events)+ARRAYLEN(exit_events)&&
		!memcmp(order.event+ARRAYLEN(init_events),exit_events,
		sizeof(exit_events))&&reset_state.asserts==2,
		"assert reset and disable clocks and rails on exit");
	reset_lifecycle(clocks,regs,&order);
	regs[2].fail=EIO;
	check(test,qcom_snps_hsphy_init(&hsphy.lane)==EIO&&!hsphy.initialized&&
		regs[1].disables==1&&regs[0].disables==1&&
		!regs[2].disables&&!clocks[0].enables&&!reset_state.asserts,
		"unwind the earlier rails in reverse order when the last rail fails");
	reset_lifecycle(clocks,regs,&order);
	clocks[1].fail=EIO;
	check(test,qcom_snps_hsphy_init(&hsphy.lane)==EIO&&!hsphy.initialized&&
		clocks[0].enables==1&&clocks[0].disables==1&&
		!clocks[1].disables&&!clocks[2].enables&&
		regs[2].disables==1&&regs[1].disables==1&&regs[0].disables==1,
		"unwind the source clock and rails when the reference clock fails");
	reset_lifecycle(clocks,regs,&order);
	clocks[2].fail=EIO;
	check(test,qcom_snps_hsphy_init(&hsphy.lane)==EIO&&!hsphy.initialized&&
		clocks[1].disables==1&&clocks[0].disables==1&&
		!clocks[2].disables&&reset_state.asserts==0,
		"unwind reference and source clocks when the configuration clock fails");
	reset_lifecycle(clocks,regs,&order);
	reset_state.fail_assert=EIO;
	check(test,qcom_snps_hsphy_init(&hsphy.lane)==EIO&&!hsphy.initialized&&
		clocks[2].disables==1&&clocks[1].disables==1&&
		clocks[0].disables==1&&regs[2].disables==1&&
		regs[1].disables==1&&regs[0].disables==1,
		"unwind all clocks and rails when reset assertion fails");
	reset_lifecycle(clocks,regs,&order);
	reset_state.fail_deassert=EIO;
	check(test,qcom_snps_hsphy_init(&hsphy.lane)==EIO&&!hsphy.initialized&&
		reset_state.asserts==2&&reset_state.deasserts==0&&
		clocks[2].disables==1&&clocks[1].disables==1&&
		clocks[0].disables==1&&regs[0].disables==1,
		"reassert reset and unwind resources when deassertion fails");
	reset_lifecycle(clocks,regs,&order);
	hsphy.variant=main;
	hsphy.ref_clk_src=NULL;
	hsphy.ref_clk=&clk[1];
	hsphy.override_count=0;
	memzero(hsphy.tuning,sizeof(hsphy.tuning));
	check(test,qcom_snps_hsphy_init(&hsphy.lane)==0&&
		clocks[1].enables==1&&clocks[2].enables==1&&!clocks[0].enables,
		"keep the mainline ref and optional cfg_ahb lifecycle");
	qcom_snps_hsphy_exit(&hsphy.lane);
	check(test,clocks[1].disables==1&&clocks[2].disables==1&&
		!clocks[0].disables,
		"disable the mainline ref and cfg_ahb clocks on exit");
	check(test,test->passed>=pass_before&&test->failed>=fail_before,
		"account every femto lifecycle assertion");
out:
	reset_control_put(control);
	for(unsigned i=0;i<3;i++){
		if(rails[i])regulator_put(rails[i]);
		if(rdev[i])(void)regulator_unregister(rdev[i]);
	}
}

static int qcom_femto_selftest(void){
	static bool ran;
	static int result;
	femto_test*test;
	if(ran)return result;
	ran=true;
	if(!(test=zalloc(sizeof(*test)))){
		result=ENOMEM;
		return result;
	}
	if((result=add_fixture(test))!=0){
		log_error("femto fixture setup failed: %d",result);
		goto out;
	}
	if((result=register_providers(test))!=0){
		log_error("femto provider setup failed: %d",result);
		goto out;
	}
	test_matches(test);
	test_tuning(test);
	test_overrides(test);
	test_resources(test);
	test_lifecycle(test);
	log_info("=== Qualcomm femto USB2 PHY self test: %u passed, %u failed ===",
		test->passed,test->failed);
	result=test->failed?EIO:0;
out:
	cleanup_providers(test);
	free(test);
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_femto,"qcom-femto",
	"Qualcomm femto USB2 PHY resources, tuning and vendor binding",
	qcom_femto_selftest,SELFTEST_DEFAULT);
