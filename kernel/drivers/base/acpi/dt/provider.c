/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Independent description provider for what only the device tree knows:
 * SoC devices in \_SB, IORT, PPTT, DBG2 and CSRT, the console and the
 * memory-mapped timer. It reads the boot tree, never probes hardware, and
 * describes devices whether or not a driver bound them.
 */

#define TAG "acpi-dt"
#include"acpi-dt.h"
#include"../description-private.h"
#include<kernel/core/driver.h>
#include<kernel/core/kexec.h>
#include<kernel/core/sections.h>
#include<kernel/connections/i2c.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<stdlib.h>

static mutex provider_lock;
static void*shared_page;
static uint64_t shared_physical;

/*
 * The first identity-mapped window with exactly @flags; non-prefetchable
 * memory must sit below 4 GiB, as the firmware protocol's MemBase does.
 */
static void pcie_window(const pci_root_description*root,uint32_t flags,uint64_t*base,uint64_t*size){
	const uint32_t kinds=PCI_RESOURCE_IO|PCI_RESOURCE_MEM|PCI_RESOURCE_PREFETCH;
	for(unsigned i=0;i<root->window_count;i++){
		const struct pci_window*window=&root->windows[i];
		if((window->flags&kinds)!=flags||window->cpu_start!=window->bus_start)continue;
		if(!(flags&PCI_RESOURCE_PREFETCH)&&window->cpu_start+window->size>UINT64_C(0x100000000))continue;
		*base=window->cpu_start;
		*size=window->size;
		return;
	}
}

/* The driver bound to the node found nothing there; see driver_call_probe(). */
static bool node_absent(void*context,int node){
	device*dev=device_find_by_node(fdt_virt_address,node);
	fdt tree=fdt_virt_address;
	of_node of={.fdt=&tree,.node=node};
	(void)context;
	return (dev&&dev->absent)||i2c_of_node_absent(&of);
}

static int pcie_bridges(void*context,acpi_dt_pcie_root*bridges,size_t capacity,size_t*count){
	pci_root_description roots[ACPI_PCIE_MAX];
	size_t total;
	(void)context;
	int error=pci_describe_roots(roots,ARRAY_SIZE(roots),&total);
	if(error&&error!=ENOSPC)return error;
	total=MIN(total,ARRAY_SIZE(roots));
	if(!total)return ENOENT;
	for(size_t i=1;i<total;i++)for(size_t j=i;j>0&&roots[j-1].of_node>roots[j].of_node;j--){
		pci_root_description swap=roots[j];
		roots[j]=roots[j-1];
		roots[j-1]=swap;
	}
	*count=MIN(total,capacity);
	for(size_t i=0;i<*count;i++){
		acpi_dt_pcie_root*bridge=&bridges[i];
		memset(bridge,0,sizeof(*bridge));
		bridge->segment=roots[i].segment;
		/* The protocol reports the window as bus 0 would see it. */
		bridge->ecam=roots[i].ecam?roots[i].ecam-((uint64_t)roots[i].bus_start<<20):0;
		bridge->first_bus=roots[i].bus_start;
		bridge->bus_count=(uint32_t)roots[i].bus_end-roots[i].bus_start+1;
		pcie_window(&roots[i],PCI_RESOURCE_MEM,&bridge->memory_base,&bridge->memory_size);
		pcie_window(&roots[i],PCI_RESOURCE_MEM|PCI_RESOURCE_PREFETCH,&bridge->prefetch_base,&bridge->prefetch_size);
	}
	return 0;
}

/* One zeroed page below 4 GiB kept from the next OS, reused across builds. */
static int reserve_page(void*context,uint64_t*address){
	(void)context;
	if(!shared_page){
		void*page=mm_mem_alloc_align_below(PAGE_SIZE,PAGE_SIZE,UINT32_MAX);
		if(!page)return ENOMEM;
		uintn_t physical=mm_virt_to_phys((uintn_t)page);
		int error=physical==UINTN_MAX?EFAULT:kexec_reserve_physical(physical,PAGE_SIZE);
		if(error){
			mm_mem_free(page);
			return error;
		}
		memset(page,0,PAGE_SIZE);
		shared_page=page;
		shared_physical=physical;
	}
	*address=shared_physical;
	return 0;
}

