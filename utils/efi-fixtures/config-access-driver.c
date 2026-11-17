/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-access-contract.h"
#include<efi/efi_ifr.h>
#include<efi/protocols/form_browser2.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/hii_package_list.h>
#include<efi/protocols/hii_string.h>

typedef struct fixture_path{
	efi_device_path_protocol pci;
	uint8_t function;
	uint8_t device;
	efi_device_path_protocol end;
}cdecl_attr_packed fixture_path;

static efi_boot_services*boot;
static efi_system_table*system_table;
static efi_hii_config_routing_protocol*routing;
static efi_hii_database_protocol*database;
static efi_hii_string_protocol*strings;
static config_access_contract*contract;
static efi_hii_config_access_protocol protocols[2];
static fixture_path paths[2]={{{1,1,6},0,1,{0x7f,0xff,4}},{{1,1,6},0,2,{0x7f,0xff,4}}};
static bool removed[2];
static bool list_removed[2];
static uint8_t blocks[2][6]={{0,1,2,3,4,5},{0xaa,0xbb,0xcc,0xdd,0xee,0xff}};
static const efi_guid access_guid=EFI_HII_CONFIG_ACCESS_PROTOCOL_GUID,path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static void print(const char16*text){
	if(system_table&&system_table->con_stdout)
		system_table->con_stdout->output_string(system_table->con_stdout,(char16*)text);
}

static size_t length(const char16*text){
	size_t count=0;
	while(text[count])count++;
	return count;
}

static size_t ascii_length(const char*text){
	size_t count=0;
	while(text[count])count++;
	return count;
}

static size_t append_strings(
	uint8_t*bytes,size_t at,const char*language,const char16*const*entries,size_t count
){
	size_t start=at,language_size=ascii_length(language)+1;
	efi_hii_string_package_hdr header={
		.header={.type=EFI_HII_PACKAGE_STRINGS},
		.hdr_size=sizeof(header)+language_size,
		.string_info_offset=sizeof(header)+language_size,
		.language_name=1,
	};
	memcpy(bytes+at,&header,sizeof(header));at+=sizeof(header);
	memcpy(bytes+at,language,language_size);at+=language_size;
	for(size_t i=0;i<count;i++){
		size_t units=length(entries[i])+1,size=units*sizeof(char16);
		bytes[at++]=EFI_HII_SIBT_STRING_UCS2;
		memcpy(bytes+at,entries[i],size);at+=size;
	}
	bytes[at++]=EFI_HII_SIBT_END;
	header.header.length=at-start;
	memcpy(bytes+start,&header,sizeof(header));
	return at;
}

static const char16*find(const char16*text,const char16*needle){
	for(;*text;text++){
		size_t i=0;
		while(needle[i]&&text[i]==needle[i])i++;
		if(!needle[i])return text;
	}
	return NULL;
}

static int slot(const efi_hii_config_access_protocol*protocol){
	for(unsigned i=0;i<2;i++)if(protocol==protocols+i)return i;
	return -1;
}

static bool reentry(void){
	if(boot->unload_image(contract->driver)!=EFI_ACCESS_DENIED)contract->failed=true;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,13,&pool)!=EFI_SUCCESS||boot->free_pool(pool)!=EFI_SUCCESS)contract->failed=true;
	return !contract->failed;
}

static efi_status copy(const char16*text,char16**result){
	size_t size=(length(text)+1)*sizeof(char16);
	efi_status status=boot->alloc_pool(efi_bs_data,size,(void**)result);
	if(status==EFI_SUCCESS)memcpy(*result,text,size);
	return status;
}

