/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "riscv-reset"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<libfdt.h>
#include<call.h>
#include<platform.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/core/sections.h>
#include<kernel/mm/mmio.h>
#include<arch/riscv/reset-selftest.h>

struct syscon_failure{
	enum riscv_syscon_action action;
	long error;
	uint64_t base,size;
	uint32_t offset,mask,value;
};

static struct riscv_syscon_reset syscon[2];
static struct syscon_failure syscon_failure[2];
static bool srst_available;
static riscv_sbi_call spec_call,probe_call,srst_call;

static void srst_probe(void);
static int syscon_setup(fdt tree,const char*compatible,
	enum riscv_syscon_action action);
static bool syscon_validate(const struct riscv_syscon_reset*reset);
static bool srst_available_for(riscv_sbi_call spec,riscv_sbi_call probe);
static int riscv_reset_mode(kern_reboot_mode mode,
	enum riscv_syscon_action*action,uint32_t*type);

int riscv_reset_selftest_spec_version(void){return (int)spec_call.value;}
int riscv_reset_selftest_srst_reset_type(uint32_t*type){
	if(!srst_available||srst_call.eid!=RISCV_SBI_EXT_SRST)return ENODEV;
	if(type)*type=(uint32_t)srst_call.a0;
	return 0;
}
int riscv_reset_selftest_syscon(enum riscv_syscon_action action,
	struct riscv_syscon_reset*out){
	if(action!=RISCV_SYSCON_POWEROFF&&action!=RISCV_SYSCON_REBOOT)return EINVAL;
	if(!syscon_validate(&syscon[action]))return ENODEV;
	if(out)*out=syscon[action];
	return 0;
}
int riscv_reset_selftest_setup(fdt tree,const char*compatible,
	enum riscv_syscon_action action){
	if(action!=RISCV_SYSCON_POWEROFF&&action!=RISCV_SYSCON_REBOOT)return EINVAL;
	syscon[action]=(struct riscv_syscon_reset){0};
	syscon_failure[action]=(struct syscon_failure){.action=action};
	return syscon_setup(tree,compatible,action);
}
int riscv_reset_selftest_srst_probe(riscv_sbi_call spec,riscv_sbi_call probe){
	return srst_available_for(spec,probe);
}
int riscv_reset_selftest_mode(kern_reboot_mode mode,uint32_t*type){
	enum riscv_syscon_action action;
	return riscv_reset_mode(mode,&action,type)?-1:(int)action;
}

static riscv_sbi_call sbi_base_call(unsigned long fid,unsigned long arg){
	riscv_sbi_call call={
		.eid=RISCV_SBI_EXT_BASE,
		.fid=fid,
		.a0=arg,
	};
	return arch_sbi_call(call);
}

static bool srst_available_for(riscv_sbi_call spec,riscv_sbi_call probe){
	return spec.error==RISCV_SBI_SUCCESS&&
		spec.value>=RISCV_SBI_SPEC_0_3&&
		probe.error==RISCV_SBI_SUCCESS&&probe.value!=0;
}

static void srst_probe(void){
	spec_call=sbi_base_call(RISCV_SBI_BASE_GET_SPEC_VERSION,0);
	if(spec_call.error!=RISCV_SBI_SUCCESS||
		spec_call.value<RISCV_SBI_SPEC_0_3)return;
	probe_call=sbi_base_call(RISCV_SBI_BASE_PROBE_EXT,RISCV_SBI_EXT_SRST);
	srst_available=srst_available_for(spec_call,probe_call);
}

static void srst_reset(uint32_t type){
	riscv_sbi_call call={
		.eid=RISCV_SBI_EXT_SRST,
		.fid=RISCV_SBI_SRST_RESET,
		.a0=type,
		.a1=0,
	};
	srst_call=arch_sbi_call(call);
	log_error("SBI SRST type %u returned error %ld value %lu",
		type,(long)srst_call.error,srst_call.value);
}

static void syscon_fail(enum riscv_syscon_action action,long error,
	uint64_t base,uint64_t size,uint32_t offset,uint32_t mask,uint32_t value){
	syscon_failure[action]=(struct syscon_failure){
		.action=action,.error=error,.base=base,.size=size,
		.offset=offset,.mask=mask,.value=value,
	};
}

static bool syscon_validate(const struct riscv_syscon_reset*reset){
	uint64_t base,end;
	if(!reset->base||reset->size<sizeof(uint32_t))return false;
	if(reset->offset>reset->size-sizeof(uint32_t))return false;
	base=(uintptr_t)reset->base;
	end=base+reset->offset+sizeof(uint32_t);
	return end>base&&(uintptr_t)end==end;
}

