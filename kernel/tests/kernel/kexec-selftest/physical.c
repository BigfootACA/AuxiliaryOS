/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-physical-test"
#include"kexec-test-private.h"
#include"physical-probe.h"
#include"runtime-map.h"
#include<kernel/core/kexec-arm64.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/irq-retirement.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpu-power.h>
#include<kernel/core/boot.h>
#include<kernel/core/fdt.h>
#include<value.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<platform.h>
#include"../../../uefi/execution/retained-binding-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/mm/cache.h>
#include"../../../kexec/arm64/handoff-private.h"

typedef struct physical_backend_context{
	kexec_arm64_handoff*architecture;
	sched_handoff*scheduler;
	cpu_shutdown_plan*cpus;
	device_handoff_plan*devices;
	efi_retained_binding*runtime;
	kexec_physical_probe*probe;
	irq_retirement_state interrupts;
}physical_backend_context;

static bool normalized_runtime_map;
static bool physical_el2;
static bool physical_smc;
static unsigned runtime_fault_mode;
static const uint64_t image_rodata=KEXEC_PROBE_IMAGE_VALUE;
static uint64_t image_data=KEXEC_PROBE_IMAGE_VALUE;

#define KEXEC_PROBE_LINUX_WINDOW UINT64_C(0x10000)

static_assert(KEXEC_PROBE_RUNTIME_METHOD_COUNT==EFI_RETAINED_METHOD_COUNT,"physical probe method count ABI");
static_assert(KEXEC_PROBE_TRAP_PAGE>KEXEC_PROBE_DATA_PAGE&&KEXEC_PROBE_TRAP_PAGE<8,"physical probe trap page ABI");

static __attribute__((noinline)) uint64_t image_function(uint64_t value){
	return ~value;
}

REGISTER_CMDLINE(kexec_runtime_map_normalized){
	.key="kexec_runtime_map_normalized",
	.type=cmd_cb_bool,
	.target.boolean=&normalized_runtime_map,
	.val_len=sizeof(normalized_runtime_map),
};

REGISTER_CMDLINE(kexec_physical_el2){
	.key="kexec_physical_el2",
	.type=cmd_cb_bool,
	.target.boolean=&physical_el2,
	.val_len=sizeof(physical_el2),
};

REGISTER_CMDLINE(kexec_physical_smc){
	.key="kexec_physical_smc",
	.type=cmd_cb_bool,
	.target.boolean=&physical_smc,
	.val_len=sizeof(physical_smc),
};

static int physical_prepare(kexec_plan*plan,void*context){
	physical_backend_context*backend=context;
	backend->scheduler=sched_handoff_prepare();
	if(!backend->scheduler)return errno?:ENOMEM;
	backend->cpus=cpu_shutdown_prepare();
	if(!backend->cpus)return errno?:ENOTSUP;
	int error=cpu_shutdown_arm(backend->cpus,backend->scheduler);
	if(error)return error;
	backend->devices=device_handoff_prepare();
	if(!backend->devices)return errno?:ENOTSUP;
	if((error=irq_retirement_capture(&backend->interrupts)))return error;
	return kexec_arm64_prepare(plan,&backend->architecture);
}

