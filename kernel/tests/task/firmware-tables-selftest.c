/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "firmware-table-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/firmware/table.h>
#include<kernel/firmware/smbios.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/mm/shmem.h>
#include<kernel/tests/selftest.h>
#include"../../firmware/tables/fdt-object-private.h"
#include"../../firmware/tables/table-private.h"

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static uint8_t checksum(const void*data,size_t size){
	const uint8_t*bytes=data;
	uint8_t sum=0;
	for(size_t i=0;i<size;i++)sum+=bytes[i];
	return sum;
}

static void fdt_tests(void){
	uint8_t*buffer=malloc(4096);
	firmware_table*table=NULL;
	check(buffer!=NULL,"allocate an FDT provider test buffer");
	if(!buffer)return;
	check(!fdt_create_empty_tree(buffer,4096)&&!fdt_setprop_string(buffer,0,"model","firmware-table-test"),"create a source FDT");
	table=firmware_table_capture_fdt(buffer,4096);
	check(table&&firmware_table_kind(table)==FIRMWARE_TABLE_FDT,"capture a validated FDT source snapshot");
	if(table){
		memset(buffer,0,4096);
		check(!firmware_table_materialize(table,buffer,4096,0x50000000ULL),"materialize an independent FDT copy");
		int length=0;
		const char*model=fdt_getprop(buffer,0,"model",&length);
		check(model&&!strcmp(model,"firmware-table-test"),"changing the original bytes cannot modify the source snapshot");
		check(firmware_table_materialize(table,buffer,1,0x50000000ULL)==ENOSPC,"bound FDT copy destination sizes");
		check(firmware_table_materialize(table,buffer,4096,UINT64_MAX)==EOVERFLOW,"reject overflowing physical table ranges");
	}
	firmware_table_unref(table);
	{
		/* Vendor device trees exceed 1 MiB; Linux arm64 accepts up to 2 MiB. */
		const size_t large=1200U*1024U;
		uint8_t*tree=malloc(3U*1024U*1024U);
		firmware_table*big=NULL;
		if(tree&&!fdt_create_empty_tree(tree,large))big=firmware_table_capture_fdt(tree,large);
		check(big&&firmware_table_size(big)==large,"capture a vendor FDT larger than 1 MiB");
		firmware_table_unref(big);
		big=NULL;
		if(tree&&!fdt_create_empty_tree(tree,3U*1024U*1024U))
			big=firmware_table_capture_fdt(tree,3U*1024U*1024U);
		check(!big,"reject an FDT larger than 2 MiB");
		firmware_table_unref(big);
		free(tree);
	}
	buffer[0]=0;
	check(firmware_table_capture_fdt(buffer,4096)==NULL,"reject invalid FDT headers");
	check(firmware_table_capture_fdt(buffer,1)==NULL,"reject truncated FDT snapshots");
	free(buffer);
}

static void fdt_snapshot_tests(void){
	const size_t size=256U*1024U;
	uint8_t*tree=malloc(size),*payload=malloc(200U*1024U),*copy=malloc(size);
	firmware_table*table=NULL,*invalid=NULL;
	file*snapshot=NULL;
	shmem_kmapping*map=NULL;
	void*address=NULL;
	unsigned seals=0;
	size_t length=0;
	check(tree&&payload&&copy,"allocate a large FDT snapshot fixture");
	if(!tree||!payload||!copy)goto out;
	for(size_t i=0;i<200U*1024U;i++)payload[i]=(uint8_t)(i*13U);
	check(!fdt_create_empty_tree(tree,size)&&!fdt_setprop(tree,0,"large-blob",payload,200U*1024U),
		"create an FDT larger than one property may carry");
	table=firmware_table_capture_fdt(tree,size);
	check(table&&firmware_table_size(table)>200U*1024U,"retain a large validated FDT");
	if(!table)goto out;
	check(!firmware_fdt_snapshot_file(table,&length,&snapshot)&&length==firmware_table_size(table),
		"copy the large FDT into a snapshot file");
	check(snapshot&&!shmem_get_seals(snapshot,&seals)&&
		(seals&(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL))==
		(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL),
		"seal the snapshot against resize and further seals");
	if(snapshot&&!shmem_kmap(snapshot,0,length,false,&map,&address)){
		memcpy(copy,address,length);
		check(!memcmp(copy,firmware_table_data(table),length),"the sealed snapshot holds the retained bytes");
	}
	if(map)shmem_kunmap(map),map=NULL;
	if(snapshot)file_unref(snapshot),snapshot=NULL;
	invalid=firmware_table_new(FIRMWARE_TABLE_FDT,64);
	if(invalid){
		memzero(invalid->bytes,64);
		check(firmware_fdt_snapshot_file(invalid,&length,&snapshot)==EINVAL,
			"reject a malformed retained FDT before sharing it");
	}
out:
	if(map)shmem_kunmap(map);
	if(snapshot)file_unref(snapshot);
	firmware_table_unref(invalid);
	firmware_table_unref(table);
	free(tree);free(payload);free(copy);
}

