/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-eliza-boot-test"
#include"../../drivers/soc/clock/qcom/qcom-tcsr.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-combo/qcom-qmp-combo.h"
#include<string.h>
#include<stdlib.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/soc/clock.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

/* The variant a compatible binds, found through the driver so this builds without it. */
static const qcom_tcsr_variant*tcsr_variant(const char*compatible){
	of_match*match=NULL;
	const driver*drv=driver_find_by_compatible(compatible,strlen(compatible),&match);
	return drv&&match?match->data:NULL;
}

static int tcsr_find(const qcom_tcsr_variant*variant,const char*name){
	for(unsigned i=0;variant&&i<variant->count;i++)
		if(!strcmp(variant->names[i],name))return (int)i;
	return -1;
}

static int qcom_eliza_boot_selftest(void){
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	{
		/*
		 * Probe qcom,kera-tcsrcc on scratch registers and resolve the stock UFS,
		 * eUSB2 and USB3 PHY phandles to it, as the Kera DT names them.
		 */
		static const struct{
			const char*node;
			const char*clock_name;
			uint32_t index;
			const char*hw_name;
			uint32_t offset;
		}consumers[]={
			{"ufsphy_mem@1d80000","ref_clk",1,"tcsr_ufs_clkref_en",0x8},
			{"hsphy@88e3000","ref_clk",2,"tcsr_usb2_clkref_en",0x4},
			{"ssphy@88e8000","ref_clk",3,"tcsr_usb3_clkref_en",0x10},
		};
		static uint8_t tree_data[2048];
		static uint32_t registers[0x20/sizeof(uint32_t)];
		static device consumer_devs[ARRAY_SIZE(consumers)];
		device*tcsr_dev=NULL;
		static device_mem resource;
		fdt tree=tree_data;
		of_match*match=NULL;
		const driver*drv=driver_find_by_compatible("qcom,kera-tcsrcc",
			sizeof("qcom,kera-tcsrcc")-1,&match);
		int tcsr_node=-1,consumer_nodes[ARRAY_SIZE(consumers)];
		bool built=fdt_create_empty_tree(tree,sizeof(tree_data))==0,registered=false,probed=false,resolved=true;
		built=built&&(tcsr_node=fdt_add_subnode(tree,0,"clock-controller@1f40000"))>=0&&
			fdt_setprop(tree,tcsr_node,"compatible","qcom,kera-tcsrcc\0syscon",
				sizeof("qcom,kera-tcsrcc\0syscon"))==0&&
			fdt_setprop_u32(tree,tcsr_node,"#clock-cells",1)==0&&
			fdt_setprop_u32(tree,tcsr_node,"phandle",0xe6)==0;
		for(unsigned i=0;built&&i<ARRAY_SIZE(consumers);i++){
			fdt32_t spec[2]={cpu_to_fdt32(0xe6),cpu_to_fdt32(consumers[i].index)};
			built=(consumer_nodes[i]=fdt_add_subnode(tree,0,consumers[i].node))>=0&&
				fdt_setprop(tree,consumer_nodes[i],"clocks",spec,sizeof(spec))==0&&
				fdt_setprop_string(tree,consumer_nodes[i],"clock-names",consumers[i].clock_name)==0;
		}
		/* Adding a subnode moves the ones added before it, so look them up again. */
		built=built&&(tcsr_node=fdt_path_offset(tree,"/clock-controller@1f40000"))>=0;
		for(unsigned i=0;built&&i<ARRAY_SIZE(consumers);i++){
			char path[64];
			snprintf(path,sizeof(path),"/%s",consumers[i].node);
			built=(consumer_nodes[i]=fdt_path_offset(tree,path))>=0;
		}
		memset(registers,0,sizeof(registers));
		resource=(device_mem){.base=(uint64_t)(uintptr_t)registers,.length=sizeof(registers)};
		/* Registered so the clock core can find the provider from its phandle. */
		if(built&&drv&&match&&(tcsr_dev=device_create_by_driver(drv))){
			strlcpy(tcsr_dev->id,"kera-tcsrcc-fixture",sizeof(tcsr_dev->id));
			tcsr_dev->of=(of_node){.fdt=&tree,.node=tcsr_node,.match=match};
			tcsr_dev->res=&resource;
			registered=device_register(drv_system,tcsr_dev)==0;
			probed=registered&&driver_call_probe(tcsr_dev)==0&&tcsr_dev->status==DEVICE_STARTED;
		}
		for(unsigned i=0;i<ARRAY_SIZE(consumers);i++){
			clk*clock=NULL;
			uint32_t bit=0;
			if(!probed){
				resolved=false;
				break;
			}
			memset(&consumer_devs[i],0,sizeof(consumer_devs[i]));
			consumer_devs[i].status=DEVICE_STARTED;
			consumer_devs[i].of=(of_node){.fdt=&tree,.node=consumer_nodes[i]};
			errno=0;
			clock=clk_get_index(&consumer_devs[i],0);
			if(!clock||!clock->hw||!clock->hw->name||strcmp(clock->hw->name,consumers[i].hw_name)){
				log_error("FAIL: %s clock %u resolved to %s (%s)",consumers[i].node,consumers[i].index,
					clock&&clock->hw&&clock->hw->name?clock->hw->name:"nothing",strerror(errno));
				resolved=false;
			}else if(clk_prepare_enable(clock)==0){
				bit=registers[consumers[i].offset/sizeof(uint32_t)]&1U;
				clk_disable_unprepare(clock);
				if(!bit||(registers[consumers[i].offset/sizeof(uint32_t)]&1U))resolved=false;
			}else resolved=false;
			if(clock)clk_put(clock);
		}
		check(probed,"probe qcom,kera-tcsrcc on its downstream node");
		check(resolved,"switch the stock UFS, eUSB2 and USB3 reference clocks 1, 2 and 3 through their phandles");
		if(tcsr_dev){
			if(registered&&device_unregister(tcsr_dev))
				check(false,"unregister the Kera TCSR fixture");
			else{
				free(tcsr_dev->data);
				free(tcsr_dev);
			}
		}
	}
	{
		/* Both bindings describe the same TCSR block at 0x01fbf000. */
		const qcom_tcsr_variant*eliza=tcsr_variant("qcom,eliza-tcsr");
		const qcom_tcsr_variant*kera=tcsr_variant("qcom,kera-tcsrcc");
		bool same=eliza&&kera&&eliza->count==kera->count;
		check(eliza&&kera&&eliza!=kera,"bind the mainline and downstream Eliza TCSR clocks");
		check(eliza&&!eliza->parentless&&kera&&kera->parentless&&
			eliza->last_reg==0x1cU&&kera->last_reg==0x1cU,
			"take the CXO input only where the binding names one");
		for(unsigned i=0;same&&i<eliza->count;i++){
			int j=tcsr_find(kera,eliza->names[i]);
			if(j<0||kera->offsets[j]!=eliza->offsets[i])same=false;
		}
		check(same,"resolve every Eliza TCSR clock to one register in both bindings");
		/* The stock UFS, eUSB2 and USB3 PHYs ask for downstream clocks 1, 2 and 3. */
		check(kera&&kera->count==6&&
			!strcmp(kera->names[1],"tcsr_ufs_clkref_en")&&kera->offsets[1]==0x8U&&
			!strcmp(kera->names[2],"tcsr_usb2_clkref_en")&&kera->offsets[2]==0x4U&&
			!strcmp(kera->names[3],"tcsr_usb3_clkref_en")&&kera->offsets[3]==0x10U,
			"give the downstream UFS and USB PHYs their reference clocks");
		check(eliza&&eliza->count==6&&
			!strcmp(eliza->names[4],"tcsr_usb2_clkref_en")&&eliza->offsets[4]==0x4U,
			"number the mainline Eliza USB2 reference clock 4");
	}
	{
		/*
		 * The downstream combo PHY compatible names no SoC, so the root node picks
		 * the tables. Kera must get what mainline Eliza gets through its SM8650
		 * fallback, not the SDM845 default.
		 */
		static uint8_t tree_data[512];
		fdt tree=tree_data;
		of_match*mainline=NULL,*downstream=NULL;
		const qmp_combo_match*mainline_match=NULL,*downstream_match=NULL;
		const struct qmp_phy_cfg*kera=NULL;
		bool built=
			fdt_create_empty_tree(tree,sizeof(tree_data))==0&&
			fdt_setprop(tree,0,"compatible","qcom,kera",sizeof("qcom,kera"))==0;
		if(driver_find_by_compatible("qcom,sm8650-qmp-usb3-dp-phy",
			sizeof("qcom,sm8650-qmp-usb3-dp-phy")-1,&mainline)&&mainline)
			mainline_match=mainline->data;
		if(driver_find_by_compatible("qcom,usb-ssphy-qmp-dp-combo",
			sizeof("qcom,usb-ssphy-qmp-dp-combo")-1,&downstream)&&downstream)
			downstream_match=downstream->data;
		if(built&&downstream_match)
			kera=qmp_combo_downstream_tree_cfg(tree,downstream_match->cfg);
		check(built&&mainline_match&&downstream_match&&downstream_match->downstream&&
			kera&&kera==mainline_match->cfg,
			"give the downstream Kera USB3 PHY the tables mainline Eliza uses");
	}
	log_info("=== Qualcomm Eliza boot binding self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_eliza_boot,"qcom-eliza-boot","Qualcomm Eliza boot binding self test",
	qcom_eliza_boot_selftest,SELFTEST_DEFAULT);
