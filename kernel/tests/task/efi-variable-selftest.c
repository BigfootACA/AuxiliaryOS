/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-variable-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<efi/efi_string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task.h>
#include"../../uefi/domain/variable-store.h"

static_assert(EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_AT==0x27,"UEFI authenticated NV variable attribute ABI");
static_assert(EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_HR_AT_AW==0x3F,"UEFI combined variable attribute ABI");

static unsigned passed,failed;

#define TEST_DIRECTORY "/tmp/efi-variable-selftest"
#define TEST_SLOT(slot) TEST_DIRECTORY "/variables." #slot
#define TEST_TEMP(slot) TEST_DIRECTORY "/variables." #slot ".tmp"
#define TEST_VARIABLE_ATTRIBUTES (EFI_VARIABLE_NON_VOLATILE|\
	EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS)

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static uint32_t test_checksum_update(uint32_t value,const void*data,size_t size){
	const uint8_t*bytes=data;
	for(size_t i=0;i<size;i++){
		value^=bytes[i];
		value*=UINT32_C(0x01000193);
	}
	return value;
}

static uint32_t test_header_checksum(efi_variable_store_header*header){
	efi_variable_store_header copy=*header;
	copy.header_checksum=0;
	return test_checksum_update(UINT32_C(0x811c9dc5),&copy,sizeof(copy));
}

static uint32_t test_record_checksum(
	const efi_variable_store_record*record,const void*name,size_t name_size,
	const void*data,size_t data_size
){
	uint32_t value=test_checksum_update(
		UINT32_C(0x811c9dc5),record,offsetof(efi_variable_store_record,checksum)
	);
	value=test_checksum_update(value,name,name_size);
	return test_checksum_update(value,data,data_size);
}

static void fixture_remove(const char*path){
	file*fo=NULL;
	if(!file_open(NULL,&fo,path,FILE_RW)){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

static bool fixture_reset(void){
	file*directory=NULL;
	int r=file_open(NULL,&directory,TEST_DIRECTORY,FILE_READ|FILE_DIR|FILE_CREATE);
	if(!r&&directory->type!=FILE_FOLDER)r=ENOTDIR;
	if(directory)file_unref(directory);
	if(r)return false;
	fixture_remove(TEST_SLOT(0));
	fixture_remove(TEST_SLOT(1));
	fixture_remove(TEST_TEMP(0));
	fixture_remove(TEST_TEMP(1));
	return true;
}

static int fixture_read(const char*path,void**bytes,size_t*size){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_RW);
	if(!r)r=file_read_all(fo,bytes,size);
	if(fo)file_unref(fo);
	return r;
}

static int fixture_write(const char*path,const void*bytes,size_t size){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_RW|FILE_CREATE);
	if(!r)r=file_truncate(fo,0);
	if(!r&&size)r=file_pwrite(fo,0,bytes,size);
	if(!r)r=file_sync(fo);
	if(fo)file_unref(fo);
	return r;
}

static void fixture_rebuild_checksums(void*bytes,size_t size){
	efi_variable_store_header*header=bytes;
	efi_variable_store_record*record=(void*)((uint8_t*)bytes+sizeof(*header));
	const void*name=(uint8_t*)record+sizeof(*record);
	const void*data=(const uint8_t*)name+record->name_bytes;
	record->checksum=test_record_checksum(record,name,record->name_bytes,data,record->data_bytes);
	header->payload_checksum=test_checksum_update(
		UINT32_C(0x811c9dc5),(uint8_t*)bytes+sizeof(*header),size-sizeof(*header)
	);
	header->header_checksum=test_header_checksum(header);
}

enum fixture_corruption{
	FIXTURE_BAD_MAGIC,
	FIXTURE_BAD_HEADER_CHECKSUM,
	FIXTURE_BAD_RECORD_CHECKSUM,
	FIXTURE_EMBEDDED_NUL,
	FIXTURE_NO_NONVOLATILE,
	FIXTURE_OVERSIZED,
};