static int syscon_setup(fdt tree,const char*compatible,
	enum riscv_syscon_action action){
	uint64_t reg_base=0,reg_size=0;
	uint32_t phandle=0,value=0,mask=0,offset=0;
	int node,regmap,parent;
	long error;
	node=of_node_offset_by_compatible(tree,-1,compatible);
	if(node<0||!fdt_is_enabled(tree,node))return 0;
	error=fdt_getprop_u32(tree,node,"regmap",0,&phandle);
	if(!error){
		regmap=of_node_offset_by_phandle(tree,phandle);
		if(regmap>=0&&fdt_get_reg(tree,regmap,0,&reg_base,&reg_size))goto reg;
	}
	parent=of_parent_offset(tree,node);
	if(parent<0||!fdt_get_reg(tree,parent,0,&reg_base,&reg_size)){
		syscon_fail(action,-FDT_ERR_NOTFOUND,0,0,0,0,0);
		return 0;
	}
reg:
	error=fdt_getprop_u32(tree,node,"offset",0,&offset);
	if(error)error=fdt_getprop_u32(tree,node,"reg",0,&offset);
	if(error){
		syscon_fail(action,error,reg_base,reg_size,offset,mask,value);
		return 0;
	}
	if(fdt_getprop_u32(tree,node,"value",0,&value)==0){
		if(fdt_getprop_u32(tree,node,"mask",0,&mask)!=0)mask=UINT32_MAX;
	}else{
		if(fdt_getprop_u32(tree,node,"mask",0,&mask)!=0){
			syscon_fail(action,-FDT_ERR_NOTFOUND,reg_base,reg_size,
				offset,mask,value);
			return 0;
		}
		value=mask;
		mask=UINT32_MAX;
	}
	if((uintptr_t)reg_base!=(uintn_t)reg_base||reg_size<sizeof(uint32_t)||
		offset>reg_size-sizeof(uint32_t)||
		reg_base>UINT64_MAX-(offset+sizeof(uint32_t))||
		reg_base+offset+sizeof(uint32_t)>UINTPTR_MAX){
		syscon_fail(action,EOVERFLOW,reg_base,reg_size,offset,mask,value);
		return 0;
	}
	syscon[action]=(struct riscv_syscon_reset){
		.base=(void*)(uintptr_t)reg_base,
		.size=reg_size,
		.offset=offset,
		.value=value,
		.mask=mask,
	};
	return 1;
}

static void syscon_reset(enum riscv_syscon_action action){
	struct riscv_syscon_reset*reset=&syscon[action];
	void*address;
	if(!syscon_validate(reset))return;
	address=(uint8_t*)reset->base+reset->offset;
	mmio_write32(address,
		(mmio_read32(address)&~reset->mask)|reset->value);
	mem_barrier();
}

static const char*syscon_name(enum riscv_syscon_action action){
	return action==RISCV_SYSCON_POWEROFF?"syscon-poweroff":"syscon-reboot";
}

static void syscon_report(enum riscv_syscon_action action){
	struct syscon_failure*failure=&syscon_failure[action];
	if(failure->error)log_error("%s DT rejected: error %ld base %#lx "
		"size %#lx offset %#x mask %#x value %#x",syscon_name(action),
		failure->error,(unsigned long)failure->base,
		(unsigned long)failure->size,failure->offset,
		failure->mask,failure->value);
	else if(!syscon_validate(&syscon[action]))log_error("%s DT has no safe "
		"register bounds",syscon_name(action));
}

static noreturn void riscv_stop(void){
	for(;;)cpu_wait_interrupt();
}

static int riscv_reset_mode(kern_reboot_mode mode,
	enum riscv_syscon_action*action,uint32_t*type){
	switch(mode){
		case REBOOT_POWER_OFF:case REBOOT_HALT:
			*action=RISCV_SYSCON_POWEROFF;
			*type=RISCV_SBI_SRST_SHUTDOWN;
			return 0;
		case REBOOT_REBOOT_WARM:
			*action=RISCV_SYSCON_REBOOT;
			*type=RISCV_SBI_SRST_WARM_REBOOT;
			return 0;
		case REBOOT_REBOOT_COLD:
			*action=RISCV_SYSCON_REBOOT;
			*type=RISCV_SBI_SRST_COLD_REBOOT;
			return 0;
		default:return EINVAL;
	}
}

static void riscv_reset(kern_reboot_notify_data*data){
	enum riscv_syscon_action action;
	uint32_t type;
	if(!data||riscv_reset_mode(data->mode,&action,&type)!=0)return;
	if(srst_available)srst_reset(type);
	syscon_reset(action);
	log_warn("no system reset took effect, stopping CPU: mode %#llx "
		"spec error %ld spec %#lx probe error %ld probe %#lx "
		"SRST error %ld SRST value %#lx",
		(unsigned long long)data->mode,
		(long)spec_call.error,spec_call.value,
		(long)probe_call.error,probe_call.value,
		(long)srst_call.error,srst_call.value);
	syscon_report(action);
	riscv_stop();
}

bool arch_reset_fallback_supported(void){
	return true;
}

bool arch_reset_fallback(void){
	kern_reboot_notify_data data={
		.mode=REBOOT_REBOOT_COLD,
		.priority=REBOOT_PRIO_FIRMWARE_FALLBACK,
		.flags=0,
	};
	riscv_reset(&data);
	return true;
}

static void riscv_reset_init(void){
	if(!fdt_address||fdt_check_header(fdt_address)!=0){
		log_warn("cannot parse device tree for system reset");
		return;
	}
	srst_probe();
	if(syscon_setup(fdt_address,"syscon-poweroff",RISCV_SYSCON_POWEROFF))
		syscon_failure[RISCV_SYSCON_POWEROFF].error=0;
	if(syscon_setup(fdt_address,"syscon-reboot",RISCV_SYSCON_REBOOT))
		syscon_failure[RISCV_SYSCON_REBOOT].error=0;
	if(kern_reboot_notify_register(REBOOT_PRIO_FIRMWARE,riscv_reset,NULL)!=0)
		log_warn("cannot register system reset notifier");
}
REGISTER_TASK_INIT(riscv_reset_init);
