/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-cpu-test"
#include<arch/arm64/virt-cpu.h>
#include<arch/arm64/virt-fault.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/page.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>

#define TABLE_BASE UINT64_C(0x12000000)
#define ALIAS UINT64_C(0x30000000)
#define TARGET UINT64_C(0x16000000)

static unsigned passed,failed;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static void cpu_model(void){
	uintn_t flags=irq_save();
	uint64_t before,after;
	__asm__ volatile("mrs %0,csselr_el1":"=r"(before));
	arm64_guest_cpu*model=arm64_guest_cpu_create(40,true);
	__asm__ volatile("mrs %0,csselr_el1":"=r"(after));
	irq_restore(flags);
	arm64_guest_cpu*other=arm64_guest_cpu_create(32,false);
	if(!check(model&&other,"create independent CPU models"))goto done;
	check(before==after,"cache discovery restores the host selector");
	uint64_t value=0,original=0;
	check(!arm64_guest_cpu_read(model,GUEST_PFR0,&value)&&value==0x1000011,"expose owned FP/SIMD and EL1/GIC state only");
	check(!arm64_guest_cpu_read(other,GUEST_PFR0,&value)&&value==0x11,"GIC system-register capability is per model");
	check(!arm64_guest_cpu_read(model,GUEST_MMFR0,&value)&&(value&15)<=2,"PA width is bounded by VM IPA width");
	check(!arm64_guest_cpu_read(other,GUEST_MMFR0,&value)&&!(value&15),"32-bit IPA cannot advertise larger PA addresses");
	check(((value>>24)&15)==15&&!((value>>20)&15)&&!((value>>28)&15),"only the supported4K granule is advertised");
	check(!arm64_guest_cpu_read(model,GUEST_MMFR0,&value),"read address-space capabilities");
	check(arm64_guest_cpu_write(model,GUEST_MMFR0,(value&~UINT64_C(0xf0))|0x10)==EINVAL,"reject reserved ASID width encoding");
	check(!arm64_guest_cpu_read(model,GUEST_DFR0,&value)&&!value,"unowned debug and PMU are hidden");
	arm64_guest_cpu_set_pmu_id(model,true);
	check(!arm64_guest_cpu_read(model,GUEST_DFR0,&value)&&((value>>8)&15)==1&&
		!((value>>12)&0xf)&&!((value>>24)&0xf),"owned PMU is PMUv3 with no debug or event counters");
	arm64_guest_cpu_set_pmu_id(model,false);
	check(!arm64_guest_cpu_read(model,GUEST_DFR0,&value)&&!((value>>8)&15),
		"a host without PMUv3 keeps guest PMU hidden");
	check(!arm64_guest_cpu_read(model,GUEST_PFR1,&value)&&!value,"unowned MTE/SME are hidden");
	check(!arm64_guest_cpu_read(model,GUEST_ISAR2,&value)&&!value,"unowned PAuth is hidden");
	check(!arm64_guest_cpu_read(model,GUEST_ISAR0,&original),"read instruction features");
	check(arm64_guest_cpu_write(model,GUEST_ISAR0,original|(UINT64_C(15)<<4))==E2BIG,"reject unsupported feature increases");
	check(arm64_guest_cpu_write(model,GUEST_ISAR0,(original&~(UINT64_C(15)<<20))|(UINT64_C(1)<<20))==EINVAL,"reject reserved LSE encoding");
	check(!arm64_guest_cpu_write(model,GUEST_PFR0,0x11),"allow supported feature reduction before entry");
	check(!arm64_guest_cpu_read(model,GUEST_PFR0,&value)&&value==0x11,"reduced model is stable");
	check(!arm64_guest_cpu_read(model,GUEST_MIDR,&value)&&!arm64_guest_cpu_write(model,GUEST_MIDR,value),"invariant same-value restore succeeds");
	check(arm64_guest_cpu_write(model,GUEST_MIDR,value^1)==EINVAL,"invariant identity cannot be forged");
	arm64_native_state state={0};
	check(!arm64_guest_cpu_access(model,&state,ARM64_CPU_SYSREG(3,0,0,7,7),&value,false)&&!value,"unallocated ID registers read as zero");
	check(arm64_guest_cpu_access(model,&state,GUEST_PFR0,&value,true)==EACCES,"guest ID writes are denied");
	check(!arm64_guest_cpu_access(model,&state,ARM64_CPU_SYSREG(1,0,7,6,1),&value,true),"support privileged DC IVAC through owned-RAM retirement");
	check(arm64_guest_cpu_access(model,&state,ARM64_CPU_SYSREG(1,0,7,6,0),&value,true)==ENOENT,"unallocated cache operations are never silently skipped");
	check(!arm64_guest_cpu_access(model,&state,GUEST_DCZID,&value,false)&&(value&16),"EL0 DZE gates ZVA availability");
	state.sys[NATIVE_SCTLR]=UINT64_C(1)<<14;
	unsigned count=arm64_guest_cpu_cache_count(model);
	for(unsigned index=0;index<count;index++){
		unsigned selector;
		uint32_t cache=0,changed;
		check(!arm64_guest_cpu_cache_selector(model,index,&selector),"enumerate a real cache selector");
		check(!arm64_guest_cpu_cache(model,selector,&cache,false),"read cache geometry");
		state.sys[NATIVE_CSSELR]=selector;
		check(!arm64_guest_cpu_access(model,&state,GUEST_CCSIDR,&value,false)&&value==cache,"guest CCSIDR matches its selected geometry");
		changed=cache^8;
		check(!arm64_guest_cpu_cache(model,selector,&changed,true),"cache geometry supports migration override");
		check(!arm64_guest_cpu_access(model,&state,GUEST_CCSIDR,&value,false)&&value==changed,"cache override is visible to the guest");
	}
	check(arm64_guest_cpu_cache_selector(model,count,&count)==ENOENT,"cache enumeration is bounded");
	check(!arm64_guest_cpu_read(other,GUEST_ISAR0,&value)&&value==original,"VM feature writes do not affect another VM");
done:
	arm64_guest_cpu_destroy(model);
	arm64_guest_cpu_destroy(other);
}

