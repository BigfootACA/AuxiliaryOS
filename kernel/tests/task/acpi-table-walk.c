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

typedef struct forbidden{
	uint64_t address;
	size_t size;
}forbidden;

static bool overlaps(uint64_t address,size_t size,const forbidden*list,size_t count){
	for(size_t i=0;i<count;i++){
		if(!list[i].size)continue;
		if(address<list[i].address+list[i].size&&list[i].address<address+size)return true;
	}
	return false;
}

/* The materializer refuses a region that overlaps the table set or another
 * region, so the window is chosen inside the block that avoids both. */
static void*region_buffer(const acpi_snapshot*snapshot,size_t size,const forbidden*list,size_t count){
	if(!size)return NULL;
	size_t span=sizeof(*snapshot)+acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM)+acpi_snapshot_size(snapshot,ACPI_REGION_NVS);
	size_t total=size+span+64;
	uint8_t*block=malloc(total);
	if(!block)return NULL;
	forbidden ranges[3];
	size_t range_count=0;
	ranges[range_count++]=(forbidden){.address=(uint64_t)(uintptr_t)snapshot,.size=span};
	for(size_t i=0;i<count&&range_count<3;i++)ranges[range_count++]=list[i];
	for(size_t offset=0;offset+size<=total;offset+=8){
		uint64_t start=(uint64_t)(uintptr_t)(block+offset);
		if(!overlaps(start,size,ranges,range_count))return block+offset;
	}
	free(block);
	return NULL;
}

int acpi_test_materialize(acpi_snapshot*snapshot,uint64_t physical,acpi_region*regions){
	if(!snapshot||!regions)return EINVAL;
	memset(regions,0,sizeof(acpi_region)*ACPI_REGION_COUNT);
	size_t reclaim=acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM);
	size_t nvs=acpi_snapshot_size(snapshot,ACPI_REGION_NVS);
	if(!reclaim)return ENOSPC;
	uint8_t*reclaim_buffer=region_buffer(snapshot,reclaim,NULL,0);
	if(!reclaim_buffer)return ENOMEM;
	forbidden reclaim_range={.address=(uint64_t)(uintptr_t)reclaim_buffer,.size=reclaim};
	uint8_t*nvs_buffer=NULL;
	if(nvs){
		nvs_buffer=region_buffer(snapshot,nvs,&reclaim_range,1);
		if(!nvs_buffer){
			free(reclaim_buffer);
			return ENOMEM;
		}
	}
	uint64_t base=physical&~7ULL;
	regions[ACPI_REGION_RECLAIM]=(acpi_region){.size=reclaim,.physical=base,.data=reclaim_buffer};
	regions[ACPI_REGION_NVS]=(acpi_region){.size=nvs,.physical=(base+reclaim+63)&~63ULL,.data=nvs_buffer};
	int error=acpi_snapshot_materialize(snapshot,regions);
	if(error){
		free(reclaim_buffer);
		free(nvs_buffer);
		memset(regions,0,sizeof(acpi_region)*ACPI_REGION_COUNT);
	}
	return error;
}

/* Reports one check and tells the caller whether the walk may continue. */
static bool require(bool condition,const char*description){
	report(condition,description);
	return condition;
}

/*
 * Walks a materialized table set the way a guest reads it. Every step that
 * does not hold stops the walk: a table set that cannot be read completely
 * never counts as a successful walk.
 */
