/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"guest-machine-private.h"
#include<arch/arm64/virt-fault.h>
#include<kernel/core/log.h>

static uint64_t endian_value(uint64_t value,unsigned size,bool big){
	if(!big)return value;
	switch(size){
		case 2:return __builtin_bswap16((uint16_t)value);
		case 4:return __builtin_bswap32((uint32_t)value);
		case 8:return __builtin_bswap64(value);
		default:return (uint8_t)value;
	}
}

int arm64_guest_machine_mmio(arm64_guest_machine*machine,arm64_native_state*state,const virt_exit*exit){
	uint64_t esr=exit->arm64.esr;
	if((esr>>26)!=0x24)return EACCES;
	uint64_t address;
	virt_memory_view*memory=virt_vm_memory(machine->vm);
	int error=arm64_guest_fault_ipa(state,memory,esr,exit->arm64.far,exit->arm64.hpfar,&address);
	virt_memory_view_unref(memory);
	if(error)return error;
	if(!(esr&(UINT64_C(1)<<24))){
		log_warn("ARM64 guest access denied at IPA %#llx",(unsigned long long)address);
		return EACCES;
	}
	unsigned width=1U<<((esr>>22)&3),rt=(esr>>16)&31;
	bool write=esr&(1U<<6);
	bool big=state->sys[NATIVE_SCTLR]&(UINT64_C(1)<<((state->pstate&31)==ARM64_NATIVE_PSTATE_EL0?24:25));
	uint64_t value=endian_value(rt==31?0:state->x[rt],width,big);
	error=arm_vgic_mmio(machine->gic,0,address,width,&value,write);
	if(error==ENOENT){
		virt_device*uart=machine->uart;
		if(width>uart->mmio_size||address<uart->mmio_base||
			address-uart->mmio_base>uart->mmio_size-width)return EACCES;
		virt_mmio_access access={.address=address,.data=value,.width=width,.write=write};
		error=uart->type->mmio(uart,&access);
		value=access.data;
	}
	if(error)return error;
	if(!write&&rt!=31){
		value=endian_value(value,width,big);
		unsigned shift=64-width*8;
		value=(value<<shift)>>shift;
		if(esr&(UINT64_C(1)<<21))value=(int64_t)(value<<shift)>>shift;
		state->x[rt]=esr&(UINT64_C(1)<<15)?value:(uint32_t)value;
	}
	state->pc+=4;
	return 0;
}
