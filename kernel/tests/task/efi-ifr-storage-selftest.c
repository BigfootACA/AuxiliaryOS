/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-ifr-storage-test"
#include"../../uefi/providers/hii/ifr-private.h"
#include"../../uefi/providers/hii/config-private.h"
#include"../../uefi/providers/hii/form-browser-private.h"
#include"../../uefi/providers/input/input-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/core/cmdline.h>
#include<kernel/task/task.h>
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
static const efi_guid browser_guid=EFI_FORM_BROWSER2_PROTOCOL_GUID;

static void append(ifr_fixture*fixture,const void*data,size_t size){
	memcpy(fixture->bytes+fixture->at,data,size);
	fixture->at+=size;
}

static void begin_store(ifr_fixture*fixture,uint16_t size){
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
		.size=size,
	};
	append(fixture,&store,sizeof(store));
	append(fixture,"Config",sizeof("Config"));
}

static void begin(ifr_fixture*fixture){
	begin_store(fixture,6);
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

static void form_begin(ifr_fixture*fixture,efi_form_id id){
	efi_ifr_form form={.header={EFI_IFR_FORM_OP,sizeof(form),1},.id=id,.title=4};
	append(fixture,&form,sizeof(form));
}

static void opcode_end(ifr_fixture*fixture){
	static const efi_ifr_op_header close={EFI_IFR_END_OP,sizeof(close),0};
	append(fixture,&close,sizeof(close));
}

static void question_start(
	ifr_fixture*fixture,uint8_t opcode,uint8_t extra,bool scope,uint16_t id,uint16_t store,uint16_t offset
){
	efi_ifr_op_header header={.opcode=opcode,.length=sizeof(efi_ifr_op_header)+sizeof(efi_ifr_question_header)+extra,.scope=scope};
	efi_ifr_question_header question={
		.header={3,4},.question_id=id,.varstore_id=store,
		.varstore_info.var_offset=offset,
	};
	append(fixture,&header,sizeof(header));
	append(fixture,&question,sizeof(question));
}

static void append_numeric(
	ifr_fixture*fixture,uint8_t opcode,uint16_t id,uint16_t offset,uint8_t width,uint8_t flags,
	uint64_t minimum,uint64_t maximum,uint64_t step,bool scope
){
	question_start(fixture,opcode,1+width*3,scope,id,1,offset);
	append(fixture,&flags,1);
	append(fixture,&minimum,width);
	append(fixture,&maximum,width);
	append(fixture,&step,width);
}

static void append_checkbox(ifr_fixture*fixture,uint16_t id,uint16_t offset,uint8_t flags){
	question_start(fixture,EFI_IFR_CHECKBOX_OP,1,false,id,1,offset);
	append(fixture,&flags,1);
}

static void append_string(ifr_fixture*fixture,uint16_t id,uint16_t offset,uint8_t minimum,uint8_t maximum){
	question_start(fixture,EFI_IFR_STRING_OP,3,false,id,1,offset);
	append(fixture,&minimum,1);
	append(fixture,&maximum,1);
	static const uint8_t flags=0;
	append(fixture,&flags,1);
}

static void append_password(ifr_fixture*fixture,uint16_t id,uint16_t offset,uint16_t minimum,uint16_t maximum){
	question_start(fixture,EFI_IFR_PASSWORD_OP,4,false,id,1,offset);
	append(fixture,&minimum,sizeof(minimum));
	append(fixture,&maximum,sizeof(maximum));
}

static void append_action(ifr_fixture*fixture,uint16_t id){
	question_start(fixture,EFI_IFR_ACTION_OP,2,false,id,1,0);
	static const efi_string_id config=1;
	append(fixture,&config,sizeof(config));
}

static void append_ref(ifr_fixture*fixture,uint16_t id,efi_form_id form){
	question_start(fixture,EFI_IFR_REF_OP,2,false,id,0,0);
	append(fixture,&form,sizeof(form));
}

static void append_option(ifr_fixture*fixture,uint16_t title,uint8_t flags,uint8_t type,uint64_t value,uint8_t width){
	efi_ifr_op_header header={.opcode=EFI_IFR_ONE_OF_OPTION_OP,.length=6+width};
	append(fixture,&header,sizeof(header));
	append(fixture,&title,sizeof(title));
	append(fixture,&flags,1);
	append(fixture,&type,1);
	append(fixture,&value,width);
}

static void append_default(ifr_fixture*fixture,uint8_t type,uint64_t value,uint8_t width){
	efi_ifr_op_header header={.opcode=EFI_IFR_DEFAULT_OP,.length=5+width};
	append(fixture,&header,sizeof(header));
	static const uint16_t standard=0;
	append(fixture,&standard,sizeof(standard));
	append(fixture,&type,1);
	append(fixture,&value,width);
}

static void questions(void){
	ifr_fixture fixture;
	begin_store(&fixture,64);
	form_begin(&fixture,7);
	append_numeric(&fixture,EFI_IFR_ONE_OF_OP,1,0,1,EFI_IFR_NUMERIC_SIZE_1,10,12,1,true);
	append_option(&fixture,5,0,EFI_IFR_TYPE_NUM_SIZE_8,10,1);
	append_option(&fixture,6,EFI_IFR_OPTION_DEFAULT,EFI_IFR_TYPE_NUM_SIZE_8,11,1);
	append_default(&fixture,EFI_IFR_TYPE_NUM_SIZE_8,11,1);
	opcode_end(&fixture);
	append_numeric(&fixture,EFI_IFR_NUMERIC_OP,2,1,2,EFI_IFR_NUMERIC_SIZE_2,0x0100,0x0200,2,true);
	append_default(&fixture,EFI_IFR_TYPE_NUM_SIZE_16,0x0123,2);
	opcode_end(&fixture);
	append_checkbox(&fixture,3,4,EFI_IFR_CHECKBOX_DEFAULT);
	append_string(&fixture,4,8,1,8);
	append_password(&fixture,5,24,1,4);
	append_action(&fixture,6);
	append_ref(&fixture,7,8);
	opcode_end(&fixture);
	form_begin(&fixture,8);
	append_numeric(&fixture,EFI_IFR_NUMERIC_OP,8,40,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,false);
	opcode_end(&fixture);
	end(&fixture);
	efi_hii_ifr ifr={0};
	if(check(efi_hii_ifr_parse(fixture.bytes,fixture.at,&ifr)==EFI_SUCCESS,"parse scoped editable questions, options and defaults")){
		container_val(set,list_first(ifr.sets),efi_hii_ifr_set,node);
		container_val(page,list_first(set->forms),efi_hii_ifr_form,node);
		efi_hii_ifr_question*one_of=efi_hii_ifr_question_find(set,1);
		efi_hii_ifr_question*numeric=efi_hii_ifr_question_find(set,2);
		efi_hii_ifr_question*checkbox=efi_hii_ifr_question_find(set,3);
		efi_hii_ifr_question*text=efi_hii_ifr_question_find(set,4);
		efi_hii_ifr_question*password=efi_hii_ifr_question_find(set,5);
		efi_hii_ifr_question*action=efi_hii_ifr_question_find(set,6);
		efi_hii_ifr_question*ref=efi_hii_ifr_question_find(set,7);
		size_t options=0,count=0;
		for(list*l=list_first(page?page->questions:NULL);l;l=list_next(l))count++;
		for(list*l=list_first(one_of?one_of->options:NULL);l;l=list_next(l))options++;
		check(one_of&&one_of->width==1&&options==2&&one_of->has_default&&one_of->default_value==11,
			"one-of owns complete option values and their standard default");
		check(numeric&&numeric->width==2&&numeric->minimum==0x100&&numeric->maximum==0x200&&
			numeric->step==2&&numeric->default_value==0x123,"wide numeric fields retain exact bounds and default");
		check(checkbox&&checkbox->default_value==1,"checkbox default flag is retained");
		check(text&&text->width==18&&text->min_units==1&&text->max_units==8&&text->text,
			"string question reserves UTF16 storage including terminator");
		check(password&&password->width==10&&password->max_units==4&&password->text,
			"password question owns bounded UTF16 storage");
		check(action&&action->width==0&&ref&&ref->navigation==8&&count==7,
			"action and reference questions remain navigable without storage bytes");
	}
	efi_hii_ifr_free(&ifr);
	check(!ifr.sets&&!ifr.metadata,"question metadata teardown releases UTF16 storage");
	begin(&fixture);
	form_begin(&fixture,7);
	append_option(&fixture,5,0,EFI_IFR_TYPE_NUM_SIZE_8,10,1);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"one-of options require an enclosing question scope");
	begin(&fixture);
	form_begin(&fixture,7);
	append_default(&fixture,EFI_IFR_TYPE_NUM_SIZE_8,10,1);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"defaults require an enclosing question scope");
	begin(&fixture);
	form_begin(&fixture,7);
	append_checkbox(&fixture,1,0,0);
	append_checkbox(&fixture,1,1,0);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"question IDs remain unique across all forms in a formset");
	begin(&fixture);
	form_begin(&fixture,7);
	append_numeric(&fixture,EFI_IFR_NUMERIC_OP,1,5,2,EFI_IFR_NUMERIC_SIZE_2,0,9,1,false);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"editable questions cannot cross their varstore bounds");
}

