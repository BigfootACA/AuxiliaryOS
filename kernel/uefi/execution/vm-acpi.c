// SPDX-License-Identifier: LGPL-3.0-or-later
#include"vm-handoff.h"
#include<asm/kvm.h>
#include<kernel/firmware/acpi-generate.h>

acpi_snapshot*efi_vm_acpi_snapshot(uint64_t generation){
	const acpi_description_context context={.view=ACPI_RESOURCE_VIEW_GUEST,.generation=generation,.major=6,.minor=6};
	acpi_description_builder*builder=acpi_description_create(&context);
	if(!builder)return NULL;
	const arm64_guest_layout*layout=&efi_vm_layout;
	acpi_object_token token;
	int error=acpi_description_add(builder,&(acpi_object_description){
		.kind=ACPI_OBJECT_CPU,.name="C000",.cpu={.mpidr=0,.enabled=true},
	},&token);
	if(!error)error=acpi_description_add(builder,&(acpi_object_description){
		.kind=ACPI_OBJECT_FIRMWARE,.firmware={.psci=ACPI_PSCI_HVC},
	},&token);
	if(!error)error=acpi_description_add(builder,&(acpi_object_description){
		.kind=ACPI_OBJECT_GIC,.gic={.version=ACPI_GIC_V2,
			.distributor=layout->distributor,.distributor_size=KVM_VGIC_V2_DIST_SIZE,
			.cpu_interface=layout->cpu_interface,.cpu_interface_size=KVM_VGIC_V2_CPU_SIZE},
	},&token);
	if(!error)error=acpi_description_add(builder,&(acpi_object_description){
		.kind=ACPI_OBJECT_TIMER,.timer={
			.gsi={[ACPI_TIMER_NONSECURE]=layout->physical_timer_irq,[ACPI_TIMER_VIRTUAL]=layout->virtual_timer_irq},
			.flags={[ACPI_TIMER_NONSECURE]=ACPI_TIMER_ALWAYS_ON,[ACPI_TIMER_VIRTUAL]=ACPI_TIMER_ALWAYS_ON}},
	},&token);
	if(!error)error=acpi_description_add(builder,&(acpi_object_description){
		.kind=ACPI_OBJECT_UART,.name="COM0",.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,
			.base=layout->uart,.size=0x1000,.gsi=layout->uart_irq,.baud=115200,.console=true},
	},&token);
	if(!error)error=acpi_description_seal(builder);
	acpi_snapshot*snapshot=NULL;
	if(!error){
		snapshot=acpi_arm_generate(builder);
		if(!snapshot)error=errno?:EINVAL;
	}
	acpi_description_destroy(builder);
	if(error)EPRET(error);
	return snapshot;
}