static size_t smbios_chassis_records(uint8_t*records,uint8_t chassis){
	size_t at=0;
	records[at++]=3,records[at++]=6,records[at++]=0,records[at++]=0;
	records[at++]=1,records[at++]=chassis;
	memcpy(records+at,"Panel\0\0",7),at+=7;
	records[at++]=127,records[at++]=4,records[at++]=1,records[at++]=0;
	records[at++]=0,records[at++]=0;
	return at;
}

static firmware_table*smbios_chassis_fixture(
	firmware_table_format format,uint8_t chassis
){
	uint8_t records[32];
	size_t size=smbios_chassis_records(records,chassis);
	if(format==FIRMWARE_TABLE_SMBIOS3){
		smbios3_entry entry={0};
		memcpy(entry.anchor,"_SM3_",5);
		entry.length=sizeof(entry),entry.major=3,entry.minor=6,entry.revision=1;
		entry.maximum_size=size;
		entry.checksum=0-checksum(&entry,sizeof(entry));
		return firmware_table_capture_smbios(&entry,sizeof(entry),records,size);
	}
	{
		smbios2_entry entry={0};
		memcpy(entry.anchor,"_SM_",4),memcpy(entry.intermediate,"_DMI_",5);
		entry.length=sizeof(entry),entry.major=2,entry.minor=8;
		entry.table_length=size,entry.structures=2;
		entry.intermediate_checksum=0-checksum(entry.intermediate,15);
		entry.checksum=0-checksum(&entry,sizeof(entry));
		return firmware_table_capture_smbios(&entry,sizeof(entry),records,size);
	}
}

static void smbios_chassis_tests(void){
	firmware_table*saved3=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	firmware_table*saved2=firmware_table_get(FIRMWARE_TABLE_SMBIOS2);
	firmware_table*fixture;
	bool replaced3=false,replaced2=false;
	fixture=smbios_chassis_fixture(FIRMWARE_TABLE_SMBIOS3,0x89);
	if(fixture&&firmware_table_replace(fixture)==0)replaced3=true;
	check(replaced3,
		"publish an SMBIOS3 chassis fixture");
	if(fixture){
		check(smbios_chassis_type()==0x09,
			"SMBIOS chassis parsing masks the lock bit from a laptop");
		firmware_table_unref(fixture);
	}
	if(replaced3)(void)firmware_table_remove(FIRMWARE_TABLE_SMBIOS3);
	fixture=smbios_chassis_fixture(FIRMWARE_TABLE_SMBIOS2,0x1F);
	if(fixture&&firmware_table_replace(fixture)==0)replaced2=true;
	check(replaced2,
		"publish a legacy SMBIOS chassis fixture");
	if(fixture){
		check(smbios_chassis_type()==0x1F,
			"SMBIOS chassis parsing falls back to a legacy table");
		firmware_table_unref(fixture);
	}
	if(saved3)check(firmware_table_replace(saved3)==0,
		"restore the original SMBIOS3 source");
	else (void)firmware_table_remove(FIRMWARE_TABLE_SMBIOS3);
	if(saved2)check(firmware_table_replace(saved2)==0,
		"restore the original SMBIOS2 source");
	else (void)firmware_table_remove(FIRMWARE_TABLE_SMBIOS2);
	firmware_table_unref(saved3),firmware_table_unref(saved2);
}

