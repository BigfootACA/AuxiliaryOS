/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-arm-test"
#include<libfdt.h>
#include<kernel/core/of.h>
#include"acpi-generation-selftest/test-private.h"
#include"../../drivers/base/acpi/description-private.h"
#include"../../drivers/serial/pl01x-private.h"
#include"../../firmware/acpi/arm/table-layouts.h"
#include<kernel/firmware/acpi-generate.h>
#include<kernel/core/of-irq-spec.h>
#include<kernel/core/sections.h>
#include<kernel/core/device-snapshot.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int add(acpi_description_builder*builder,acpi_object_description object){
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static acpi_description_builder *fixture(bool version3, bool msi_frame, bool per_cpu)
{
	const acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=7,.major=6,.minor=6};
	acpi_description_builder*builder=acpi_description_create(&context);
	if(!builder)return NULL;
	int error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_GIC,
		.gic={.version=version3?ACPI_GIC_V3:ACPI_GIC_V2,.distributor=0x8000000,.distributor_size=0x10000,
			.cpu_interface=0x8010000,.cpu_interface_size=0x10000,.redistributor=0x80a0000,.redistributor_size=0x100000},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_FIRMWARE,.firmware={.psci=ACPI_PSCI_HVC}});
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_TIMER,
		.timer={.gsi={29,30,27,26},.flags={ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON}},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_CPU,.uid=0,.name="C000",.cpu={.mpidr=0,.enabled=true}});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_CPU,.uid=1,.name="C001",.cpu={.mpidr=1,.enabled=false}});
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_UART,.name="COM0",
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x9000000,.size=0x1000,.gsi=33,.baud=115200,.console=true},
	});
	acpi_object_token root;
	if(!error)error=acpi_description_add(builder,&(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_ROOT,.name="PCI0",
		.pci_root={.ecam=0x4010000000ULL,.size=0x10000000,.segment=0,.first_bus=0,.last_bus=255,.coherent=true},
	},&root);
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_WINDOW,.pci_window={.parent=root,.type=ACPI_PCI_MEMORY,.bus=0x10000000,.cpu=0x10000000,.size=0x10000000},
	});
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_WINDOW,.pci_window={.parent=root,.type=ACPI_PCI_IO,.bus=0,.cpu=0x3eff0000,.size=0x10000},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_PCI_ROUTE,.pci_route={.parent=root,.slot=1,.pin=0,.gsi=35}});
	if (!error && msi_frame)
		error = add(builder, (acpi_object_description) {
			.kind = ACPI_OBJECT_GIC_MSI,
			.uid = 80,
			.gic_msi = {
				.base = 0x8020000,
				.size = 0x1000,
				.first = 80,
				.count = 64,
			},
		});
	/* Per-CPU redistributors, PMU PPI and VGIC maintenance with SoC identity. */
	for (unsigned i = 0; !error && per_cpu && i < 2; i++) {
		error = add(builder, (acpi_object_description) {
			.kind = ACPI_OBJECT_GIC_REDIST, .uid = i,
			.gic_redist = { .base = 0x80a0000 + i * 0x40000 },
		});
		if (!error)
			error = add(builder, (acpi_object_description) {
				.kind = ACPI_OBJECT_PMU, .uid = i,
				.pmu = { .gsi = 23 },
			});
	}
	if (!error && per_cpu)
		error = add(builder, (acpi_object_description) {
			.kind = ACPI_OBJECT_MACHINE,
			.machine = {
				.oem_id = { 'Q', 'C', 'O', 'M', ' ', ' ' },
				.oem_table_id = { 'S', 'M', '8', '7', '5', '0', ' ', ' ' },
			},
		});
	if(!error)error=acpi_description_seal(builder);
	if(error){
		acpi_description_destroy(builder);
		errno=error;
		return NULL;
	}
	return builder;
}

