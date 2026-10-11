/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-physical-test"
#include"kexec-test-private.h"
#include"physical-probe.h"
#include"runtime-map.h"
#include<kernel/core/kexec-arm64.h>
#include<kernel/core/device-handoff.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpu-power.h>
#include<kernel/core/boot.h>
#include<kernel/core/fdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<libfdt.h>
#include"../../../uefi/retained/retained-private.h"
#include<kernel/firmware/efi-variable.h>

typedef struct physical_backend_context{
	kexec_arm64_handoff*architecture;
	sched_handoff*scheduler;
	cpu_shutdown_plan*cpus;
	device_handoff_plan*devices;
}physical_backend_context;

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
	return kexec_arm64_prepare(plan,&backend->architecture);
}

static int physical_quiesce(kexec_plan*plan,void*context){
	(void)plan;
	physical_backend_context*backend=context;
	int error=sched_handoff_begin(backend->scheduler,1000);
	if(error)return error;
	if((error=sched_handoff_freeze(backend->scheduler,1000)))return error;
	return device_handoff_drain(backend->devices);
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
	kexec_arm64_enter(backend->architecture);
}

static const kexec_backend_ops physical_ops={
	.name="physical-smp-test-only",
	.capabilities=KEXEC_BACKEND_ARM64_CONTINUATION|KEXEC_BACKEND_EL1|KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|
		KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF,
	.prepare=physical_prepare,
	.quiesce=physical_quiesce,
	.rollback=physical_rollback,
	.release=physical_release,
	.commit=physical_commit,
};