static void smbios_tests(void){
	efi_memory_descriptor map[2]={0};
	map[0].type=efi_bs_data;
	map[0].physical_start.uintn=0x1000;
	map[0].pages=2;
	map[1].type=efi_loader_data;
	map[1].physical_start.uintn=0x3000;
	map[1].pages=1;
	check(!firmware_source_range(map,sizeof(map),sizeof(map[0]),0x2800,0x1000),
		"accept an SMBIOS range covered by contiguous EFI descriptors");
	map[1].physical_start.uintn=0x4000;
	check(firmware_source_range(map,sizeof(map),sizeof(map[0]),0x2800,0x1000)==EFAULT,
		"reject an SMBIOS range crossing an EFI descriptor hole");
	map[0].type=efi_conventional_memory;
	check(firmware_source_range(map,sizeof(map),sizeof(map[0]),0x1800,0x1000)==EACCES,
		"reject an SMBIOS range in conventional memory");
	map[0].type=efi_bs_data;
	map[0].attribute=EFI_MEMORY_RP;
	check(firmware_source_range(map,sizeof(map),sizeof(map[0]),0x1800,0x1000)==EACCES,
		"reject an SMBIOS range with EFI read protection");
	check(firmware_source_range(map,sizeof(map)-1,sizeof(map[0]),0x1800,0x1000)==EINVAL,
		"reject an EFI map with a partial descriptor");
	map[0].attribute=0;
	map[0].pages=UINT64_MAX;
	check(firmware_source_range(map,sizeof(map),sizeof(map[0]),0x1800,0x1000)==EOVERFLOW,
		"reject an EFI descriptor whose page count overflows");
	const uint8_t records[]={0,4,0,0,0,0,127,4,127,0,0,0};
	uint8_t bad[sizeof(records)],copy[256]={0};
	smbios3_entry entry={0};
	smbios2_entry legacy={0};
	size_t used=0,count=0;
	firmware_table*table=NULL;
	check(!smbios_validate_records(records,sizeof(records),&used,&count)&&used==sizeof(records)&&count==2,"validate bounded SMBIOS structure/string records");
	memcpy(bad,records,sizeof(bad));
	bad[7]=3;
	check(smbios_validate_records(bad,sizeof(bad),&used,&count)==EINVAL,"reject undersized SMBIOS structure headers");
	memcpy(bad,records,sizeof(bad));
	bad[8]=0;
	check(smbios_validate_records(bad,sizeof(bad),&used,&count)==EINVAL,"reject duplicate SMBIOS structure handles");
	check(smbios_validate_records(records,sizeof(records)-1,&used,&count)==EINVAL,"require bounded double-NUL string termination");
	uint8_t reference[]={17,8,17,0,16,0,0xFE,0xFF,0,0,127,4,127,0,0,0};
	check(smbios_validate_records(reference,sizeof(reference),&used,&count)==EINVAL,"reject a dangling memory-array handle reference");
	memcpy(entry.anchor,"_SM3_",5);
	entry.length=sizeof(entry),entry.major=3,entry.minor=6,entry.revision=1;
	entry.maximum_size=sizeof(records),entry.address=0x12340000;
	entry.checksum=0-checksum(&entry,sizeof(entry));
	table=firmware_table_capture_smbios(&entry,sizeof(entry),records,sizeof(records));
	check(table&&firmware_table_kind(table)==FIRMWARE_TABLE_SMBIOS3,"capture the SMBIOS3 entry point and structure table together");
	if(table){
		check(!firmware_table_materialize(table,copy,sizeof(copy),0x60000000ULL),"copy SMBIOS3 to a new physical range");
		smbios3_entry*output=(void*)copy;
		check(output->address==0x60000020ULL&&!checksum(copy,output->length),"repair SMBIOS3 embedded physical addresses and checksum");
		check(!memcmp(copy+32,records,sizeof(records)),"the SMBIOS3 copy contains the actual structure payload");
	}
	firmware_table_unref(table);
	entry.checksum++;
	check(firmware_table_capture_smbios(&entry,sizeof(entry),records,sizeof(records))==NULL,"reject a corrupt SMBIOS3 entry checksum");
	memcpy(legacy.anchor,"_SM_",4),memcpy(legacy.intermediate,"_DMI_",5);
	legacy.length=sizeof(legacy),legacy.major=2,legacy.minor=8;
	legacy.table_length=sizeof(records),legacy.structures=2;
	legacy.intermediate_checksum=0-checksum(legacy.intermediate,15);
	legacy.checksum=0-checksum(&legacy,sizeof(legacy));
	table=firmware_table_capture_smbios(&legacy,sizeof(legacy),records,sizeof(records));
	check(table&&firmware_table_kind(table)==FIRMWARE_TABLE_SMBIOS2,"capture legacy SMBIOS entries with count and intermediate validation");
	if(table){
		check(!firmware_table_materialize(table,copy,sizeof(copy),0x70000000ULL),"materialize a legacy SMBIOS table below four GiB");
		smbios2_entry*output=(void*)copy;
		check(
			output->address==0x70000020ULL&&!checksum(copy,output->length)&&!checksum(output->intermediate,15),
			"repair both legacy SMBIOS checksums and table pointer"
		);
		check(firmware_table_materialize(table,copy,sizeof(copy),0x100000000ULL)==EOVERFLOW,"never truncate a legacy SMBIOS physical address");
	}
	firmware_table_unref(table);
	table=firmware_table_generate_smbios();
	check(table!=NULL,"generate baseline SMBIOS when platform firmware has none");
	if(table){
		size_t size=firmware_table_size(table);
		uint8_t*generated=malloc(size);
		check(generated!=NULL,"allocate baseline SMBIOS validation storage");
		if(generated){
			check(!firmware_table_materialize(table,generated,size,0x80000000ULL),"materialize the baseline SMBIOS table");
			smbios3_entry*header=(void*)generated;
			uint8_t*data=generated+(header->address-0x80000000ULL);
			check(
				!checksum(header,header->length)&&!smbios_validate_records(data,header->maximum_size,&used,&count),
				"baseline SMBIOS has valid checksum, strings and handle references"
			);
			bool types[128]={0},unknown_uuid=false;
			for(size_t at=0;at<used;){
				smbios_record*record=(void*)(data+at);
				if(record->type<128)types[record->type]=true;
				if(record->type==1){
					unknown_uuid=true;
					for(size_t i=8;i<24;i++)if(data[at+i]!=0xFF)unknown_uuid=false;
				}
				at+=record->length;
				while(at+1<used&&(data[at]||data[at+1]))at++;
				at+=2;
			}
			check(
				types[0]&&types[1]&&types[2]&&types[3]&&types[4]&&types[16]&&types[17]&&types[32]&&types[127],
				"baseline SMBIOS includes identity, CPU, memory and end records"
			);
			check(unknown_uuid,"baseline SMBIOS does not invent a platform UUID");
			free(generated);
		}
	}
	firmware_table_unref(table);
	smbios_chassis_tests();
}

