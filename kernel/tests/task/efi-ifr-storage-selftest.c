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
static const efi_guid probe_guid={0x11223344,0x5566,0x7788,{0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0}};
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

static efi_status parse_status(ifr_fixture*fixture){
	efi_hii_ifr ifr={0};
	efi_status status=efi_hii_ifr_parse(fixture->bytes,fixture->at,&ifr);
	efi_hii_ifr_free(&ifr);
	return status;
}

static efi_hii_ifr_default*fixture_default(efi_hii_ifr_question*question,uint16_t id){
	for(list*l=list_first(question->defaults);l;l=list_next(l)){
		container_val(value,l,efi_hii_ifr_default,node);
		if(value->id==id)return value;
	}
	return NULL;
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

static void append_ordered(ifr_fixture*fixture,uint16_t id,uint16_t offset,uint8_t containers,uint8_t flags){
	question_start(fixture,EFI_IFR_ORDERED_LIST_OP,2,true,id,1,offset);
	append(fixture,&containers,1);
	append(fixture,&flags,1);
}

static void append_option(ifr_fixture*fixture,uint16_t title,uint8_t flags,uint8_t type,uint64_t value,uint8_t width){
	efi_ifr_op_header header={.opcode=EFI_IFR_ONE_OF_OPTION_OP,.length=6+width};
	append(fixture,&header,sizeof(header));
	append(fixture,&title,sizeof(title));
	append(fixture,&flags,1);
	append(fixture,&type,1);
	append(fixture,&value,width);
}

static void append_default_id(ifr_fixture*fixture,uint16_t id,uint8_t type,uint64_t value,uint8_t width);

static void append_default(ifr_fixture*fixture,uint8_t type,uint64_t value,uint8_t width){
	append_default_id(fixture,0,type,value,width);
}

static void append_default_id(ifr_fixture*fixture,uint16_t id,uint8_t type,uint64_t value,uint8_t width){
	efi_ifr_op_header header={.opcode=EFI_IFR_DEFAULT_OP,.length=5+width};
	append(fixture,&header,sizeof(header));
	append(fixture,&id,sizeof(id));
	append(fixture,&type,1);
	append(fixture,&value,width);
}

static void append_op(ifr_fixture*fixture,uint8_t opcode,bool scope);

static void append_expr_uint8(ifr_fixture*fixture,uint8_t value){
	efi_ifr_uint8 op={.header={EFI_IFR_UINT8_OP,sizeof(op),false},.value=value};
	append(fixture,&op,sizeof(op));
}

static void append_default_expression(
	ifr_fixture*fixture,uint16_t id,uint8_t type,uint8_t opcode,uint8_t left,uint8_t right
){
	efi_ifr_op_header header={.opcode=EFI_IFR_DEFAULT_OP,.length=5,.scope=true};
	append(fixture,&header,sizeof(header));
	append(fixture,&id,sizeof(id));
	append(fixture,&type,1);
	append_op(fixture,EFI_IFR_VALUE_OP,true);
	append_op(fixture,opcode,true);
	append_expr_uint8(fixture,left);
	append_expr_uint8(fixture,right);
	opcode_end(fixture);
	opcode_end(fixture);
	opcode_end(fixture);
}

static void append_op(ifr_fixture*fixture,uint8_t opcode,bool scope){
	efi_ifr_op_header header={.opcode=opcode,.length=sizeof(header),.scope=scope};
	append(fixture,&header,sizeof(header));
}

static void append_eq_id_val(ifr_fixture*fixture,efi_question_id id,uint16_t value){
	efi_ifr_eq_id_val eq={
		.header={EFI_IFR_EQ_ID_VAL_OP,sizeof(eq),false},
		.question_id=id,
		.value=value,
	};
	append(fixture,&eq,sizeof(eq));
}

static void append_condition(
	ifr_fixture*fixture,uint8_t opcode,efi_question_id id,uint16_t value,efi_string_id error
){
	size_t header_size=opcode==EFI_IFR_WARNING_IF_OP?sizeof(efi_ifr_warning):
		opcode==EFI_IFR_INCONSISTENT_IF_OP||opcode==EFI_IFR_NO_SUBMIT_IF_OP?
		sizeof(efi_ifr_condition):sizeof(efi_ifr_op_header);
	efi_ifr_op_header header={.opcode=opcode,.length=header_size,.scope=true};
	append(fixture,&header,sizeof(header));
	if(header_size==sizeof(efi_ifr_condition)){
		append(fixture,&error,sizeof(efi_string_id));
	}else if(header_size==sizeof(efi_ifr_warning)){
		append(fixture,&error,sizeof(efi_string_id));
		static const uint8_t timeout=1;
		append(fixture,&timeout,1);
	}
	append_eq_id_val(fixture,id,value);
	opcode_end(fixture);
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

static void conditions(void){
	ifr_fixture fixture;
	begin_store(&fixture,64);
	form_begin(&fixture,7);
	append_numeric(&fixture,EFI_IFR_NUMERIC_OP,1,0,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,true);
	append_default_id(&fixture,EFI_HII_DEFAULT_CLASS_STANDARD,EFI_IFR_TYPE_NUM_SIZE_8,7,1);
	append_default_id(&fixture,EFI_HII_DEFAULT_CLASS_MANUFACTURING,EFI_IFR_TYPE_NUM_SIZE_8,8,1);
	append_condition(&fixture,EFI_IFR_NO_SUBMIT_IF_OP,1,5,9);
	opcode_end(&fixture);
	append_numeric(&fixture,EFI_IFR_NUMERIC_OP,2,1,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,true);
	append_condition(&fixture,EFI_IFR_SUPPRESS_IF_OP,1,1,0);
	opcode_end(&fixture);
	append_numeric(&fixture,EFI_IFR_NUMERIC_OP,3,2,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,true);
	append_condition(&fixture,EFI_IFR_GRAY_OUT_IF_OP,2,2,0);
	opcode_end(&fixture);
	append_numeric(&fixture,EFI_IFR_ONE_OF_OP,5,20,1,EFI_IFR_NUMERIC_SIZE_1,10,12,1,true);
	append_option(&fixture,5,EFI_IFR_OPTION_DEFAULT,EFI_IFR_TYPE_NUM_SIZE_8,11,1);
	append_option(&fixture,6,EFI_IFR_OPTION_DEFAULT_MFG,EFI_IFR_TYPE_NUM_SIZE_8,12,1);
	append_option(&fixture,7,0,EFI_IFR_TYPE_NUM_SIZE_8,13,1);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	efi_hii_ifr ifr={0};
	if(check(efi_hii_ifr_parse(fixture.bytes,fixture.at,&ifr)==EFI_SUCCESS,
		"parse defaults, options and bounded conditional expressions")){
		container_val(set,list_first(ifr.sets),efi_hii_ifr_set,node);
		container_val(form,list_first(set->forms),efi_hii_ifr_form,node);
		efi_hii_ifr_question*q1=efi_hii_ifr_question_find(set,1);
		efi_hii_ifr_question*q2=efi_hii_ifr_question_find(set,2);
		efi_hii_ifr_question*q3=efi_hii_ifr_question_find(set,3);
		efi_hii_ifr_question*q5=efi_hii_ifr_question_find(set,5);
		efi_hii_ifr_default*mfg=q5?fixture_default(q5,EFI_HII_DEFAULT_CLASS_MANUFACTURING):NULL;
		efi_hii_ifr_eval eval={.set=set,.form=form};
		check(q1&&q1->has_default&&q1->default_value==7&&q1->defaults,
			"standard defaults are retained separately from manufacturing defaults");
		check(q5&&q5->has_default&&q5->default_value==11&&mfg&&mfg->value.u64==12,
			"option default flags populate both standard and manufacturing classes");
		q1->value.u64=1;
		check(efi_hii_ifr_question_state(&eval,q2)==EFI_HII_IFR_DISPLAY_SUPPRESS,
			"suppression expressions hide a dependent question");
		q1->value.u64=0;
		check(efi_hii_ifr_question_state(&eval,q2)==EFI_HII_IFR_DISPLAY_NORMAL,
			"suppression expressions follow the referenced value");
		q2->value.u64=2;
		check(efi_hii_ifr_question_state(&eval,q3)==EFI_HII_IFR_DISPLAY_GRAY_OUT,
			"gray-out expressions make a dependent question read-only");
		q2->value.u64=1;
		check(efi_hii_ifr_question_state(&eval,q3)==EFI_HII_IFR_DISPLAY_NORMAL,
			"gray-out expressions restore editability when false");
		q1->value.u64=5;
		check(efi_hii_ifr_question_problem(&eval,q1,true)==EFI_INVALID_PARAMETER,
			"no-submit expressions reject an invalid submission");
		q1->value.u64=4;
		check(efi_hii_ifr_question_problem(&eval,q1,true)==EFI_SUCCESS,
			"submission recovers after the constrained value changes");
	}
	efi_hii_ifr_free(&ifr);
	begin(&fixture);
	form_begin(&fixture,7);
	append_op(&fixture,EFI_IFR_SUPPRESS_IF_OP,true);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"conditional expressions cannot be empty");
	begin(&fixture);
	form_begin(&fixture,7);
	append_op(&fixture,EFI_IFR_SUPPRESS_IF_OP,true);
	append_op(&fixture,EFI_IFR_AND_OP,true);
	opcode_end(&fixture);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"binary expression operands are mandatory");
	begin(&fixture);
	form_begin(&fixture,7);
	efi_ifr_op_header no_scope={.opcode=EFI_IFR_NO_SUBMIT_IF_OP,.length=4,.scope=false};
	append(&fixture,&no_scope,sizeof(no_scope));
	static const efi_string_id error=9;
	append(&fixture,&error,sizeof(error));
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"conditional statements require a scope");
	begin(&fixture);
	form_begin(&fixture,7);
	append_op(&fixture,EFI_IFR_SUPPRESS_IF_OP,true);
	append_op(&fixture,EFI_IFR_ANIMATION_OP,false);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"unknown expression opcodes are rejected");
	begin(&fixture);
	form_begin(&fixture,7);
	append_op(&fixture,EFI_IFR_SUPPRESS_IF_OP,true);
	for(unsigned i=0;i<EFI_HII_IFR_SCOPE_LIMIT+2;i++)append_op(&fixture,EFI_IFR_NOT_OP,true);
	append_op(&fixture,EFI_IFR_TRUE_OP,false);
	for(unsigned i=0;i<EFI_HII_IFR_SCOPE_LIMIT+2;i++)opcode_end(&fixture);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(parse_status(&fixture)==EFI_OUT_OF_RESOURCES,"expression nesting is bounded");
	begin(&fixture);
	form_begin(&fixture,7);
	append_numeric(&fixture,EFI_IFR_ONE_OF_OP,1,0,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,true);
	append_option(&fixture,5,0,EFI_IFR_TYPE_NUM_SIZE_16,1,2);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"one-of option widths must match the question");
	begin(&fixture);
	form_begin(&fixture,7);
	append_numeric(&fixture,EFI_IFR_NUMERIC_OP,1,0,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,true);
	append_default(&fixture,EFI_IFR_TYPE_NUM_SIZE_16,1,2);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"default widths must match the question");
	begin_store(&fixture,10000);
	form_begin(&fixture,7);
	append_password(&fixture,1,0,1,EFI_HII_IFR_STRING_LIMIT+1);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"password storage cannot exceed the global string bound");
	begin(&fixture);
	form_begin(&fixture,7);
	append_string(&fixture,1,0,0,0);
	opcode_end(&fixture);
	opcode_end(&fixture);
	end(&fixture);
	check(rejected(&fixture),"string questions require nonzero bounded storage");
}