typedef struct browser_send_context{
	efi_form_browser_state*browser;
	uint64_t args[7];
	efi_status status;
}browser_send_context;

static int browser_send_worker(void*data){
	browser_send_context*context=data;
	context->status=efi_hii_browser_method(context->browser,EFI_FORM_BROWSER_SEND_FORM,context->args);
	return 0;
}

static bool browser_ready(efi_form_browser_state*browser){
	for(unsigned i=0;i<2000;i++){
		if(efi_hii_browser_ready(browser))return true;
		task_msleep(1);
	}
	return false;
}

static bool keyboard_ready(efi_form_browser_state*browser){
	efi_input_state*input=efi_provider_state(browser->hii->domain,EFI_PROVIDER_INPUT);
	for(unsigned i=0;i<2000;i++){
		if(efi_input_keyboard_present(input))return true;
		task_msleep(1);
	}
	return false;
}

static task*browser_start(browser_send_context*context){
	task*worker=task_create_kernel_ex("efi-form-browser",browser_send_worker,context,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return NULL;
	if(task_start(worker)){
		task_free(worker);
		return NULL;
	}
	return worker;
}

static bool browser_finish(task*worker,browser_send_context*context){
	if(!worker)return false;
	int code=-1;
	bool joined=!task_join(worker,&code)&&!code;
	return check(joined&&context->status==EFI_SUCCESS,"SendForm blocks until the interactive session ends");
}

static void browser_fixture(ifr_fixture*fixture){
	begin(fixture);
	uint16_t store_size=64;
	memcpy(fixture->bytes+fixture->store+offsetof(efi_ifr_varstore_efi,size),&store_size,sizeof(store_size));
	form_begin(fixture,7);
	append_numeric(fixture,EFI_IFR_NUMERIC_OP,1,0,1,EFI_IFR_NUMERIC_SIZE_1,1,20,1,true);
	append_default(fixture,EFI_IFR_TYPE_NUM_SIZE_8,2,1);
	opcode_end(fixture);
	append_checkbox(fixture,2,1,0);
	append_numeric(fixture,EFI_IFR_ONE_OF_OP,3,2,1,EFI_IFR_NUMERIC_SIZE_1,20,22,1,true);
	append_option(fixture,5,0,EFI_IFR_TYPE_NUM_SIZE_8,20,1);
	append_option(fixture,6,0,EFI_IFR_TYPE_NUM_SIZE_8,21,1);
	append_option(fixture,7,0,EFI_IFR_TYPE_NUM_SIZE_8,22,1);
	append_default(fixture,EFI_IFR_TYPE_NUM_SIZE_8,20,1);
	opcode_end(fixture);
	append_string(fixture,4,4,1,4);
	append_password(fixture,5,16,1,4);
	append_action(fixture,6);
	append_ref(fixture,7,8);
	opcode_end(fixture);
	form_begin(fixture,8);
	append_numeric(fixture,EFI_IFR_NUMERIC_OP,8,40,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,false);
	opcode_end(fixture);
	end(fixture);
}

static bool browser_setup(
	efi_hii_database**out_state,efi_form_browser_state**out_browser,efi_domain**out_domain,
	efi_hii_list**out_record,uintn_t*out_local,uintn_t*out_handles
){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create FormBrowser Runtime"))return false;
	if(!check(!efi_execution_tables_create(domain),"publish FormBrowser2 with HII provider"))goto fail;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	efi_hii_database*state=browser?browser->hii:NULL;
	if(!check(browser&&state&&browser->interface,"locate FormBrowser2 provider state"))goto fail;
	ifr_fixture fixture;
	browser_fixture(&fixture);
	efi_hii_list*record=zalloc(sizeof(*record));
	uint8_t*bytes=NULL;
	uintn_t local=0;
	if(!check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)&&record&&
		(bytes=malloc(fixture.at))!=NULL,"allocate browser fixture buffers"))goto fail;
	memcpy(bytes,fixture.bytes,fixture.at);
	memcpy((void*)mm_phys_to_virt(local+528),&fixture_guid,sizeof(fixture_guid));
	memcpy((void*)mm_phys_to_virt(local+560),L"Config",sizeof(L"Config"));
	efi_protocol_view view={0};
	check(efi_protocol_view_get(domain,browser->handle,&browser_guid,&view)==EFI_SUCCESS&&
		view.interface==browser->interface,"FormBrowser2 is installed as its own protocol");
	efi_hii_ifr probe={0};
	check(efi_hii_ifr_parse(bytes,fixture.at,&probe)==EFI_SUCCESS,"browser fixture parses into a formset");
	efi_hii_ifr_free(&probe);
	record->handle=efi_hii_handle_new();
	record->bytes=bytes;
	record->size=fixture.at;
	record->live=true;
	list_obj_add(&state->lists,&record->node);
	uintn_t handle=record->handle;
	memcpy((void*)mm_phys_to_virt(local),&handle,sizeof(handle));
	*out_state=state;
	*out_browser=browser;
	*out_domain=domain;
	*out_record=record;
	*out_local=local;
	*out_handles=local;
	return true;