static void fixture_corrupt(const char*path,enum fixture_corruption corruption){
	void*bytes=NULL;
	size_t size=0;
	if(corruption==FIXTURE_OVERSIZED){
		size=EFI_VARIABLE_STORE_HEADER_SIZE+EFI_VARIABLE_STORAGE_MAX+1;
		if((bytes=zalloc(size)))fixture_write(path,bytes,size);
		free(bytes);
		return;
	}
	if(fixture_read(path,&bytes,&size)||size<EFI_VARIABLE_STORE_HEADER_SIZE+sizeof(efi_variable_store_record)){
		free(bytes);
		return;
	}
	efi_variable_store_header*header=bytes;
	efi_variable_store_record*record=(void*)((uint8_t*)bytes+sizeof(*header));
	char16*name=(void*)((uint8_t*)record+sizeof(*record));
	switch(corruption){
		case FIXTURE_BAD_MAGIC:header->magic^=1U;break;
		case FIXTURE_BAD_HEADER_CHECKSUM:header->header_checksum^=1U;break;
		case FIXTURE_BAD_RECORD_CHECKSUM:record->checksum^=1U;break;
		case FIXTURE_EMBEDDED_NUL:
			if(record->name_bytes>=4*sizeof(char16))name[0]=0;
			fixture_rebuild_checksums(bytes,size);
			break;
		case FIXTURE_NO_NONVOLATILE:
			record->attributes&=~EFI_VARIABLE_NON_VOLATILE;
			fixture_rebuild_checksums(bytes,size);
			break;
		default:break;
	}
	fixture_write(path,bytes,size);
	free(bytes);
}

static bool fixture_create_valid(const efi_guid*guid){
	static const char16 name[]=L"FixtureVariable";
	static const uint8_t data[]={0x11,0x22};
	efi_domain*domain;
	if(!fixture_reset()||!(domain=efi_domain_create(2,EFI_EXECUTION_EL0)))return false;
	bool success=efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_SUCCESS&&
		efi_variable_set(
			domain,name,guid,EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|
			EFI_VARIABLE_RUNTIME_ACCESS,sizeof(data),data
		)==EFI_SUCCESS;
	efi_variables_detach_store(domain);
	efi_domain_unref(domain);
	return success;
}