static efi_hii_ifr_expr*expr_new(efi_hii_ifr_expr*nodes,unsigned*used,uint8_t opcode){
	efi_hii_ifr_expr*expr=&nodes[(*used)++];
	memzero(expr,sizeof(*expr));
	expr->opcode=opcode;
	return expr;
}

static efi_hii_ifr_expr*expr_uint(efi_hii_ifr_expr*nodes,unsigned*used,uint64_t value){
	efi_hii_ifr_expr*expr=expr_new(nodes,used,EFI_IFR_UINT64_OP);
	expr->value=value;
	return expr;
}

static efi_hii_ifr_expr*expr_string(efi_hii_ifr_expr*nodes,unsigned*used,const char16*text){
	efi_hii_ifr_expr*expr=expr_new(nodes,used,EFI_IFR_STRING_REF1_OP);
	expr->text=(char16*)text;
	expr->units=wcslen(text);
	return expr;
}

static void expr_child(efi_hii_ifr_expr*parent,efi_hii_ifr_expr*child){
	list_obj_add(&parent->children,&child->node);
}

static bool expr_eval(efi_hii_ifr_expr*expr,const efi_hii_ifr_set*set,efi_hii_ifr_value*value){
	efi_hii_ifr_eval eval={.set=set,.budget=EFI_HII_IFR_EXPR_LIMIT};
	return efi_hii_ifr_expr_eval(&eval,expr,value);
}