fail:
	if(domain){
		(void)efi_domain_terminate(domain);
		efi_domain_unref(domain);
	}
	return false;
}

static void browser_teardown(efi_domain*domain,efi_form_browser_state*browser,efi_hii_list*record){
	efi_hii_database*state=browser->hii;
	efi_hii_browser_clear(browser);
	if(record){
		list_obj_strip(&state->lists,&record->node);
		free(record->bytes);
		free(record);
	}
	if(domain){
		(void)efi_domain_terminate(domain);
		efi_domain_unref(domain);
	}
}

static void browser_callback(void){
	efi_hii_database*state=NULL;
	efi_form_browser_state*browser=NULL;
	efi_domain*domain=NULL;
	efi_hii_list*record=NULL;
	uintn_t local=0,handles=0;
	if(!browser_setup(&state,&browser,&domain,&record,&local,&handles))return;
	browser_send_context context={.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	task*worker=browser_start(&context);
	if(!check(worker!=NULL,"start an interactive SendForm worker"))goto done;
	if(!check(browser_ready(browser),"SendForm publishes its active browser session"))goto stop;
	uintn_t size=0;
	memcpy((void*)mm_phys_to_virt(local+512),&size,sizeof(size));
	memcpy((void*)mm_phys_to_virt(local+600),
		L"OFFSET=0&WIDTH=1&VALUE=0c&OFFSET=4&WIDTH=a&VALUE=00000000000000000061"
		L"&OFFSET=10&WIDTH=a&VALUE=00000000000000000070",
		sizeof(L"OFFSET=0&WIDTH=1&VALUE=0c&OFFSET=4&WIDTH=a&VALUE=00000000000000000061"
			L"&OFFSET=10&WIDTH=a&VALUE=00000000000000000070"));
	uint64_t callback[]={browser->interface,local+512,local+600,false,local+528,local+560};
	efi_status callback_status=efi_hii_browser_method(browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback);
	check(callback_status==EFI_SUCCESS,"BrowserCallback updates uncommitted numeric state by config body");
	size=512;
	memcpy((void*)mm_phys_to_virt(local+512),&size,sizeof(size));
	memcpy((void*)mm_phys_to_virt(local+600),L"\0",sizeof(L"\0"));
	callback[3]=true;
	callback_status=efi_hii_browser_method(browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback);
	check(callback_status==EFI_SUCCESS&&
		wcsstr((char16*)mm_phys_to_virt(local+600),L"OFFSET=0&WIDTH=1&VALUE=0c")!=NULL,
		"BrowserCallback retrieves the updated uncommitted value");
	efi_key_data submit={.key={.scan_code=SCAN_F10}};
	check(!efi_hii_browser_key(browser,&submit),"queue an interactive submit key");
	bool completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"submit records the browser action request");
	check(browser->session&&efi_hii_ifr_question_find(browser->session->set,1)->value.u64==12,
		"BrowserCallback and submit preserve the edited numeric value");
stop:
	if(worker){
		efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
		(void)efi_hii_browser_key(browser,&cancel);
		(void)browser_finish(worker,&context);
	}
done:
	browser_teardown(domain,browser,record);
}

