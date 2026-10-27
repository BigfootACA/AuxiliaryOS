/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "smp"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<mmu.h>
#include<platform.h>
#include<efi/efi_spec.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>

static uintn_t trampoline;
static mmu_table*startup_root;
static bool late_test;
static unsigned late_id=256;
static bool late_discarded;
extern char x86_ap_start[],x86_ap_end[],x86_ap_root[],x86_ap_slots[];
extern char x86_ap_entry[],x86_ap_far[],x86_ap_long[];
extern char x86_ap_gdtr[],x86_ap_gdt[];
extern void x86_secondary_entry(void);
extern void x86_traps_init(void);
extern void x86_apic_init_cpu(void);
extern int x86_apic_send(unsigned id,uint32_t command);
extern void x86_apic_delay(unsigned us);
extern bool x86_tlb_online(void);
extern bool x86_tlb_cancel_start(cpu*c);

int x86_smp_prepare(efi_system_table*st){
	efi_address address={.uintn=0xfffff};
	efi_status status=st->boot_services->alloc_pages(
		allocate_max_address,efi_rs_data,2,&address
	);
	trampoline=address.uintn;
	if(efi_error(status)||!trampoline||trampoline>SIZE_1MB-2*PAGE_SIZE)return ENOMEM;
	return 0;
}

static void patch64(char*symbol,uint64_t value){
	memcpy((void*)mm_phys_to_virt(trampoline)+(symbol-x86_ap_start),&value,8);
}

static void patch32(char*symbol,uint32_t value){
	memcpy((void*)mm_phys_to_virt(trampoline)+(symbol-x86_ap_start),&value,4);
}

static int prepare_cpu(cpu*c){return cpu_alloc_stack(c,KERNEL_STACK_SIZE);}

static int start_cpu(cpu*c){
	if(c->cpu_id>=PAGE_SIZE/16){
		log_warn("skip unsupported APIC ID %llu",c->cpu_id);
		return ERANGE;
	}
	if(!trampoline||x86_ap_end-x86_ap_start>PAGE_SIZE)return ENOTSUP;
	if(!startup_root){
		startup_root=mmu_alloc_tbl();
		if(!startup_root)return ENOMEM;
		/* SIPI code and APIC-indexed slots stay private to this startup root. */
		int r=mmu_map_virt_to_phy(startup_root,trampoline,trampoline,PAGE_SIZE,
			MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RWX});
		if(r)return r;
		r=mmu_map_virt_to_phy(startup_root,trampoline+PAGE_SIZE,trampoline+PAGE_SIZE,PAGE_SIZE,
			MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});
		if(r)return r;
		uintn_t root=mm_virt_to_phys((uintn_t)startup_root);
		if(root>=SIZE_4GB)return ERANGE;
		memcpy((void*)mm_phys_to_virt(trampoline),x86_ap_start,x86_ap_end-x86_ap_start);
		memzero((void*)mm_phys_to_virt(trampoline+PAGE_SIZE),PAGE_SIZE);
		patch64(x86_ap_root,root);
		patch64(x86_ap_slots,trampoline+PAGE_SIZE);
		patch64(x86_ap_entry,(uintn_t)x86_secondary_entry);
		patch32(x86_ap_far,trampoline+(x86_ap_long-x86_ap_start));
		patch32(x86_ap_gdtr+2,trampoline+(x86_ap_gdt-x86_ap_start));
		late_test=cmdline_lookup("x86_smp_late_test")>=0;
		if(late_test)late_id=c->cpu_id;
	}
	uint64_t*slot=(void*)mm_phys_to_virt(trampoline+PAGE_SIZE)+c->cpu_id*16;
	slot[0]=(uintn_t)c->stack_virt_start;
	slot[1]=(uintn_t)c;
	mem_barrier();
	int r=x86_apic_send(c->cpu_id,(5<<8)|BIT(14)|BIT(15));
	if(r)goto failed;
	x86_apic_delay(10000);
	if((r=x86_apic_send(c->cpu_id,(5<<8)|BIT(15))))goto failed;
	x86_apic_delay(200);
	if((r=x86_apic_send(c->cpu_id,(6<<8)|(trampoline>>12))))goto failed;
	x86_apic_delay(200);
	if((r=x86_apic_send(c->cpu_id,(6<<8)|(trampoline>>12))))goto failed;
	uint64_t start=x86_apic_ticks();
	while(!x86_apic_timeout(start,1000000)){
		if(__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)==CPU_RUNNING)return 0;
		x86_apic_delay(100);
	}
failed:
	if(!x86_tlb_cancel_start(c))return 0;
	if(late_test){
		uint64_t start=x86_apic_ticks();
		while(!__atomic_load_n(&late_discarded,__ATOMIC_ACQUIRE)&&!x86_apic_timeout(start,1000000))cpu_relax();
		if(__atomic_load_n(&late_discarded,__ATOMIC_ACQUIRE))log_info("x86 late AP test: rejected before online publication");
	}
	panic("x86 CPU %llu startup failed (%d); startup closed, late APs discarded",c->cpu_id,r?:ETIMEDOUT);
}

REGISTER_CPU_OPS(xapic){.name="xapic",.cpu_init=prepare_cpu,.cpu_on=start_cpu};

cpu*x86_secondary_setup(cpu*c){
	arch_set_cpu_pointer(c);
	x86_traps_init();
	arch_mmu_deactivate();
	x86_apic_init_cpu();
	if(c->cpu_id==late_id)x86_apic_delay(1200000);
	if(!x86_tlb_online()){
		__atomic_store_n(&late_discarded,true,__ATOMIC_RELEASE);
		cpu_freeze();
	}
	return c;
}
