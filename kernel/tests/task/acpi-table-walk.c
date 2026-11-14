/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Walks an ACPI table set the way a Linux guest reads it at boot: the root
 * pointer at the start of the reclaim region, the root table it names, every
 * table inside that root table and the DSDT the FADT points at.
 */

#include"acpi-generation-selftest/test-private.h"
#include<kernel/firmware/acpi.h>

/* The FADT names the DSDT in the 32-bit and the 64-bit field. */
#define ACPI_FADT_DSDT_OFFSET 40U
#define ACPI_FADT_X_DSDT_OFFSET 140U

static unsigned failures;
static acpi_test_check reporter;

static void report(bool success,const char*description){
	if(!success)failures++;
	if(reporter)reporter(success,description);
}

static uint8_t table_checksum(const void*buffer,size_t size){
	const uint8_t*bytes=buffer;
	uint8_t sum=0;
	for(size_t i=0;i<size;i++)sum+=bytes[i];
	return sum;
}

static bool region_holds(const acpi_region*region,uint64_t address,size_t size){
	if(address<region->physical)return false;
	uint64_t offset=address-region->physical;
	if(offset>region->size)return false;
	return size<=region->size-offset;
}

unsigned acpi_test_walk_tables(acpi_snapshot*snapshot,uint64_t physical,acpi_test_check check){
	failures=0;
	reporter=check;
	size_t size=acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM);
	if(!size){
		report(false,"the table set holds reclaim storage");
		return failures;
	}
	acpi_region regions[ACPI_REGION_COUNT]={0};
	regions[ACPI_REGION_RECLAIM]=(acpi_region){.size=size,.physical=physical};
	regions[ACPI_REGION_RECLAIM].data=malloc(size);
	if(!regions[ACPI_REGION_RECLAIM].data){
		report(false,"allocate the table storage");
		return failures;
	}
	int error=acpi_snapshot_materialize(snapshot,regions);
	report(!error,"materialize the table set");
	if(error){
		free(regions[ACPI_REGION_RECLAIM].data);
		return failures;
	}
	const acpi_region*region=&regions[ACPI_REGION_RECLAIM];
	const uint8_t*base=region->data;
	acpi_rsdp*rsdp=(void*)base;
	report(!memcmp(rsdp->signature,"RSD PTR ",8),"the reclaim region starts with a root system descriptor pointer");
	report(!table_checksum(rsdp,20),"the root system descriptor pointer checksums");
	report(rsdp->xsdt||rsdp->rsdt,"the table set publishes a root table");
	if(!rsdp->xsdt){
		/* Only a 64-bit root table is walked here. */
		free(region->data);
		return failures;
	}
	acpi_header*root=(void*)(base+(rsdp->xsdt-region->physical));
	report(!memcmp(root->signature,"XSDT",4),"the root table carries the XSDT signature");
	report(root->length>=sizeof(*root)&&root->length<=region->size-(rsdp->xsdt-region->physical),"the root table fits its region");
	report((root->length-sizeof(*root))%8==0,"the root table holds 64-bit entries");
	report(!table_checksum(root,root->length),"the root table checksums");
	size_t entries=(root->length-sizeof(*root))/8;
	unsigned tables=0,fadt=0,madt=0;
	uint64_t fadt_address=0;
	for(size_t i=0;i<entries;i++){
		uint64_t address=0;
		memcpy(&address,(const uint8_t*)root+sizeof(*root)+i*8,sizeof(address));
		if(!address||!region_holds(region,address,sizeof(acpi_header)))continue;
		acpi_header*table=(void*)(base+(address-region->physical));
		if(table->length<sizeof(*table)||table->length>region->size-(address-region->physical))continue;
		if(table_checksum(table,table->length))continue;
		tables++;
		if(!memcmp(table->signature,"FACP",4))fadt++,fadt_address=address;
		else if(!memcmp(table->signature,"APIC",4))madt++;
	}
	report(tables>0,"the root table points at complete tables");
	report(fadt==1,"the table set holds one FADT");
	report(madt==1,"the table set holds one interrupt controller table");
	if(fadt==1&&region_holds(region,fadt_address,ACPI_FADT_X_DSDT_OFFSET+8)){
		acpi_header*facp=(void*)(base+(fadt_address-region->physical));
		uint64_t x_dsdt=0;
		uint32_t dsdt32=0;
		memcpy(&x_dsdt,(const uint8_t*)facp+ACPI_FADT_X_DSDT_OFFSET,sizeof(x_dsdt));
		memcpy(&dsdt32,(const uint8_t*)facp+ACPI_FADT_DSDT_OFFSET,sizeof(dsdt32));
		uint64_t dsdt_address=x_dsdt?x_dsdt:dsdt32;
		report(dsdt_address!=0,"the FADT names a DSDT");
		if(dsdt_address&&region_holds(region,dsdt_address,sizeof(acpi_header))){
			acpi_header*dsdt=(void*)(base+(dsdt_address-region->physical));
			report(!memcmp(dsdt->signature,"DSDT",4),"the FADT names the DSDT of the table set");
			report(dsdt->length>=sizeof(*dsdt)&&dsdt->length<=region->size-(dsdt_address-region->physical),"the DSDT fits its region");
			report(!table_checksum(dsdt,dsdt->length),"the DSDT checksums");
		}else report(false,"the FADT names the DSDT of the table set");
	}
	free(region->data);
	return failures;
}
