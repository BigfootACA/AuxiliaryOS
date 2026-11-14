/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test-private.h"
#include"../../../firmware/acpi/description-private.h"

static void provider_order_tests(void){
	acpi_driver_description providers[4]={
		{.source=ACPI_DESCRIPTION_PLATFORM,.driver_id="device-tree",.order=10},
		{.source=ACPI_DESCRIPTION_PLATFORM,.driver_id="cpu",.order=0},
		{.source=ACPI_DESCRIPTION_PLATFORM,.driver_id="alpha",.order=10},
		{.source=ACPI_DESCRIPTION_PLATFORM,.driver_id="beta",.order=5},
	};
	acpi_description_sort_providers(providers,ARRAY_SIZE(providers));
	acpi_generation_check(
		!strcmp(providers[0].driver_id,"cpu")&&!strcmp(providers[1].driver_id,"beta")&&
		!strcmp(providers[2].driver_id,"alpha")&&!strcmp(providers[3].driver_id,"device-tree"),
		"collect the platform providers by their declared order, not by registration"
	);
}

void acpi_description_tests(void){
	const acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=1,.major=6,.minor=6};
	provider_order_tests();
	acpi_description_builder*builder=acpi_description_create(&context);
	acpi_generation_check(builder!=NULL,"create an independent typed platform object repository");
	if(!builder)return;
	acpi_object_token root=0,route=0,cpu=0,other=0;
	acpi_generation_check(!acpi_description_reserve(builder,&root)&&root!=ACPI_OBJECT_TOKEN_NONE,"reserve a stable token before its provider runs");
	acpi_object_description object={.kind=ACPI_OBJECT_PCI_ROUTE,.pci_route={.parent=root,.slot=1,.pin=0,.gsi=35}};
	acpi_generation_check(!acpi_description_add(builder,&object,&route),"accept a forward reference to a reserved PCI host");
	acpi_generation_check(acpi_description_seal(builder)==ENOENT,"do not seal unresolved provider references");
	object=(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_ROOT,
		.uid=0,
		.name="PCI0",
		.pci_root={.ecam=0x4010000000ULL,.size=0x10000000,.segment=0,.first_bus=0,.last_bus=255,.coherent=true},
	};
	acpi_generation_check(!acpi_description_put(builder,root,&object),"fill a forward token with its actual host-bridge description");
	object=(acpi_object_description){.kind=ACPI_OBJECT_CPU,.uid=0,.name="CPU0",.cpu={.mpidr=0,.enabled=true}};
	acpi_generation_check(!acpi_description_add(builder,&object,&cpu),"record CPU identity independently of its memory address");
	object.uid=1;
	memcpy(object.name,"CPU1",5);
	acpi_generation_check(acpi_description_add(builder,&object,&other)==EEXIST,"reject duplicate MPIDR topology even with different UIDs");
	object.cpu.mpidr=1;
	memcpy(object.name,"PCI0",5);
	acpi_generation_check(acpi_description_add(builder,&object,&other)==EEXIST,"detect namespace collisions between different device classes");
	acpi_object_description read={0};
	acpi_generation_check(!acpi_description_get(builder,cpu,&read)&&!strcmp(read.name,"CPU0"),"failed insertion does not change the existing object");
	object=(acpi_object_description){.kind=ACPI_OBJECT_PCI_ROUTE,.pci_route={.parent=root,.slot=1,.pin=0,.gsi=36}};
	acpi_generation_check(acpi_description_add(builder,&object,&other)==EEXIST,"reject conflicting duplicate PCI slot/pin routes");
	object.pci_route.parent=cpu;
	acpi_generation_check(!acpi_description_put(builder,route,&object),"retain a typed reference while allowing a collection transaction to repair it");
	acpi_generation_check(acpi_description_seal(builder)==EINVAL,"require a PCI route parent to resolve to a PCI host");
	object.pci_route.parent=root;
	acpi_generation_check(!acpi_description_put(builder,route,&object),"repair a provider reference before sealing");
	object=(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_WINDOW,
		.pci_window={.parent=root,.type=ACPI_PCI_MEMORY,.bus=0x10000000,.cpu=0x10000000,.size=0x1000000},
	};
	acpi_generation_check(!acpi_description_add(builder,&object,&other),"record a host window as a separate typed producer object");
	object.pci_window.type=ACPI_PCI_PREFETCH;
	object.pci_window.bus+=0x1000;
	acpi_generation_check(acpi_description_add(builder,&object,&other)==EADDRINUSE,"prefetch and ordinary memory windows share the same bus address space");
	object=(acpi_object_description){
		.kind=ACPI_OBJECT_UART,
		.uid=0,
		.name="COM0",
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x9000000,.size=0x1000,.gsi=33,.console=true},
	};
	acpi_generation_check(!acpi_description_add(builder,&object,&other),"add a typed physical console description");
	object.uid=1;
	memcpy(object.name,"COM1",5);
	object.uart.base+=0x2000;
	acpi_generation_check(!acpi_description_add(builder,&object,&other),"accept a second serial port that claims the console");
	object.uart.console=false;
	object.uart.base-=0x2000;
	acpi_generation_check(acpi_description_add(builder,&object,&other)==EADDRINUSE,"reject overlapping UART consumers");
	acpi_generation_check(acpi_description_count(builder)==6,"failed object additions leave tokens and object count unchanged");
	acpi_generation_check(!acpi_description_seal(builder),"resolve and freeze the complete object generation");
	acpi_generation_check(acpi_description_add(builder,&object,&other)==EBUSY,"a sealed generation cannot be changed by a later provider");
	acpi_generation_check(acpi_description_collect_drivers(builder)==EBUSY,"do not collect callbacks into an already frozen generation");
	acpi_description_destroy(builder);
	acpi_description_context guest=context;
	guest.view=ACPI_RESOURCE_VIEW_GUEST;
	builder=acpi_description_create(&guest);
	if(builder){
		acpi_generation_check(acpi_description_collect_drivers(builder)==EPERM,"guest collection requires an explicit resource ownership policy");
		acpi_description_destroy(builder);
	}
}
