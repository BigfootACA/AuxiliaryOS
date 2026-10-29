/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"psci-entry-private.h"
#include<kernel/core/reset-handoff.h>
#include<kernel/soc/cpu.h>

int kexec_arm64_psci_prepare(kexec_arm64_handoff*handoff){
	if(kexec_plan_target(handoff->plan)->level!=KEXEC_LEVEL_EL1||!kexec_arm64_owns_el2())return 0;
	reset_handoff_state firmware;
	int error=reset_handoff_capture(&firmware);
	if(error)return error;
	if(firmware.conduit!=RESET_HANDOFF_SMC)return ENOTSUP;
	size_t count=0,code_size=kexec_psci_end-kexec_psci_start;
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status!=CPU_INVALID)count++;
	if(!count||!code_size||code_size>PAGE_SIZE)return EINVAL;
	size_t bytes=KEXEC_PSCI_SLOTS_OFFSET+count*KEXEC_PSCI_SLOT_SIZE;
	unsigned order=0;
	while(((size_t)PAGE_SIZE<<order)<bytes)order++;
	handoff->psci=kexec_plan_control_alloc(handoff->plan,order);
	if(!handoff->psci)return errno?:ENOMEM;
	uint64_t base=mm_pinned_phys(handoff->psci);
	uint8_t*data=mm_pinned_data(handoff->psci);
	memzero(data,mm_pinned_size(handoff->psci));
	memcpy(data,kexec_psci_start,code_size);
	uint32_t*vectors=(void*)(data+KEXEC_PSCI_VECTOR_OFFSET);
	for(unsigned i=0;i<16;i++){
		vectors[i*32]=UINT32_C(0xd503205f);
		vectors[i*32+1]=UINT32_C(0x17ffffff);
	}
	int64_t branch=(kexec_psci_sync-kexec_psci_start)-(KEXEC_PSCI_VECTOR_OFFSET+0x400);
	vectors[0x400/4]=UINT32_C(0x14000000)|((uint32_t)(branch/4)&UINT32_C(0x03ffffff));
	kexec_psci_header*header=(void*)(data+KEXEC_PSCI_HEADER_OFFSET);
	*header=(kexec_psci_header){
		.vectors=base+KEXEC_PSCI_VECTOR_OFFSET,
		.secondary=base+(kexec_psci_secondary-kexec_psci_start),
		.count=count,.slots=base+KEXEC_PSCI_SLOTS_OFFSET,
		.install=base+(kexec_psci_install-kexec_psci_start),
	};
	kexec_psci_slot*slots=(void*)(data+KEXEC_PSCI_SLOTS_OFFSET);
	size_t index=0;
	cpu*bsp=cpus_virt_map[0];
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(!processor||processor->status==CPU_INVALID)continue;
		slots[index].mpidr=processor->cpu_id&UINT64_C(0xff00ffffff);
		slots[index].header=base+KEXEC_PSCI_HEADER_OFFSET;
		if(processor==bsp){
			slots[index].state=2;
			handoff->psci_bsp=base+KEXEC_PSCI_SLOTS_OFFSET+index*KEXEC_PSCI_SLOT_SIZE;
		}
		index++;
	}
	if(!handoff->psci_bsp)return ENODEV;
	cache_inv_ins(data,2*PAGE_SIZE);
	cache_wb_data(data,mm_pinned_size(handoff->psci));
	return 0;
}