static int physical_quiesce(kexec_plan*plan,void*context){
	physical_backend_context*backend=context;
	int error=sched_handoff_begin(backend->scheduler,selftest_wait_budget());
	if(error)return error;
	if((error=sched_handoff_freeze(backend->scheduler,selftest_wait_budget())))return error;
	if((error=device_handoff_drain(backend->devices)))return error;
	uint64_t before;
	uintn_t key;
	if(!mm_inventory_read_begin(&before))return EBUSY;
	if(efi_execution_retained_arm(backend->runtime,kexec_plan_target(plan)->level,&key)!=EFI_SUCCESS)return EIO;
	/* Runtime arming may intentionally publish its final memory attributes.
	 * Validate a fresh stable inventory after that publication rather than
	 * treating the expected refresh as a failed concurrent handoff. */
	if(!mm_inventory_read_begin(&before)||!mm_inventory_snapshot_valid(before)||
		!efi_domain_map_key_current(backend->runtime->domain,key))return EBUSY;
	uintn_t vectors=efi_execution_retained_vectors(backend->runtime);
	if(!vectors)return EFAULT;
	backend->probe->runtime_vectors=vectors;
	if(!physical_el2){
		backend->architecture->mmu=(kexec_arm64_mmu){
			.apply=true,
			.sctlr=KEXEC_ARM64_SCTLR_MMU_OFF,
			.vbar=vectors,
		};
	}
	if(runtime_fault_mode)log_info("KEXEC_RUNTIME_FAULT mode=%llu state=%#llx vectors=%#llx probe=%#llx-%#llx",
		(unsigned long long)backend->probe->fault_mode,
		(unsigned long long)backend->probe->runtime_state,
		(unsigned long long)backend->probe->runtime_vectors,
		(unsigned long long)backend->probe->fault_start,
		(unsigned long long)backend->probe->fault_end);
	efi_retained_state*state=backend->runtime->runtime->state;
	for(size_t i=0;i<state->memory_count;i++){
		const efi_memory_descriptor*actual=state->memory+i;
		uint64_t end=actual->physical_start.uintn+actual->pages*PAGE_SIZE;
		bool covered=false;
		for(size_t j=0;j<backend->probe->runtime_count;j++){
			const efi_memory_descriptor*expected=backend->probe->runtime_map+j;
			uint64_t expected_end=expected->physical_start.uintn+expected->pages*PAGE_SIZE;
			if(
				actual->physical_start.uintn>=expected->physical_start.uintn&&end<=expected_end&&
				actual->type==expected->type&&
				!((actual->attribute^expected->attribute)&~EFI_MEMORY_ACCESS_MASK)
			){
				covered=true;
				break;
			}
		}
		if(!covered||actual->virtual_start.uintn)return EBUSY;
	}
	return 0;
}

static void physical_rollback(kexec_plan*plan,void*context){
	(void)plan;
	physical_backend_context*backend=context;
	(void)device_handoff_cancel(backend->devices);
	(void)sched_handoff_cancel(backend->scheduler);
}

static void physical_release(kexec_plan*plan,void*context){
	(void)plan;
	physical_backend_context*backend=context;
	irq_retirement_release(&backend->interrupts);
	if(backend->devices)(void)device_handoff_destroy(backend->devices);
	if(backend->scheduler)(void)sched_handoff_cancel(backend->scheduler);
	if(backend->cpus)(void)cpu_shutdown_destroy(backend->cpus);
	if(backend->scheduler)(void)sched_handoff_destroy(backend->scheduler);
	kexec_arm64_release(backend->architecture);
	*backend=(physical_backend_context){0};
}

static void physical_commit(kexec_plan*plan,void*context){
	(void)plan;
	physical_backend_context*backend=context;
	int error=device_handoff_stop(backend->devices);
	PANIC_IF(error,"physical probe device DMA stop failed: %d",error);
	log_info("confirmed %zu device shutdown participants stopped",device_handoff_count(backend->devices));
	PANIC_IF(sched_handoff_commit(backend->scheduler),"physical probe scheduler stop failed");
	error=cpu_shutdown_execute(backend->cpus,1000);
	PANIC_IF(error,"physical probe CPU_OFF confirmation failed: %d",error);
	log_info("confirmed %zu secondary CPUs OFF through firmware",cpu_shutdown_count(backend->cpus));
	arm_disable_exceptions();
	PANIC_IF(irq_retirement_stop(&backend->interrupts),"physical probe interrupt controller retirement failed");
	PANIC_IF(!efi_execution_retained_activate(backend->runtime),"production Runtime activation failed after machine shutdown");
	if(normalized_runtime_map)for(size_t i=0;i<backend->probe->runtime_count;i++)
		backend->probe->runtime_map[i].attribute&=~EFI_MEMORY_ACCESS_MASK;
	kexec_arm64_enter(backend->architecture);
}

