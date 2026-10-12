/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

typedef enum pmu_probe_flag{
	PMU_PROBE_ENABLE=1U<<0,
	PMU_PROBE_RESET_CYCLE=1U<<2,
	PMU_PROBE_LONG_CYCLE=1U<<6,
	PMU_PROBE_CYCLE=1U<<31,
	PMU_PROBE_EXCLUDE_EL1=1U<<31,
}pmu_probe_flag;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static uint64_t cycles(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmccntr_el0":"=r"(value));
	return value;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	uint64_t control,enabled,cycle=PMU_PROBE_CYCLE;
	uint64_t cpacr;
	__asm__ volatile("mrs %0, cpacr_el1":"=r"(cpacr));
	if(cpacr!=(UINT64_C(3)<<20))return EFI_DEVICE_ERROR;
	__asm__ volatile("msr cpacr_el1, %0; isb"::"r"(cpacr):"memory");
	uint64_t features;
	__asm__ volatile("mrs %0, id_aa64isar0_el1":"=r"(features));
	if(features&~UINT64_C(0x000ffffff0fffff0))return EFI_DEVICE_ERROR;
	if((features>>4)&15U){
		uint8_t result[16];
		__asm__ volatile(
			".arch_extension crypto\n"
			"eor v0.16b, v0.16b, v0.16b; eor v1.16b, v1.16b, v1.16b; aese v0.16b, v1.16b; str q0, [%0]"
			::"r"(result):"v0","v1","memory"
		);
		for(unsigned byte=0;byte<sizeof(result);byte++)if(result[byte]!=0x63)return EFI_DEVICE_ERROR;
	}
	__asm__ volatile("mrs %0, pmcr_el0; mrs %1, pmcntenset_el0":"=r"(control),"=r"(enabled));
	if((control&(PMU_PROBE_ENABLE|PMU_PROBE_LONG_CYCLE))!=(PMU_PROBE_ENABLE|PMU_PROBE_LONG_CYCLE)||!(enabled&cycle))return EFI_DEVICE_ERROR;
#ifdef EFI_PMU_IRQ_FAULT
	__asm__ volatile("msr pmintenset_el1, %0; isb"::"r"(cycle):"memory");
	return EFI_ABORTED;
#else
	uint64_t start=cycles();
	if(system->boot_services->stall(10000)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(cycles()<=start)return EFI_DEVICE_ERROR;
	__asm__ volatile("msr pmcntenclr_el0, %0; isb"::"r"(cycle):"memory");
	start=cycles();
	if(system->boot_services->stall(10000)!=EFI_SUCCESS||cycles()!=start)return EFI_DEVICE_ERROR;
	__asm__ volatile("msr pmccntr_el0, %0; isb"::"r"(UINT64_C(0x123456789abcdef0)):"memory");
	if(cycles()!=UINT64_C(0x123456789abcdef0))return EFI_DEVICE_ERROR;
	uint64_t reset=PMU_PROBE_ENABLE|PMU_PROBE_RESET_CYCLE;
	__asm__ volatile("msr pmcr_el0, %0; isb"::"r"(reset):"memory");
	if(cycles())return EFI_DEVICE_ERROR;
	__asm__ volatile("msr pmcr_el0, %0; mrs %1, pmcr_el0":"+r"(control),"=r"(enabled)::"memory");
	if(enabled&(UINT64_C(3)<<1))return EFI_DEVICE_ERROR;
	__asm__ volatile("msr pmccntr_el0, %0; msr pmcntenset_el0, %1; isb"::"r"(UINT64_MAX-128),"r"(cycle):"memory");
	if(system->boot_services->stall(10000)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	__asm__ volatile("mrs %0, pmovsclr_el0":"=r"(enabled));
	if(!(enabled&cycle))return EFI_DEVICE_ERROR;
	__asm__ volatile("msr pmovsclr_el0, %0; mrs %1, pmovsset_el0":"+r"(cycle),"=r"(enabled)::"memory");
	if(enabled&cycle)return EFI_DEVICE_ERROR;
	uint64_t filter=PMU_PROBE_EXCLUDE_EL1;
	__asm__ volatile("msr pmccfiltr_el0, %0; isb"::"r"(filter):"memory");
	start=cycles();
	if(system->boot_services->stall(10000)!=EFI_SUCCESS||cycles()!=start)return EFI_DEVICE_ERROR;
	uint64_t selected=31;
	__asm__ volatile("msr pmselr_el0, %0; msr pmxevtyper_el0, xzr; isb"::"r"(selected):"memory");
	if(system->boot_services->stall(10000)!=EFI_SUCCESS||cycles()<=start)return EFI_DEVICE_ERROR;
	__asm__ volatile("msr pmintenclr_el1, %0; mrs %1, pmintenset_el1":"+r"(cycle),"=r"(enabled)::"memory");
	if(enabled)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI isolated virtual PMU counter and controls passed\r\n");
#endif
}