unsigned acpi_test_walk_regions(const acpi_region*region,acpi_test_check check){
	failures=0;
	reporter=check;
	const uint8_t*base=region->data;
	acpi_rsdp*rsdp=(void*)base;
	if(!require(!memcmp(rsdp->signature,"RSD PTR ",8),"the reclaim region starts with a root system descriptor pointer"))return failures;
	if(!require(!table_checksum(rsdp,20),"the root system descriptor pointer checksums"))return failures;
	if(!require(rsdp->xsdt||rsdp->rsdt,"the table set publishes a root table"))return failures;
	if(!require(rsdp->xsdt,"the table set publishes a 64-bit root table"))return failures;
	if(!require(region_holds(region,rsdp->xsdt,sizeof(acpi_header)),"the root table lies inside the reclaim region"))return failures;
	size_t root_offset=rsdp->xsdt-region->physical;
	acpi_header*root=(void*)(base+root_offset);
	if(!require(!memcmp(root->signature,"XSDT",4),"the root table carries the XSDT signature"))return failures;
	if(!require(root->length>=sizeof(*root)&&root->length<=region->size-root_offset,"the root table fits its region"))return failures;
	if(!require((root->length-sizeof(*root))%8==0,"the root table holds 64-bit entries"))return failures;
	if(!require(!table_checksum(root,root->length),"the root table checksums"))return failures;
	size_t entries=(root->length-sizeof(*root))/8;
	unsigned tables=0,fadt=0,madt=0;
	uint64_t fadt_address=0;
	for(size_t i=0;i<entries;i++){
		uint64_t address=0;
		memcpy(&address,(const uint8_t*)root+sizeof(*root)+i*8,sizeof(address));
		if(!require(address!=0,"every root table entry names a table"))return failures;
		if(!require(region_holds(region,address,sizeof(acpi_header)),"every root table entry lies inside the reclaim region"))return failures;
		size_t offset=address-region->physical;
		acpi_header*table=(void*)(base+offset);
		if(!require(table->length>=sizeof(*table)&&table->length<=region->size-offset,"every root table entry holds a complete table"))return failures;
		if(!require(!table_checksum(table,table->length),"every root table entry checksums"))return failures;
		tables++;
		if(!memcmp(table->signature,"FACP",4))fadt++,fadt_address=address;
		else if(!memcmp(table->signature,"APIC",4))madt++;
	}
	if(!require(tables>0,"the root table points at complete tables"))return failures;
	if(!require(fadt==1,"the table set holds one FADT"))return failures;
	if(!require(madt==1,"the table set holds one interrupt controller table"))return failures;
	if(!require(region_holds(region,fadt_address,ACPI_FADT_X_DSDT_OFFSET+8),"the FADT holds the DSDT pointers"))return failures;
	acpi_header*facp=(void*)(base+(fadt_address-region->physical));
	uint64_t x_dsdt=0;
	uint32_t dsdt32=0;
	memcpy(&x_dsdt,(const uint8_t*)facp+ACPI_FADT_X_DSDT_OFFSET,sizeof(x_dsdt));
	memcpy(&dsdt32,(const uint8_t*)facp+ACPI_FADT_DSDT_OFFSET,sizeof(dsdt32));
	uint64_t dsdt_address=x_dsdt?x_dsdt:dsdt32;
	if(!require(dsdt_address!=0,"the FADT names a DSDT"))return failures;
	if(!require(region_holds(region,dsdt_address,sizeof(acpi_header)),"the DSDT lies inside the reclaim region"))return failures;
	size_t dsdt_offset=dsdt_address-region->physical;
	acpi_header*dsdt=(void*)(base+dsdt_offset);
	if(!require(!memcmp(dsdt->signature,"DSDT",4),"the FADT names the DSDT of the table set"))return failures;
	if(!require(dsdt->length>=sizeof(*dsdt)&&dsdt->length<=region->size-dsdt_offset,"the DSDT fits its region"))return failures;
	if(!require(!table_checksum(dsdt,dsdt->length),"the DSDT checksums"))return failures;
	return failures;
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
	int error=acpi_test_materialize(snapshot,physical,regions);
	report(!error,"materialize the table set");
	if(error){
		log_error("acpi table walk: the table set does not materialize: %d",error);
		return failures;
	}
	unsigned walked=acpi_test_walk_regions(&regions[ACPI_REGION_RECLAIM],check);
	free(regions[ACPI_REGION_RECLAIM].data);
	free(regions[ACPI_REGION_NVS].data);
	return walked;
}