static void*find_table(acpi_region*regions,const char signature[4]){
	if(!memcmp(signature,"DSDT",4)){
		acpi_arm_fadt*fadt=find_table(regions,"FACP");
		if(!fadt)return NULL;
		uint64_t base=regions[ACPI_REGION_RECLAIM].physical,address=fadt->x_dsdt;
		acpi_header header;
		if(acpi_test_read_regions(regions,address,&header,sizeof(header)))return NULL;
		if(address<base||address-base>regions[ACPI_REGION_RECLAIM].size)return NULL;
		if(header.length>regions[ACPI_REGION_RECLAIM].size-(address-base))return NULL;
		return (uint8_t*)regions[ACPI_REGION_RECLAIM].data+(address-base);
	}
	acpi_rsdp*rsdp=regions[ACPI_REGION_RECLAIM].data;
	acpi_header xsdt;
	if(acpi_test_read_regions(regions,rsdp->xsdt,&xsdt,sizeof(xsdt)))return NULL;
	if(xsdt.length<sizeof(xsdt)||(xsdt.length-sizeof(xsdt))%8)return NULL;
	for(size_t i=0;i<(xsdt.length-sizeof(xsdt))/8;i++){
		uint64_t address;
		acpi_header header;
		if(acpi_test_read_regions(regions,rsdp->xsdt+sizeof(xsdt)+i*8,&address,sizeof(address)))return NULL;
		if(acpi_test_read_regions(regions,address,&header,sizeof(header)))return NULL;
		if(memcmp(header.signature,signature,4))continue;
		uint64_t base=regions[ACPI_REGION_RECLAIM].physical;
		if(address<base||address-base>regions[ACPI_REGION_RECLAIM].size)return NULL;
		if(header.length>regions[ACPI_REGION_RECLAIM].size-(address-base))return NULL;
		return (uint8_t*)regions[ACPI_REGION_RECLAIM].data+(address-base);
	}
	return NULL;
}

static void generated_tests(bool version3, bool msi_frame, bool per_cpu)
{
	acpi_description_builder *builder = fixture(version3, msi_frame, per_cpu);

	check(builder!=NULL,"assemble a sealed typed ARM platform fixture");
	if(!builder)return;
	acpi_snapshot*snapshot=acpi_arm_generate(builder);
	check(snapshot!=NULL,"generate a complete ARM ACPI set");
	acpi_description_destroy(builder);
	if(!snapshot)return;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	regions[ACPI_REGION_RECLAIM]=(acpi_region){.size=acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM),.physical=0x60000000};
	regions[ACPI_REGION_RECLAIM].data=malloc(regions[ACPI_REGION_RECLAIM].size);
	check(regions[ACPI_REGION_RECLAIM].data!=NULL,"allocate independent generated ACPI table storage");
	if(!regions[ACPI_REGION_RECLAIM].data)goto done;
	check(!acpi_snapshot_size(snapshot,ACPI_REGION_NVS),"hardware-reduced ARM does not invent FACS storage");
	check(!acpi_snapshot_materialize(snapshot,regions),"materialize the independently generated platform snapshot");
	check(!acpi_source_walk(regions[ACPI_REGION_RECLAIM].physical,acpi_test_read_regions,NULL,regions),"all generated physical references and checksums validate");
	acpi_arm_fadt*fadt=find_table(regions,"FACP");
	check(fadt&&fadt->header.length==sizeof(*fadt)&&fadt->arm_boot_arch==3&&(fadt->flags&(1U<<20)),"FADT declares hardware-reduced ARM with actual HVC PSCI");
	acpi_arm_gtdt*gtdt=find_table(regions,"GTDT");
	check(gtdt&&gtdt->timers[ACPI_TIMER_VIRTUAL].gsi==27&&gtdt->read_base==UINT64_MAX,"GTDT retains actual virtual PPI and system-register counter semantics");
	acpi_arm_spcr*spcr=find_table(regions,"SPCR");
	check(spcr&&spcr->base.address==0x9000000&&spcr->gsi==33&&spcr->baud==7,"SPCR describes console MMIO, GSI and baud");
	acpi_header*mcfg=find_table(regions,"MCFG");
	acpi_mcfg_entry*entry=mcfg?(void*)((uint8_t*)mcfg+sizeof(*mcfg)+8):NULL;
	check(entry&&entry->base==0x4010000000ULL&&entry->last_bus==255,"MCFG describes the real ECAM bus range");
	acpi_header*madt=find_table(regions,"APIC");
	check(madt!=NULL,"provide a MADT");
	unsigned cpus=0,msi=0,redists=0;
	if(madt)for(size_t at=sizeof(*madt)+8;at<madt->length;){
		uint8_t*record=(uint8_t*)madt+at;
		if(record[1]<2||record[1]>madt->length-at){
			check(false,"bound every MADT subtable record");
			break;
		}
		if(record[0]==ACPI_MADT_GICC){
			acpi_arm_gicc*cpu=(void*)record;
			check(cpu->uid==cpus&&cpu->mpidr==cpus&&cpu->flags==(cpus?8U:1U),"MADT preserves CPU UID, MPIDR and enabled/online-capable state");
			check(cpu->gicr == (per_cpu ? 0x80a0000 + cpus * 0x40000 : 0) &&
			      cpu->performance_gsi == (per_cpu ? 23U : 0U),
			      "MADT GICC carries its own redistributor and PMU GSI");
			cpus++;
		} else if (record[0] == ACPI_MADT_MSI_FRAME) {
			acpi_arm_msi_frame *frame = (void *)record;

			check(frame->length == sizeof(*frame) &&
			      frame->id == 80 && frame->base == 0x8020000,
			      "MADT retains MSI frame identity and doorbell base");
			check(frame->flags == 1 && frame->first == 80 &&
			      frame->count == 64,
			      "MADT overrides MSI_TYPER with the declared SPI range");
			msi++;
		} else if (record[0] == ACPI_MADT_GICR) {
			redists++;
		}
		at+=record[1];
	}
	check(madt && !memcmp(madt->oem_id, per_cpu ? "QCOM  " : "AUXOS ", 6) &&
	      !memcmp(madt->oem_table_id, per_cpu ? "SM8750  " : "AUXOS   ", 8),
	      "table headers carry the machine identity");
	check(cpus == 2 && msi == (msi_frame ? 1U : 0U) &&
	      redists == (version3 && !per_cpu ? 1U : 0U),
	      "emit the selected GIC's CPU, MSI and redistributor records");
	acpi_header*dsdt=find_table(regions,"DSDT");
	check(dsdt&&dsdt->length>sizeof(*dsdt),"build a structured CPU/UART/PCI namespace");
	if(dsdt&&!version3)acpi_test_export_aml(dsdt,dsdt->length);
