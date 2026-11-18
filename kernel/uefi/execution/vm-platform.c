/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vm-handoff.h"
#include<libfdt.h>
#include<kernel/mm/memory.h>

const arm64_guest_layout efi_vm_layout={
	.distributor=0x08000000,.cpu_interface=0x08010000,.uart=0x09000000,
	.uart_irq=33,.physical_timer_irq=30,.virtual_timer_irq=27,
};

static int reg(void*tree,int node,uint64_t base,uint64_t size){
	fdt64_t cells[]={cpu_to_fdt64(base),cpu_to_fdt64(size)};
	return fdt_setprop(tree,node,"reg",cells,sizeof(cells));
}

int efi_vm_fdt_locked(efi_domain*domain,uintn_t*address,size_t*pages){
	*pages=2;
	if(efi_allocate_locked(domain,allocate_any_pages,efi_acpi_reclaim_memory,*pages,
		EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,address)!=EFI_SUCCESS)return ENOMEM;
	void*tree=(void*)mm_phys_to_virt(*address);
	int error=fdt_create_empty_tree(tree,*pages*PAGE_SIZE),node;
#define SET(_call) do{if((error=(_call))<0)return EINVAL;}while(0)
#define NODE(_name) do{node=fdt_add_subnode(tree,0,_name);if(node<0)return EINVAL;}while(0)
	if(error)return EINVAL;
	SET(fdt_setprop_u32(tree,0,"#address-cells",2));
	SET(fdt_setprop_u32(tree,0,"#size-cells",2));
	SET(fdt_setprop_string(tree,0,"compatible","linux,dummy-virt"));
	NODE("chosen");
	SET(fdt_setprop_string(tree,node,"stdout-path","/uart@9000000"));
	NODE("memory");
	SET(fdt_setprop_string(tree,node,"device_type","memory"));
	SET(reg(tree,node,mm_pinned_phys(domain->memory),mm_pinned_size(domain->memory)));
	NODE("cpus");
	SET(fdt_setprop_u32(tree,node,"#address-cells",1));
	SET(fdt_setprop_u32(tree,node,"#size-cells",0));
	int cpu=fdt_add_subnode(tree,node,"cpu@0");
	if(cpu<0)return EINVAL;
	SET(fdt_setprop_string(tree,cpu,"device_type","cpu"));
	SET(fdt_setprop_string(tree,cpu,"compatible","arm,armv8"));
	SET(fdt_setprop_string(tree,cpu,"enable-method","psci"));
	SET(fdt_setprop_u32(tree,cpu,"reg",0));
	NODE("psci");
	SET(fdt_setprop_string(tree,node,"compatible","arm,psci-0.2"));
	SET(fdt_setprop_string(tree,node,"method","hvc"));
	NODE("interrupt-controller@8000000");
	SET(fdt_setprop_string(tree,node,"compatible","arm,cortex-a15-gic"));
	SET(fdt_setprop_u32(tree,node,"#interrupt-cells",3));
	SET(fdt_setprop(tree,node,"interrupt-controller",NULL,0));
	SET(fdt_setprop_u32(tree,node,"phandle",1));
	fdt64_t regions[]={cpu_to_fdt64(efi_vm_layout.distributor),cpu_to_fdt64(0x1000),
		cpu_to_fdt64(efi_vm_layout.cpu_interface),cpu_to_fdt64(0x2000)};
	SET(fdt_setprop(tree,node,"reg",regions,sizeof(regions)));
	SET(fdt_setprop_u32(tree,0,"interrupt-parent",1));
	NODE("timer");
	SET(fdt_setprop_string(tree,node,"compatible","arm,armv8-timer"));
	fdt32_t timers[]={cpu_to_fdt32(1),cpu_to_fdt32(13),cpu_to_fdt32(0x104),
		cpu_to_fdt32(1),cpu_to_fdt32(efi_vm_layout.physical_timer_irq-16),cpu_to_fdt32(0x104),
		cpu_to_fdt32(1),cpu_to_fdt32(efi_vm_layout.virtual_timer_irq-16),cpu_to_fdt32(0x104),
		cpu_to_fdt32(1),cpu_to_fdt32(10),cpu_to_fdt32(0x104)};
	SET(fdt_setprop(tree,node,"interrupts",timers,sizeof(timers)));
	NODE("clock");
	SET(fdt_setprop_string(tree,node,"compatible","fixed-clock"));
	SET(fdt_setprop_u32(tree,node,"#clock-cells",0));
	SET(fdt_setprop_u32(tree,node,"clock-frequency",24000000));
	SET(fdt_setprop_u32(tree,node,"phandle",2));
	NODE("uart@9000000");
	static const char compatible[]="arm,pl011\0arm,primecell";
	SET(fdt_setprop(tree,node,"compatible",compatible,sizeof(compatible)));
	SET(reg(tree,node,efi_vm_layout.uart,0x1000));
	SET(fdt_setprop_u32(tree,node,"reg-io-width",4));
	fdt32_t irq[]={0,cpu_to_fdt32(efi_vm_layout.uart_irq-32),cpu_to_fdt32(4)};
	fdt32_t clocks[]={cpu_to_fdt32(2),cpu_to_fdt32(2)};
	SET(fdt_setprop(tree,node,"interrupts",irq,sizeof(irq)));
	SET(fdt_setprop(tree,node,"clocks",clocks,sizeof(clocks)));
	static const char names[]="uartclk\0apb_pclk";
	SET(fdt_setprop(tree,node,"clock-names",names,sizeof(names)));
	SET(fdt_pack(tree));
#undef SET
#undef NODE
	return 0;
}