static void expressions(void){
	efi_hii_ifr_expr*nodes=malloc(128*sizeof(*nodes));
	if(!check(nodes!=NULL,"allocate expression test nodes"))return;
	memzero(nodes,128*sizeof(*nodes));
	unsigned used=0;
	efi_hii_ifr_value value={0};
	efi_hii_ifr_expr*add=expr_new(nodes,&used,EFI_IFR_ADD_OP);
	expr_child(add,expr_uint(nodes,&used,2));
	expr_child(add,expr_uint(nodes,&used,3));
	check(expr_eval(add,NULL,&value)&&value.number==5,"ADD evaluates both operands");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*equal=expr_new(nodes,&used,EFI_IFR_EQUAL_OP);
	expr_child(equal,add);
	expr_child(equal,expr_uint(nodes,&used,5));
	check(expr_eval(equal,NULL,&value)&&value.number==1,"EQUAL compares expression results");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*conditional=expr_new(nodes,&used,EFI_IFR_CONDITIONAL_OP);
	expr_child(conditional,expr_new(nodes,&used,EFI_IFR_TRUE_OP));
	expr_child(conditional,expr_uint(nodes,&used,7));
	expr_child(conditional,expr_uint(nodes,&used,9));
	check(expr_eval(conditional,NULL,&value)&&value.number==7,"CONDITIONAL selects only the true branch");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*and_expr=expr_new(nodes,&used,EFI_IFR_AND_OP);
	expr_child(and_expr,expr_new(nodes,&used,EFI_IFR_TRUE_OP));
	expr_child(and_expr,expr_new(nodes,&used,EFI_IFR_FALSE_OP));
	check(expr_eval(and_expr,NULL,&value)&&value.number==0,"AND evaluates boolean operands");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*not_expr=expr_new(nodes,&used,EFI_IFR_NOT_OP);
	expr_child(not_expr,expr_new(nodes,&used,EFI_IFR_FALSE_OP));
	check(expr_eval(not_expr,NULL,&value)&&value.number==1,"NOT inverts booleans");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*shift=expr_new(nodes,&used,EFI_IFR_SHIFT_LEFT_OP);
	expr_child(shift,expr_uint(nodes,&used,1));
	expr_child(shift,expr_uint(nodes,&used,4));
	check(expr_eval(shift,NULL,&value)&&value.number==16,"SHIFT_LEFT is bounded by operand width");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*invert=expr_new(nodes,&used,EFI_IFR_BITWISE_NOT_OP);
	expr_child(invert,expr_uint(nodes,&used,0));
	check(expr_eval(invert,NULL,&value)&&value.number==UINT64_MAX,"BITWISE_NOT complements all bits");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*divide=expr_new(nodes,&used,EFI_IFR_DIVIDE_OP);
	expr_child(divide,expr_uint(nodes,&used,7));
	expr_child(divide,expr_uint(nodes,&used,0));
	check(!expr_eval(divide,NULL,&value),"division by zero is rejected");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*catenate=expr_new(nodes,&used,EFI_IFR_CATENATE_OP);
	expr_child(catenate,expr_string(nodes,&used,L"ab"));
	expr_child(catenate,expr_string(nodes,&used,L"cd"));
	check(expr_eval(catenate,NULL,&value)&&!wcscmp(value.text,L"abcd"),"CATENATE joins strings");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*mid=expr_new(nodes,&used,EFI_IFR_MID_OP);
	expr_child(mid,expr_string(nodes,&used,L"abcd"));
	expr_child(mid,expr_uint(nodes,&used,1));
	expr_child(mid,expr_uint(nodes,&used,2));
	check(expr_eval(mid,NULL,&value)&&!wcscmp(value.text,L"bc"),"MID extracts a bounded substring");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*find=expr_new(nodes,&used,EFI_IFR_FIND_OP);
	find->format=1;
	expr_child(find,expr_string(nodes,&used,L"AbCd"));
	expr_child(find,expr_string(nodes,&used,L"bc"));
	expr_child(find,expr_uint(nodes,&used,0));
	check(expr_eval(find,NULL,&value)&&value.number==1,"FIND honors case-insensitive matching");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*token=expr_new(nodes,&used,EFI_IFR_TOKEN_OP);
	expr_child(token,expr_string(nodes,&used,L"a,b,c"));
	expr_child(token,expr_string(nodes,&used,L","));
	expr_child(token,expr_uint(nodes,&used,1));
	check(expr_eval(token,NULL,&value)&&!wcscmp(value.text,L"b"),"TOKEN selects a delimited token");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*span=expr_new(nodes,&used,EFI_IFR_SPAN_OP);
	expr_child(span,expr_string(nodes,&used,L"abc"));
	expr_child(span,expr_string(nodes,&used,L"b"));
	expr_child(span,expr_uint(nodes,&used,0));
	check(expr_eval(span,NULL,&value)&&value.number==1,"SPAN finds the first matching character");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*match=expr_new(nodes,&used,EFI_IFR_MATCH_OP);
	expr_child(match,expr_string(nodes,&used,L"a*c"));
	expr_child(match,expr_string(nodes,&used,L"abc"));
	check(expr_eval(match,NULL,&value)&&value.number==1,"MATCH applies a bounded glob");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*to_string=expr_new(nodes,&used,EFI_IFR_TO_STRING_OP);
	to_string->format=2;
	expr_child(to_string,expr_uint(nodes,&used,10));
	check(expr_eval(to_string,NULL,&value)&&!wcscmp(value.text,L"a"),"TO_STRING formats hexadecimal");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*to_uint=expr_new(nodes,&used,EFI_IFR_TO_UINT_OP);
	expr_child(to_uint,expr_string(nodes,&used,L"123"));
	check(expr_eval(to_uint,NULL,&value)&&value.number==123,"TO_UINT parses decimal input");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*upper=expr_new(nodes,&used,EFI_IFR_TO_UPPER_OP);
	expr_child(upper,expr_string(nodes,&used,L"ab"));
	check(expr_eval(upper,NULL,&value)&&!wcscmp(value.text,L"AB"),"TO_UPPER converts string case");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*length=expr_new(nodes,&used,EFI_IFR_LENGTH_OP);
	expr_child(length,expr_string(nodes,&used,L"abcd"));
	check(expr_eval(length,NULL,&value)&&value.number==4,"LENGTH returns string units");
	efi_hii_ifr_value_free(&value);
	uint8_t store_data[8]={0x78,0x56,0x34,0x12};
	efi_hii_ifr_store store={.id=1,.size=sizeof(store_data),.data=store_data};
	efi_hii_ifr_set set={.stores=&store.node};
	efi_hii_ifr_expr*get=expr_new(nodes,&used,EFI_IFR_GET_OP);
	get->varstore=1;
	get->var_type=EFI_IFR_TYPE_NUM_SIZE_32;
	check(expr_eval(get,&set,&value)&&value.number==UINT32_C(0x12345678),
		"GET reads a typed value from storage");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_expr*set_value=expr_new(nodes,&used,EFI_IFR_SET_OP);
	set_value->varstore=1;
	set_value->var_info=4;
	set_value->var_type=EFI_IFR_TYPE_NUM_SIZE_16;
	expr_child(set_value,expr_uint(nodes,&used,0x1234));
	check(expr_eval(set_value,&set,&value)&&value.number==0x1234&&store_data[4]==0x34&&store_data[5]==0x12,
		"SET writes a typed value through the same storage view");
	efi_hii_ifr_value_free(&value);
	efi_hii_ifr_condition unsupported={.kind=EFI_HII_IFR_NO_SUBMIT,
		.expr=expr_new(nodes,&used,EFI_IFR_DUP_OP)};
	efi_hii_ifr_question guarded={.conditions=&unsupported.node};
	efi_hii_ifr_eval eval={.budget=EFI_HII_IFR_EXPR_LIMIT};
	check(efi_hii_ifr_question_state(&eval,&guarded)==EFI_HII_IFR_DISPLAY_DISABLE&&
		efi_hii_ifr_question_problem(&eval,&guarded,true)==EFI_INVALID_PARAMETER,
		"unsupported condition expressions fail closed");
	free(nodes);
}