static void persistence_basic_tests(const efi_guid*vendor){
	static const char16 name[]=L"PersistentVariable";
	static const char16 second_name[]=L"PersistentSecond";
	static const char16 volatile_name[]=L"VolatileVariable";
	static const uint8_t data[]={1,2,3,4};
	static const uint8_t appended[]={5,6};
	static const uint8_t second_data[]={9};
	efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	efi_domain*rebuilt;
	efi_variable_state state={0};
	uint8_t readback[sizeof(data)+sizeof(appended)]={0};
	uint64_t maximum=0,variable_max=0,before=0,after=0;
	uintn_t size=sizeof(data);
	uint32_t attributes=0;
	if(!fixture_reset()||!domain)return;
	check(efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"attach the persistent variable store");
	check(
		efi_variable_set(domain,name,vendor,TEST_VARIABLE_ATTRIBUTES,sizeof(data),data)==EFI_SUCCESS,
		"commit a nonvolatile runtime variable"
	);
	check(
		efi_variable_set(
			domain,second_name,vendor,EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS,
			sizeof(second_data),second_data
		)==EFI_SUCCESS,"commit a boot-service nonvolatile variable"
	);
	check(!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&before,&variable_max),
		"read quota after persistence writes");
	efi_variables_detach_store(domain);
	efi_domain_unref(domain);

	rebuilt=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(rebuilt&&efi_variables_attach_store(rebuilt,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"rebuild a domain from its persistent store");
	check(
		rebuilt&&!efi_variable_get(rebuilt,name,vendor,&attributes,&size,readback)&&
		size==sizeof(data)&&attributes==TEST_VARIABLE_ATTRIBUTES&&!memcmp(readback,data,sizeof(data)),
		"reload preserves GUID, name, attributes, and data"
	);
	size=sizeof(second_data);
	check(
		rebuilt&&!efi_variable_get(rebuilt,second_name,vendor,NULL,&size,readback)&&
		size==sizeof(second_data)&&!memcmp(readback,second_data,sizeof(second_data)),
		"reload preserves a boot-service-only variable"
	);
	check(
		rebuilt&&!efi_variable_query(rebuilt,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&after,&variable_max)&&
		after==before,"reload preserves the storage quota"
	);
	check(rebuilt&&!efi_variable_get_state(rebuilt,&state)&&state.generation==2,
		"reload restores the persistent generation");
	check(
		rebuilt&&efi_variable_set(
			rebuilt,volatile_name,vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,
			sizeof(data),data
		)==EFI_SUCCESS,"commit a volatile runtime variable"
	);
	check(
		rebuilt&&!efi_variable_get_state(rebuilt,&state)&&state.generation==2,
		"volatile writes do not advance the persistent generation"
	);
	check(rebuilt&&efi_variable_set(rebuilt,volatile_name,vendor,0,0,NULL)==EFI_SUCCESS,
		"delete a volatile variable");
	check(
		rebuilt&&efi_variable_set(
			rebuilt,name,vendor,TEST_VARIABLE_ATTRIBUTES|EFI_VARIABLE_APPEND_WRITE,
			sizeof(appended),appended
		)==EFI_SUCCESS,"append to a nonvolatile runtime variable"
	);
	check(rebuilt&&efi_variable_set(rebuilt,second_name,vendor,0,0,NULL)==EFI_SUCCESS,
		"delete a nonvolatile variable");
	if(rebuilt){
		efi_variables_detach_store(rebuilt);
		efi_domain_unref(rebuilt);
	}

	rebuilt=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(rebuilt&&efi_variables_attach_store(rebuilt,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"reload after append and delete");
	size=sizeof(readback);
	attributes=0;
	check(
		rebuilt&&!efi_variable_get(rebuilt,name,vendor,&attributes,&size,readback)&&
		size==sizeof(data)+sizeof(appended)&&attributes==TEST_VARIABLE_ATTRIBUTES&&
		!memcmp(readback,data,sizeof(data))&&!memcmp(readback+sizeof(data),appended,sizeof(appended)),
		"APPEND_WRITE persists in order without becoming a stored attribute"
	);
	size=sizeof(readback);
	check(rebuilt&&efi_variable_get(rebuilt,second_name,vendor,NULL,&size,readback)==EFI_NOT_FOUND,
		"a deleted variable stays absent after reload");
	if(rebuilt){
		efi_variables_detach_store(rebuilt);
		efi_domain_unref(rebuilt);
	}
}

static void persistence_recovery_tests(const efi_guid*vendor){
	static const char16 name[]=L"RecoveryVariable";
	static const uint8_t older[]={0xAA};
	static const uint8_t newer[]={0xBB};
	static const char torn[]="torn temporary write";
	efi_domain*domain;
	efi_variable_state state={0};
	uint8_t readback[sizeof(older)]={0};
	uintn_t size=sizeof(readback);
	unsigned newest;
	if(!fixture_reset())return;
	domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(domain&&efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"attach a store for crash recovery");
	check(
		domain&&efi_variable_set(domain,name,vendor,TEST_VARIABLE_ATTRIBUTES,sizeof(older),older)==EFI_SUCCESS&&
		efi_variable_set(domain,name,vendor,TEST_VARIABLE_ATTRIBUTES,sizeof(newer),newer)==EFI_SUCCESS,
		"write two committed generations"
	);
	check(domain&&!efi_variable_get_state(domain,&state)&&state.generation==2,
		"read the current persistent generation");
	newest=(unsigned)(state.generation&1U);
	efi_variables_detach_store(domain);
	efi_domain_unref(domain);

	fixture_write(newest?TEST_TEMP(1):TEST_TEMP(0),torn,sizeof(torn));
	domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(domain&&efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"ignore a torn temporary file");
	check(
		domain&&!efi_variable_get(domain,name,vendor,NULL,&size,readback)&&
		size==sizeof(newer)&&!memcmp(readback,newer,sizeof(newer)),
		"the committed slot remains visible beside a torn temporary file"
	);
	efi_variables_detach_store(domain);
	efi_domain_unref(domain);

	fixture_corrupt(newest?TEST_SLOT(1):TEST_SLOT(0),FIXTURE_BAD_MAGIC);
	domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(domain&&efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"recover the older slot after the newest slot is torn");
	size=sizeof(readback);
	check(
		domain&&!efi_variable_get(domain,name,vendor,NULL,&size,readback)&&
		size==sizeof(older)&&!memcmp(readback,older,sizeof(older)),
		"recovery returns the previous committed generation"
	);
	efi_variables_detach_store(domain);
	efi_domain_unref(domain);

	fixture_corrupt(newest?TEST_SLOT(0):TEST_SLOT(1),FIXTURE_BAD_MAGIC);
	domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(domain&&efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_COMPROMISED_DATA,
		"reject a store with no valid slot");
	if(domain)efi_domain_unref(domain);
}

static void persistence_merge_tests(const efi_guid*vendor){
	static const char16 volatile_name[]=L"VolatileBeforeAttach";
	static const char16 persistent_name[]=L"FixtureVariable";
	static const uint8_t volatile_data[]={0x33,0x44};
	static const uint8_t persistent_data[]={0x11,0x22};
	uint8_t readback[sizeof(volatile_data)]={0};
	uintn_t size=sizeof(readback);
	if(!fixture_create_valid(vendor)){
		check(false,"create a store for attach merging");
		fixture_reset();
		return;
	}
	efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(
		domain&&efi_variable_set(
			domain,volatile_name,vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,
			sizeof(volatile_data),volatile_data
		)==EFI_SUCCESS,"create a volatile variable before store attachment"
	);
	check(domain&&efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"attach a persistent store to a nonempty Runtime");
	size=sizeof(readback);
	check(
		domain&&!efi_variable_get(domain,persistent_name,vendor,NULL,&size,readback)&&
		size==sizeof(persistent_data)&&!memcmp(readback,persistent_data,sizeof(persistent_data)),
		"store attachment loads persistent variables"
	);
	size=sizeof(readback);
	check(
		domain&&!efi_variable_get(domain,volatile_name,vendor,NULL,&size,readback)&&
		size==sizeof(volatile_data)&&!memcmp(readback,volatile_data,sizeof(volatile_data)),
		"store attachment preserves existing volatile variables"
	);
	if(domain){
		efi_variables_detach_store(domain);
		efi_domain_unref(domain);
	}
	fixture_reset();
}

static void persistence_malformed_tests(const efi_guid*vendor){
	static const struct{
		enum fixture_corruption corruption;
		const char*description;
	}cases[]={
		{FIXTURE_BAD_HEADER_CHECKSUM,"reject a bad header checksum"},
		{FIXTURE_BAD_RECORD_CHECKSUM,"reject a bad record checksum"},
		{FIXTURE_EMBEDDED_NUL,"reject an embedded NUL in a persistent name"},
		{FIXTURE_NO_NONVOLATILE,"reject a persistent record without its nonvolatile attribute"},
		{FIXTURE_OVERSIZED,"reject an oversized persistent record"},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		check(fixture_create_valid(vendor),"create a valid store fixture");
		fixture_corrupt(TEST_SLOT(1),cases[i].corruption);
		efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0);
		check(
			domain&&efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_COMPROMISED_DATA,
			cases[i].description
		);
		if(domain)efi_domain_unref(domain);
	}
}