done:
	free(regions[ACPI_REGION_RECLAIM].data);
	acpi_snapshot_unref(snapshot);
}

static bool uart_irq_flags(const acpi_header*dsdt,uint32_t gsi,uint8_t*flags){
	const uint8_t*bytes=(const void*)dsdt;
	for(size_t i=0;i+4<=dsdt->length;i++)if(!memcmp(bytes+i,"_CRS",4)){
		for(size_t j=i+4;j+9<=dsdt->length;j++)if(
			bytes[j]==0x89&&bytes[j+1]==6&&!bytes[j+2]&&
			bytes[j+5]==(gsi&0xff)&&bytes[j+6]==((gsi>>8)&0xff)&&
			bytes[j+7]==((gsi>>16)&0xff)&&bytes[j+8]==((gsi>>24)&0xff)
		){
			*flags=bytes[j+3];
			return true;
		}
		return false;
	}
	return false;
}
static acpi_description_builder*ecam_fixture(uint8_t first_bus,uint8_t last_bus,uint64_t base,uint64_t size){
	const acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=8,.major=6,.minor=6};
	acpi_description_builder*builder=acpi_description_create(&context);
	if(!builder)return NULL;
	int error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_GIC,
		.gic={.version=ACPI_GIC_V3,.distributor=0x8000000,.distributor_size=0x10000,
			.redistributor=0x80a0000,.redistributor_size=0x100000},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_FIRMWARE,.firmware={.psci=ACPI_PSCI_HVC}});
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_TIMER,
		.timer={.gsi={29,30,27,26},.flags={ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON}},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_CPU,.uid=0,.name="C000",.cpu={.mpidr=0,.enabled=true}});
	acpi_object_token root;
	if(!error)error=acpi_description_add(builder,&(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_ROOT,.name="PCI0",
		.pci_root={.ecam=base+((uint64_t)first_bus<<20),.size=size,.segment=0,.first_bus=first_bus,.last_bus=last_bus,.coherent=true},
	},&root);
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_WINDOW,.pci_window={.parent=root,.type=ACPI_PCI_MEMORY,.bus=0x10000000,.cpu=0x10000000,.size=0x10000},
	});
	if(!error)error=acpi_description_seal(builder);
	if(error){
		acpi_description_destroy(builder);
		EPRET(error);
		return NULL;
	}
	return builder;
}

static void ecam_tests(void){
	acpi_description_builder*builder=ecam_fixture(1,1,UINT64_C(0x10000),UINT64_C(0x100000));
	check(builder!=NULL,"accept a page-aligned ECAM whose first bus is non-zero");
	if(builder){
		acpi_snapshot*snapshot=acpi_arm_generate(builder);
		check(snapshot!=NULL,"generate a table set for the page-aligned ECAM");
		acpi_description_destroy(builder);
		if(snapshot){
			acpi_region regions[ACPI_REGION_COUNT]={0};
			check(!acpi_test_materialize(snapshot,0x63000000,regions),"materialize the page-aligned ECAM table set");
			acpi_header*mcfg=find_table(regions,"MCFG");
			acpi_mcfg_entry*entry=mcfg?(void*)((uint8_t*)mcfg+sizeof(*mcfg)+8):NULL;
			check(entry&&entry->base==UINT64_C(0x10000)&&entry->first_bus==1&&entry->last_bus==1,
				"the generated MCFG keeps the 0x10000 base and non-zero first bus");
			free(regions[ACPI_REGION_RECLAIM].data);
			free(regions[ACPI_REGION_NVS].data);
			acpi_snapshot_unref(snapshot);
		}
	}
}