typedef struct browser_send_context{
	efi_form_browser_state*browser;
	uint64_t args[7];
	efi_status status;
}browser_send_context;

static int browser_send_worker(void*data){
	browser_send_context*context=data;
	context->status=efi_hii_browser_method(NULL,context->browser,EFI_FORM_BROWSER_SEND_FORM,context->args);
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
	if(!joined||context->status!=EFI_SUCCESS)
		log_error("SendForm worker returned code %d, status %#lx",code,(unsigned long)context->status);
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
	append_string(fixture,4,4,0,4);
	append_password(fixture,5,16,0,4);
	append_action(fixture,6);
	append_ref(fixture,7,8);
	opcode_end(fixture);
	form_begin(fixture,8);
	append_numeric(fixture,EFI_IFR_NUMERIC_OP,8,40,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,true);
	append_condition(fixture,EFI_IFR_NO_SUBMIT_IF_OP,1,5,9);
	opcode_end(fixture);
	opcode_end(fixture);
	end(fixture);
}

static bool browser_setup_fixture(
	efi_hii_database**out_state,efi_form_browser_state**out_browser,efi_domain**out_domain,
	efi_hii_list**out_record,uintn_t*out_local,uintn_t*out_handles,const ifr_fixture*fixture
){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create FormBrowser Runtime"))return false;
	if(!check(!efi_execution_tables_create(domain),"publish FormBrowser2 with HII provider"))goto fail;
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	efi_hii_database*state=browser?browser->hii:NULL;
	if(!check(browser&&state&&browser->interface,"locate FormBrowser2 provider state"))goto fail;
	efi_hii_list*record=zalloc(sizeof(*record));
	uint8_t*bytes=NULL;
	uintn_t local=0;
	if(!check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)&&record&&
		(bytes=malloc(fixture->at))!=NULL,"allocate browser fixture buffers"))goto fail;
	memcpy(bytes,fixture->bytes,fixture->at);
	memcpy((void*)mm_phys_to_virt(local+528),&fixture_guid,sizeof(fixture_guid));
	memcpy((void*)mm_phys_to_virt(local+560),L"Config",sizeof(L"Config"));
	efi_protocol_view view={0};
	check(efi_protocol_view_get(domain,browser->handle,&browser_guid,&view)==EFI_SUCCESS&&
		view.interface==browser->interface,"FormBrowser2 is installed as its own protocol");
	efi_hii_ifr probe={0};
	check(efi_hii_ifr_parse(bytes,fixture->at,&probe)==EFI_SUCCESS,"browser fixture parses into a formset");
	efi_hii_ifr_free(&probe);
	record->handle=efi_hii_handle_new();
	record->bytes=bytes;
	record->size=fixture->at;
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