static efi_retained_runtime*prepare_physical_runtime(kexec_physical_probe*probe){
	efi_domain*domain=efi_domain_create(5,EFI_EXECUTION_EL0);
	efi_retained_runtime*runtime=efi_retained_create();
	if(!domain||!runtime)goto fail;
	memcpy(probe->variable_name,L"rt",sizeof(L"rt"));
	probe->variable_guid.data1=UINT32_C(0x7abe5310);
	uint32_t value=KEXEC_PROBE_VARIABLE_VALUE;
	efi_status status=efi_variable_set(
		domain,probe->variable_name,&probe->variable_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,sizeof(value),&value
	);
	if(status!=EFI_SUCCESS||efi_retained_refresh(runtime,domain)!=EFI_SUCCESS)goto fail;
	efi_domain_destroy(domain);
	efi_domain_unref(domain);
	domain=NULL;
	efi_retained_state*state=runtime->state;
	state->phase=EFI_RETAINED_PHYSICAL;
	state->reset=EFI_RETAINED_RESET_HVC;
	state->power_off=KEXEC_PROBE_PSCI_SYSTEM_OFF;
	size_t tables=round_up(sizeof(*state),16);
	efi_system_table*system=mm_pinned_data(runtime->data)+tables;
	efi_runtime_services*services=(void*)(system+1);
	state->system=mm_pinned_phys(runtime->data)+tables;
	state->runtime=state->system+sizeof(*system);
	system->header.sign=EFI_SYSTEM_TABLE_SIGNATURE;
	system->header.header_size=sizeof(*system);
	system->runtime_services=(void*)(uintn_t)state->runtime;
	services->header.sign=EFI_RUNTIME_SERVICES_SIGNATURE;
	services->header.header_size=sizeof(*services);
	state->stubs=mm_pinned_phys(runtime->thunks)+KEXEC_PROBE_RUNTIME_STUB_OFFSET;
	uintn_t*functions=(void*)((uint8_t*)services+sizeof(efi_table_header));
	for(unsigned i=0;i<EFI_RETAINED_METHOD_COUNT;i++){
		uint8_t*stub=mm_pinned_data(runtime->thunks)+KEXEC_PROBE_RUNTIME_STUB_OFFSET+i*state->stub_stride;
		((uint32_t*)stub)[0]=UINT32_C(0x58000050); /* ldr x16, .+8 */
		((uint32_t*)stub)[1]=UINT32_C(0xd61f0200); /* br x16 */
		*(uint64_t*)(stub+state->stub_runtime_offset)=efi_retained_wrapper(runtime,(efi_retained_method)i);
		functions[i]=state->stubs+i*state->stub_stride;
	}
	/* A caller-owned GetTime hook must survive table conversion; its literal
	 * models a runtime image relocation rather than a default service slot. */
	uint8_t*hook=mm_pinned_data(runtime->thunks)+KEXEC_PROBE_RUNTIME_HOOK_OFFSET;
	((uint32_t*)hook)[0]=UINT32_C(0x58000050);
	((uint32_t*)hook)[1]=UINT32_C(0xd61f0200);
	*(uint64_t*)(hook+8)=functions[EFI_RETAINED_GET_TIME];
	uintn_t hook_address=mm_pinned_phys(runtime->thunks)+KEXEC_PROBE_RUNTIME_HOOK_OFFSET;
	state->fixup_count=1;
	state->fixups[0]=(efi_retained_fixup){.address=hook_address+8,.original=functions[EFI_RETAINED_GET_TIME]};
	functions[EFI_RETAINED_GET_TIME]=hook_address;
	size_t notification_size=kexec_runtime_notify_end-kexec_runtime_notify_start;
	if(notification_size>PAGE_SIZE-KEXEC_PROBE_RUNTIME_NOTIFY_OFFSET)goto fail;
	memcpy(mm_pinned_data(runtime->thunks)+KEXEC_PROBE_RUNTIME_NOTIFY_OFFSET,kexec_runtime_notify_start,notification_size);
	kexec_runtime_notification*notification=(void*)(services+1);
	probe->notification=state->runtime+sizeof(*services);
	notification->converter=functions[EFI_RETAINED_CONVERT_POINTER];
	notification->pointer=state->runtime;
	state->event_count=1;
	state->events[0]=(efi_retained_event){
		.function=mm_pinned_phys(runtime->thunks)+KEXEC_PROBE_RUNTIME_NOTIFY_OFFSET,
		.handle=KEXEC_PROBE_NOTIFICATION_HANDLE,
		.context=probe->notification,
	};
	probe->get_time=functions[EFI_RETAINED_GET_TIME];
	probe->get_variable=functions[EFI_RETAINED_GET_VARIABLE];
	probe->high_monotonic=functions[EFI_RETAINED_HIGH_MONOTONIC];
	probe->reset=functions[EFI_RETAINED_RESET_SYSTEM];
	probe->set_virtual_map=functions[EFI_RETAINED_SET_VIRTUAL_MAP];
	probe->variable_size=sizeof(value);
	probe->runtime_map[0]=(efi_memory_descriptor){
		.type=efi_rs_code,
		.physical_start.uintn=mm_pinned_phys(runtime->code),
		.virtual_start.uintn=mm_pinned_phys(runtime->code)+UINT64_C(0x100000000),
		.pages=mm_pinned_size(runtime->code)/PAGE_SIZE,
		.attribute=EFI_MEMORY_RUNTIME|EFI_MEMORY_WB|EFI_MEMORY_RO,
	};
	probe->runtime_map[1]=(efi_memory_descriptor){
		.type=efi_rs_code,
		.physical_start.uintn=mm_pinned_phys(runtime->thunks),
		.virtual_start.uintn=mm_pinned_phys(runtime->thunks)+UINT64_C(0x200000000),
		.pages=mm_pinned_size(runtime->thunks)/PAGE_SIZE,
		/* WP is a cacheability capability, not the RO protection attribute. */
		.attribute=EFI_MEMORY_RUNTIME|EFI_MEMORY_WB|EFI_MEMORY_WP,
	};
	probe->runtime_map[2]=(efi_memory_descriptor){
		.type=efi_rs_data,
		.physical_start.uintn=mm_pinned_phys(runtime->data),
		.virtual_start.uintn=mm_pinned_phys(runtime->data)+UINT64_C(0x300000000),
		.pages=mm_pinned_size(runtime->data)/PAGE_SIZE,
		.attribute=EFI_MEMORY_RUNTIME|EFI_MEMORY_WB|EFI_MEMORY_XP,
	};
	memcpy(state->memory,probe->runtime_map,sizeof(probe->runtime_map));
	state->memory_count=ARRAY_SIZE(probe->runtime_map);
	for(size_t i=0;i<state->memory_count;i++)state->memory[i].virtual_start.uintn=0;
	probe->virtual_runtime=state->runtime+UINT64_C(0x300000000);
	return runtime;
fail:
	if(domain){
		efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	efi_retained_destroy(runtime);
	return NULL;
}

static int kexec_physical_selftest(void){
	mm_pinned_region*payload=NULL,*destination=NULL,*translations=NULL;
	kexec_plan*plan=NULL;
	physical_backend_context backend={0};
	efi_retained_runtime*runtime=NULL;
	int error=ENOTSUP;
	fdt tree=fdt_virt_address;
	int uart=tree?fdt_node_offset_by_compatible(tree,-1,"arm,pl011"):-1;
	int psci=tree?fdt_node_offset_by_compatible(tree,-1,"arm,psci-0.2"):-1;
	uint64_t uart_base=0,uart_size=0;
	if(uart<0||psci<0||!fdt_get_reg(tree,uart,0,&uart_base,&uart_size)||uart_size<0x100)return ENOTSUP;
	int length=0;
	const char*method=fdt_getprop(tree,psci,"method",&length);
	if(!method||length!=4||memcmp(method,"hvc",4))return ENOTSUP;
	if(!(payload=mm_pinned_alloc(3))||!(destination=mm_pinned_alloc(2))){
		error=ENOMEM;
		goto done;
	}
	size_t code_size=kexec_physical_probe_end-kexec_physical_probe_start;
	if(code_size>PAGE_SIZE){
		error=E2BIG;
		goto done;
	}
	uint64_t base=mm_pinned_phys(payload);
	kexec_target target={
		.kind=KEXEC_ENTRY_ARM64_CONTINUATION,
		.level=KEXEC_LEVEL_EL1,
		.pc=base,
		.sp=base+mm_pinned_size(payload),
		.condition=UINT64_C(0xa0000000),
		.fpsr=UINT32_C(0x08000000),
		.fpcr=UINT32_C(0x02000000),
	};
	for(unsigned i=0;i<ARRAY_SIZE(target.registers);i++)target.registers[i]=UINT64_C(0x1234567800000000)+i;
	for(unsigned i=0;i<ARRAY_SIZE(target.vectors);i++)target.vectors[i]=UINT64_C(0xabcdefff00000000)+i;
	target.registers[0]=base+PAGE_SIZE;
	kexec_physical_probe*probe=mm_pinned_data(payload)+PAGE_SIZE;
	probe->expected=target;
	probe->uart=uart_base;
	probe->destination=mm_pinned_phys(destination);
	if(!(runtime=prepare_physical_runtime(probe))){
		error=errno?:ENOMEM;
		goto done;
	}
	if(!(translations=kexec_probe_runtime_map(probe))){
		error=errno?:ENOMEM;
		goto done;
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
	memcpy(mm_pinned_data(payload),kexec_physical_probe_start,code_size);
	plan=kexec_plan_create(&target);
	if(!plan){
		error=ENOMEM;
		goto done;
	}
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
		plan->segments[0]=(kexec_segment){
			.memory=mm_pinned_ref(destination),
			.target=probe->destination,
			.size=3*PAGE_SIZE,
			.permissions=KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE,
		};
		plan->segment_count=1;
	}
	error=kexec_plan_preserve(plan,runtime->code,0,mm_pinned_size(runtime->code),KEXEC_MEMORY_READ|KEXEC_MEMORY_EXECUTE);
	if(error)goto done;
	error=kexec_plan_preserve(plan,runtime->thunks,0,mm_pinned_size(runtime->thunks),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE);
	if(error)goto done;
	error=kexec_plan_preserve(plan,runtime->data,0,mm_pinned_size(runtime->data),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(error)goto done;
	error=kexec_plan_preserve(plan,translations,0,mm_pinned_size(translations),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(error)goto done;
	if((error=kexec_plan_prepare(plan,&physical_ops,&backend)))goto done;
	if((error=kexec_plan_quiesce(plan)))goto done;
	log_info("entering physical continuation probe with retained registers, vectors and relocation data");
	kexec_plan_commit(plan);
done:
	if(plan)kexec_plan_destroy(plan);
	efi_retained_destroy(runtime);
	mm_pinned_unref(payload);
	mm_pinned_unref(destination);
	mm_pinned_unref(translations);
	return error;
}

/* Explicit selector only; driver_selftest=all must not discard its running VM. */
static int kexec_physical_selected(void){
	if(cmdline_lookup("kexec_physical_test")<0)return 0;
	return kexec_physical_selftest();
}

REGISTER_DRIVER_SELFTEST(kexec_physical,"kexec-physical","ARM64 physical continuation probe",kexec_physical_selected,SELFTEST_DEFAULT);