static bool probe_virtual_address(const kexec_physical_probe*probe,uintn_t physical,uint64_t*virtual){
	for(size_t i=0;i<probe->runtime_count;i++){
		const efi_memory_descriptor*descriptor=probe->runtime_map+i;
		uint64_t start=descriptor->physical_start.uintn,bytes=descriptor->pages*PAGE_SIZE;
		if(physical<start||physical-start>=bytes)continue;
		*virtual=descriptor->virtual_start.uintn+(physical-start);
		return true;
	}
	return false;
}

static bool prepare_probe_trap(kexec_physical_probe*probe,void*payload,uint64_t base,efi_retained_binding*binding){
	efi_retained_state*state=binding->runtime->state;
	uint64_t page=state->wrappers&~(uint64_t)(PAGE_SIZE-1);
	size_t offset=state->wrappers-page;
	if(offset+EFI_RETAINED_METHOD_COUNT*EFI_RETAINED_WRAPPER_SIZE>PAGE_SIZE)return false;
	uint8_t*trap=mm_pinned_data(payload)+KEXEC_PROBE_TRAP_PAGE*PAGE_SIZE;
	memset(trap,0,PAGE_SIZE);
	for(size_t i=0;i<EFI_RETAINED_METHOD_COUNT;i++){
		uint32_t*slot=(void*)(trap+offset+i*EFI_RETAINED_WRAPPER_SIZE);
		slot[0]=UINT32_C(0x52800020); /* mov w0, #1 */
		slot[1]=UINT32_C(0xd65f03c0); /* ret */
	}
	cache_wb_data(trap,PAGE_SIZE);
	cache_inv_ins(trap,PAGE_SIZE);
	probe->trap_virtual=page;
	probe->trap_physical=base+(uint64_t)KEXEC_PROBE_TRAP_PAGE*PAGE_SIZE;
	return true;
}

static const kexec_backend_ops physical_ops={
	.name="physical-smp-test-only",
	.capabilities=KEXEC_BACKEND_ARM64_CONTINUATION|KEXEC_BACKEND_EL1|KEXEC_BACKEND_EL2|KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|
		KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF|KEXEC_BACKEND_ARM64_MMU,
	.prepare=physical_prepare,
	.quiesce=physical_quiesce,
	.rollback=physical_rollback,
	.release=physical_release,
	.commit=physical_commit,
};