static bool bytes_contain(const void*data,size_t size,const char*text){
	size_t length=strlen(text);
	if(length>size)return false;
	for(size_t i=0;i+length<=size;i++){
		if(!memcmp((const uint8_t*)data+i,text,length))return true;
	}
	return false;
}

/* A platform policy that names the UID of the serial port it prefers. */
static bool select_high_console(const struct acpi_object_description*candidate,void*context){
	return candidate->uid==*(const uint32_t*)context;
}

static acpi_description_builder*console_fixture(const acpi_description_context*context){
	acpi_description_builder*builder=acpi_description_create(context);
	if(!builder)return NULL;
	int error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_GIC,
		.gic={.version=ACPI_GIC_V3,.distributor=0x8000000,.distributor_size=0x10000,
			.cpu_interface=0x8010000,.cpu_interface_size=0x10000,.redistributor=0x80a0000,.redistributor_size=0x100000},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_FIRMWARE,.firmware={.psci=ACPI_PSCI_HVC}});
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_TIMER,
		.timer={.gsi={29,30,27,26},.flags={ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON}},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_CPU,.uid=0,.name="C000",.cpu={.mpidr=0,.enabled=true}});
	/* Two serial ports claim the console. */
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_UART,.uid=0,.name="COM0",
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x9000000,.size=0x1000,.gsi=33,.baud=115200,.console=true},
	});
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_UART,.uid=3,.name="COM1",
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x9010000,.size=0x1000,.gsi=34,.baud=115200,.console=true},
	});
	if(!error)error=acpi_description_seal(builder);
	if(error){
		acpi_description_destroy(builder);
		errno=error;
		return NULL;
	}
	return builder;
}

static acpi_arm_spcr*console_spcr(acpi_snapshot*snapshot,uint64_t physical,acpi_region*regions){
	if(acpi_test_materialize(snapshot,physical,regions))return NULL;
	return find_table(regions,"SPCR");
}

static void console_tests(void){
	acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=9,.major=6,.minor=6};
	acpi_description_builder*builder=console_fixture(&context);
	check(builder!=NULL,"assemble a fixture with several console serial ports");
	if(!builder)return;
	acpi_snapshot*snapshot=acpi_arm_generate(builder);
	acpi_description_destroy(builder);
	check(snapshot!=NULL,"generate a table set for several serial ports");
	if(!snapshot)return;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	acpi_arm_spcr*spcr=console_spcr(snapshot,0x61000000,regions);
	check(spcr&&spcr->base.address==0x9000000&&spcr->gsi==33,"SPCR describes the lowest UID console without a policy");
	acpi_header*dsdt=find_table(regions,"DSDT");
	check(dsdt&&bytes_contain(dsdt,dsdt->length,"COM0")&&bytes_contain(dsdt,dsdt->length,"COM1"),"the DSDT describes every serial port");
	free(regions[ACPI_REGION_RECLAIM].data);
	free(regions[ACPI_REGION_NVS].data);
	acpi_snapshot_unref(snapshot);
	/* A platform policy selects another console among the candidates. */
	uint32_t preferred=3;
	context.select_console=select_high_console;
	context.policy=&preferred;
	builder=console_fixture(&context);
	check(builder!=NULL,"assemble a fixture with a console policy");
	if(!builder)return;
	snapshot=acpi_arm_generate(builder);
	acpi_description_destroy(builder);
	check(snapshot!=NULL,"generate a table set with a console policy");
	if(!snapshot)return;
	memset(regions,0,sizeof(regions));
	spcr=console_spcr(snapshot,0x62000000,regions);
	check(spcr&&spcr->base.address==0x9010000&&spcr->gsi==34,"the platform policy selects the console for SPCR");
	free(regions[ACPI_REGION_RECLAIM].data);
	free(regions[ACPI_REGION_NVS].data);
	acpi_snapshot_unref(snapshot);
}

static void guest_view_tests(void){
	acpi_description_builder*builder=fixture(true,true,false);
	check(builder!=NULL,"assemble a platform fixture for the guest view");
	if(!builder)return;
	acpi_snapshot*snapshot=acpi_arm_generate(builder);
	acpi_description_destroy(builder);
	check(snapshot!=NULL,"generate a table set for the guest view");
	if(!snapshot)return;
	unsigned failures=acpi_test_walk_tables(snapshot,0x63000000,check);
	check(!failures,"the generated table set reads like a guest table set");
	acpi_snapshot_unref(snapshot);
}

/* Counts the failures of a walk without marking the self test as failed. */
static unsigned walk_failures;

static void walk_count(bool success,const char*description){
	(void)description;
	if(!success)walk_failures++;
}