static bool browser_setup(
	efi_hii_database**out_state,efi_form_browser_state**out_browser,efi_domain**out_domain,
	efi_hii_list**out_record,uintn_t*out_local,uintn_t*out_handles
){
	ifr_fixture fixture;
	browser_fixture(&fixture);
	return browser_setup_fixture(
		out_state,out_browser,out_domain,out_record,out_local,out_handles,&fixture
	);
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
	efi_status callback_status=efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback);
	check(callback_status==EFI_SUCCESS,"BrowserCallback updates uncommitted numeric state by config body");
	size=512;
	memcpy((void*)mm_phys_to_virt(local+512),&size,sizeof(size));
	memcpy((void*)mm_phys_to_virt(local+600),L"\0",sizeof(L"\0"));
	callback[3]=true;
	callback_status=efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback);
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
	check(numeric&&!numeric->changed&&numeric->value.u64==3,"QMP submits a numeric edit");
	check(checkbox&&!checkbox->changed&&checkbox->value.b,"QMP submits a checkbox edit");
	check(one_of&&!one_of->changed&&one_of->value.u64==21,"QMP submits a one-of edit");
	check(string&&!string->changed&&!wcscmp(string->text,L"ab"),"QMP submits a UTF16 string");
	check(password&&!password->changed&&!wcscmp(password->text,L"xy"),"QMP submits a password");
	check(action&&!action->changed,"QMP submits the activated action question");
	check(browser->session->form&&browser->session->form->id==8,"QMP Enter follows a reference form");
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"QMP F10 submits the edited form");
	efi_hii_browser_clear(browser);
	context=(browser_send_context){.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"restart SendForm for defaults"))goto done;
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
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,"QMP submits the restored defaults");
	efi_hii_browser_clear(browser);
	context=(browser_send_context){.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"restart SendForm for cancellation"))goto done;
	log_info("EFI FormBrowser2 cancel ready");
	completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	numeric=efi_hii_ifr_question_find(browser->session->set,1);
	check(numeric&&numeric->value.u64==2&&!numeric->changed,"QMP Escape discards the numeric edit");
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