static void quota_tests(efi_domain*domain,const efi_guid*vendor){
	uint8_t*data=malloc(EFI_VARIABLE_DATA_MAX);
	char16 name[]=L"Quota00";
	uint64_t maximum=0,remaining=0,variable_max=0,before=0;
	unsigned count=0;
	check(data!=NULL,"allocate a full-size variable fixture");
	if(!data)return;
	memset(data,0xA5,EFI_VARIABLE_DATA_MAX);
	for(unsigned i=0;i<32;i++){
		name[5]=L'0'+i/10;
		name[6]=L'0'+i%10;
		if(efi_variable_set(domain,name,vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,EFI_VARIABLE_DATA_MAX,data)!=EFI_SUCCESS)break;
		count++;
	}
	check(count>0&&count<16,"the storage quota rejects large variables before unbounded heap use");
	check(!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&before,&variable_max),"read the exhausted quota");
	check(
		efi_variable_set(domain,L"Excess",vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,EFI_VARIABLE_DATA_MAX,data)==EFI_OUT_OF_RESOURCES,
		"an exhausted store reports out of resources"
	);
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&remaining==before,
		"a rejected allocation does not consume storage quota"
	);
	for(unsigned i=0;i<count;i++){
		name[5]=L'0'+i/10;
		name[6]=L'0'+i%10;
		if(efi_variable_set(domain,name,vendor,0,0,NULL)!=EFI_SUCCESS){
			check(false,"remove a quota fixture");
			break;
		}
	}
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&remaining==maximum,
		"quota fixture cleanup releases every variable"
	);
	free(data);
}