static void fix_checksum(uint8_t*bytes,size_t size){
	uint8_t sum=0;
	for(size_t i=0;i+1<size;i++)sum+=bytes[i];
	bytes[size-1]=(uint8_t)(0-sum);
}

/*
 * A table set that a guest cannot read completely must never walk
 * successfully: a missing 64-bit root table, a root table that does not fit
 * its region and a corrupted table inside the root table all fail.
 */
static void walker_failure_tests(void){
	acpi_description_builder*builder=fixture(true,true,false);
	check(builder!=NULL,"assemble a platform fixture for the walker failures");
	if(!builder)return;
	acpi_snapshot*snapshot=acpi_arm_generate(builder);
	acpi_description_destroy(builder);
	check(snapshot!=NULL,"generate a table set for the walker failures");
	if(!snapshot)return;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	int error=acpi_test_materialize(snapshot,0x64000000,regions);
	check(!error,"materialize the table set for the walker failures");
	if(error){
		acpi_snapshot_unref(snapshot);
		return;
	}
	const acpi_region*region=&regions[ACPI_REGION_RECLAIM];
	uint8_t*base=region->data;
	walk_failures=0;
	acpi_test_walk_regions(region,walk_count);
	check(!walk_failures,"the complete table set walks without a failure");
	/* A table set that publishes only the 32-bit root table is incomplete. */
	acpi_rsdp*rsdp=(void*)base;
	uint64_t xsdt=rsdp->xsdt;
	rsdp->xsdt=0;
	fix_checksum((uint8_t*)rsdp,20);
	walk_failures=0;
	acpi_test_walk_regions(region,walk_count);
	check(walk_failures>0,"a table set without a 64-bit root table does not walk");
	rsdp->xsdt=xsdt;
	fix_checksum((uint8_t*)rsdp,20);
	/* A root table that reaches past its region is incomplete. */
	acpi_header*root=(void*)(base+(xsdt-region->physical));
	uint32_t length=root->length;
	root->length=(uint32_t)(region->size+0x1000);
	walk_failures=0;
	acpi_test_walk_regions(region,walk_count);
	check(walk_failures>0,"a root table that does not fit its region does not walk");
	root->length=length;
	fix_checksum((uint8_t*)root,length);
	/* A corrupted table inside the root table is incomplete. */
	size_t entries=(length-sizeof(*root))/8;
	uint8_t corrupted=0;
	for(size_t i=0;i<entries;i++){
		uint64_t address=0;
		memcpy(&address,(const uint8_t*)root+sizeof(*root)+i*8,sizeof(address));
		if(address<region->physical||address-region->physical>region->size-sizeof(acpi_header))continue;
		acpi_header*table=(void*)(base+(address-region->physical));
		if(table->length<sizeof(*table)||table->length>region->size-(address-region->physical))continue;
		corrupted=table->length-1;
		((uint8_t*)table)[corrupted]^=0xff;
		break;
	}
	check(corrupted>0,"find a table inside the root table to corrupt");
	walk_failures=0;
	acpi_test_walk_regions(region,walk_count);
	check(walk_failures>0,"a corrupted table inside the root table does not walk");
	free(regions[ACPI_REGION_RECLAIM].data);
	free(regions[ACPI_REGION_NVS].data);
	acpi_snapshot_unref(snapshot);
}

static void rollback_tests(void){
	uint64_t generation=0;
	acpi_snapshot*original=acpi_snapshot_get(&generation);
	/* A generation that cannot complete must not drop the published tables. */
	const acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=8,.major=6,.minor=6};
	acpi_description_builder*broken=acpi_description_create(&context);
	check(broken!=NULL,"assemble an incomplete platform fixture");
	if(broken){
		check(!acpi_description_seal(broken),"seal an incomplete platform fixture");
		check(acpi_publish_generated(broken)==ENODEV,"refuse to publish an incomplete table set");
		acpi_description_destroy(broken);
	}
	uint64_t kept_generation=0;
	acpi_snapshot*kept=acpi_snapshot_get(&kept_generation);
	if(!original){
		check(!kept,"a failed rebuild publishes no table set");
		acpi_snapshot_unref(kept);
		return;
	}
	check(kept==original&&kept_generation==generation,"a failed rebuild keeps the last complete table set");
	acpi_snapshot_unref(kept);
	/* A complete rebuild replaces the published set. */
	acpi_description_builder*builder=fixture(true,true,false);
	check(builder!=NULL,"assemble a complete platform fixture");
	if(builder){
		check(!acpi_publish_generated(builder),"publish a rebuilt table set");
		acpi_description_destroy(builder);
	}
	uint64_t published_generation=0;
	acpi_snapshot*published=acpi_snapshot_get(&published_generation);
	check(published&&published!=original&&published_generation!=generation,"a rebuilt set replaces the published tables");
	/* Restore the tables the platform published at boot. */
	check(!acpi_snapshot_publish(original),"restore the published table set");
	acpi_snapshot_unref(published);
	acpi_snapshot_unref(original);
}

