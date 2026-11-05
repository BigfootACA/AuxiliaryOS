/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<platform.h>
#include<smccc.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/core/sections.h>
#include<kernel/soc/firmware/psci.h>

static const char*panic_psci_method(void){
	const char*method;
	int node,length;
	if(unlikely(!fdt_address||fdt_check_header(fdt_address)!=0))return NULL;
	if((node=fdt_path_offset(fdt_address,"/psci"))<0)return NULL;
	method=fdt_getprop(fdt_address,node,"method",&length);
	if(!method||length<4)return NULL;
	if(!strcmp(method,"smc")||!strcmp(method,"hvc"))return method;
	return NULL;
}

bool arch_panic_counter_get(uint64_t*frequency){
	uint64_t value=arm_read_cntfrq();
	uint32_t dt_frequency;
	int node;
	if(!value){
		if(!fdt_address||fdt_check_header(fdt_address)!=0)return false;
		node=fdt_node_offset_by_compatible(
			fdt_address,-1,"arm,armv8-timer"
		);
		if(node<0)node=fdt_node_offset_by_compatible(
			fdt_address,-1,"arm,armv7-timer"
		);
		if(node<0||!fdt_is_enabled(fdt_address,node))return false;
		if(fdt_getprop_u32(
			fdt_address,node,"clock-frequency",0,&dt_frequency
		)!=0)return false;
		value=dt_frequency;
	}
	if(!value)return false;
	if(frequency)*frequency=value;
	return true;
}

uint64_t arch_panic_counter_read(void){
	return arm_read_cntpct();
}

bool arch_reset_fallback_supported(void){
	return panic_psci_method()!=NULL;
}

bool arch_reset_fallback(void){
	const char*method=panic_psci_method();
	arm_smccc_res result;
	if(!method)return false;
	log_emerg("request PSCI SYSTEM_RESET via %s",method);
	if(!strcmp(method,"hvc"))arm_smccc_hvc(
		PSCI_0_2_FN_SYSTEM_RESET,0,0,0,0,0,0,0,&result
	);
	else arm_smccc_smc(
		PSCI_0_2_FN_SYSTEM_RESET,0,0,0,0,0,0,0,&result
	);
	log_emerg("PSCI SYSTEM_RESET returned 0x%"FMT_H64,result.a0);
	return true;
}