static efi_status efiapi extract(const efi_hii_config_access_protocol*this,const efi_string request,efi_string*progress,efi_string*result){
	int id=slot(this);
	if(id<0||!progress||!result||!reentry())return EFI_INVALID_PARAMETER;
	contract->extracts[id]++;
	if(contract->browser_extract_pause){
		uintn_t index=0;
		if(boot->signal_event(contract->browser_events[0])!=EFI_SUCCESS||
			boot->wait_for_event(1,&contract->browser_events[1],&index)!=EFI_SUCCESS)
			return EFI_DEVICE_ERROR;
	}
	*progress=request?request+length(request):NULL;
	if(contract->browser_extract_fail)return contract->browser_not_ready?EFI_NOT_READY:EFI_DEVICE_ERROR;
	if(contract->browser_extract_invalid)return copy(L"invalid",result);
	if(contract->mode==CONFIG_ACCESS_FAULT)*(volatile uint64_t*)0=1;
	if(contract->mode==CONFIG_ACCESS_FAIL)return EFI_DEVICE_ERROR;
	if(contract->mode==CONFIG_ACCESS_BAD_RESULT){
		*result=(void*)1;
		return EFI_SUCCESS;
	}
	if(contract->mode==CONFIG_ACCESS_NON_POOL_RESULT){
		*result=CONFIG_FIXTURE_HEADER_A L"&Fred=1";
		return EFI_SUCCESS;
	}
	if(contract->mode==CONFIG_ACCESS_UNTERMINATED_RESULT){
		efi_status status=boot->alloc_pool(efi_bs_data,4096,(void**)result);
		if(status==EFI_SUCCESS)for(unsigned i=0;i<4096/sizeof(char16);i++)(*result)[i]='A';
		return status;
	}
	const char16*unknown=request?find(request,L"&Unknown"):NULL;
	if(unknown){
		*progress=(void*)unknown;
		return EFI_INVALID_PARAMETER;
	}
	const char16*header=id?CONFIG_FIXTURE_HEADER_B:CONFIG_FIXTURE_HEADER_A;
	const char16*all=id?CONFIG_FIXTURE_HEADER_B L"&OFFSET=0&WIDTH=6":CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=6";
	const char16*names=id?CONFIG_FIXTURE_HEADER_B L"&Fred=1234":CONFIG_FIXTURE_HEADER_A L"&Fred=1234";
	efi_status status;
	if(contract->browser_names&&contract->mode==CONFIG_ACCESS_KEYWORD){
		const char16*name=request?find(request,L"&One"):NULL;
		if(!name)return EFI_INVALID_PARAMETER;
		char16 values[]=L"&One=00";
		static const char16 digits[]=L"0123456789abcdef";
		values[5]=digits[blocks[id][0]>>4];
		values[6]=digits[blocks[id][0]&15];
		size_t body_units=length(values)+1,prefix=name-request;
		status=boot->alloc_pool(efi_bs_data,(prefix+body_units)*sizeof(char16),(void**)result);
		if(status==EFI_SUCCESS){
			memcpy(*result,request,prefix*sizeof(char16));
			memcpy(*result+prefix,values,body_units*sizeof(char16));
		}
		return status;
	}
	if(contract->browser_names){
		const char16*names=request?find(request,L"&One"):NULL;
		if(!names)return EFI_INVALID_PARAMETER;
		char16 values[]=L"&One=00&Two=01&Three=02";
		char16 aliases[]=L"&One=00&Three=02";
		static const char16 digits[]=L"0123456789abcdef";
		values[5]=digits[blocks[id][0]>>4];
		values[6]=digits[blocks[id][0]&15];
		aliases[5]=values[5];
		aliases[6]=values[6];
		const char16*body=contract->browser_alias?aliases:values;
		size_t body_units=length(body)+1;
		size_t prefix=names-request;
		status=boot->alloc_pool(efi_bs_data,(prefix+body_units)*sizeof(char16),(void**)result);
		if(status==EFI_SUCCESS){
			memcpy(*result,request,prefix*sizeof(char16));
			memcpy(*result+prefix,body,body_units*sizeof(char16));
		}
		return status;
	}
	if(request&&find(request,L"&Fred"))status=copy(names,result);
	else{
		char16*temporary=NULL;
		status=routing->block_to_config(routing,request?request:(char16*)all,blocks[id],sizeof(blocks[id]),&temporary,progress);
		if(!request)*progress=NULL;
		if(status!=EFI_SUCCESS)return status;
		if(contract->browser_buffer){
			*result=temporary;
			return EFI_SUCCESS;
		}
		size_t current=length(temporary),prefix=length(header);
		const char16*alternate=L"&ALTCFG=0001&OFFSET=0&WIDTH=1&VALUE=7f";
		size_t size=(current+1+prefix+length(alternate)+1)*sizeof(char16);
		status=boot->alloc_pool(efi_bs_data,size,(void**)result);
		if(status==EFI_SUCCESS){
			memcpy(*result,temporary,current*sizeof(char16));
			(*result)[current++]='&';
			memcpy(*result+current,header,prefix*sizeof(char16));
			memcpy(*result+current+prefix,alternate,(length(alternate)+1)*sizeof(char16));
		}
		if(boot->free_pool(temporary)!=EFI_SUCCESS)contract->failed=true;
	}
	if(status!=EFI_SUCCESS)return status;
	if(contract->mode==CONFIG_ACCESS_BAD_PROGRESS)*progress=(void*)1;
	if(contract->mode==CONFIG_ACCESS_WRONG_PATH){
		if(boot->free_pool(*result)!=EFI_SUCCESS)contract->failed=true;
		status=copy(id?CONFIG_FIXTURE_HEADER_A L"&Fred=1":CONFIG_FIXTURE_HEADER_B L"&Fred=1",result);
	}
	if(contract->mode==CONFIG_ACCESS_REMOVE){
		if(boot->uninstall_proto_interface(contract->handles[id],&access_guid,protocols+id)!=EFI_SUCCESS)contract->failed=true;
		else removed[id]=true;
	}
	if(contract->mode==CONFIG_ACCESS_PATH_MUTATION)paths[id].device=3;
	else paths[id].device=id+1;
	return status;
}

