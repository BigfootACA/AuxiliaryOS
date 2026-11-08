/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-ifr-storage-test"
#include"../../uefi/providers/hii/ifr-private.h"
#include"../../uefi/providers/hii/config-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct ifr_fixture{
	uint8_t bytes[1024];
	size_t at;
	size_t package;
	size_t set;
	size_t store;
}ifr_fixture;

static const efi_guid fixture_guid={0x84277712,0x0981,0x4cca,{0x9e,0x65,0xd5,0x10,0x71,0xab,0x19,0x22}};

static void append(ifr_fixture*fixture,const void*data,size_t size){
	memcpy(fixture->bytes+fixture->at,data,size);
	fixture->at+=size;
}

static void begin(ifr_fixture*fixture){
	memzero(fixture,sizeof(*fixture));
	efi_hii_package_list_header list={.guid=fixture_guid};
	append(fixture,&list,sizeof(list));
	fixture->package=fixture->at;
	efi_hii_package_header package={.type=EFI_HII_PACKAGE_FORMS};
	append(fixture,&package,sizeof(package));
	fixture->set=fixture->at;
	efi_ifr_form_set set={.header={EFI_IFR_FORM_SET_OP,sizeof(set),1},.title=1,.help=2};
	memcpy(set.guid,&fixture_guid,sizeof(fixture_guid));
	append(fixture,&set,sizeof(set));
	fixture->store=fixture->at;
	efi_ifr_varstore_efi store={
		.header={EFI_IFR_VARSTORE_EFI_OP,sizeof(store)+sizeof("Config"),0},
		.id=1,
		.guid=fixture_guid,
		.attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS,
		.size=6,
	};
	append(fixture,&store,sizeof(store));
	append(fixture,"Config",sizeof("Config"));
}

static void end(ifr_fixture*fixture){
	static const efi_ifr_op_header end={EFI_IFR_END_OP,sizeof(end),0};
	append(fixture,&end,sizeof(end));
	efi_hii_package_header package={.length=fixture->at-fixture->package,.type=EFI_HII_PACKAGE_FORMS};
	memcpy(fixture->bytes+fixture->package,&package,sizeof(package));
	uint32_t finish=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(finish);
	append(fixture,&finish,sizeof(finish));
	efi_hii_package_list_header list={.guid=fixture_guid,.length=fixture->at};
	memcpy(fixture->bytes,&list,sizeof(list));
}

static bool rejected(ifr_fixture*fixture){
	efi_hii_ifr ifr={0};
	efi_status status=efi_hii_ifr_parse(fixture->bytes,fixture->at,&ifr);
	efi_hii_ifr_free(&ifr);
	return status==EFI_INVALID_PARAMETER;
}