/* Bootloaders put zero-length ranges in /memory; they must not cost the whole table. */
static void smbios_empty_memory_tests(void){
	static uint64_t storage[256];
	const fdt32_t reg[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x80000000),cpu_to_fdt32(0),cpu_to_fdt32(0x40000000),
		cpu_to_fdt32(0),cpu_to_fdt32(0xd8600000),cpu_to_fdt32(0),cpu_to_fdt32(0),
		cpu_to_fdt32(8),cpu_to_fdt32(0x80000000),cpu_to_fdt32(0),cpu_to_fdt32(0x40000000),
	};
	void*tree=storage;
	firmware_table*table=NULL;
	int memory=-1;
	bool built=!fdt_create_empty_tree(tree,sizeof(storage))&&
		!fdt_setprop_u32(tree,0,"#address-cells",2)&&!fdt_setprop_u32(tree,0,"#size-cells",2)&&
		(memory=fdt_add_subnode(tree,0,"memory@80000000"))>=0&&
		!fdt_setprop_string(tree,memory,"device_type","memory")&&
		!fdt_setprop(tree,memory,"reg",reg,sizeof(reg));
	check(built,"build a device tree whose memory node holds an empty range");
	if(built)table=firmware_table_generate_smbios_fdt(tree);
	check(table!=NULL,"an empty memory range does not stop baseline SMBIOS");
	if(table){
		size_t size=firmware_table_size(table),used=0,count=0,arrays=0;
		uint8_t*generated=malloc(size);
		if(generated&&!firmware_table_materialize(table,generated,size,0x80000000ULL)){
			smbios3_entry*header=(void*)generated;
			uint8_t*data=generated+(header->address-0x80000000ULL);
			check(!smbios_validate_records(data,header->maximum_size,&used,&count),"SMBIOS without the empty range validates");
			for(size_t at=0;at<used;){
				smbios_record*record=(void*)(data+at);
				if(record->type==19)arrays++;
				at+=record->length;
				while(at+1<used&&(data[at]||data[at+1]))at++;
				at+=2;
			}
			check(arrays==2,"only the non-empty memory ranges get address records");
		}else check(false,"materialize SMBIOS generated from a test device tree");
		free(generated);
	}
	firmware_table_unref(table);
}

static int firmware_tables_selftest(void){
	passed=failed=0;
	fdt_tests();
	fdt_snapshot_tests();
	smbios_tests();
	smbios_empty_memory_tests();
	check(!firmware_tables_init(),"initialize boot table providers");
	firmware_table*fdt=firmware_table_get(FIRMWARE_TABLE_FDT),*smbios=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	check(!fdt_address||fdt!=NULL,"register the actual boot device tree");
	check(smbios!=NULL,"provide inherited or baseline SMBIOS3");
	if(fdt)check(firmware_table_publish(fdt)==EEXIST,"registry does not overwrite a published immutable source");
	firmware_table_unref(fdt),firmware_table_unref(smbios);
	log_info("firmware tables self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(firmware_tables,"firmware-tables","firmware table provider self test",firmware_tables_selftest,SELFTEST_DEFAULT);
