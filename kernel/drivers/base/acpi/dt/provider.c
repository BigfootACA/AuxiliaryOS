/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Independent description provider for what only the device tree knows:
 * SoC devices in \_SB, IORT, PPTT, DBG2 and CSRT, the GENI console and the
 * memory-mapped timer. It reads the boot tree, never probes hardware, and
 * describes devices whether or not a driver bound them.
 */

#define TAG "acpi-dt"
#include"acpi-dt.h"
#include"../description-private.h"
#include<kernel/core/driver.h>
#include<kernel/core/kexec.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/qcom/llcc.h>
#include<kernel/soc/qcom/smem.h>
#include<kernel/soc/qcom/spmi-pmic-arb.h>
#include<kernel/task/sync.h>
#include<stdlib.h>

#define SMEM_HOST_ANY UINT32_MAX
#define SMEM_HW_SW_BUILD_ID 137
#define SOCINFO_VERSION_OFFSET 8

static mutex provider_lock;
static void*shared_page;
static uint64_t shared_physical;

static int socinfo_address(void*context,uint64_t*address){
	(void)context;
	size_t size=0;
	void*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo)return ENOENT;
	*address=qcom_smem_virt_to_phys(socinfo);
	return *address?0:ENOENT;
}

static int chip_version(void*context,uint32_t*version){
	(void)context;
	size_t size=0;
	const uint8_t*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo||size<SOCINFO_VERSION_OFFSET+sizeof(*version))return ENOENT;
	memcpy(version,socinfo+SOCINFO_VERSION_OFFSET,sizeof(*version));
	return 0;
}

/* socinfo v0.12 added the chip family after the PMIC array offset. */
#define SOCINFO_FORMAT_FAMILY 12U
#define SOCINFO_FAMILY_OFFSET 108

static int chip_family(void*context,uint32_t*family){
	(void)context;
	size_t size=0;
	uint32_t format;
	const uint8_t*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo||size<SOCINFO_FAMILY_OFFSET+sizeof(*family))return ENOENT;
	memcpy(&format,socinfo,sizeof(format));
	if(format<SOCINFO_FORMAT_FAMILY)return ENOENT;
	memcpy(family,socinfo+SOCINFO_FAMILY_OFFSET,sizeof(*family));
	return 0;
}

/*
 * The boot device XBL records in the shared IMEM cookie. Firmware copies it
 * into SharedImemBootCfgVal, a boot-services-only variable gone by now.
 */
#define SHARED_IMEM_SM8750 UINT64_C(0x14680000)
#define SHARED_IMEM_MAGIC 0xC1F8DB40U
#define SHARED_IMEM_VERSION 4U
#define SHARED_IMEM_VERSION_OFFSET 4
#define SHARED_IMEM_BOOT_DEVICE_OFFSET 80

static int boot_device(void*context,uint32_t*flash){
	(void)context;
	if(fdt_node_check_compatible(fdt_virt_address,0,"qcom,sm8750"))return ENOENT;
	uintn_t virt=mm_map_kernel_phy_mem(SHARED_IMEM_SM8750,PAGE_SIZE,MEM_MMIO,(memory_map_flags){.num=MEM_FLAG_RO});
	if(!virt)return ENOMEM;
	const volatile uint32_t*cookie=(const volatile uint32_t*)virt;
	int error=ENOENT;
	if(cookie[0]==SHARED_IMEM_MAGIC&&cookie[SHARED_IMEM_VERSION_OFFSET/4]>=SHARED_IMEM_VERSION){
		*flash=cookie[SHARED_IMEM_BOOT_DEVICE_OFFSET/4];
		error=0;
	}
	mm_unmap_virt(virt,PAGE_SIZE);
	return error;
}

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

/*
 * Root bridges as the PCIe controller drivers configured them, in tree
 * order: what the firmware PCIe protocol answers on a UEFI boot.
 */
static int system_cache(void*context,uint64_t*bytes,unsigned*ways){
	(void)context;
	return qcom_llcc_system_cache(bytes,ways);
}