static void parser(void){
	ifr_fixture fixture;
	begin(&fixture);
	efi_ifr_varstore buffer={.header={EFI_IFR_VARSTORE_OP,sizeof(buffer)+sizeof("Buffer"),0},.id=2,.size=8};
	memcpy(buffer.guid,&fixture_guid,sizeof(fixture_guid));
	append(&fixture,&buffer,sizeof(buffer));
	append(&fixture,"Buffer",sizeof("Buffer"));
	efi_ifr_varstore_name_value names={.header={EFI_IFR_VARSTORE_NAME_VALUE_OP,sizeof(names),0},.id=3,.guid=fixture_guid};
	append(&fixture,&names,sizeof(names));
	efi_ifr_form form={.header={EFI_IFR_FORM_OP,sizeof(form),1},.id=7,.title=4};
	append(&fixture,&form,sizeof(form));
	static const efi_ifr_op_header close={EFI_IFR_END_OP,sizeof(close),0};
	append(&fixture,&close,sizeof(close));
	end(&fixture);
	efi_hii_ifr ifr={0};
	if(check(efi_hii_ifr_parse(fixture.bytes,fixture.at,&ifr)==EFI_SUCCESS,"parse real formset, form and all three distinct IFR storage kinds")){
		container_val(set,list_first(ifr.sets),efi_hii_ifr_set,node);
		efi_hii_ifr_store*a=efi_hii_ifr_store_find(set,1),*b=efi_hii_ifr_store_find(set,2),*c=efi_hii_ifr_store_find(set,3);
		check(a&&a->kind==EFI_HII_VARSTORE_EFI&&a->size==6&&a->attributes==EFI_VARIABLE_BOOTSERVICE_ACCESS&&!wcscmp(a->name,L"Config"),
			"EFI varstore retains exact size, attributes and owned UTF16 name");
		check(b&&b->kind==EFI_HII_VARSTORE_BUFFER&&b->size==8&&!wcscmp(b->name,L"Buffer"),"buffer varstore never becomes a direct EFI variable");
		check(c&&c->kind==EFI_HII_VARSTORE_NAME_VALUE&&!c->name&&!c->size,"name-value storage remains named by questions rather than invented buffer bytes");
		container_val(page,list_first(set->forms),efi_hii_ifr_form,node);
		check(page->id==7&&page->title==4&&set->title==1&&set->help==2,"form and formset metadata preserves actual string IDs");
		memset(fixture.bytes,0xff,fixture.at);
		check(!wcscmp(a->name,L"Config")&&!memcmp(&set->guid,&fixture_guid,sizeof(fixture_guid)),"owned metadata survives source package replacement");
	}
	efi_hii_ifr_free(&ifr);
	check(!ifr.sets&&!ifr.metadata&&!ifr.opcodes,"IFR teardown frees all owned stores, names and form records");
	begin(&fixture);
	end(&fixture);
	fixture.bytes[fixture.store+1]=1;
	check(rejected(&fixture),"an opcode cannot be shorter than its two-byte header");
	fixture.bytes[fixture.store+1]=127;
	check(rejected(&fixture),"opcode length cannot escape its package");
	begin(&fixture);
	end(&fixture);
	fixture.bytes[fixture.set+1]&=0x7f;
	check(rejected(&fixture),"a formset must open its scope");
	fixture.bytes[fixture.set+1]|=0x80;
	fixture.bytes[fixture.set+offsetof(efi_ifr_form_set,flags)]=1;
	check(rejected(&fixture),"formset class GUID count must fit complete declared bytes");
	begin(&fixture);
	end(&fixture);
	fixture.bytes[fixture.store+offsetof(efi_ifr_varstore_efi,id)]=0;
	check(rejected(&fixture),"varstore ID zero is invalid");
	begin(&fixture);
	end(&fixture);
	memset(fixture.bytes+fixture.store+offsetof(efi_ifr_varstore_efi,size),0,sizeof(uint16_t));
	check(rejected(&fixture),"buffer EFI varstores require nonzero size");
	begin(&fixture);
	end(&fixture);
	fixture.bytes[fixture.store+offsetof(efi_ifr_varstore_efi,name)]='\0';
	check(rejected(&fixture),"embedded ASCII NUL cannot shorten a varstore name silently");
	fixture.bytes[fixture.store+offsetof(efi_ifr_varstore_efi,name)]=0x80;
	check(rejected(&fixture),"varstore ASCII names reject non-ASCII bytes");
	begin(&fixture);
	end(&fixture);
	fixture.bytes[fixture.store+sizeof(efi_ifr_varstore_efi)+sizeof("Config")-1]='x';
	check(rejected(&fixture),"varstore names require a terminator within their own opcode");
	begin(&fixture);
	size_t size=fixture.at-fixture.store;
	append(&fixture,fixture.bytes+fixture.store,size);
	end(&fixture);
	check(rejected(&fixture),"varstore IDs are unique across kinds inside a formset");
	begin(&fixture);
	append(&fixture,fixture.bytes+fixture.set,sizeof(efi_ifr_form_set));
	end(&fixture);
	check(rejected(&fixture),"a formset cannot nest inside a live formset");
	begin(&fixture);
	append(&fixture,&close,sizeof(close));
	end(&fixture);
	check(rejected(&fixture),"extra END opcodes cannot underflow the scope stack");
	begin(&fixture);
	end(&fixture);
	fixture.bytes[fixture.at-sizeof(uint32_t)-sizeof(close)]=EFI_IFR_TRUE_OP;
	check(rejected(&fixture),"unclosed scopes cannot leak into the next forms package");
	begin(&fixture);
	append(&fixture,&form,sizeof(form));
	append(&fixture,&close,sizeof(close));
	append(&fixture,&form,sizeof(form));
	append(&fixture,&close,sizeof(close));
	end(&fixture);
	check(rejected(&fixture),"form IDs must remain unique within a formset");
	begin(&fixture);
	append(&fixture,&close,sizeof(close));
	efi_ifr_form_set second={.header={EFI_IFR_FORM_SET_OP,sizeof(second)+sizeof(efi_guid),1},.flags=1};
	efi_guid second_guid=fixture_guid;
	second_guid.data1++;
	memcpy(second.guid,&second_guid,sizeof(second_guid));
	append(&fixture,&second,sizeof(second));
	append(&fixture,&fixture_guid,sizeof(fixture_guid));
	append(&fixture,fixture.bytes+fixture.store,sizeof(efi_ifr_varstore_efi)+sizeof("Config"));
	end(&fixture);
	if(check(efi_hii_ifr_parse(fixture.bytes,fixture.at,&ifr)==EFI_SUCCESS,"a second formset may reuse the first formset's storage ID")){
		container_val(set,list_next(list_first(ifr.sets)),efi_hii_ifr_set,node);
		check(set->class_count==1&&!memcmp(&set->classes[0],&fixture_guid,sizeof(fixture_guid))&&efi_hii_ifr_store_find(set,1),
			"formset class IDs and reused storage definitions remain independently owned");
	}
	efi_hii_ifr_free(&ifr);
	begin(&fixture);
	static const efi_ifr_op_header scope={EFI_IFR_VALUE_OP,sizeof(scope),1};
	for(unsigned i=0;i<EFI_HII_IFR_SCOPE_LIMIT;i++)append(&fixture,&scope,sizeof(scope));
	for(unsigned i=0;i<EFI_HII_IFR_SCOPE_LIMIT;i++)append(&fixture,&close,sizeof(close));
	end(&fixture);
	efi_status status=efi_hii_ifr_parse(fixture.bytes,fixture.at,&ifr);
	check(status==EFI_OUT_OF_RESOURCES,"nested scope quota rejects amplification before a stack overflow");
	efi_hii_ifr_free(&ifr);
}

