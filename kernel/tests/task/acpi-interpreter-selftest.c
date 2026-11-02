/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-interpreter-test"
#include"../../firmware/acpi/acpi-private.h"
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>

#define FIXTURE_PHYSICAL UINT64_C(0x14000000)
#define FIXTURE_RSDP     0U
#define FIXTURE_XSDT     64U
#define FIXTURE_FADT     128U
#define FIXTURE_DSDT     384U
#define FIXTURE_SIZE     2048U

extern const uint8_t acpi_aml_fixture[];
extern const size_t acpi_aml_fixture_size;
extern void*AcpiOsMapMemory(uint64_t where,size_t length);
extern void AcpiOsUnmapMemory(void*logical,size_t length);

struct fixture{
	uint8_t bytes[FIXTURE_SIZE];
};

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void header(uint8_t*base,const char*signature,size_t length){
	acpi_header*header=(void*)base;
	memcpy(header->signature,signature,4);
	header->length=length;
	header->revision=2;
	memcpy(header->oem_id,"AUXOS ",6);
	header->checksum=0;
	header->checksum=0-acpi_checksum(header,length);
}

static int fixture_build(struct fixture*fixture,uint64_t region){
	uint32_t region32;
	bool patched=false;
	memset(fixture,0,sizeof(*fixture));
	acpi_rsdp*rsdp=(void*)fixture->bytes;
	memcpy(rsdp->signature,"RSD PTR ",8);
	rsdp->revision=2;
	rsdp->length=sizeof(*rsdp);
	rsdp->xsdt=FIXTURE_PHYSICAL+FIXTURE_XSDT;
	rsdp->checksum=0-acpi_checksum(rsdp,offsetof(acpi_rsdp,length));
	rsdp->extended_checksum=0-acpi_checksum(rsdp,sizeof(*rsdp));

	header(fixture->bytes+FIXTURE_XSDT,"XSDT",sizeof(acpi_header)+sizeof(uint64_t));
	uint64_t fadt_address=FIXTURE_PHYSICAL+FIXTURE_FADT;
	memcpy(fixture->bytes+FIXTURE_XSDT+sizeof(acpi_header),&fadt_address,sizeof(fadt_address));
	header(fixture->bytes+FIXTURE_XSDT,"XSDT",sizeof(acpi_header)+sizeof(uint64_t));

	header(fixture->bytes+FIXTURE_FADT,"FACP",sizeof(acpi_fadt_links));
	acpi_fadt_links*fadt=(void*)(fixture->bytes+FIXTURE_FADT);
	fadt->dsdt=fadt->x_dsdt=FIXTURE_PHYSICAL+FIXTURE_DSDT;
	uint32_t reduced=1U<<20;
	memcpy((uint8_t*)fadt+112,&reduced,sizeof(reduced));
	memcpy(fixture->bytes+FIXTURE_DSDT,acpi_aml_fixture,acpi_aml_fixture_size);
	region32=(uint32_t)region;
	if((uint64_t)region32!=region)return EOVERFLOW;
	for(size_t i=0;i+5<acpi_aml_fixture_size;i++){
		if(fixture->bytes[FIXTURE_DSDT+i]!=0x0c||
			fixture->bytes[FIXTURE_DSDT+i+1]!=0x00||
			fixture->bytes[FIXTURE_DSDT+i+2]!=0x00||
			fixture->bytes[FIXTURE_DSDT+i+3]!=0x00||
			fixture->bytes[FIXTURE_DSDT+i+4]!=0x10)continue;
		memcpy(fixture->bytes+FIXTURE_DSDT+i+1,&region32,sizeof(region32));
		patched=true;
		break;
	}
	if(!patched)return ENOENT;
	acpi_header*dsdt=(void*)(fixture->bytes+FIXTURE_DSDT);
	dsdt->checksum=0;
	dsdt->checksum=0-acpi_checksum(dsdt,dsdt->length);
	header((uint8_t*)fadt,"FACP",sizeof(*fadt));
	return 0;
}

static int fixture_read(void*context,uint64_t address,void*buffer,size_t size){
	struct fixture*fixture=context;
	if(address<FIXTURE_PHYSICAL||address-FIXTURE_PHYSICAL>=FIXTURE_SIZE||
		size>FIXTURE_SIZE-(address-FIXTURE_PHYSICAL))return EFAULT;
	memcpy(buffer,fixture->bytes+(address-FIXTURE_PHYSICAL),size);
	return 0;
}