static void cache_exit_kinds(void){
	/* Actual AArch64 EC=0x18/IL=1 ISS encodings, including the observed
	 * Windows AT S1E2R,X0 syndrome. Cache effects depend on the operation,
	 * not on its sharing the CRn=7 system-instruction space. */
	static const struct{
		uint64_t esr;
		arm64_guest_cache_kind kind;
	}operations[]={
		{UINT64_C(0x62111c10),GUEST_CACHE_NONE}, /* AT S1E2R */
		{UINT64_C(0x62131c10),GUEST_CACHE_NONE}, /* AT S1E2W */
		{UINT64_C(0x62101c10),GUEST_CACHE_NONE}, /* AT S1E1R */
		{UINT64_C(0x62121c10),GUEST_CACHE_NONE}, /* AT S1E1W */
		{UINT64_C(0x62141c10),GUEST_CACHE_NONE}, /* AT S1E0R */
		{UINT64_C(0x62161c10),GUEST_CACHE_NONE}, /* AT S1E0W */
		{UINT64_C(0x6212dc16),GUEST_CACHE_DATA_VA}, /* DC CVAU */
		{UINT64_C(0x6212dc0a),GUEST_CACHE_INSTRUCTION_VA}, /* IC IVAU */
		{UINT64_C(0x62141c0c),GUEST_CACHE_DATA_ALL}, /* DC ISW */
		{UINT64_C(0x62101c0a),GUEST_CACHE_INSTRUCTION_ALL}, /* IC IALLU */
	};
	for(unsigned i=0;i<ARRAY_SIZE(operations);i++)check(
		arm64_guest_exit_cache_kind(NATIVE_EXIT_SYSREG,operations[i].esr)==operations[i].kind,
		"cache exit classification distinguishes address translation from actual VA/global/setway maintenance"
	);
	check(arm64_guest_exit_cache_kind(NATIVE_EXIT_INTERRUPT,UINT64_C(0x6212dc16))==GUEST_CACHE_NONE,"an IRQ cannot inherit stale cache effects");
	check(arm64_guest_exit_cache_kind(NATIVE_EXIT_HVC,UINT64_C(0x6212dc16))==GUEST_CACHE_NONE,"an HVC cannot inherit stale cache effects");
	check(arm64_guest_exit_cache_kind(NATIVE_EXIT_SYSREG,UINT64_C(0x6212dc17))==GUEST_CACHE_NONE,"a system-register read is not cache maintenance");
	check(arm64_guest_exit_cache_kind(NATIVE_EXIT_SYSREG,UINT64_C(0x0212dc16))==GUEST_CACHE_NONE,"an unknown-instruction syndrome is not maintenance");
}