static efi_status efiapi route(const efi_hii_config_access_protocol*this,const efi_string configuration,efi_string*progress){
	int id=slot(this);
	if(id<0||!configuration||!progress||!reentry())return EFI_INVALID_PARAMETER;
	contract->routes[id]++;
	if(contract->browser_route_pause&&contract->routes[id]==1){
		uintn_t index=0;
		if(boot->signal_event(contract->browser_events[0])!=EFI_SUCCESS||
			boot->wait_for_event(1,&contract->browser_events[1],&index)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	}
	if(contract->browser_route_fail){
		*progress=configuration;
		return contract->browser_not_ready?EFI_NOT_READY:EFI_DEVICE_ERROR;
	}
	if(contract->browser_names){
		const char16*one=find(configuration,L"&One=");
		if(!one)return EFI_INVALID_PARAMETER;
		contract->routed_first_value=blocks[id][0]=(one[5]-'0')*16+(one[6]-'0');
		if(contract->routes[id]<=2)contract->routed_values[contract->routes[id]-1]=blocks[id][0];
		*progress=configuration+length(configuration);
		return EFI_SUCCESS;
	}
	if(contract->mode==CONFIG_ACCESS_ROUTE_FAULT)*(volatile uint64_t*)0=1;
	const char16*unknown=find(configuration,L"&Unknown");
	if(unknown){
		*progress=(void*)unknown;
		return EFI_INVALID_PARAMETER;
	}
	uintn_t size=sizeof(blocks[id]);
	efi_status status=routing->config_to_block(routing,configuration,blocks[id],&size,progress);
	if(status==EFI_SUCCESS){
		contract->routed_first_value=blocks[id][0];
		if(contract->routes[id]<=2)contract->routed_values[contract->routes[id]-1]=blocks[id][0];
		if(contract->browser_route_write_fail&&contract->routes[id]==1){
			*progress=configuration;
			return EFI_DEVICE_ERROR;
		}
	}
	return status;
}

static bool text_equal(const char16*left,const char16*right){
	while(*left&&*left==*right)left++,right++;
	return *left==*right;
}

static efi_status string_callback(
	int id,efi_browser_action action,efi_question_id question,efi_ifr_type_value*value
){
	unsigned index=question-5;
	char16 text[16]={0};
	uintn_t size=sizeof(text);
	if(!value->string||index>=2||strings->get_string(
		strings,"en-US",contract->lists[id],value->string,text,&size,NULL
	)!=EFI_SUCCESS)goto invalid;
	if(!contract->browser_tokens[index])contract->browser_tokens[index]=value->string;
	else if(contract->browser_tokens[index]!=value->string)goto invalid;
	if(index&&contract->browser_tokens[0]==value->string)goto invalid;
	if(action==EFI_BROWSER_ACTION_CHANGING&&!text_equal(text,index?L"bbY":L"aaX"))goto invalid;
	if(action==EFI_BROWSER_ACTION_CHANGED&&!text_equal(text,index?L"zz":L"xy"))goto invalid;
	if(action==EFI_BROWSER_ACTION_RETRIEVE||action==EFI_BROWSER_ACTION_CHANGING){
		char16*replacement=action==EFI_BROWSER_ACTION_RETRIEVE?(index?L"bb":L"aa"):(index?L"zz":L"xy");
		if(strings->set_string(strings,contract->lists[id],value->string,"en-US",replacement,NULL)!=EFI_SUCCESS)
			goto invalid;
	}
	return EFI_SUCCESS;
invalid:
	contract->callback_failed=true;
	return EFI_DEVICE_ERROR;
}

static efi_status efiapi callback(
	const efi_hii_config_access_protocol*this,efi_browser_action action,efi_question_id question,uint8_t type,
	efi_ifr_type_value*value,efi_browser_action_request*request
){
	int id=slot(this);
	if(id>=0&&contract->mode==CONFIG_ACCESS_BROWSER_STRING&&question>=5&&question<=6&&
		type==EFI_IFR_TYPE_STRING&&value&&request){
		*request=EFI_BROWSER_ACTION_REQUEST_NONE;
		return string_callback(id,action,question,value);
	}
	if(id<0||question<1||question>3||type!=EFI_IFR_TYPE_NUM_SIZE_8||!value||!request){
		contract->callback_failed=true;
		return EFI_INVALID_PARAMETER;
	}
	if(action>EFI_BROWSER_ACTION_SUBMITTED){
		contract->callback_failed=true;
		return EFI_INVALID_PARAMETER;
	}
	contract->callbacks[action]++;
	if(action==EFI_BROWSER_ACTION_RETRIEVE&&question==2&&contract->browser_retrieve_pause){
		uintn_t index=0;
		if(boot->signal_event(contract->browser_events[0])!=EFI_SUCCESS||
			boot->wait_for_event(1,&contract->browser_events[1],&index)!=EFI_SUCCESS)
			return EFI_DEVICE_ERROR;
	}
	if(action==EFI_BROWSER_ACTION_FORM_OPEN&&question==1)
		contract->open_first_value=value->u8;
	if(action==EFI_BROWSER_ACTION_FORM_CLOSE&&question==1)
		contract->close_first_value=value->u8;
	contract->callback_questions[question-1][action]++;
	if((action==EFI_BROWSER_ACTION_FORM_OPEN||action==EFI_BROWSER_ACTION_FORM_CLOSE)&&
		contract->callback_event_count<sizeof(contract->callback_events))
		contract->callback_events[contract->callback_event_count++]=(action<<4)|question;
	*request=EFI_BROWSER_ACTION_REQUEST_NONE;
	if(action==EFI_BROWSER_ACTION_FORM_OPEN&&!list_removed[id]&&
		contract->mode!=CONFIG_ACCESS_BROWSER_REQUEST&&contract->mode!=CONFIG_ACCESS_BROWSER_POPUP){
		static const efi_guid browser_guid=EFI_FORM_BROWSER2_PROTOCOL_GUID;
		efi_form_browser2_protocol*browser=NULL;
		char16 buffer[128]={0};
		uintn_t size=sizeof(buffer);
		if(!reentry()||boot->locate_proto(&browser_guid,NULL,(void**)&browser)!=EFI_SUCCESS||
			browser->browser_callback(browser,&size,buffer,true,NULL,NULL)!=EFI_SUCCESS)
			contract->callback_failed=true;
		if(database->remove_package_list(database,contract->lists[id])!=EFI_SUCCESS)
			contract->callback_failed=true;
		else list_removed[id]=true;
	}
	if(action==EFI_BROWSER_ACTION_CHANGING&&contract->mode==CONFIG_ACCESS_BROWSER_POPUP){
		static const efi_guid popup_guid=EFI_HII_POPUP_PROTOCOL_GUID;
		efi_hii_popup_protocol*popup=NULL;
		efi_hii_popup_selection selection=0xff;
		contract->changing_popup_calls++;
		print(L"EFI HII popup changing ready\r\n");
		efi_status status=boot->locate_proto(&popup_guid,NULL,(void**)&popup);
		if(status==EFI_SUCCESS)status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
			EFI_HII_POPUP_TYPE_YES_NO,contract->lists[id],7,&selection);
		print(L"EFI HII popup changing closed\r\n");
		contract->changing_popup_status=status;
		contract->changing_popup_selection=selection;
		if(status!=EFI_SUCCESS||selection!=EFI_HII_POPUP_SELECTION_YES){
			contract->callback_failed=true;
			return EFI_DEVICE_ERROR;
		}
		value->u8=7;
		contract->callback_value=value->u8;
		return EFI_SUCCESS;
	}
	if(action==EFI_BROWSER_ACTION_CHANGING){
		if(question==1&&contract->browser_concurrent){
			uintn_t index=0;
			if(boot->signal_event(contract->browser_events[0])!=EFI_SUCCESS||
				boot->wait_for_event(1,&contract->browser_events[1],&index)!=EFI_SUCCESS)
				return EFI_DEVICE_ERROR;
			return EFI_SUCCESS;
		}
		if(question==1&&contract->browser_remove){
			efi_status status=boot->uninstall_proto_interface(contract->handles[id],&access_guid,protocols+id);
			if(status==EFI_SUCCESS)removed[id]=true;
			return status;
		}
		unsigned count=contract->callback_questions[question-1][action];
		if(question==2&&count<=2)contract->callback_change_values[count-1]=value->u8;
		if(question==2&&count==1&&contract->mode!=CONFIG_ACCESS_BROWSER_REQUEST&&
			contract->mode!=CONFIG_ACCESS_BROWSER_POPUP){
			static const efi_guid browser_guid=EFI_FORM_BROWSER2_PROTOCOL_GUID;
			static const efi_guid formset=CONFIG_BROWSER_FORMSET_GUID;
			efi_form_browser2_protocol*browser=NULL;
			efi_browser_action_request nested_request=EFI_BROWSER_ACTION_REQUEST_NONE;
			contract->nested_status=boot->locate_proto(&browser_guid,NULL,(void**)&browser);
			if(contract->nested_status==EFI_SUCCESS)
				contract->nested_status=browser->send_form(browser,&contract->lists[1],1,&formset,1,NULL,&nested_request);
			if(contract->nested_status!=EFI_SUCCESS||nested_request!=EFI_BROWSER_ACTION_REQUEST_EXIT)
				contract->callback_failed=true;
			return EFI_DEVICE_ERROR;
		}
		value->u8=7;
	}
	if(action==EFI_BROWSER_ACTION_CHANGED&&question==1&&contract->mode==CONFIG_ACCESS_BROWSER_REQUEST)
		*request=contract->browser_request;
	contract->callback_value=value->u8;
	return EFI_SUCCESS;
}