static void browser_interactive(void){
	efi_hii_database*state=NULL;
	efi_form_browser_state*browser=NULL;
	efi_domain*domain=NULL;
	efi_hii_list*record=NULL;
	uintn_t local=0,handles=0;
	if(!browser_setup(&state,&browser,&domain,&record,&local,&handles))return;
	browser_send_context context={.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	task*worker=browser_start(&context);
	if(!check(worker!=NULL,"start the QMP-driven SendForm worker"))goto done;
	if(!check(browser_ready(browser)&&keyboard_ready(browser),"wait for the browser and physical keyboard"))goto stop;
	log_info("EFI FormBrowser2 edit ready");
	bool completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	efi_hii_ifr_question*numeric=efi_hii_ifr_question_find(browser->session->set,1);
	efi_hii_ifr_question*checkbox=efi_hii_ifr_question_find(browser->session->set,2);
	efi_hii_ifr_question*one_of=efi_hii_ifr_question_find(browser->session->set,3);
	efi_hii_ifr_question*string=efi_hii_ifr_question_find(browser->session->set,4);
	efi_hii_ifr_question*password=efi_hii_ifr_question_find(browser->session->set,5);
	efi_hii_ifr_question*action=efi_hii_ifr_question_find(browser->session->set,6);
	check(numeric&&numeric->changed&&numeric->value.u64==3,"QMP plus edits a numeric question");
	check(checkbox&&checkbox->changed&&checkbox->value.b,"QMP space toggles a checkbox");
	check(one_of&&one_of->changed&&one_of->value.u64==21,"QMP right cycles a one-of option");
	check(string&&string->changed&&!wcscmp(string->text,L"ab"),"QMP edits a bounded UTF16 string");
	check(password&&password->changed&&!wcscmp(password->text,L"xy"),"QMP edits a bounded password");
	check(action&&action->changed,"QMP Enter activates an action question");
	check(browser->session->form&&browser->session->form->id==8,"QMP Enter follows a reference form");
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"QMP F10 submits the edited form");
	efi_hii_browser_clear(browser);
	context=(browser_send_context){.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"restart SendForm for defaults and cancellation"))goto done;
	log_info("EFI FormBrowser2 defaults ready");
	completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	numeric=efi_hii_ifr_question_find(browser->session->set,1);
	checkbox=efi_hii_ifr_question_find(browser->session->set,2);
	one_of=efi_hii_ifr_question_find(browser->session->set,3);
	string=efi_hii_ifr_question_find(browser->session->set,4);
	password=efi_hii_ifr_question_find(browser->session->set,5);
	check(numeric&&numeric->value.u64==2&&!checkbox->value.b&&one_of&&one_of->value.u64==20&&
		string&&!string->text[0]&&password&&!password->text[0],"QMP F9 restores every form default");
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_EXIT,"QMP Escape cancels the form");
stop:
	if(worker){
		efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
		(void)efi_hii_browser_key(browser,&cancel);
		(void)browser_finish(worker,&context);
	}