typedef struct variable_worker_context{
	efi_domain*domain;
	uint8_t value;
}variable_worker_context;

static int variable_worker(void*argument){
	variable_worker_context*context=argument;
	const efi_guid guid={0};
	static const char16 name[]=L"ConcurrentVariable";
	for(unsigned i=0;i<64;i++)if(efi_variable_set(
		context->domain,name,&guid,TEST_VARIABLE_ATTRIBUTES,sizeof(context->value),&context->value
	)!=EFI_SUCCESS)return EIO;
	return 0;
}

static void persistence_tests(const efi_guid*vendor){
	persistence_basic_tests(vendor);
	persistence_recovery_tests(vendor);
	persistence_merge_tests(vendor);
	persistence_malformed_tests(vendor);
	fixture_reset();
}

static void read_only_tests(const efi_guid*vendor){
	static const char16 name[]=L"ReadOnlyVariable";
	static const uint8_t data[]={1};
	efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	uintn_t size=sizeof(data);
	if(!domain)return;
	check(efi_variable_set(domain,name,vendor,EFI_VARIABLE_RUNTIME_ACCESS|EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(data),data)==EFI_SUCCESS,
		"create a runtime variable before the boot-exit transition");
	efi_variables_mark_read_only(domain);
	size=sizeof(data);
	check(efi_variable_get(domain,name,vendor,NULL,&size,(uint8_t[1]){0})==EFI_SUCCESS,
		"runtime reads remain available after the transition");
	check(efi_variable_set(domain,name,vendor,EFI_VARIABLE_RUNTIME_ACCESS|EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(data),data)
		==EFI_WRITE_PROTECTED,"SetVariable rejects writes after the transition");
	efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static void concurrent_tests(const efi_guid*vendor){
	static const char16 name[]=L"ConcurrentVariable";
	static const efi_guid guid={0};
	efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	efi_domain*rebuilt;
	variable_worker_context contexts[2]={{.domain=domain,.value=1},{.domain=domain,.value=2}};
	task*workers[2]={0};
	efi_variable_state state={0};
	uint8_t final=0,readback=0;
	uintn_t size=sizeof(readback);
	if(!fixture_reset()||!domain)return;
	check(efi_variables_attach_store(domain,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"attach a store for concurrent writers");
	for(size_t i=0;i<ARRAY_SIZE(workers);i++){
		efi_domain_ref(domain);
		workers[i]=task_create_kernel_ex(
			"efi-variable-worker",variable_worker,&contexts[i],TASK_PRIORITY_DEFAULT,false
		);
		if(!workers[i])efi_domain_unref(domain);
		else if(task_start(workers[i])){task_free(workers[i]);workers[i]=NULL;efi_domain_unref(domain);}
		check(workers[i]!=NULL,"start a concurrent variable writer");
	}
	for(size_t i=0;i<ARRAY_SIZE(workers);i++)if(workers[i]){
		int result=-1;
		check(!task_join(workers[i],&result)&&result==0,"concurrent variable writes retain a valid store");
	}
	check(
		!efi_variable_get(domain,name,&guid,NULL,&size,&final)&&size==sizeof(final)&&
		(final==1||final==2),"concurrent commits leave one coherent value");
	check(!efi_variable_get_state(domain,&state)&&state.generation==128,
		"every concurrent update advanced the persistent generation");
	efi_variables_detach_store(domain);
	efi_domain_unref(domain);
	rebuilt=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(rebuilt&&efi_variables_attach_store(rebuilt,TEST_DIRECTORY,"variables")==EFI_SUCCESS,
		"reload after concurrent updates");
	size=sizeof(readback);
	check(
		rebuilt&&!efi_variable_get(rebuilt,name,&guid,NULL,&size,&readback)&&
		size==sizeof(readback)&&readback==final,
		"the last concurrent value survives a rebuild");
	if(rebuilt){
		efi_domain_unref(rebuilt);
	}
	fixture_reset();
	(void)vendor;
}

static int efi_variable_selftest(void){
	static const char16 first_name[]=L"TestVariable";
	static const char16 second_name[]=L"SecondVariable";
	static const efi_guid vendor={0x83f7d7c0,0x7d0a,0x4f1c,{0x8e,0x24,0x51,0x42,0x3c,0x4d,0xb1,0x01}};
	static const uint8_t first_data[]={0x10,0x20,0x30};
	static const uint8_t append_data[]={0x40,0x50};
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_domain*foreign=efi_domain_create(6,EFI_EXECUTION_EL0);
	uintn_t size;
	uint32_t attributes=0;
	uint64_t maximum=0,remaining=0,variable_max=0;
	uint8_t readback[sizeof(first_data)+sizeof(append_data)]={0};
	char16 next_name[32]={0};
	efi_guid next_guid={0};
	passed=failed=0;
	check(domain&&foreign,"create independent variable stores");
	if(!domain||!foreign)goto done;
	persistence_tests(&vendor);
	read_only_tests(&vendor);
	concurrent_tests(&vendor);
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(first_data),first_data)==EFI_SUCCESS,
		"create a volatile EFI variable"
	);
	size=0;
	check(
		efi_variable_get(domain,first_name,&vendor,&attributes,&size,NULL)==EFI_BUFFER_TOO_SMALL&&
		size==sizeof(first_data)&&attributes==EFI_VARIABLE_BOOTSERVICE_ACCESS,
		"GetVariable reports size and attributes before copying"
	);
	size=sizeof(readback);
	check(
		!efi_variable_get(domain,first_name,&vendor,&attributes,&size,readback)&&
		size==sizeof(first_data)&&!memcmp(readback,first_data,sizeof(first_data)),
		"GetVariable returns data from the owning Runtime"
	);
	size=sizeof(readback);
	check(
		efi_variable_get(foreign,first_name,&vendor,NULL,&size,readback)==EFI_NOT_FOUND,
		"a foreign Runtime cannot read another Runtime's variables"
	);
	check(
		efi_variable_set(
			domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,sizeof(append_data),append_data
		)==EFI_SUCCESS,
		"APPEND_WRITE extends an existing variable transactionally"
	);
	size=sizeof(readback);
	check(
		!efi_variable_get(domain,first_name,&vendor,NULL,&size,readback)&&size==sizeof(readback)&&
		!memcmp(readback,first_data,sizeof(first_data))&&!memcmp(readback+sizeof(first_data),append_data,sizeof(append_data)),
		"appended variable data remains ordered and bounded"
	);
	check(
		efi_variable_set(domain,second_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(first_data),first_data)==EFI_SUCCESS,
		"create a second variable for enumeration"
	);
	size=sizeof(next_name);
	check(
		!efi_variable_next(domain,&size,next_name,&next_guid)&&!ustrcmp(next_name,first_name)&&
		!memcmp(&next_guid,&vendor,sizeof(vendor)),
		"GetNextVariableName returns the first variable"
	);
	size=sizeof(next_name);
	check(
		!efi_variable_next(domain,&size,next_name,&next_guid)&&!ustrcmp(next_name,second_name),
		"GetNextVariableName advances from the previous name and GUID"
	);
	size=sizeof(next_name);
	check(efi_variable_next(domain,&size,next_name,&next_guid)==EFI_NOT_FOUND,"enumeration ends after the last variable");
	memcpy(next_name,L"Unknown",sizeof(L"Unknown"));
	size=sizeof(next_name);
	check(
		efi_variable_next(domain,&size,next_name,&next_guid)==EFI_INVALID_PARAMETER,
		"enumeration rejects a name and GUID that do not identify a variable"
	);
	next_name[0]=0;
	size=sizeof(char16);
	check(
		efi_variable_next(domain,&size,next_name,&next_guid)==EFI_BUFFER_TOO_SMALL&&size==sizeof(first_name)&&!next_name[0],
		"a short enumeration buffer reports the needed size without changing its cursor"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,0,NULL)==EFI_SUCCESS,
		"an empty append preserves an existing variable"
	);
	check(
		efi_variable_set(domain,L"Absent",&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,0,NULL)==EFI_SUCCESS,
		"an empty append to a missing variable succeeds without creating it"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_RUNTIME_ACCESS,sizeof(first_data),first_data)==EFI_INVALID_PARAMETER,
		"runtime access requires boot service access"
	);
	check(
		efi_variable_set(
			domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,sizeof(first_data),first_data
		)==EFI_INVALID_PARAMETER,
		"replacement cannot change an existing variable's access attributes"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,EFI_VARIABLE_DATA_MAX+1,first_data)
			==EFI_INVALID_PARAMETER,
		"oversized data is rejected before accessing its buffer"
	);
	check(
		efi_variable_set(
			domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS|
			EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS,
			sizeof(first_data),first_data
		)==EFI_SECURITY_VIOLATION,
		"authenticated variable writes are rejected without an authentication backend"
	);
	check(
		efi_variable_set(
			domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_NON_VOLATILE,sizeof(first_data),first_data
		)==EFI_UNSUPPORTED,
		"volatile storage cannot claim nonvolatile persistence"
	);
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&
		maximum==EFI_VARIABLE_STORAGE_MAX&&remaining<maximum&&variable_max==EFI_VARIABLE_DATA_MAX,
		"QueryVariableInfo reports the quota actually enforced by the store"
	);
	check(
		efi_variable_query(domain,0,&maximum,&remaining,&variable_max)==EFI_INVALID_PARAMETER,
		"QueryVariableInfo requires access attributes"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,0,0,NULL)==EFI_SUCCESS,
		"zero-sized SetVariable deletes a variable without access attributes"
	);
	size=sizeof(readback);
	check(
		efi_variable_get(domain,first_name,&vendor,NULL,&size,readback)==EFI_NOT_FOUND,
		"deleted variables are no longer visible"
	);
	check(
		efi_variable_set(domain,second_name,&vendor,0,sizeof(first_data),first_data)==EFI_SUCCESS,
		"zero Attributes deletes a variable even with nonempty data"
	);
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&remaining==maximum,
		"deleting all variables restores the entire storage quota"
	);
	quota_tests(domain,&vendor);
	check(efi_domain_destroy(domain)==0,"destroy the variable-owning Runtime");
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(first_data),first_data)==EFI_ABORTED,
		"a destroyed Runtime rejects variable writes even when its last reference remains"
	);
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
	log_info("EFI variable self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_variable,"efi-variable","EFI Runtime variable service self test",efi_variable_selftest,SELFTEST_DEFAULT);