static void parser_tests(void){
	irq_domain*domain=irq_get_primary_domain();
	if(!domain)return;
	unsigned mappings=domain->map_count;
	int node=of_node_offset_by_compatible(fdt_address,-1,"arm,pl011");
	if(node<0)return;
	of_node source={.fdt=&fdt_address,.node=node};
	irq_fwspec spec={0};
	check(!of_irq_parse_spec(&source,0,&spec)&&spec.node==domain->node,"parse actual UART firmware interrupt spec without a mapping");
	check(of_irq_parse_spec(&source,INT_MAX,&spec)==ENOENT,"bound interrupt indexes before reading cells");
	check(domain->map_count==mappings,"read-only parsing never allocates or changes IRQ mappings");
}

/* A described device, used to separate the runtime views and to check that a
 * removal waits for the description pins. */
typedef struct runtime_device_state{
	unsigned descriptions;
}runtime_device_state;

static int runtime_device_probe(device*dev){
	return dev->data?0:EINVAL;
}

static int runtime_device_remove(device*dev){
	(void)dev;
	return 0;
}

static int runtime_device_describe(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	runtime_device_state*state=dev->data;
	(void)context;
	state->descriptions++;
	acpi_object_description object={
		.kind=ACPI_OBJECT_UART,.uid=9,.name="MOCK",
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x10200000,.size=0x1000,.gsi=36},
	};
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops runtime_device_acpi={.describe=runtime_device_describe};

static const driver runtime_device_driver={
	.id="acpi-runtime-device-selftest",
	.name="ACPI runtime separation test device",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(runtime_device_state),
	.probe=runtime_device_probe,
	.remove=runtime_device_remove,
	.acpi=&runtime_device_acpi,
};

static bool deny_device(const device*dev,void*context){
	(void)dev;(void)context;
	return false;
}

static bool own_device(const device*dev,void*context){
	return dev==context;
}

/* The tables every runtime needs, without the seal, so the runtime can
 * collect its own devices before the generation. */
static acpi_description_builder*runtime_fixture(const acpi_description_context*context){
	acpi_description_builder*builder=acpi_description_create(context);
	if(!builder)return NULL;
	int error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_GIC,
		.gic={.version=ACPI_GIC_V3,.distributor=0x8000000,.distributor_size=0x10000,
			.cpu_interface=0x8010000,.cpu_interface_size=0x10000,.redistributor=0x80a0000,.redistributor_size=0x100000},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_FIRMWARE,.firmware={.psci=ACPI_PSCI_HVC}});
	if(!error)error=add(builder,(acpi_object_description){
		.kind=ACPI_OBJECT_TIMER,
		.timer={.gsi={29,30,27,26},.flags={ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON,ACPI_TIMER_ALWAYS_ON}},
	});
	if(!error)error=add(builder,(acpi_object_description){.kind=ACPI_OBJECT_CPU,.uid=0,.name="C000",.cpu={.mpidr=0,.enabled=true}});
	if(error){
		acpi_description_destroy(builder);
		errno=error;
		return NULL;
	}
	return builder;
}

static uint64_t pl01x_reg_base(fdt tree,int node){
	int parent=fdt_parent_offset(tree,node),length=0;
	if(parent<0)return 0;
	int cells=fdt_address_cells(tree,parent);
	const fdt32_t*reg=fdt_getprop(tree,node,"reg",&length);
	if(!reg||(cells!=1&&cells!=2)||length<cells*(int)sizeof(*reg))return 0;
	if(cells==1)return fdt32_to_cpu(reg[0]);
	return (uint64_t)fdt32_to_cpu(reg[0])<<32|fdt32_to_cpu(reg[1]);
}