static void browser_storage(void){
	efi_hii_database*state=NULL;
	efi_form_browser_state*browser=NULL;
	efi_domain*domain=NULL;
	efi_hii_list*record=NULL;
	task*worker=NULL;
	uintn_t local=0,handles=0;
	if(!browser_setup(&state,&browser,&domain,&record,&local,&handles))return;
	uint8_t data[64]={0};
	data[0]=5;
	data[1]=1;
	data[2]=22;
	memcpy(data+4,L"hi",sizeof(L"hi"));
	memcpy(data+16,L"pw",sizeof(L"pw"));
	if(!check(efi_variable_set(
		domain,L"Config",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(data),data
	)==EFI_SUCCESS,"create the IFR variable store backing the browser"))goto done;
	browser_send_context context={.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"start SendForm over an existing variable store"))goto done;
	efi_hii_ifr_question*numeric=efi_hii_ifr_question_find(browser->session->set,1);
	efi_hii_ifr_question*checkbox=efi_hii_ifr_question_find(browser->session->set,2);
	efi_hii_ifr_question*one_of=efi_hii_ifr_question_find(browser->session->set,3);
	efi_hii_ifr_question*string=efi_hii_ifr_question_find(browser->session->set,4);
	efi_hii_ifr_question*password=efi_hii_ifr_question_find(browser->session->set,5);
	check(numeric&&numeric->value.u64==5,"SendForm loads numeric values from storage");
	check(checkbox&&checkbox->value.b,"SendForm loads boolean values from storage");
	check(one_of&&one_of->value.u64==22,"SendForm loads one-of values from storage");
	check(string&&!wcscmp(string->text,L"hi"),"SendForm loads UCS-2 strings from storage");
	check(password&&!wcscmp(password->text,L"pw"),"SendForm loads password strings from storage");
	efi_key_data submit={.key={.scan_code=SCAN_F10}};
	check(!efi_hii_browser_key(browser,&submit),"queue a submission rejected by NO_SUBMIT_IF");
	check(efi_hii_browser_ready(browser),"failed submission keeps the browser session active");
	efi_key_data decrement={.key={.unicode_char='-'}};
	check(!efi_hii_browser_key(browser,&decrement),"edit the constrained value after a failed submit");
	check(!efi_hii_browser_key(browser,&submit),"queue the recovered submission");
	bool completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	memset(data,0,sizeof(data));
	uintn_t size=sizeof(data);
	uint32_t attributes=0;
	check(efi_variable_get(domain,L"Config",&fixture_guid,&attributes,&size,data)==EFI_SUCCESS&&
		attributes==EFI_VARIABLE_BOOTSERVICE_ACCESS&&size==sizeof(data)&&data[0]==4&&
		data[1]==1&&data[2]==22&&!memcmp(data+4,L"hi",sizeof(L"hi"))&&
		!memcmp(data+16,L"pw",sizeof(L"pw")),
		"successful submission commits every staged question through the variable transaction");
	efi_hii_browser_clear(browser);
	context=(browser_send_context){.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"restart SendForm after a committed store"))goto done;
	efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
	check(!efi_hii_browser_key(browser,&cancel),"cancel a loaded form without writing it");
	completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	size=sizeof(data);
	check(efi_variable_get(domain,L"Config",&fixture_guid,&attributes,&size,data)==EFI_SUCCESS&&
		data[0]==4,"canceling SendForm leaves the committed variable unchanged");
	efi_hii_browser_clear(browser);
done:
	if(worker){
		efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
		(void)efi_hii_browser_key(browser,&cancel);
		(void)browser_finish(worker,&context);
	}
	browser_teardown(domain,browser,record);
}

static void expression_default_fixture(ifr_fixture*fixture,bool invalid){
	begin_store(fixture,8);
	form_begin(fixture,7);
	append_numeric(
		fixture,EFI_IFR_NUMERIC_OP,1,0,1,EFI_IFR_NUMERIC_SIZE_1,
		invalid?0:1,9,1,true
	);
	append_default_expression(
		fixture,0,EFI_IFR_TYPE_NUM_SIZE_8,
		invalid?EFI_IFR_DIVIDE_OP:EFI_IFR_ADD_OP,1,invalid?0:1
	);
	opcode_end(fixture);
	opcode_end(fixture);
	end(fixture);
}

static void browser_expression_default(void){
	efi_hii_database*state=NULL;
	efi_form_browser_state*browser=NULL;
	efi_domain*domain=NULL;
	efi_hii_list*record=NULL;
	uintn_t local=0,handles=0;
	ifr_fixture fixture;
	expression_default_fixture(&fixture,false);
	if(!browser_setup_fixture(&state,&browser,&domain,&record,&local,&handles,&fixture))return;
	browser_send_context context={.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	task*worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"start SendForm with an expression default"))goto done;
	efi_hii_ifr_question*question=efi_hii_ifr_question_find(browser->session->set,1);
	check(question&&question->value.u64==2,"expression default is evaluated and applied");
	efi_key_data submit={.key={.scan_code=SCAN_F10}};
	efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
	check(!efi_hii_browser_key(browser,&submit),"submit the expression-default form");
	check(!efi_hii_browser_key(browser,&cancel),"bound submission termination for the expression-default form");
	bool completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"expression default form submits");
	uint8_t data[8]={0};
	uintn_t size=sizeof(data);
	uint32_t attributes=0;
	check(efi_variable_get(domain,L"Config",&fixture_guid,&attributes,&size,data)==EFI_SUCCESS&&
		size==sizeof(data)&&data[0]==2,"expression default is persisted through the variable transaction");
	efi_hii_browser_clear(browser);
done:
	if(worker){
		efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
		(void)efi_hii_browser_key(browser,&cancel);
		(void)browser_finish(worker,&context);
	}
	browser_teardown(domain,browser,record);
}

