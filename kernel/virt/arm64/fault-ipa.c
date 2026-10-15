/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Resolve an unreported fault IPA without dereferencing guest host pointers. */

#include<arch/arm64/virt-fault.h>
#include<kernel/mm/arm64-stage1.h>
#include<kernel/mm/memory.h>
#include<errno.h>
#include<string.h>

#define GUEST_ESR_S1PTW (UINT64_C(1)<<7)
#define GUEST_HPFAR_MASK UINT64_C(0x000000fffffff0)

typedef struct guest_table_context{
	const virt_memory_view*memory;
	bool big_endian;
}guest_table_context;

static int ipa_range(void*context,uint64_t address,size_t size,arm64_stage1_access access){
	(void)access;
	const virt_memory_view*memory=((guest_table_context*)context)->memory;
	uint64_t limit=UINT64_C(1)<<virt_memory_view_ipa_bits(memory);
	return address<limit&&size<=limit-address?0:EFAULT;
}

static int read_table(void*context,uint64_t address,void*data,size_t size){
	guest_table_context*tables=context;
	const virt_memory_view*memory=tables->memory;
	if(!virt_memory_view_valid(memory))return EAGAIN;
	uintn_t physical;
	int result=virt_memory_translate(memory,address,size,VIRT_MEMORY_READ,&physical);
	if(result)return result;
	memcpy(data,(void*)mm_phys_to_virt(physical),size);
	if(tables->big_endian){
		if(size!=sizeof(uint64_t))return EINVAL;
		uint64_t descriptor;
		memcpy(&descriptor,data,sizeof(descriptor));
		descriptor=__builtin_bswap64(descriptor);
		memcpy(data,&descriptor,sizeof(descriptor));
	}
	return virt_memory_view_valid(memory)?0:EAGAIN;
}

static const arm64_stage1_physical_ops guest_tables={
	.authorize=ipa_range,
	.read_authorized=read_table,
};

int arm64_guest_virtual_ipa(const arm64_native_state*state,const virt_memory_view*memory,uint64_t address,uint64_t*ipa){
	if(!state||!memory||!ipa)return EINVAL;
	if(!(state->sys[NATIVE_SCTLR]&1)){
		*ipa=address;
		return 0;
	}
	arm64_stage1_state stage1={0};
	stage1.registers[ARM64_STAGE1_SCTLR]=state->sys[NATIVE_SCTLR];
	stage1.registers[ARM64_STAGE1_TTBR0]=state->sys[NATIVE_TTBR0];
	stage1.registers[ARM64_STAGE1_TTBR1]=state->sys[NATIVE_TTBR1];
	stage1.registers[ARM64_STAGE1_TCR]=state->sys[NATIVE_TCR];
	stage1.registers[ARM64_STAGE1_MAIR]=state->sys[NATIVE_MAIR];
	arm64_stage1_context context={.level=ARM64_STAGE1_EL1,.address_translate=true};
	guest_table_context tables={.memory=memory,.big_endian=!!(state->sys[NATIVE_SCTLR]&(UINT64_C(1)<<25))};
	arm64_stage1_translation result={0};
	/* Resolve through EL1 READ without touching PAR. The caller separately
	 * authorizes backing access, including readonly RAM or an MMIO target. */
	int error=arm64_stage1_translate(&stage1,&guest_tables,&tables,address,1,ARM64_STAGE1_READ,&context,&result);
	if(error||!virt_memory_view_valid(memory))return EAGAIN;
	*ipa=result.physical;
	return 0;
}

int arm64_guest_fault_ipa(
	const arm64_native_state*state,const virt_memory_view*memory,
	uint64_t esr,uint64_t far,uint64_t hpfar,uint64_t*ipa
){
	if(!state||!memory||!ipa)return EINVAL;
	if((state->sys[NATIVE_SCTLR]&1)&&((esr&0x3c)!=ARM64_STAGE1_PERMISSION||(esr&GUEST_ESR_S1PTW))){
		*ipa=((hpfar&GUEST_HPFAR_MASK)<<8)|(far&(PAGE_SIZE-1));
		return 0;
	}
	return arm64_guest_virtual_ipa(state,memory,far,ipa);
}
