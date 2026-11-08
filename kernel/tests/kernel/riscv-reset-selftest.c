/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "riscv-reset-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<call.h>
#include<arch/riscv/reset-selftest.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define TREE_SIZE 4096
#define REGBASE 0x10000000U
#define REGSIZE 0x100U

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int add_syscon(fdt tree,const char*name,const char*compatible,
	bool parent_regmap){
	int parent=0,node;
	fdt32_t reg[4]={0,cpu_to_fdt32(REGBASE),0,cpu_to_fdt32(REGSIZE)};
	if(fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2))return -1;
	if(parent_regmap){
		if((parent=fdt_add_subnode(tree,0,"syscon"))<0)return -1;
		if(fdt_setprop_string(tree,parent,"compatible","syscon")||
			fdt_setprop_u32(tree,parent,"#address-cells",1)||
			fdt_setprop_u32(tree,parent,"#size-cells",1)||
			fdt_setprop(tree,parent,"reg",reg,sizeof(reg)))return -1;
	}
	if((node=fdt_add_subnode(tree,parent,name))<0)return -1;
	if(fdt_setprop_string(tree,node,"compatible",compatible))return -1;
	return node;
}

static int fixture(fdt tree,const char*compatible,bool parent_regmap,
	const char*offset_prop,uint32_t offset,bool use_value,bool use_mask){
	int node=add_syscon(tree,"poweroff",compatible,true);
	if(node<0)return -1;
	(void)parent_regmap;
	if(offset_prop&&fdt_setprop_u32(tree,node,offset_prop,offset))return -1;
	if(use_value&&fdt_setprop_u32(tree,node,"value",0x55))return -1;
	if(use_mask&&fdt_setprop_u32(tree,node,"mask",0x0f))return -1;
	return 0;
}

static bool setup(const char*compatible,bool parent_regmap,
	const char*offset_prop,uint32_t offset,bool use_value,bool use_mask,
	struct riscv_syscon_reset*out){
	fdt tree=zalloc(TREE_SIZE);
	int found;
	if(!tree)return false;
	if(fdt_create_empty_tree(tree,TREE_SIZE)||
		fixture(tree,compatible,parent_regmap,offset_prop,offset,
			use_value,use_mask)){
		free(tree);
		return false;
	}
	found=riscv_reset_selftest_setup(tree,compatible,
		RISCV_SYSCON_POWEROFF);
	if(found)riscv_reset_selftest_syscon(RISCV_SYSCON_POWEROFF,out);
	free(tree);
	return found>0;
}

static int sbi_probe_test(void){
	riscv_sbi_call spec={.error=RISCV_SBI_SUCCESS,
		.value=RISCV_SBI_SPEC_0_3};
	riscv_sbi_call probe={.error=RISCV_SBI_SUCCESS,.value=1};
	check(riscv_reset_selftest_srst_probe(spec,probe)==1,
		"probe SRST when SBI spec is at least 0.3");
	spec.value=RISCV_SBI_SPEC_VERSION(0,2);
	check(riscv_reset_selftest_srst_probe(spec,probe)==0,
		"skip SRST probe on older SBI spec");
	spec.value=RISCV_SBI_SPEC_0_3;
	spec.error=RISCV_SBI_ERR_FAILURE;
	check(riscv_reset_selftest_srst_probe(spec,probe)==0,
		"skip SRST probe when spec version fails");
	spec.error=RISCV_SBI_SUCCESS;
	probe.value=0;
	check(riscv_reset_selftest_srst_probe(spec,probe)==0,
		"skip SRST when the extension is absent");
	return 0;
}

static int syscon_test(void){
	struct riscv_syscon_reset reset;
	uint32_t type;
	memzero(&reset,sizeof(reset));
	check(setup("syscon-poweroff",false,"offset",4,true,true,&reset),
		"child without regmap inherits the parent syscon reg");
	check((uintptr_t)reset.base==REGBASE&&reset.size==REGSIZE&&
		reset.offset==4&&reset.value==0x55&&reset.mask==0x0f,
		"offset/value/mask resolve with checked bounds");
	memzero(&reset,sizeof(reset));
	check(setup("syscon-poweroff",false,"reg",8,true,false,&reset)&&
		reset.offset==8&&reset.mask==UINT32_MAX,
		"reg is used when offset is absent");
	memzero(&reset,sizeof(reset));
	check(setup("syscon-poweroff",true,"offset",4,false,true,&reset)&&
		reset.value==0x0f&&reset.mask==UINT32_MAX,
		"legacy mask-only binding becomes value with full mask");
	check(!setup("syscon-poweroff",false,"offset",REGSIZE-3,true,true,&reset),
		"reject offset whose 32-bit write exceeds reg size");
	check(!setup("syscon-poweroff",false,"offset",UINT32_MAX,true,true,&reset),
		"reject an offset near the 32-bit limit");
	check(!setup("syscon-poweroff",false,NULL,0,false,false,&reset),
		"reject a syscon with no offset or value/mask");
	check(riscv_reset_selftest_mode(REBOOT_HALT,&type)==
		RISCV_SYSCON_POWEROFF&&type==RISCV_SBI_SRST_SHUTDOWN,
		"halt maps to shutdown and the power-off syscon");
	check(riscv_reset_selftest_mode(REBOOT_POWER_OFF,&type)==
		RISCV_SYSCON_POWEROFF&&type==RISCV_SBI_SRST_SHUTDOWN,
		"power off maps to shutdown");
	check(riscv_reset_selftest_mode(REBOOT_REBOOT_WARM,&type)==
		RISCV_SYSCON_REBOOT&&type==RISCV_SBI_SRST_WARM_REBOOT,
		"warm reboot maps to the reboot syscon");
	check(riscv_reset_selftest_mode(REBOOT_REBOOT_COLD,&type)==
		RISCV_SYSCON_REBOOT&&type==RISCV_SBI_SRST_COLD_REBOOT,
		"cold reboot maps to the reboot syscon");
	return 0;
}

static int run(void){
	passed=failed=0;
	sbi_probe_test();
	syscon_test();
	log_info("riscv reset self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(riscv_reset,"riscv-reset",
	"RISC-V SBI SRST and syscon reset fixtures",run,SELFTEST_DEFAULT);