done:
	browser_teardown(domain,browser,record);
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

static void release_domain(void*data){
	efi_domain_unref(data);
}

static task*guest_start(efi_domain*domain,const char*path){
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args(
		"efi-form-browser-guest",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain
	);
	if(child&&task_start(child)){
		user_task_discard(child);
		child=NULL;
	}
	return child;
}

static bool guest_ready(efi_form_browser_state*browser,task*child){
	task*pin=task_get(child);
	bool ready=false;
	for(unsigned i=0;i<5000;i++){
		if(efi_hii_browser_ready(browser)){
			ready=true;
			break;
		}
		if(pin->state==TASK_ZOMBIE)break;
		task_msleep(1);
	}
	task_put(pin);
	return ready;
}

static void guest_cross_runtime(efi_hii_database*source){
	if(!source||!list_first(source->lists))return;
	efi_hii_list*record=container_of(list_first(source->lists),efi_hii_list,node);
	uintn_t handle=record->handle;
	efi_domain*foreign=efi_domain_create(2,EFI_EXECUTION_EL0);
	if(!check(foreign!=NULL,"create a second FormBrowser2 Runtime"))return;
	if(!check(!efi_execution_tables_create(foreign),"publish FormBrowser2 in the second Runtime"))goto done;
	efi_form_browser_state*browser=efi_provider_state(foreign,EFI_PROVIDER_FORM_BROWSER);
	efi_hii_database*hii=browser?browser->hii:NULL;
	uintn_t local=0;
	if(!check(browser&&hii&&!efi_domain_allocate_owned(
		foreign,efi_bs_data,1,VM_READ|VM_WRITE,&local
	),"allocate a second-Runtime handle array"))goto done;
	memcpy((void*)mm_phys_to_virt(local),&handle,sizeof(handle));
	uint64_t send[]={browser->interface,local,1,0,0,0,0};
	check(efi_hii_browser_method(browser,EFI_FORM_BROWSER_SEND_FORM,send)==EFI_INVALID_PARAMETER,
		"a package-list handle from another Runtime is rejected");
	uint64_t capacity=0,name=0;
	uint64_t callback[]={browser->interface,(uint64_t)(uintn_t)&capacity,local,false,0,name};
	check(efi_hii_browser_method(browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback)==EFI_NOT_READY,
		"BrowserCallback is not ready in a Runtime without an active SendForm");
done:
	(void)efi_domain_terminate(foreign);
	efi_domain_unref(foreign);
}

