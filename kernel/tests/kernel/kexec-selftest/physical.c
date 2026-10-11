/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-physical-test"
#include"kexec-test-private.h"
#include"physical-probe.h"
#include<kernel/core/kexec-arm64.h>
#include<kernel/soc/cpu.h>
#include<kernel/core/boot.h>
#include<kernel/core/fdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<libfdt.h>

static int physical_prepare(kexec_plan*plan,void*context){
	return kexec_arm64_prepare(plan,context);
}

static int physical_quiesce(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
	/* This fixture runs only in a one-CPU VM without DMA devices/userspace.
	 * It does not publish a production SMP/device shutdown backend. */
	for(size_t i=1;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)return EBUSY;
	return 0;
}

static void physical_rollback(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
}

static void physical_release(kexec_plan*plan,void*context){
	(void)plan;
	kexec_arm64_handoff**handoff=context;
	kexec_arm64_release(*handoff);
	*handoff=NULL;
}

static void physical_commit(kexec_plan*plan,void*context){
	(void)plan;
	kexec_arm64_handoff**handoff=context;
	kexec_arm64_enter(*handoff);
}

static const kexec_backend_ops physical_ops={
	.name="single-cpu-physical-test-only",
	.capabilities=KEXEC_BACKEND_ARM64_CONTINUATION|KEXEC_BACKEND_EL1|KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|
		KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF,
	.prepare=physical_prepare,
	.quiesce=physical_quiesce,
	.rollback=physical_rollback,
	.release=physical_release,
	.commit=physical_commit,
};

static int kexec_physical_selftest(void){
	mm_pinned_region*payload=NULL,*destination=NULL;
	kexec_plan*plan=NULL;
	kexec_arm64_handoff*handoff=NULL;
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
	if((error=kexec_plan_prepare(plan,&physical_ops,&handoff)))goto done;
	if((error=kexec_plan_quiesce(plan)))goto done;
	log_info("entering physical continuation probe with retained registers, vectors and relocation data");
	kexec_plan_commit(plan);
done:
	if(plan)kexec_plan_destroy(plan);
	mm_pinned_unref(payload);
	mm_pinned_unref(destination);
	return error;
}

/* Explicit selector only; driver_selftest=all must not discard its running VM. */
static int kexec_physical_selected(void){
	if(cmdline_lookup("kexec_physical_test")<0)return 0;
	return kexec_physical_selftest();
}

REGISTER_DRIVER_SELFTEST(kexec_physical,"kexec-physical","ARM64 physical continuation probe",kexec_physical_selected,SELFTEST_DEFAULT);