/* The driver bound to the node found nothing there; see driver_call_probe(). */
static bool node_absent(void*context,int node){
	device*dev=device_find_by_node(fdt_virt_address,node);
	(void)context;
	return dev&&dev->absent;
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

static int spmi_arbiter(void*context,uint64_t core,uint32_t*version,uint32_t*features){
	(void)context;
	return qcom_spmi_pmic_arb_identity(core,version,features);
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

static uint32_t timer_flags(uint32_t flags){
	uint32_t out=0;
	if(flags&(ACPI_DT_IRQ_EDGE_RISING|ACPI_DT_IRQ_EDGE_FALLING))out|=ACPI_TIMER_INTERRUPT_EDGE;
	if(flags&(ACPI_DT_IRQ_LEVEL_LOW|ACPI_DT_IRQ_EDGE_FALLING))out|=ACPI_TIMER_INTERRUPT_LOW;
	return out;
}

/* A wake-up timer for CPUs whose own timer stops in deep idle. */
static int describe_timer_blocks(const void*fdt,acpi_description_builder*builder){
	uint32_t index=0;
	for(int node=acpi_dt_find_compatible(fdt,"arm,armv7-timer-mem");node>=0;node=acpi_dt_next_compatible(fdt,node,"arm,armv7-timer-mem")){
		acpi_object_description object={.kind=ACPI_OBJECT_TIMER_BLOCK,.uid=index};
		int frame;
		if(!acpi_dt_is_enabled(fdt,node)||acpi_dt_get_reg(fdt,node,0,&object.timer_block.control,NULL))continue;
		fdt_for_each_subnode(frame,fdt,node){
			acpi_timer_frame*out=object.timer_block.frames+object.timer_block.count;
			uint64_t number;
			uint32_t flags;
			if(object.timer_block.count==ACPI_TIMER_BLOCK_FRAMES)break;
			if(!acpi_dt_is_enabled(fdt,frame)||acpi_dt_get_integer(fdt,frame,"frame-number",&number))continue;
			if(acpi_dt_get_reg(fdt,frame,0,&out->base,NULL)||acpi_dt_get_interrupt(fdt,frame,0,&out->gsi,&flags))continue;
			out->number=(uint8_t)number;
			out->flags=timer_flags(flags);
			if(acpi_dt_get_reg(fdt,frame,1,&out->el0_base,NULL))out->el0_base=UINT64_MAX;
			if(!acpi_dt_get_interrupt(fdt,frame,1,&out->virtual_gsi,&flags))out->virtual_flags=timer_flags(flags);
			out->always_on=true;
			object.timer_block.count++;
		}
		if(!object.timer_block.count)continue;
		acpi_object_token token;
		int error=acpi_description_add(builder,&object,&token);
		if(error)return error;
		index++;
	}
	return 0;
}

/*
 * Qualcomm's AcpiTablesDxe marks the generic timer always-on and publishes no
 * GT Block: Windows idles through the PEP, never through a memory-mapped timer.
 */
static int qualcomm_timer(acpi_description_builder*builder){
	acpi_object_description object;
	acpi_object_token token;
	int error=acpi_description_find(builder,ACPI_OBJECT_TIMER,0,&token);
	if(error)return error==ENOENT?0:error;
	if((error=acpi_description_get(builder,token,&object)))return error;
	for(unsigned i=0;i<ACPI_TIMER_INDEX_COUNT;i++)if(object.timer.gsi[i])object.timer.flags[i]|=ACPI_TIMER_ALWAYS_ON;
	return acpi_description_put(builder,token,&object);
}

static int describe_console(acpi_dt_context*context,acpi_description_builder*builder){
	acpi_dt_line line;
	if(!context->has_console||!context->console.has_interrupt)return 0;
	acpi_object_description object={.kind=ACPI_OBJECT_UART,.uid=0,.name="UARD"};
	object.uart.type=ACPI_SERIAL_GENI;
	object.uart.width=ACPI_SERIAL_32BIT;
	object.uart.base=context->console.base;
	object.uart.size=context->console.size;
	object.uart.gsi=context->console.gsi;
	object.uart.console=true;
	if(acpi_dt_parse_line(context->console.options,&line))object.uart.baud=line.baud;
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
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
		acpi_object_token token;
		int error=acpi_description_add(builder,&object,&token);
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
	static const acpi_dt_services services={
		.socinfo=socinfo_address,
		.chip_version=chip_version,
		.chip_family=chip_family,
		.boot_device=boot_device,
		.spmi_arbiter=spmi_arbiter,
		.reserve_page=reserve_page,
		.pcie_bridges=pcie_bridges,
		.system_cache=system_cache,
		.absent=node_absent,
	};
	acpi_dt_context context;
	if(description->view!=ACPI_RESOURCE_VIEW_PHYSICAL||!fdt_virt_address)return 0;
	mutex_lock_uninterruptible(&provider_lock);
	int error=acpi_dt_context_create(&context,fdt_virt_address,&services);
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
	if(!error)error=describe_console(&context,builder);
	if(!error&&acpi_dt_compatible_contains(fdt_virt_address,0,"qcom,"))error=qualcomm_timer(builder);
	else if(!error)error=describe_timer_blocks(fdt_virt_address,builder);
	acpi_dt_context_destroy(&context);
	mutex_unlock(&provider_lock);
	return error;
}

static void provider_initialize(void){
	mutex_init(&provider_lock,"acpi-dt");
}
KERNEL_CONSTRUCTOR(provider_initialize);

static const acpi_driver_description provider_description={.source=ACPI_DESCRIPTION_PLATFORM,.collect=collect};
INITDATA(provider_description,INITDATA_ACPI_DESCRIPTION,&provider_description);