static void guest(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a guest FormBrowser2 Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish FormBrowser2 for guest fixtures"))goto done;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	efi_hii_database*hii=browser?browser->hii:NULL;
	if(!check(browser&&hii&&browser->interface,"locate the guest FormBrowser2 state"))goto done;
	task*sender=guest_start(domain,"/efi/form-browser-probe.efi");
	if(!check(sender!=NULL,"start the guest ABI SendForm fixture"))goto done;
	bool ready=guest_ready(browser,sender);
	check(ready,"guest SendForm reaches the active browser through the published protocol");
	guest_cross_runtime(hii);
	task*worker=NULL;
	bool callback_ok=false;
	if(ready){
		worker=guest_start(domain,"/efi/form-browser-callback-probe.efi");
		check(worker!=NULL,"start the guest ABI BrowserCallback fixture");
		if(worker){
			task*pin=task_get(worker);
			int code=-1;
			callback_ok=!task_join(worker,&code)&&!code&&pin->image_status_valid&&
				pin->image_status==EFI_SUCCESS;
			task_put(pin);
			check(callback_ok,"guest BrowserCallback handles reentrancy, malformed bodies and package removal");
		}
	}
	efi_key_data key={.key={.scan_code=callback_ok?SCAN_F10:SCAN_ESC}};
	check(efi_hii_browser_key(browser,&key)==EFI_SUCCESS,"release the guest SendForm with a queued key");
	task*pin=task_get(sender);
	int code=-1;
	bool joined=!task_join(sender,&code);
	check(joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"the guest SendForm fixture exits with EFI_SUCCESS");
	task_put(pin);
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"guest SendForm returns the submitted action request");
	efi_hii_browser_clear(browser);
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
	questions();
	browser_callback();
	char qmp[8];
	bool qmp_enabled = cmdline_get_value(qmp, sizeof(qmp), "form_browser_qmp");

	if (qmp_enabled)
		browser_interactive();
	transactions();
	if (qmp_enabled)
		guest();
	native();
	log_info("EFI FormBrowser2 self test done: %u passed, %u failed",passed,failed);
	log_info("EFI IFR storage self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_ifr_storage,"efi-ifr-storage","IFR metadata and native variable routing",ifr_storage_selftest,SELFTEST_ALLOW_ENODEV);