static void browser_expression_default_error(void){
	efi_hii_database*state=NULL;
	efi_form_browser_state*browser=NULL;
	efi_domain*domain=NULL;
	efi_hii_list*record=NULL;
	uintn_t local=0,handles=0;
	ifr_fixture fixture;
	expression_default_fixture(&fixture,true);
	if(!browser_setup_fixture(&state,&browser,&domain,&record,&local,&handles,&fixture))return;
	browser_send_context context={.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	task*worker=browser_start(&context);
	if(!check(worker!=NULL,"start SendForm with an invalid expression default"))goto done;
	task_msleep(20);
	efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
	(void)efi_hii_browser_key(browser,&cancel);
	int code=-1;
	bool joined=!task_join(worker,&code);
	worker=NULL;
	check(joined&&!code&&context.status!=EFI_SUCCESS,
		"invalid expression default rejects SendForm without committing");
	uint8_t data[8]={0};
	uintn_t size=sizeof(data);
	check(efi_variable_get(domain,L"Config",&fixture_guid,NULL,&size,data)==EFI_NOT_FOUND,
		"invalid expression default never writes the EFI variable");
	efi_hii_browser_clear(browser);
done:
	if(worker){
		efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
		(void)efi_hii_browser_key(browser,&cancel);
		int code=-1;
		(void)task_join(worker,&code);
	}
	browser_teardown(domain,browser,record);
}

static void ordered_fixture(ifr_fixture*fixture,uint16_t store_size){
	begin_store(fixture,store_size);
	form_begin(fixture,7);
	append_ordered(fixture,1,0,2,0);
	append_option(fixture,5,0,EFI_IFR_TYPE_NUM_SIZE_16,1,2);
	append_option(fixture,6,0,EFI_IFR_TYPE_NUM_SIZE_16,2,2);
	append_option(fixture,7,0,EFI_IFR_TYPE_NUM_SIZE_16,3,2);
	opcode_end(fixture);
	opcode_end(fixture);
	end(fixture);
}

static void browser_ordered(void){
	efi_hii_database*state=NULL;
	efi_form_browser_state*browser=NULL;
	efi_domain*domain=NULL;
	efi_hii_list*record=NULL;
	task*worker=NULL;
	uintn_t local=0,handles=0;
	ifr_fixture fixture;
	ordered_fixture(&fixture,16);
	if(!browser_setup_fixture(&state,&browser,&domain,&record,&local,&handles,&fixture))return;
	uint8_t data[16]={1,0,2,0};
	if(!check(efi_variable_set(
		domain,L"Config",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(data),data
	)==EFI_SUCCESS,"create ordered-list variable storage"))goto done;
	browser_send_context context={.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"start SendForm over ordered-list storage"))goto done;
	efi_hii_ifr_question*question=efi_hii_ifr_question_find(browser->session->set,1);
	check(question&&question->width==2&&question->buffer_size==4&&
		question->buffer&&!memcmp(question->buffer,data,4),
		"ordered-list loads every container from storage");
	if(question){
		const uint16_t values[]={3,4};
		memcpy(question->buffer,values,sizeof(values));
		question->changed=true;
	}
	uintn_t size=512;
	memcpy((void*)mm_phys_to_virt(local+512),&size,sizeof(size));
	uint64_t callback[]={browser->interface,local+512,local+600,true,local+528,local+560};
	check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback)==EFI_SUCCESS&&
		wcsstr((char16*)mm_phys_to_virt(local+600),L"OFFSET=0&WIDTH=4&VALUE=00040003")!=NULL,
		"ordered-list retrieval encodes the complete buffer");
	efi_key_data submit={.key={.scan_code=SCAN_F10}};
	efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
	check(!efi_hii_browser_key(browser,&submit),"submit ordered-list changes");
	check(!efi_hii_browser_key(browser,&cancel),"bound ordered-list submission termination");
	bool completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"ordered-list form submits");
	memset(data,0,sizeof(data));
	size=sizeof(data);
	check(efi_variable_get(domain,L"Config",&fixture_guid,NULL,&size,data)==EFI_SUCCESS&&
		size==sizeof(data)&&data[0]==3&&data[1]==0&&data[2]==4&&data[3]==0,
		"ordered-list writes every container back to storage");
	efi_hii_browser_clear(browser);
done:
	if(worker){
		efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
		(void)efi_hii_browser_key(browser,&cancel);
		(void)browser_finish(worker,&context);
	}
	browser_teardown(domain,browser,record);
}

static void ordered_capacity(void){
	ifr_fixture fixture;
	ordered_fixture(&fixture,3);
	check(rejected(&fixture),"ordered-list storage must fit every container");
}

static void mixed_store_fixture(ifr_fixture*fixture){
	memzero(fixture,sizeof(*fixture));
	efi_hii_package_list_header list={.guid=fixture_guid};
	append(fixture,&list,sizeof(list));
	size_t strings=fixture->at;
	efi_hii_string_package_hdr header={
		.header={.type=EFI_HII_PACKAGE_STRINGS},
		.hdr_size=sizeof(header)+sizeof("en-US"),
		.string_info_offset=sizeof(header)+sizeof("en-US"),
	};
	append(fixture,&header,sizeof(header));
	append(fixture,"en-US",sizeof("en-US"));
	static const uint8_t type=EFI_HII_SIBT_STRING_UCS2;
	append(fixture,&type,1);
	append(fixture,L"Name",sizeof(L"Name"));
	static const uint8_t strings_end=EFI_HII_SIBT_END;
	append(fixture,&strings_end,1);
	efi_hii_package_header package={
		.length=fixture->at-strings,
		.type=EFI_HII_PACKAGE_STRINGS,
	};
	memcpy(fixture->bytes+strings,&package,sizeof(package));
	fixture->package=fixture->at;
	efi_hii_package_header forms={.type=EFI_HII_PACKAGE_FORMS};
	append(fixture,&forms,sizeof(forms));
	fixture->set=fixture->at;
	efi_ifr_form_set set={.header={EFI_IFR_FORM_SET_OP,sizeof(set),1},.title=1,.help=1};
	memcpy(set.guid,&fixture_guid,sizeof(fixture_guid));
	append(fixture,&set,sizeof(set));
	fixture->store=fixture->at;
	efi_ifr_varstore_efi store={
		.header={EFI_IFR_VARSTORE_EFI_OP,sizeof(store)+sizeof("Config"),0},
		.id=1,
		.guid=fixture_guid,
		.attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS,
		.size=8,
	};
	append(fixture,&store,sizeof(store));
	append(fixture,"Config",sizeof("Config"));
	efi_ifr_varstore_name_value names={
		.header={EFI_IFR_VARSTORE_NAME_VALUE_OP,sizeof(names),0},
		.id=2,
		.guid=fixture_guid,
	};
	append(fixture,&names,sizeof(names));
	form_begin(fixture,7);
	append_numeric(fixture,EFI_IFR_NUMERIC_OP,1,0,1,EFI_IFR_NUMERIC_SIZE_1,0,9,1,false);
	question_start(fixture,EFI_IFR_STRING_OP,3,false,2,2,1);
	const uint8_t minimum=0,maximum=4,flags=0;
	append(fixture,&minimum,1);
	append(fixture,&maximum,1);
	append(fixture,&flags,1);
	opcode_end(fixture);
	end(fixture);
}