static void release(void*data){
	efi_domain_unref(data);
}

static efi_status increment(void*bytes,size_t size,void*context){
	if(size!=sizeof(uint32_t))return EFI_BAD_BUFFER_SIZE;
	uint32_t value;
	memcpy(&value,bytes,sizeof(value));
	value++;
	memcpy(bytes,&value,sizeof(value));
	return context?EFI_DEVICE_ERROR:EFI_SUCCESS;
}

static int increment_worker(void*data){
	efi_domain*domain=data;
	for(unsigned i=0;i<128;i++){
		if(efi_variable_update(domain,L"Counter",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(uint32_t),increment,NULL)!=EFI_SUCCESS)return EIO;
		task_yield();
	}
	return 0;
}

static void transactions(void){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0),*foreign=efi_domain_create(8,EFI_EXECUTION_EL0);
	if(!check(domain&&foreign,"create isolated variable transaction stores"))goto done;
	uint32_t value=0;
	check(efi_variable_set(domain,L"Counter",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(value),&value)==EFI_SUCCESS,
		"create a real transactional variable");
	uint64_t maximum,remaining,before,limit;
	(void)efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&before,&limit);
	check(efi_variable_update(domain,L"Counter",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(value),increment,(void*)1)==EFI_DEVICE_ERROR,
		"a failing patch propagates its status without committing its private bytes");
	uintn_t size=sizeof(value);
	check(efi_variable_get(domain,L"Counter",&fixture_guid,NULL,&size,&value)==EFI_SUCCESS&&!value,"failed transaction leaves original data untouched");
	check(efi_variable_update(domain,L"Counter",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,1,increment,NULL)==EFI_BAD_BUFFER_SIZE,
		"transaction validates the exact declared storage size before invoking its callback");
	check(efi_variable_update(domain,L"Counter",&fixture_guid,EFI_VARIABLE_ATTRIBUTE_BS_RT,sizeof(value),increment,NULL)==EFI_ACCESS_DENIED,
		"transaction rejects an attribute mismatch instead of changing variable policy");
	check(efi_variable_update(foreign,L"Counter",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(value),increment,NULL)==EFI_NOT_FOUND,
		"transaction cannot access another Runtime's same-name variable");
	task*a=task_create_kernel_ex("efi-variable-a",increment_worker,domain,TASK_PRIORITY_DEFAULT,false);
	task*b=task_create_kernel_ex("efi-variable-b",increment_worker,domain,TASK_PRIORITY_DEFAULT,false);
	if(check(a&&b,"create two concurrent variable update workers")){
		bool started_a=!task_start(a),started_b=!task_start(b);
		check(started_a&&started_b,"start both serialized variable transaction workers");
		int code_a=-1,code_b=-1;
		if(started_a)check(!task_join(a,&code_a)&&!code_a,"first concurrent worker completes every patch");
		else task_free(a);
		if(started_b)check(!task_join(b,&code_b)&&!code_b,"second concurrent worker completes every patch");
		else task_free(b);
		size=sizeof(value);
		check(efi_variable_get(domain,L"Counter",&fixture_guid,NULL,&size,&value)==EFI_SUCCESS&&value==256,
			"concurrent read-modify-write transactions lose no updates");
	}else{
		if(a)task_free(a);
		if(b)task_free(b);
	}
	check(!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&limit)&&remaining==before,
		"temporary update buffers and failed patches consume no persistent variable quota");
	check(!efi_variable_set(domain,L"Counter",&fixture_guid,0,0,NULL),"remove the transaction fixture");
done:
	if(domain){
		(void)efi_domain_terminate(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_terminate(foreign);
		efi_domain_unref(foreign);
	}
}

static void native(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native IFR variable Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish real configuration routing methods"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	size_t regions=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))regions++;
	char*argv[]={"/efi/ifr-variable-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-ifr-variable",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load actual EFI forms and direct-variable configuration fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start IFR variable native fixture");
		user_task_discard(child);
	}else{
		int error=task_join(child,&code);
		check(
			!error&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"actual IFR declarations route, extract and export Runtime variables without ConfigAccess and guard invalid writes"
		);
	}
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	size_t remaining=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))remaining++;
	check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&
		regions==remaining&&!domain->provider_calls,
		"native storage and error paths return every temporary guest mapping and Pool"
	);
	efi_hii_database*state=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	check(state&&!state->bytes&&!domain->variables,"fixture removes every real forms record and variable backing");
	check(!efi_domain_destroy(domain),"destroy Runtime after IFR variable use");
	(void)efi_domain_query(domain,&after);
	check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,"IFR storage teardown reclaims the complete Runtime");
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int ifr_storage_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/ifr-variable-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	parser();
	transactions();
	native();
	log_info("EFI IFR storage self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_ifr_storage,"efi-ifr-storage","IFR metadata and native variable routing",ifr_storage_selftest,SELFTEST_ALLOW_ENODEV);