/* Host bridges with an ECAM window; the AML holds their devices, these feed MCFG. */
static int describe_pcie_roots(const acpi_dt_context*context,acpi_description_builder*builder){
	for(size_t i=0;i<context->pcie.count;i++){
		const acpi_dt_pcie_bridge*bridge=&context->pcie.entries[i];
		if(!bridge->ecam)continue;
		acpi_object_description object={.kind=ACPI_OBJECT_PCI_ROOT,.uid=bridge->segment};
		if(!dsdt_device_name(object.name,"PCI","PC",bridge->segment))continue;
		object.pci_root.segment=(uint16_t)bridge->segment;
		object.pci_root.first_bus=(uint8_t)bridge->first_bus;
		object.pci_root.last_bus=(uint8_t)bridge->last_bus;
		object.pci_root.ecam=bridge->ecam+((uint64_t)bridge->first_bus<<20);
		object.pci_root.size=((uint64_t)bridge->last_bus-bridge->first_bus+1)<<20;
		object.pci_root.coherent=bridge->coherent;
		object.pci_root.described=true;
		bool adopted;
		int error=acpi_description_adopt_pci_root(builder,&object,&adopted);
		if(error)return error;
		/* The raw AML above already declares this bridge and its windows. */
		if(adopted)continue;
		acpi_object_token token;
		error=acpi_description_add(builder,&object,&token);
		/* A host driver that describes its own bridge already feeds MCFG. */
		if(error==EEXIST||error==EADDRINUSE)continue;
		if(error)return error;
	}
	return 0;
}

static int add_table(acpi_description_builder*builder,acpi_dt_context*context,int(*build)(acpi_dt_context*,acpi_dt_table*)){
	acpi_dt_table table={0};
	int error=build(context,&table);
	if(error)return error==ENODEV?0:error;
	acpi_object_description object={.kind=ACPI_OBJECT_TABLE};
	memcpy(object.table.signature,table.signature,4);
	object.table.revision=table.revision;
	object.table.data=table.data;
	object.table.size=table.size;
	acpi_object_token token;
	error=acpi_description_add(builder,&object,&token);
	free(table.data);
	return error;
}

static int collect(const acpi_description_context*description,acpi_description_builder*builder){
	acpi_dt_services services={
		.reserve_page=reserve_page,
		.pcie_bridges=pcie_bridges,
		.absent=node_absent,
	};
	acpi_dt_context context;
	if(description->view!=ACPI_RESOURCE_VIEW_PHYSICAL||!fdt_virt_address)return 0;
	mutex_lock_uninterruptible(&provider_lock);
	int error=acpi_dt_services_init(&services);
	if(!error)error=acpi_dt_context_create(&context,fdt_virt_address,&services);
	if(error){
		mutex_unlock(&provider_lock);
		return error==ENOENT?0:error;
	}
	acpi_dt_run_drivers(&context);
	error=context.devices.error;
	if(!error&&context.devices.size){
		acpi_object_description object={.kind=ACPI_OBJECT_AML};
		object.aml.data=context.devices.data;
		object.aml.size=context.devices.size;
		object.aml.processors=context.topology.core_count!=0;
		acpi_object_token token;
		error=acpi_description_add(builder,&object,&token);
		if(!error)error=describe_pcie_roots(&context,builder);
	}
	if(!error)error=add_table(builder,&context,acpi_dt_build_iort);
	if(!error)error=add_table(builder,&context,acpi_dt_build_pptt);
	if(!error)error=add_table(builder,&context,acpi_dt_build_dbg2);
	if(!error)error=add_table(builder,&context,acpi_dt_build_csrt);
	if(!error)error=acpi_dt_collect_objects(&context,builder,ACPI_OBJECT_UART);
	if(!error)error=acpi_dt_collect_objects(&context,builder,ACPI_OBJECT_TIMER_BLOCK);
	acpi_dt_context_destroy(&context);
	mutex_unlock(&provider_lock);
	return error;
}

static void provider_initialize(void){
	mutex_init(&provider_lock,"acpi-dt");
}
KERNEL_CONSTRUCTOR(provider_initialize);

static const acpi_driver_description provider_description={
	.source=ACPI_DESCRIPTION_PLATFORM,
	.driver_id="device-tree",
	.collect=collect,
	.order=10,
};
INITDATA(provider_description,INITDATA_ACPI_DESCRIPTION,&provider_description);