static int interpreter_selftest(void){
	uint8_t region[16]={0};
	uint64_t value,array[3]={0};
	enum acpi_property_type kind;
	uint32_t property;
	size_t count=0;
	char string[32];
	const char*dependency=NULL;
	struct fixture*fixture;
	acpi_snapshot*snapshot;
	device*tst0,*tst4,*tst5;
	uint8_t*mapped;
	passed=failed=0;
	if(acpi_interpreter_ready()){
		log_info("ACPI interpreter already active; fixture test skipped");
		return 0;
	}
	if(!(fixture=malloc(sizeof(*fixture)))){
		check(false,"allocate interpreter fixture");
		return ENOMEM;
	}
	region[0]=0x5a;
	mapped=AcpiOsMapMemory(mm_virt_to_phys((uintn_t)region),sizeof(region));
	check(mapped&&!memcmp(mapped,region,sizeof(region)),
		"read managed RAM through the ACPI mapping consistently");
	if(mapped)mapped[1]=0xa5;
	check(!mapped||region[1]==0xa5,
		"write managed RAM through the ACPI mapping consistently");
	AcpiOsUnmapMemory(mapped,sizeof(region));
	check(!fixture_build(fixture,mm_virt_to_phys((uintn_t)region)),
		"build a valid AML fixture");
	snapshot=acpi_snapshot_capture(FIXTURE_PHYSICAL,fixture_read,fixture);
	check(snapshot!=NULL,"capture a controlled DSDT fixture");
	if(snapshot){
		check(!acpi_interpreter_initialize_snapshot(snapshot),
			"initialize ACPICA from the validated snapshot");
		check(acpi_interpreter_ready(),"publish interpreter readiness after object initialization");
		check(!acpi_interpreter_evaluate_integer("\\TST0.VAL0",&value)&&value==0x1234,
			"evaluate an integer AML method");
		check(!acpi_interpreter_evaluate_integer("\\TST0._STA",&value)&&value==0x0f,
			"evaluate device _STA");
		check(!acpi_interpreter_evaluate_integer("\\TST0.INCT",&value)&&value==1,
			"execute _INI exactly once during object initialization");
		check(!acpi_interpreter_evaluate_integer("\\TST0.VALU",&value)&&value==0x5a,
			"read a SystemMemory OperationRegion through the OSL");
		check(!acpi_interpreter_evaluate_integer("\\TST0.MUTX",&value)&&value==0x55,
			"acquire and release an AML mutex");
		check(!acpi_interpreter_evaluate_integer("\\TST0.SLP0",&value)&&value==0x66,
			"honor an AML Stall without entering a scheduler sleep");
		check(!acpi_interpreter_evaluate_string("\\TST0.STR0",string,sizeof(string))&&
			!strcmp(string,"auxos"),"marshal a returned AML string with bounds");
		check(acpi_interpreter_evaluate_integer("\\TST0.BADT",&value)==EPROTO,
			"reject an integer request for a package result");
		check(acpi_interpreter_evaluate_integer("\\TST0.NONE",&value)==ENOENT,
			"distinguish an absent method from a type error");
		check(!acpi_namespace_scan(),"enumerate the controlled ACPI namespace");
		tst0=device_find_by_id("acpi:\\TST0");
		check(tst0&&tst0->acpi&&!strcmp(tst0->acpi->hid,"AUX0001"),
			"bind a present ACPI device through its _HID");
		check(tst0&&tst0->acpi&&!strcmp(tst0->acpi->cid,"AUX0002")&&
			tst0->acpi->uid==42,"decode ACPI _CID and integer _UID");
		check(!acpi_device_resource_memory(tst0?tst0->acpi:NULL,0,&value,&array[0])&&
			value==0x20000000&&array[0]==0x1000,
			"decode an ACPI memory _CRS resource");
		check(!acpi_device_property_u32(tst0?tst0->acpi:NULL,"test-u32",&property)&&
			property==0x12345678,"decode an ACPI _DSD scalar property");
		check(!acpi_device_property_u64_array(tst0?tst0->acpi:NULL,"test-array",
			array,3,&count)&&count==3&&array[0]==1&&array[1]==2&&array[2]==3,
			"decode an ACPI _DSD array property");
		check(!acpi_device_property_string(tst0?tst0->acpi:NULL,"test-string",
			string,sizeof(string))&&!strcmp(string,"auxos-property"),
			"decode an ACPI _DSD string property");
		check(!acpi_device_property_type(tst0?tst0->acpi:NULL,"test-reference",&kind)&&
			kind==ACPI_PROPERTY_REFERENCE,"preserve an ACPI _DSD reference property");
		check(!device_find_by_id("acpi:\\TST1")&&!device_find_by_id("acpi:\\TST2")&&
			!device_find_by_id("acpi:\\TST3"),
			"skip disabled, invalid _STA and invalid _CRS namespace objects");
		tst4=device_find_by_id("acpi:\\TST4");
		check(tst4&&tst4->driver&&!strcmp(tst4->driver->id,"ns16550"),
			"match PRP0001 through its _DSD compatible property");
		tst5=device_find_by_id("acpi:\\TST5");
		check(tst5&&tst5->acpi&&tst5->acpi->uid_string&&
			!strcmp(tst5->acpi->uid_string,"dependency-user"),
			"decode a string ACPI _UID");
		check(!acpi_device_depends(tst5?tst5->acpi:NULL,0,&dependency)&&dependency&&
			!strcmp(dependency,"\\TST0"),"decode an ACPI _DEP reference");
		check(!acpi_interpreter_evaluate_integer("\\TST0.INCT",&value)&&value==1,
			"keep _INI side effects single across namespace enumeration");
		acpi_snapshot_unref(snapshot);
	}
	free(fixture);
	log_info("ACPI interpreter self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	acpi_interpreter,"acpi-interpreter",
	"ACPI interpreter and AML fixture self test",interpreter_selftest,SELFTEST_DEFAULT
);