static void pl01x_trigger_case(uint32_t trigger,bool edge){
	int length=0;
	size_t tree_size=fdt_totalsize(fdt_address);
	fdt tree=zalloc(tree_size);
	bool allocated=tree&&tree_size;
	check(allocated,"copy the live PL011 device tree");
	if(!allocated){
		free(tree);
		return;
	}
	memcpy(tree,fdt_address,tree_size);
	int node=fdt_node_offset_by_compatible(tree,-1,"arm,pl011");
	const fdt32_t*interrupts=node>=0?fdt_getprop(tree,node,"interrupts",&length):NULL;
	fdt32_t saved[3],changed[3];
	acpi_description_builder*builder=NULL;
	device*dev=NULL;
	uint8_t*regs=NULL;
	uint32_t gsi=0;
	irq_type type=IRQ_TYPE_NONE;
	bool described=false,mapped=false;
	bool found=interrupts&&length==sizeof(saved);
	check(found,"find the PL011 DT interrupt cells");
	if(!found){
		free(tree);
		return;
	}
	memcpy(saved,interrupts,sizeof(saved));
	memcpy(changed,saved,sizeof(changed));
	changed[2]=cpu_to_fdt32(trigger);
	bool patched=!fdt_setprop_inplace(tree,node,"interrupts",changed,sizeof(changed));
	check(patched,"override the PL011 DT interrupt trigger");
	if(!patched){
		free(tree);
		return;
	}
	acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=9,.major=6,.minor=6};
	const driver*driver=driver_find_by_id("arm-pl01x");
	irq_domain*domain=irq_get_primary_domain();
	void*domain_fdt=domain?domain->fdt:NULL;
	dev=driver?device_create_by_driver(driver):NULL;
	context.device_allowed=own_device;
	context.policy=dev;
	builder=runtime_fixture(&context);
	regs=zalloc(0x1000);
	uint64_t base=pl01x_reg_base(tree,node);
	of_node source={.fdt=&tree,.node=node};
	bool registered=false;
	if(domain)domain->fdt=tree;
	mapped=driver&&builder&&dev&&regs&&base&&!acpi_driver_gsi(&source,0,&gsi,&type);
	check(mapped&&type==trigger,"map the PL011 DT interrupt to the primary domain");
	if(mapped){
		device_mem res={.base=(uintn_t)regs,.real=base,.length=0x1000};
		strlcpy(dev->id,"acpi-pl01x-selftest",sizeof(dev->id));
		dev->of=source;
		dev->res=&res;
		dev->features.early=true;
		struct pl01x_port*port=dev->data;
		*port=(struct pl01x_port){
			.base=(uintn_t)regs,.length=0x1000,.fifo_depth=32,.mem32=true,.pl011=true,
		};
		registered=!device_register(drv_system,dev);
		check(registered,"register the PL011 ACPI test device");
		if(registered){
			dev->status=DEVICE_STARTED;
			int error=acpi_description_collect_drivers(builder);
			if(error)log_error("PL01x %s description failed: %d",edge?"edge":"level",error);
			described=!error;
		}
		dev->res=NULL;
	}
	if(domain)domain->fdt=domain_fdt;
	if(registered){
		dev->status=DEVICE_STOPPED;
		check(!device_unregister(dev),"unregister the PL011 ACPI test device");
	}
	if(dev){
		free(dev->data);
		free(dev);
	}
	free(regs);
	free(tree);
	check(described,edge?"describe a DT edge-rising PL011":"describe a DT level-high PL011");
	if(!described||!builder){
		acpi_description_destroy(builder);
		return;
	}
	check(!acpi_description_seal(builder),"seal the PL011 description");
	acpi_snapshot*snapshot=acpi_arm_generate(builder);
	check(snapshot!=NULL,"generate the PL011 table set");
	acpi_description_destroy(builder);
	if(!snapshot)return;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	check(!acpi_test_materialize(snapshot,0x64000000+(edge?0:0x10000),regions),"materialize the PL011 table set");
	acpi_header*dsdt=find_table(regions,"DSDT");
	uint8_t flags=0;
	check(dsdt&&uart_irq_flags(dsdt,gsi,&flags),"find the generated PL011 interrupt descriptor");
	check(dsdt&&!!(flags&2)==edge,edge?"generate an edge-triggered PL011 interrupt":"generate a level-high PL011 interrupt");
	free(regions[ACPI_REGION_RECLAIM].data);
	free(regions[ACPI_REGION_NVS].data);
	acpi_snapshot_unref(snapshot);
}

static void pl01x_trigger_tests(void){
	pl01x_trigger_case(IRQ_TYPE_EDGE_RISING,true);
	pl01x_trigger_case(IRQ_TYPE_LEVEL_HIGH,false);
}