static efi_status efiapi unload(efi_handle image){
	if(image!=contract->driver)return EFI_INVALID_PARAMETER;
	for(unsigned i=0;i<2;i++){
		if(!contract->no_config_access&&!removed[i]&&
			boot->uninstall_proto_interface(contract->handles[i],&access_guid,protocols+i)!=EFI_SUCCESS)
			return EFI_DEVICE_ERROR;
		if(boot->uninstall_proto_interface(contract->handles[i],&path_guid,paths+i)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
		if(!list_removed[i]&&database->remove_package_list(database,contract->lists[i])!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	}
	contract->unloads++;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	system_table=system;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID,route_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,string_guid=EFI_HII_STRING_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||loaded->load_options_size!=sizeof(*contract))return EFI_LOAD_ERROR;
	contract=loaded->load_options;
	if(contract->browser_buffer||contract->browser_names)blocks[0][0]=3;
	contract->driver=image;
	loaded->unload=unload;
	if(boot->locate_proto(&route_guid,NULL,(void**)&routing)!=EFI_SUCCESS||boot->locate_proto(&database_guid,NULL,(void**)&database)!=EFI_SUCCESS)
		return EFI_LOAD_ERROR;
	if(boot->locate_proto(&string_guid,NULL,(void**)&strings)!=EFI_SUCCESS)return EFI_LOAD_ERROR;
	for(unsigned i=0;i<2;i++){
		efi_status status=EFI_SUCCESS;
		if(!contract->no_config_access){
			protocols[i]=(efi_hii_config_access_protocol){extract,route,callback};
			status=boot->install_proto_interface(contract->handles+i,&access_guid,efi_native_interface,protocols+i);
		}
		if(status==EFI_SUCCESS)status=boot->install_proto_interface(contract->handles+i,&path_guid,efi_native_interface,paths+i);
		if(status!=EFI_SUCCESS)return status;
		uint8_t bytes[2048]={0};
		size_t at=sizeof(efi_hii_package_list_header);
		bool keyword=contract->mode==CONFIG_ACCESS_KEYWORD||contract->mode==CONFIG_ACCESS_BROWSER_POPUP;
		efi_hii_package_header package={.type=EFI_HII_PACKAGE_FORMS};
		efi_ifr_form_set set={.header={EFI_IFR_FORM_SET_OP,sizeof(set),1},.title=1,.help=2};
		memcpy(set.guid,&(efi_guid)CONFIG_BROWSER_FORMSET_GUID,sizeof(efi_guid));
		efi_ifr_varstore_efi store={
			.header={EFI_IFR_VARSTORE_EFI_OP,sizeof(store)+sizeof("Config"),0},
			.id=1,.guid=CONFIG_BROWSER_FORMSET_GUID,
			.attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS,
			.size=contract->mode==CONFIG_ACCESS_BROWSER_STRING?24:3,
		};
		efi_ifr_form form={.header={EFI_IFR_FORM_OP,sizeof(form),1},.id=1,.title=3};
		efi_ifr_ref ref={
			.header={EFI_IFR_REF_OP,sizeof(ref),0},
			.question={.header={4,5},.question_id=4},.form_id=2,
		};
		struct{efi_ifr_op_header header;efi_ifr_question_header question;uint8_t flags;uint8_t data[3];}
			numeric={
				.header={EFI_IFR_NUMERIC_OP,sizeof(numeric),0},
				.question={.header={4,5},.question_id=1,.varstore_id=1,
					.varstore_info.var_offset=0,.flags=EFI_IFR_FLAG_CALLBACK},
				.flags=EFI_IFR_NUMERIC_SIZE_1,.data={0,9,1},
			};
		efi_ifr_op_header end={EFI_IFR_END_OP,sizeof(end),0};
		size_t body=at;
		memcpy(bytes+at,&package,sizeof(package));
		at+=sizeof(package);
		memcpy(bytes+at,&set,sizeof(set)); at+=sizeof(set);
		if(contract->browser_names){
			efi_ifr_varstore_name_value names_store={
				.header={EFI_IFR_VARSTORE_NAME_VALUE_OP,sizeof(names_store),0},
				.id=1,.guid=CONFIG_BROWSER_FORMSET_GUID,
			};
			memcpy(bytes+at,&names_store,sizeof(names_store)); at+=sizeof(names_store);
		}else if(contract->browser_buffer){
			efi_ifr_varstore buffer_store={
				.header={EFI_IFR_VARSTORE_OP,sizeof(buffer_store)+sizeof("Config"),0},
				.id=1,.size=3,
			};
			memcpy(buffer_store.guid,&(efi_guid)CONFIG_BROWSER_FORMSET_GUID,sizeof(efi_guid));
			memcpy(bytes+at,&buffer_store,sizeof(buffer_store)); at+=sizeof(buffer_store);
		}else{
			memcpy(bytes+at,&store,sizeof(store)); at+=sizeof(store);
		}
		if(!contract->browser_names){memcpy(bytes+at,"Config",sizeof("Config")); at+=sizeof("Config");}
		if(contract->keyword_broken||contract->keyword_unsupported){
			efi_ifr_varstore_name_value broken_store={
				.header={EFI_IFR_VARSTORE_NAME_VALUE_OP,sizeof(broken_store),0},
				.id=2,.guid=CONFIG_BROWSER_FORMSET_GUID,
			};
			memcpy(bytes+at,&broken_store,sizeof(broken_store)); at+=sizeof(broken_store);
		}
		if(contract->browser_empty_names){
			efi_ifr_varstore_name_value empty_store={
				.header={EFI_IFR_VARSTORE_NAME_VALUE_OP,sizeof(empty_store),0},
				.id=10,.guid=CONFIG_BROWSER_FORMSET_GUID,
			};
			memcpy(bytes+at,&empty_store,sizeof(empty_store)); at+=sizeof(empty_store);
		}
		memcpy(bytes+at,&form,sizeof(form)); at+=sizeof(form);
		if(contract->browser_names)numeric.question.varstore_info.var_name=keyword?4:2;
		if(keyword)numeric.question.header.prompt=4;
		memcpy(bytes+at,&numeric,sizeof(numeric)); at+=sizeof(numeric);
		numeric.question.question_id=2;
		numeric.question.varstore_info.var_offset=contract->browser_alias?
			(contract->browser_names?2:0):(contract->browser_names?3:1);
		if(keyword){
			numeric.question.header.prompt=5;
			numeric.question.flags=EFI_IFR_FLAG_CALLBACK|EFI_IFR_FLAG_READ_ONLY;
		}
		memcpy(bytes+at,&numeric,sizeof(numeric)); at+=sizeof(numeric);
		if(contract->keyword_broken){
			numeric.question.question_id=5;
			numeric.question.varstore_id=2;
			numeric.question.varstore_info.var_name=9;
			numeric.question.header.prompt=8;
			numeric.question.header.help=9;
			numeric.question.flags=0;
			memcpy(bytes+at,&numeric,sizeof(numeric)); at+=sizeof(numeric);
		}
		if(contract->keyword_unsupported){
			numeric.question.question_id=5;
			numeric.question.varstore_id=2;
			numeric.question.varstore_info.var_name=9;
			numeric.question.header.prompt=9;
			numeric.question.header.help=9;
			numeric.question.flags=0;
			memcpy(bytes+at,&numeric,sizeof(numeric)); at+=sizeof(numeric);
		}
		memcpy(bytes+at,&ref,sizeof(ref)); at+=sizeof(ref);
		memcpy(bytes+at,&end,sizeof(end)); at+=sizeof(end);
		form.id=2;
		memcpy(bytes+at,&form,sizeof(form)); at+=sizeof(form);
		numeric.question.question_id=3;
		numeric.question.varstore_id=1;
		numeric.question.varstore_info.var_offset=contract->browser_names?4:2;
		if(keyword){
			numeric.question.header.prompt=6;
			numeric.question.flags=EFI_IFR_FLAG_CALLBACK;
		}
		memcpy(bytes+at,&numeric,sizeof(numeric)); at+=sizeof(numeric);
		ref.question.question_id=7;
		ref.form_id=1;
		memcpy(bytes+at,&ref,sizeof(ref)); at+=sizeof(ref);
		memcpy(bytes+at,&end,sizeof(end)); at+=sizeof(end);
		if(contract->mode==CONFIG_ACCESS_BROWSER_STRING){
			form.id=3;
			memcpy(bytes+at,&form,sizeof(form)); at+=sizeof(form);
			efi_ifr_string string={
				.header={EFI_IFR_STRING_OP,sizeof(string),0},
				.question={.header={4,5},.question_id=5,.varstore_id=1,
					.varstore_info.var_offset=4,.flags=EFI_IFR_FLAG_CALLBACK},
				.maximum=4,
			};
			efi_ifr_password password={
				.header={EFI_IFR_PASSWORD_OP,sizeof(password),0},
				.question={.header={4,5},.question_id=6,.varstore_id=1,
					.varstore_info.var_offset=14,.flags=EFI_IFR_FLAG_CALLBACK},
				.maximum=4,
			};
			memcpy(bytes+at,&string,sizeof(string)); at+=sizeof(string);
			memcpy(bytes+at,&password,sizeof(password)); at+=sizeof(password);
			memcpy(bytes+at,&end,sizeof(end)); at+=sizeof(end);
		}
		memcpy(bytes+at,&end,sizeof(end)); at+=sizeof(end);
		uint32_t package_length=(uint32_t)(at-body);
		memcpy(bytes+body,&(efi_hii_package_header){.length=package_length,.type=EFI_HII_PACKAGE_FORMS},sizeof(package));
		if(keyword){
			static const char16*const en[]={
				L"English",L"Help",L"Form",L"One",L"Two",L"Three",
				L"Popup Message",L"Navigate Message",
				L"Stale Message",L"Overflow Message",L"Bottom Message",
			};
			static const char16*const config[]={
				L"x-UEFI-Test",L"Help",L"Form",L"One",L"Two",L"Three",
				L"Popup Message",L"Navigate Message",
				L"Stale Message",L"Overflow Message",L"Bottom Message",
			};
			static const char16*const en_unsupported[]={
				L"English",L"Help",L"Form",L"One",L"Two",L"Three",
				L"Popup Message",L"Navigate Message",L"Legacy"
			};
			static const char16*const config_unsupported[]={
				L"x-UEFI-Test",L"Help",L"Form",L"One",L"Two",L"Three",
				L"Popup Message",L"Navigate Message",L"Legacy"
			};
			static const char16*const en_broken[]={
				L"English",L"Help",L"Form",L"One",L"Two",L"Three",
				L"Popup Message",L"Broken",L"",L"Navigate Message"
			};
			static const char16*const config_broken[]={
				L"x-UEFI-Test",L"Help",L"Form",L"One",L"Two",L"Three",
				L"Popup Message",L"Broken",L"",L"Navigate Message"
			};
			if(contract->keyword_broken){
				at=append_strings(bytes,at,"en-US",en_broken,10);
				at=append_strings(bytes,at,"x-UEFI-Test",config_broken,10);
			}else if(contract->keyword_unsupported){
				at=append_strings(bytes,at,"en-US",en_unsupported,9);
				at=append_strings(bytes,at,"x-UEFI-Test",config_unsupported,9);
			}else{
				at=append_strings(bytes,at,"en-US",en,11);
				at=append_strings(bytes,at,"x-UEFI-Test",config,11);
			}
		}else if(contract->mode==CONFIG_ACCESS_BROWSER_STRING||contract->browser_names){
			size_t start=at;
			efi_hii_string_package_hdr header={
				.header={.type=EFI_HII_PACKAGE_STRINGS},
				.hdr_size=sizeof(header)+sizeof("en-US"),
				.string_info_offset=sizeof(header)+sizeof("en-US"),.language_name=1,
			};
			memcpy(bytes+at,&header,sizeof(header)); at+=sizeof(header);
			memcpy(bytes+at,"en-US",sizeof("en-US")); at+=sizeof("en-US");
			bytes[at++]=EFI_HII_SIBT_STRING_UCS2;
			memcpy(bytes+at,L"English",sizeof(L"English")); at+=sizeof(L"English");
			if(contract->browser_names){
				bytes[at++]=EFI_HII_SIBT_STRING_UCS2;
				memcpy(bytes+at,L"One",sizeof(L"One")); at+=sizeof(L"One");
				bytes[at++]=EFI_HII_SIBT_STRING_UCS2;
				memcpy(bytes+at,L"Two",sizeof(L"Two")); at+=sizeof(L"Two");
				bytes[at++]=EFI_HII_SIBT_STRING_UCS2;
				memcpy(bytes+at,L"Three",sizeof(L"Three")); at+=sizeof(L"Three");
			}
			bytes[at++]=EFI_HII_SIBT_END;
			header.header.length=at-start;
			memcpy(bytes+start,&header,sizeof(header));
		}
		uint32_t finish=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(finish);
		memcpy(bytes+at,&finish,sizeof(finish)); at+=sizeof(finish);
		efi_hii_package_list_header list={
			.guid={0x43219900+i,0x17dd,0x4421,{0xaa,0xbc,0x67,0x38,0x00,0x05,0x01,0x02}},
			.length=at,
		};
		memcpy(bytes,&list,sizeof(list));
		status=database->new_package_list(database,(void*)bytes,contract->handles[i],contract->lists+i);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}