static void fault_address(void){
	virt_memory*memory=virt_memory_create(40);
	mm_pinned_region*backing=mm_pinned_alloc(2);
	virt_memory_view*view=NULL;
	if(!check(memory&&backing,"allocate authorized guest translation tables"))goto done;
	uint64_t*root=mm_pinned_data(backing),*middle=root+PAGE_SIZE/8,*leaf=middle+PAGE_SIZE/8;
	root[0]=(TABLE_BASE+PAGE_SIZE)|3;
	middle[384]=(TABLE_BASE+2*PAGE_SIZE)|3;
	leaf[0]=TARGET|0x703;
	virt_memory_slot slot={.address=TABLE_BASE,.size=3*PAGE_SIZE,.access=VIRT_MEMORY_READ,.backing=backing};
	if(!check(!virt_memory_set_slot(memory,0,&slot),"publish only readable table backing"))goto done;
	view=virt_memory_acquire(memory);
	arm64_native_state state={0};
	state.sys[NATIVE_SCTLR]=1;
	state.sys[NATIVE_TTBR0]=TABLE_BASE;
	state.sys[NATIVE_TCR]=32|(UINT64_C(2)<<32)|(UINT64_C(1)<<23);
	state.sys[NATIVE_MAIR]=0xff;
	state.sys[NATIVE_PAR]=0xabcdef;
	uint64_t ipa=0,stale=UINT64_C(0x280000);
	check(!arm64_guest_fault_ipa(&state,view,0xf,ALIAS+37,stale,&ipa)&&ipa==TARGET+37,"permission IPA comes from S1, not stale HPFAR");
	check(state.sys[NATIVE_PAR]==0xabcdef,"software resolution preserves guest PAR");
	check(!arm64_guest_fault_ipa(&state,view,0xf|(1U<<7),ALIAS+37,stale,&ipa)&&ipa==0x28000025,"S1PTW permission faults retain valid HPFAR");
	check(!arm64_guest_fault_ipa(&state,view,7,ALIAS+37,stale,&ipa)&&ipa==0x28000025,"translation faults retain valid HPFAR");
	state.sys[NATIVE_SCTLR]|=UINT64_C(1)<<25;
	root[0]=__builtin_bswap64(root[0]);
	middle[384]=__builtin_bswap64(middle[384]);
	leaf[0]=__builtin_bswap64(leaf[0]);
	check(!arm64_guest_fault_ipa(&state,view,0xf,ALIAS+37,stale,&ipa)&&ipa==TARGET+37,"SCTLR.EE selects big-endian table descriptors");
	leaf[0]=0;
	check(arm64_guest_fault_ipa(&state,view,0xf,ALIAS,stale,&ipa)==EAGAIN,"raced or missing descriptors request a guest retry");
	root[0]=__builtin_bswap64(UINT64_C(0xffff0000)|3);
	check(arm64_guest_fault_ipa(&state,view,0xf,ALIAS,stale,&ipa)==EAGAIN,"guest table pointers cannot escape owned backing");
	state.sys[NATIVE_SCTLR]=0;
	check(!arm64_guest_fault_ipa(&state,view,0xf,ALIAS+37,stale,&ipa)&&ipa==ALIAS+37,"MMU-off FAR is already an IPA");
done:
	virt_memory_view_unref(view);
	mm_pinned_unref(backing);
	virt_memory_unref(memory);
}

static void debug_controls(void){
	arm64_guest_debug first={0},second={0};
	uint64_t value=0;
	check(!arm64_guest_debug_access(&first,GUEST_OSLSR,&value,false,false)&&value==8,"virtual OS lock starts implemented and unlocked");
	value=1;
	check(!arm64_guest_debug_access(&first,GUEST_OSLAR,&value,true,false),"guest controls its virtual OS lock");
	check(!arm64_guest_debug_access(&first,GUEST_OSLSR,&value,false,false)&&value==10,"OSLSR reflects virtual OS lock state");
	check(!arm64_guest_debug_access(&second,GUEST_OSLSR,&value,false,false)&&value==8,"debug control state is isolated per vCPU");
	value=0x1000;
	check(!arm64_guest_debug_access(&first,GUEST_MDSCR,&value,true,false),"Linux can disable EL0 DCC access");
	check(!arm64_guest_debug_access(&first,GUEST_MDSCR,&value,false,false)&&value==0x1000,"virtual MDSCR control reads back");
	check(arm64_guest_debug_access(&first,GUEST_OSLSR,&value,true,false)==EACCES,"guest cannot write OSLSR directly");
	value=8;
	check(!arm64_guest_debug_access(&first,GUEST_OSLSR,&value,true,true),"migration restores OS lock through OSLSR");
	value=0;
	check(arm64_guest_debug_access(&first,GUEST_OSLSR,&value,true,true)==EINVAL,"migration preserves architectural OS lock model");
	value=1;
	check(!arm64_guest_debug_access(&first,GUEST_OSDLR,&value,true,false),"OS double-lock writes cannot lock physical debug");
	check(!arm64_guest_debug_access(&first,GUEST_OSDLR,&value,false,false)&&!value,"OS double-lock reads zero as on Linux KVM");
}

static int run_test(void){
	passed=failed=0;
	cpu_model();
	cache_exit_kinds();
	fault_address();
	debug_controls();
	log_info("ARM64 CPU model self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_cpu,"virt-cpu","virtual CPU identity and fault IPA",run_test,0);