static void runtime_tests(void){
	device*dev=device_create_by_driver(&runtime_device_driver);
	check(dev!=NULL,"create a device with an ACPI description callback");
	if(!dev)return;
	strlcpy(dev->id,"acpi-runtime-device",sizeof(dev->id));
	bool registered=device_register(drv_system,dev)==0;
	check(registered,"publish the described device through the device registry");
	if(!registered)goto free_device;
	check(!driver_call_probe(dev),"start the described device driver");
	/* The runtime that owns the device describes it and publishes it. */
	acpi_description_context host={
		.view=ACPI_RESOURCE_VIEW_GUEST,
		.generation=11,
		.major=6,
		.minor=6,
		.device_allowed=own_device,
		.policy=dev,
	};
	acpi_description_builder*builder=runtime_fixture(&host);
	check(builder!=NULL,"assemble a host runtime transaction");
	if(builder){
		size_t base=acpi_description_count(builder);
		check(!acpi_description_collect_drivers(builder),"collect the host devices for the host runtime");
		check(acpi_description_count(builder)==base+1,"the host runtime describes the device");
		check(!acpi_description_seal(builder),"seal the host runtime transaction");
		acpi_snapshot*snapshot=acpi_arm_generate(builder);
		check(snapshot!=NULL,"generate the host runtime table set");
		if(snapshot){
			acpi_region regions[ACPI_REGION_COUNT]={0};
			check(!acpi_test_materialize(snapshot,0x64000000,regions),"materialize the host runtime table set");
			acpi_header*dsdt=find_table(regions,"DSDT");
			check(dsdt&&bytes_contain(dsdt,dsdt->length,"MOCK"),"the host table set describes the device");
			free(regions[ACPI_REGION_RECLAIM].data);
			free(regions[ACPI_REGION_NVS].data);
			acpi_snapshot_unref(snapshot);
		}
		acpi_description_destroy(builder);
	}
	/* Another runtime that does not own the device publishes it nowhere. */
	acpi_description_context customer={
		.view=ACPI_RESOURCE_VIEW_GUEST,
		.generation=11,
		.major=6,
		.minor=6,
		.device_allowed=deny_device,
	};
	builder=runtime_fixture(&customer);
	check(builder!=NULL,"assemble a customer runtime transaction");
	if(builder){
		size_t base=acpi_description_count(builder);
		check(!acpi_description_collect_drivers(builder),"collect the customer devices for the customer runtime");
		check(acpi_description_count(builder)==base,"the customer runtime does not describe the host device");
		check(!acpi_description_seal(builder),"seal the customer runtime transaction");
		acpi_snapshot*snapshot=acpi_arm_generate(builder);
		check(snapshot!=NULL,"generate the customer runtime table set");
		if(snapshot){
			acpi_region regions[ACPI_REGION_COUNT]={0};
			check(!acpi_test_materialize(snapshot,0x65000000,regions),"materialize the customer runtime table set");
			acpi_header*dsdt=find_table(regions,"DSDT");
			check(dsdt&&!bytes_contain(dsdt,dsdt->length,"MOCK"),"the customer table set does not reference the host device");
			free(regions[ACPI_REGION_RECLAIM].data);
			free(regions[ACPI_REGION_NVS].data);
			acpi_snapshot_unref(snapshot);
		}
		acpi_description_destroy(builder);
	}
	/* A customer runtime without a device policy never sees the host devices. */
	acpi_description_context blind={
		.view=ACPI_RESOURCE_VIEW_GUEST,
		.generation=12,
		.major=6,
		.minor=6,
	};
	builder=runtime_fixture(&blind);
	check(builder!=NULL,"assemble a customer runtime without a device policy");
	if(builder){
		check(acpi_description_collect_drivers(builder)==EPERM,"a customer runtime without a policy collects no host device");
		acpi_description_destroy(builder);
	}
	/* The removal of a described device waits for the description pins. */
	device_snapshot*pin=device_snapshot_take();
	check(pin!=NULL,"pin the device registry for the description");
	if(pin){
		check(device_unregister(dev)==EBUSY,"a pinned device refuses the removal");
		device_snapshot_release(pin);
	}
	check(!device_unregister(dev),"release the device after the description pins end");
	/* A removed device is not described again. */
	acpi_description_context after={
		.view=ACPI_RESOURCE_VIEW_GUEST,
		.generation=13,
		.major=6,
		.minor=6,
		.device_allowed=own_device,
		.policy=dev,
	};
	builder=runtime_fixture(&after);
	check(builder!=NULL,"assemble a transaction after the removal");
	if(builder){
		size_t base=acpi_description_count(builder);
		check(!acpi_description_collect_drivers(builder),"collect the drivers after the removal");
		check(acpi_description_count(builder)==base,"a removed device is not described again");
		acpi_description_destroy(builder);
	}
	if(dev->parent)return;
free_device:
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

static int acpi_arm_selftest(void){
	passed=failed=0;
	generated_tests(false, true, false);
	generated_tests(true, false, false);
	generated_tests(true, true, false);
	generated_tests(true, false, true);
	ecam_tests();
	pl01x_trigger_tests();
	console_tests();
	guest_view_tests();
	walker_failure_tests();
	rollback_tests();
	runtime_tests();
	parser_tests();
	log_info("ARM ACPI self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(acpi_arm,"acpi-arm","ARM ACPI table generation self test",acpi_arm_selftest,SELFTEST_DEFAULT);
