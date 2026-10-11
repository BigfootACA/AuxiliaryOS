/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test-private.h"

void acpi_set_tests(void){
	acpi_set_builder*builder=acpi_set_create(NULL);
	acpi_generation_check(builder!=NULL,"create a table-set assembly transaction");
	if(!builder)return;
	acpi_table_token fadt=0,dsdt=0,facs=0,ssdt=0;
	acpi_fadt_links fixed={0};
	uint8_t firmware_control[64]={0};
	memcpy(firmware_control,"FACS",4);
	uint32_t length=sizeof(firmware_control);
	memcpy(firmware_control+4,&length,sizeof(length));
	acpi_generation_check(!acpi_set_finish(builder),"do not finish an empty firmware table set");
	acpi_generation_check(
		!acpi_set_add_table(builder,"FACP",6,(uint8_t*)&fixed+sizeof(acpi_header),sizeof(fixed)-sizeof(acpi_header),&fadt),
		"add an FADT body with generated identity and checksum"
	);
	acpi_generation_check(!acpi_set_finish(builder),"reject a table set without its required DSDT link");
	const uint8_t aml[]={0x08,'T','E','S','T',0x01};
	acpi_generation_check(!acpi_set_add_table(builder,"DSDT",2,aml,sizeof(aml),&dsdt),"own an independent copy of DSDT payload bytes");
	acpi_generation_check(!acpi_set_add_facs(builder,firmware_control,sizeof(firmware_control),&facs),"add a checksum-free NVS FACS object");
	acpi_generation_check(!acpi_set_add_table(builder,"SSDT",2,NULL,0,&ssdt),"keep an ordinary supplemental root table");
	acpi_generation_check(acpi_set_link(builder,fadt,ACPI_TABLE_LINK_DSDT,ssdt)==EINVAL,"reject a link to the wrong description-table type");
	acpi_generation_check(!acpi_set_link(builder,fadt,ACPI_TABLE_LINK_DSDT,dsdt),"resolve the FADT DSDT through a typed token");
	acpi_generation_check(acpi_set_link(builder,fadt,ACPI_TABLE_LINK_DSDT,dsdt)==EEXIST,"do not overwrite an existing table reference");
	acpi_generation_check(!acpi_set_link(builder,fadt,ACPI_TABLE_LINK_FACS,facs),"resolve the optional FACS token separately");
	acpi_generation_check(acpi_set_link(builder,fadt,ACPI_TABLE_LINK_FACS,fadt)==EINVAL,"reject a self-reference");
	acpi_generation_check(acpi_set_link(builder,UINT32_MAX,ACPI_TABLE_LINK_DSDT,dsdt)==EINVAL,"bound token lookup before indexing");
	acpi_snapshot*snapshot=acpi_set_finish(builder);
	acpi_generation_check(snapshot!=NULL,"finish a fully validated independent table snapshot");
	if(snapshot){
		acpi_region regions[ACPI_REGION_COUNT]={0};
		for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
			regions[i].size=acpi_snapshot_size(snapshot,i);
			regions[i].data=malloc(regions[i].size);
			regions[i].physical=i==ACPI_REGION_NVS?UINT64_C(0x70000000):UINT64_C(0x60000000);
		}
		acpi_set_destroy(builder);
		builder=NULL;
		if(regions[ACPI_REGION_RECLAIM].data&&regions[ACPI_REGION_NVS].data){
			acpi_generation_check(!acpi_snapshot_materialize(snapshot,regions),"materialize the result after its assembly transaction is destroyed");
			acpi_generation_check(
				!acpi_source_walk(regions[ACPI_REGION_RECLAIM].physical,acpi_test_read_regions,NULL,regions),
				"verify generated RSDP/XSDT/FADT/DSDT/FACS references and checksums"
			);
		}else acpi_generation_check(false,"allocate independent generated table output regions");
		for(unsigned i=0;i<ACPI_REGION_COUNT;i++)free(regions[i].data);
		acpi_snapshot_unref(snapshot);
	}
	acpi_set_destroy(builder);
	builder=acpi_set_create(NULL);
	if(!builder)return;
	acpi_generation_check(acpi_set_add_table(builder,"FACP",6,NULL,0,&fadt)==EINVAL,"reject truncated pointer-bearing FADT bodies");
	acpi_generation_check(acpi_set_add_table(builder,"BGRT",1,NULL,0,&fadt)==EINVAL,"reject truncated BGRT bodies before assembly can write their fields");
	acpi_generation_check(acpi_set_add_table(builder,"XSDT",1,NULL,0,&fadt)==EINVAL,"the assembler owns the root-table topology");
	acpi_generation_check(acpi_set_add_table(builder,"TEST",1,NULL,ACPI_SOURCE_LIMIT,&fadt)==EINVAL,"reject an absent nonempty input payload");
	acpi_set_destroy(builder);
}