static void browser_mixed_store(void){
	efi_hii_database*state=NULL;
	efi_form_browser_state*browser=NULL;
	efi_domain*domain=NULL;
	efi_hii_list*record=NULL;
	task*worker=NULL;
	uintn_t local=0,handles=0;
	ifr_fixture fixture;
	mixed_store_fixture(&fixture);
	if(!browser_setup_fixture(&state,&browser,&domain,&record,&local,&handles,&fixture))return;
	uint8_t data[8]={3};
	if(!check(efi_variable_set(
		domain,L"Config",&fixture_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(data),data
	)==EFI_SUCCESS,"create mixed-store variable storage"))goto done;
	browser_send_context context={.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"start SendForm over mixed stores"))goto done;
	efi_hii_ifr_question*numeric=efi_hii_ifr_question_find(browser->session->set,1);
	efi_hii_ifr_question*named=efi_hii_ifr_question_find(browser->session->set,2);
	check(numeric&&numeric->value.u64==3&&named,"mixed EFI and NAME_VALUE questions load");
	efi_key_data plus={.key={.unicode_char='+'}};
	efi_key_data submit={.key={.scan_code=SCAN_F10}};
	efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
	check(!efi_hii_browser_key(browser,&plus),"edit the EFI question in a mixed form");
	check(!efi_hii_browser_key(browser,&submit),"submit a mixed form with an unedited NAME_VALUE question");
	check(!efi_hii_browser_key(browser,&cancel),"bound mixed-form submission termination");
	bool completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"unedited NAME_VALUE question does not block submission");
	check(named&&!named->changed&&!named->text[0],"unedited NAME_VALUE question stays clean");
	uintn_t size=sizeof(data);
	check(efi_variable_get(domain,L"Config",&fixture_guid,NULL,&size,data)==EFI_SUCCESS&&
		size==sizeof(data)&&data[0]==4,"mixed form persists the EFI question edit");
	efi_hii_browser_clear(browser);
	context=(browser_send_context){.browser=browser,.args={
		browser->interface,handles,1,local+528,7,0,local+520
	}};
	worker=browser_start(&context);
	if(!check(worker!=NULL&&browser_ready(browser),"restart SendForm to edit NAME_VALUE"))goto done;
	named=efi_hii_ifr_question_find(browser->session->set,2);
	efi_key_data down={.key={.scan_code=SCAN_DOWN}};
	efi_key_data edit={.key={.unicode_char='z'}};
	check(!efi_hii_browser_key(browser,&down),"navigate to the NAME_VALUE question");
	check(!efi_hii_browser_key(browser,&edit),"attempt to edit the NAME_VALUE question");
	check(!efi_hii_browser_key(browser,&submit),"submit after rejecting the NAME_VALUE edit");
	check(!efi_hii_browser_key(browser,&cancel),"bound NAME_VALUE submission termination");
	completed=browser_finish(worker,&context);
	worker=NULL;
	if(!completed)goto done;
	check(efi_hii_browser_request(browser)==EFI_BROWSER_ACTION_REQUEST_SUBMIT,
		"rejected NAME_VALUE edit does not block EFI submission");
	check(named&&!named->changed&&!named->text[0],"NAME_VALUE question rejects editing");
	size=sizeof(data);
	check(efi_variable_get(domain,L"Config",&fixture_guid,NULL,&size,data)==EFI_SUCCESS&&
		size==sizeof(data)&&data[0]==4,"rejected NAME_VALUE edit writes nothing");
	efi_hii_browser_clear(browser);
done:
	if(worker){
		efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
		(void)efi_hii_browser_key(browser,&cancel);
		(void)browser_finish(worker,&context);
	}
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
	check(rejected(&fixture),"standalone expression opcodes cannot escape condition scopes");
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

static bool native_fixture_variable_absent(efi_domain*domain,const char16*name){
	uintn_t size=0;
	return efi_variable_get(domain,name,&native_fixture_guid,NULL,&size,NULL)==EFI_NOT_FOUND;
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
	uintn_t probe_size=0;
	check(state&&!state->bytes&&
		efi_variable_get(domain,L"Settings",&probe_guid,NULL,&probe_size,NULL)==EFI_NOT_FOUND&&
		efi_variable_get(domain,L"Other",&probe_guid,NULL,&probe_size,NULL)==EFI_NOT_FOUND&&
		efi_variable_get(domain,L"Second",&probe_guid,NULL,&probe_size,NULL)==EFI_NOT_FOUND,
		"fixture removes every real forms record and variable backing");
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
	check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_SEND_FORM,send)==EFI_INVALID_PARAMETER,
		"a package-list handle from another Runtime is rejected");
	uint64_t capacity=0,name=0;
	uint64_t callback[]={browser->interface,(uint64_t)(uintn_t)&capacity,local,false,0,name};
	check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback)==EFI_NOT_READY,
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
	ordered_capacity();
	questions();
	conditions();
	expressions();
	browser_callback();
	browser_storage();
	browser_expression_default();
	browser_expression_default_error();
	browser_ordered();
	browser_mixed_store();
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