static efi_retained_binding*prepare_physical_runtime(kexec_physical_probe*probe,kexec_plan*plan){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	efi_retained_binding*binding=NULL;
	if(!domain||efi_execution_tables_create(domain)||efi_execution_retained_prepare(domain)!=EFI_SUCCESS)goto fail;
	if(efi_execution_retained_hold(domain,plan,&binding)!=EFI_SUCCESS)goto fail;
	efi_retained_runtime*runtime=binding->runtime;
	memcpy(probe->variable_name,L"rt",sizeof(L"rt"));
	probe->variable_guid.data1=UINT32_C(0x7abe5310);
	uint32_t value=KEXEC_PROBE_VARIABLE_VALUE;
	efi_status status=efi_variable_set(
		domain,probe->variable_name,&probe->variable_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,sizeof(value),&value
	);
	if(status!=EFI_SUCCESS)goto fail;
	efi_retained_state*state=runtime->state;
	probe->runtime_state=mm_pinned_phys(runtime->data);
	probe->fault_mode=runtime_fault_mode;
	if(runtime_fault_mode){
		state->fault.park=1;
		state->fault.reset=EFI_RETAINED_RESET_UNAVAILABLE;
		state->fault.cold_reset=state->cold_reset;
		if(runtime_fault_mode==4||runtime_fault_mode==6){
			/* Exercise the production PSCI conduit after the retained fault. */
			state->fault.park=0;
			state->fault.reset=state->reset;
			log_info("KEXEC_RUNTIME_PSCI_EXPECTED: x0=%#llx x1=0",
				(unsigned long long)state->cold_reset);
		}
		if(runtime_fault_mode==8){
			/* Make the reset instruction itself fault at the active EL. */
			state->fault.park=0;
			state->fault.reset=state->reset;
			uint8_t*page=(uint8_t*)mm_pinned_data(runtime->image)+EFI_RETAINED_CODE_VECTORS_OFFSET;
			uint32_t target=state->reset==EFI_RETAINED_RESET_SMC?UINT32_C(0xd4000003):UINT32_C(0xd4000002);
			bool patched=false;
			for(size_t offset=EFI_RETAINED_VECTOR_HANDLER_OFFSET;offset+sizeof(uint32_t)<=EFI_RETAINED_VECTOR_TABLE_OFFSET;offset+=sizeof(uint32_t)){
				if(*(uint32_t*)(page+offset)!=target)continue;
				*(uint32_t*)(page+offset)=0;
				patched=true;
				break;
			}
			if(!patched)goto fail;
			cache_wb_data(page,EFI_RETAINED_PAGE_SIZE);
			cache_inv_ins(page,EFI_RETAINED_PAGE_SIZE);
			log_info("KEXEC_RUNTIME_FAULT_BADRESET: reset=%llu fault_insn=0x00000000",
				(unsigned long long)state->fault.reset);
		}
		if(runtime_fault_mode==9){
			/* Let a losing fault reach the valid PSCI reset if it falls through. */
			state->fault.park=0;
			state->fault.reset=state->reset;
		}
		if(runtime_fault_mode==6){
			/* The handler's first RtData access must take a nested fault. */
			uint8_t*page=(uint8_t*)mm_pinned_data(runtime->image)+EFI_RETAINED_CODE_VECTORS_OFFSET;
			*(uint64_t*)(page+EFI_RETAINED_VECTOR_STATE_OFFSET)=UINT64_C(0xdead00000000);
			cache_wb_data(page,EFI_RETAINED_PAGE_SIZE);
		}
	}
	efi_retained_reset_conduit conduit=physical_el2||physical_smc?EFI_RETAINED_RESET_SMC:EFI_RETAINED_RESET_HVC;
	if(state->reset!=conduit||state->power_off!=KEXEC_PROBE_PSCI_SYSTEM_OFF||!state->cold_reset||!state->warm_reset)goto fail;
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_runtime_services*services=&tables->runtime;
	uintn_t stubs=efi_stub_address(domain,EFI_SVC_GET_TIME);
	probe->runtime_stubs=stubs;
	uintn_t stub_target_page=(stubs&~(uintn_t)(PAGE_SIZE-1))+PAGE_SIZE;
	uintn_t*functions=(void*)((uint8_t*)services+sizeof(efi_table_header));
	size_t notification_size=kexec_runtime_notify_end-kexec_runtime_notify_start;
	if(notification_size>mm_pinned_size(runtime->thunks)-KEXEC_PROBE_RUNTIME_NOTIFY_OFFSET)goto fail;
	memcpy(mm_pinned_data(runtime->thunks)+KEXEC_PROBE_RUNTIME_NOTIFY_OFFSET,kexec_runtime_notify_start,notification_size);
	size_t notification_offset=round_up(sizeof(*state),16);
	kexec_runtime_notification*notification=mm_pinned_data(runtime->data)+notification_offset;
	probe->notification=mm_pinned_phys(runtime->data)+notification_offset;
	notification->converter=functions[EFI_RETAINED_CONVERT_POINTER];
	notification->pointer=(uintn_t)tables->system.runtime_services;
	uintn_t handle;
	status=efi_event_create(
		domain,EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE,TPL_NOTIFY,
		mm_pinned_phys(runtime->thunks)+KEXEC_PROBE_RUNTIME_NOTIFY_OFFSET,probe->notification,&handle
	);
	if(status!=EFI_SUCCESS)goto fail;
	probe->expected_notify_handle=handle;
	probe->get_time=functions[EFI_RETAINED_GET_TIME];
	probe->get_variable=functions[EFI_RETAINED_GET_VARIABLE];
	probe->high_monotonic=functions[EFI_RETAINED_HIGH_MONOTONIC];
	probe->reset=functions[EFI_RETAINED_RESET_SYSTEM];
	probe->set_virtual_map=functions[EFI_RETAINED_SET_VIRTUAL_MAP];
	probe->variable_size=sizeof(value);
	uintn_t key;
	if(efi_execution_retained_arm(binding,kexec_plan_target(plan)->level,&key)!=EFI_SUCCESS)goto fail;
	log_info("kexec retained Runtime map memory_count=%zu",state->memory_count);
	if(state->memory_count>ARRAY_SIZE(probe->runtime_map))goto fail;
	probe->runtime_count=state->memory_count;
	memcpy(probe->runtime_map,state->memory,state->memory_count*sizeof(*state->memory));
	/* Model a loader's GetMemoryMap: adjacent RuntimeCode sections are one
	 * descriptor, while the MAT retains their per-page permissions. Only a map
	 * that keeps the dispatch data apart can move it away from its code. */
	for(size_t i=0;i<probe->runtime_count;){
		efi_memory_descriptor*descriptor=probe->runtime_map+i;
		if(i+1<probe->runtime_count){
			efi_memory_descriptor*next=descriptor+1;
			uint64_t end=descriptor->physical_start.uintn+descriptor->pages*PAGE_SIZE;
			bool apart=runtime_fault_mode==7&&
				(descriptor->physical_start.uintn==state->dispatch||next->physical_start.uintn==state->dispatch);
			if(
				!apart&&
				descriptor->type==efi_rs_code&&next->type==efi_rs_code&&
				end==next->physical_start.uintn&&
				!((descriptor->attribute^next->attribute)&~EFI_MEMORY_ACCESS_MASK)
			){
				descriptor->pages+=next->pages;
				memmove(next,next+1,(probe->runtime_count-i-2)*sizeof(*next));
				probe->runtime_count--;
				continue;
			}
		}
		i++;
	}
	const uintn_t image_addresses[]={
		mm_virt_to_phys((uintn_t)image_function),
		mm_virt_to_phys((uintn_t)&image_rodata),
		mm_virt_to_phys((uintn_t)&image_data),
	};
	uint64_t*image_outputs[]={&probe->image_function,&probe->image_rodata,&probe->image_data};
	for(size_t i=0;i<probe->runtime_count;i++){
		efi_memory_descriptor*descriptor=probe->runtime_map+i;
		uint64_t offset=UINT64_C(0x300000000);
		uint64_t start=descriptor->physical_start.uintn,bytes=descriptor->pages*PAGE_SIZE;
		if(start==stub_target_page)offset=UINT64_C(0x100000000)+KEXEC_PROBE_LINUX_WINDOW;
		else if(
			(state->code>=start&&state->code-start<bytes)||
			(state->dispatch_state>=start&&state->dispatch_state-start<bytes)
		)offset=UINT64_C(0x100000000);
		else if(descriptor->type==efi_rs_code)
			offset=descriptor->attribute&EFI_MEMORY_RO?UINT64_C(0x100000000):UINT64_C(0x200000000);
		descriptor->virtual_start.uintn=descriptor->physical_start.uintn+offset;
		for(size_t n=0;n<ARRAY_SIZE(image_addresses);n++){
			uintn_t address=image_addresses[n];
			if(address>=descriptor->physical_start.uintn&&address-descriptor->physical_start.uintn<descriptor->pages*PAGE_SIZE)
				*image_outputs[n]=address+offset;
		}
	}
	if(runtime_fault_mode==7){
		for(size_t i=0;i<probe->runtime_count;i++){
			efi_memory_descriptor*descriptor=probe->runtime_map+i;
			if(
				state->dispatch_state>=descriptor->physical_start.uintn&&
				state->dispatch_state-descriptor->physical_start.uintn<
					descriptor->pages*PAGE_SIZE
			)descriptor->virtual_start.uintn=descriptor->physical_start.uintn+
				UINT64_C(0x300000000);
		}
	}
	probe->expected_code=state->code;
	probe->expected_dispatch=state->dispatch_state;
	probe->runtime_map_slot=state->runtime+offsetof(efi_runtime_services,set_va_map);
	if(!probe_virtual_address(probe,state->code,&probe->expected_code_virtual)||
		!probe_virtual_address(probe,state->dispatch_state,&probe->expected_dispatch_virtual))goto fail;
	if(!probe->image_function||!probe->image_rodata||!probe->image_data)goto fail;
	if(
		!probe_virtual_address(probe,state->runtime,&probe->virtual_runtime)||
		!probe_virtual_address(probe,stubs,&probe->runtime_stubs_virtual)||
		!probe_virtual_address(probe,state->wrappers,&probe->runtime_wrappers_virtual)||
		!probe_virtual_address(probe,mm_pinned_phys(runtime->data),&probe->runtime_state_virtual)||
		!probe_virtual_address(probe,probe->notification,&probe->notification_virtual)||
		!probe_virtual_address(probe,probe->get_time,&probe->virtual_get_time)||
		!probe_virtual_address(probe,probe->get_variable,&probe->virtual_get_variable)||
		!probe_virtual_address(probe,probe->high_monotonic,&probe->virtual_high_monotonic)||
		!probe_virtual_address(probe,state->system,&probe->expected_system_virtual)
	)goto fail;
	if(tables->system.firmware_vendor&&
		!probe_virtual_address(probe,(uintn_t)tables->system.firmware_vendor,&probe->expected_vendor_virtual))goto fail;
	if(tables->system.cfg_table&&
		!probe_virtual_address(probe,(uintn_t)tables->system.cfg_table,&probe->expected_config_virtual))goto fail;
	return binding;
fail:
	if(binding)efi_execution_retained_release(binding);
	if(domain){
		efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	return NULL;
}

static int kexec_physical_selftest(void){
	mm_pinned_region*payload=NULL,*destination=NULL,*translations=NULL;
	mm_pinned_region*virtual_translations=NULL;
	kexec_plan*plan=NULL;
	physical_backend_context backend={0};
	uint64_t el1_tcr=0;
	efi_retained_binding*runtime=NULL;
	int error=ENOTSUP;
	char fault[16];
	if(cmdline_get_value(fault,sizeof(fault),"kexec_runtime_fault")){
		if(!strcmp(fault,"before"))runtime_fault_mode=1;
		else if(!strcmp(fault,"after"))runtime_fault_mode=2;
		else if(!strcmp(fault,"recursive"))runtime_fault_mode=3;
		else if(!strcmp(fault,"reset"))runtime_fault_mode=4;
		else if(!strcmp(fault,"thunk"))runtime_fault_mode=5;
		else if(!strcmp(fault,"nested"))runtime_fault_mode=6;
		else if(!strcmp(fault,"mismatch"))runtime_fault_mode=7;
		else if(!strcmp(fault,"badreset"))runtime_fault_mode=8;
		else if(!strcmp(fault,"overlap"))runtime_fault_mode=9;
	}
	fdt tree=fdt_virt_address;
	int uart=tree?of_node_offset_by_compatible(tree,-1,"arm,pl011"):-1;
	int psci=tree?of_node_offset_by_compatible(tree,-1,"arm,psci-0.2"):-1;
	uint64_t uart_base=0,uart_size=0;
	if(uart<0||psci<0||!fdt_get_reg(tree,uart,0,&uart_base,&uart_size)||uart_size<0x100)return ENOTSUP;
	int length=0;
	const char*method=fdt_getprop(tree,psci,"method",&length);
	if(!method||length!=4||memcmp(method,physical_el2||physical_smc?"smc":"hvc",4))return ENOTSUP;
	if(physical_el2&&!kexec_arm64_owns_el2())return ENOTSUP;
	if(!(payload=mm_pinned_alloc(3))||!(destination=mm_pinned_alloc(2))){
		error=ENOMEM;
		goto done;
	}
	const uint8_t*code=physical_el2?kexec_physical_el2_probe_start:kexec_physical_probe_start;
	const uint8_t*end=physical_el2?kexec_physical_el2_probe_end:kexec_physical_probe_end;
	const uint8_t*fault_start=physical_el2?kexec_physical_el2_probe_fault_start:kexec_physical_probe_fault_start;
	const uint8_t*fault_end=physical_el2?kexec_physical_el2_probe_fault_end:kexec_physical_probe_fault_end;
	if(physical_smc&&!physical_el2){
		code=kexec_physical_smc_probe_start;
		end=kexec_physical_smc_probe_end;
		fault_start=kexec_physical_smc_probe_fault_start;
		fault_end=kexec_physical_smc_probe_fault_end;
	}
	size_t code_size=end-code;
	if(code_size>KEXEC_PROBE_DATA_PAGE*PAGE_SIZE){
		error=E2BIG;
		goto done;
	}
	uint64_t base=mm_pinned_phys(payload);
	kexec_target target={
		.kind=KEXEC_ENTRY_ARM64_CONTINUATION,
		.level=physical_el2?KEXEC_LEVEL_EL2:KEXEC_LEVEL_EL1,
		.pc=base,
		.sp=base+mm_pinned_size(payload),
		.condition=UINT64_C(0xa0000000),
		.fpsr=UINT32_C(0x08000000),
		.fpcr=UINT32_C(0x02000000),
	};
	for(unsigned i=0;i<ARRAY_SIZE(target.registers);i++)target.registers[i]=UINT64_C(0x1234567800000000)+i;
	for(unsigned i=0;i<ARRAY_SIZE(target.vectors);i++)target.vectors[i]=UINT64_C(0xabcdefff00000000)+i;
	target.registers[0]=base+KEXEC_PROBE_DATA_PAGE*PAGE_SIZE;
	kexec_physical_probe*probe=mm_pinned_data(payload)+KEXEC_PROBE_DATA_PAGE*PAGE_SIZE;
	probe->expected=target;
	probe->svam_status=UINT64_MAX;
	probe->uart=uart_base;
	probe->destination=mm_pinned_phys(destination);
	probe->fault_start=base+(fault_start-code);
	probe->fault_end=base+(fault_end-code);
	plan=kexec_plan_create(&target);
	if(!plan){
		error=ENOMEM;
		goto done;
	}
	if(!(runtime=prepare_physical_runtime(probe,plan))){
		error=errno?:ENOMEM;
		goto done;
	}
	backend.runtime=runtime;
	backend.probe=probe;
	if(!prepare_probe_trap(probe,payload,base,runtime)){
		error=E2BIG;
		goto done;
	}
	const efi_retained_state*state=runtime->runtime->state;
	if(!(translations=kexec_probe_runtime_map(probe,state,physical_el2,true,&probe->translation_root,&probe->translation_tcr))||
		!(virtual_translations=kexec_probe_runtime_map(probe,state,physical_el2,false,&probe->virtual_translation_root,NULL))){
		error=errno?:ENOMEM;
		goto done;
	}
	uintn_t vectors=0;
	if(physical_el2){
		vectors=efi_execution_retained_vectors(runtime);
		if(!vectors){
			error=EFAULT;
			goto done;
		}
		el1_tcr=probe->translation_tcr;
		kexec_arm64_mmu logical={
			.apply=true,
			.sctlr=KEXEC_ARM64_SCTLR_MMU_OFF|KEXEC_ARM64_SCTLR_MMU_ENABLE,
			.ttbr0=probe->translation_root,
			.tcr=probe->translation_tcr,
		};
		kexec_arm64_el2_registers converted;
		if((error=kexec_arm64_el2_format(&logical,false,&converted)))goto done;
		probe->translation_tcr=converted.tcr;
	}
	for(size_t i=1;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING)continue;
		if(probe->cpu_count==KEXEC_PROBE_CPU_LIMIT){
			error=E2BIG;
			goto done;
		}
		probe->cpu_ids[probe->cpu_count++]=c->cpu_id;
	}
	memcpy(mm_pinned_data(payload),code,code_size);
	error=kexec_plan_preserve(plan,payload,0,mm_pinned_size(payload),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE);
	if(error)goto done;
	uint8_t bytes[64];
	memset(bytes,KEXEC_PROBE_MARKER,sizeof(bytes));
	memset(mm_pinned_data(destination),0xc3,mm_pinned_size(destination));
	error=kexec_plan_stage(plan,probe->destination,bytes,sizeof(bytes),3*PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(error)goto done;
	if(cmdline_lookup("kexec_physical_overlap")>=0){
		/* Deterministically exercise a relocation source overlapping its own
		 * later destination. The production planner already uses memmove rules. */
		uint8_t*source=mm_pinned_data(destination);
		memset(source,0,3*PAGE_SIZE);
		memset(source,KEXEC_PROBE_MARKER,sizeof(bytes));
		for(size_t i=0;i<plan->segment_count;i++)mm_pinned_unref(plan->segments[i].memory);
		probe->destination+=PAGE_SIZE;
		plan->segments[0]=(kexec_staged_segment){
			.memory=mm_pinned_ref(destination),
			.target=probe->destination,
			.size=3*PAGE_SIZE,
			.permissions=KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE,
		};
		plan->segment_count=1;
	}
	error=kexec_plan_preserve(plan,translations,0,mm_pinned_size(translations),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(error)goto done;
	error=kexec_plan_preserve(plan,virtual_translations,0,mm_pinned_size(virtual_translations),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(error)goto done;
	if((error=kexec_plan_prepare(plan,&physical_ops,&backend)))goto done;
	if(physical_el2){
		kexec_arm64_mmu lower={
			.sctlr=KEXEC_ARM64_SCTLR_MMU_OFF,
			.ttbr0=probe->translation_root,
			.ttbr1=probe->translation_root,
			.tcr=el1_tcr,
			.mair=UINT64_C(0xff),
			.vbar=vectors,
			.apply=true,
		};
		kexec_arm64_el2_registers upper={
			.hcr=KEXEC_ARM64_HCR_RW,
			.sctlr=KEXEC_ARM64_SCTLR_EL2_MMU_OFF,
			.tcr=probe->translation_tcr,
			.mair=UINT64_C(0x44),
			.vbar=vectors,
		};
		if(cmdline_lookup("kexec_physical_overlap")>=0)upper.vbar=0;
		if((error=kexec_arm64_set_banks(backend.architecture,&lower,&upper)))goto done;
		probe->el1_root=lower.ttbr0;
		probe->el2_root=upper.ttbr0;
		probe->el1_mair=lower.mair;
		probe->el2_mair=upper.mair;
		probe->el1_vbar=lower.vbar;
		probe->el2_vbar=upper.vbar;
	}
	if((error=kexec_plan_quiesce(plan)))goto done;
	if(runtime_fault_mode==3)runtime->runtime->state->fault.count=1;
	if(runtime_fault_mode==9){
		runtime->runtime->state->fault.magic=0;
		runtime->runtime->state->fault.count=EFI_RETAINED_FAULT_CLAIM_BASE;
	}
	log_debug("entering physical continuation probe with retained registers, vectors and relocation data");
	kexec_plan_commit(plan);
done:
	if(plan)kexec_plan_destroy(plan);
	if(runtime){
		efi_domain*domain=runtime->domain;
		efi_execution_retained_release(runtime);
		efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	mm_pinned_unref(payload);
	mm_pinned_unref(destination);
	mm_pinned_unref(translations);
	mm_pinned_unref(virtual_translations);
	return error;
}

/* Explicit selector only; driver_selftest=all must not discard its running VM. */
static int kexec_physical_selected(void){
	if(cmdline_lookup("kexec_physical_test")<0)return 0;
	return kexec_physical_selftest();
}

REGISTER_DRIVER_SELFTEST(kexec_physical,"kexec-physical","ARM64 physical continuation probe",kexec_physical_selected,SELFTEST_DEFAULT);
