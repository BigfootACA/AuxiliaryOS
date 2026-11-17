/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"keyword-private.h"
#include"config-private.h"
#include"string-private.h"
#include<kernel/crypt/crypto.h>
#include<kernel/firmware/efi-path.h>

#define EFI_HII_KEYWORD_ELEMENT_LIMIT 64U
#define EFI_HII_KEYWORD_UNIT_LIMIT 4096U
#define EFI_HII_NAMESPACE_LIMIT 256U

#define KEYWORD_FILTER_READ_ONLY 0x01U
#define KEYWORD_FILTER_READ_WRITE 0x02U
#define KEYWORD_FILTER_BUFFER 0x04U
#define KEYWORD_FILTER_NUMERIC 0x08U

typedef struct keyword_element{
	size_t progress;
	char*namespace;
	char16*keyword;
	char16*value;
	uint8_t*path;
	size_t path_size;
	efi_hii_list*record;
	efi_guid store_guid;
	char16*store_name;
	uint16_t store_size;
	uint32_t store_attributes;
	efi_hii_varstore_kind store_kind;
	uint16_t offset;
	uint16_t width;
	uint8_t opcode;
	char16*var_name;
	uint8_t filters;
	uint8_t numeric_width;
	bool readonly;
	bool name_value;
	bool external;
	efi_hii_config_buffer request;
	char16*response_value;
	size_t response_units;
}keyword_element;

typedef struct keyword_operation{
	efi_hii_database*state;
	unsigned method;
	uintn_t keyword_address;
	uintn_t progress_address;
	uintn_t error_address;
	uintn_t results_address;
	char16*keyword_string;
	size_t units;
	keyword_element*elements;
	size_t count;
	size_t index;
	size_t failure_index;
	uint32_t progress_error;
	efi_status failure;
	efi_memory_region*request;
	efi_memory_region*outputs;
	efi_hii_config_buffer results;
}keyword_operation;

static const efi_guid access_guid=EFI_HII_CONFIG_ACCESS_PROTOCOL_GUID;

static bool prefix(const char16*text,size_t units,size_t at,const char16*key){
	size_t length=wcslen(key);
	return at<=units&&length<=units-at&&!memcmp(text+at,key,length*sizeof(*text));
}

static bool field(
	const char16*text,size_t units,size_t at,const char16*key,size_t*start,size_t*end
){
	if(!prefix(text,units,at,key))return false;
	at+=wcslen(key);
	*start=at;
	while(at<units&&text[at]!='&')at++;
	*end=at;
	return true;
}

static char16*text_copy(const char16*text,size_t units){
	char16*copy=malloc((units+1)*sizeof(*copy));
	if(!copy)return NULL;
	if(units)memcpy(copy,text,units*sizeof(*copy));
	copy[units]=0;
	return copy;
}

static efi_status namespace_copy(const char16*text,size_t units,char**out){
	if(!units||units>EFI_HII_NAMESPACE_LIMIT)return EFI_INVALID_PARAMETER;
	char*name=malloc(units+1);
	if(!name)return EFI_OUT_OF_RESOURCES;
	for(size_t i=0;i<units;i++){
		if(text[i]<0x20||text[i]>0x7e||text[i]=='&'||text[i]=='='){
			free(name);
			return EFI_INVALID_PARAMETER;
		}
		name[i]=(char)text[i];
	}
	name[units]=0;
	if(strncmp(name,"x-UEFI-",7)){
		free(name);
		return EFI_INVALID_PARAMETER;
	}
	*out=name;
	return EFI_SUCCESS;
}

static bool namespace_match(const char*package,const char*request){
	if(!package)return false;
	if(!request)return !strncmp(package,"x-UEFI-",7);
	return !strcmp(package,request);
}

static efi_status path_copy(const char16*text,size_t units,uint8_t**out,size_t*size){
	if(!units||units%2||units/2>EFI_PATH_MAX_BYTES)return EFI_INVALID_PARAMETER;
	size_t bytes=units/2;
	uint8_t*path=malloc(bytes);
	if(!path)return EFI_OUT_OF_RESOURCES;
	for(size_t i=0;i<bytes;i++){
		int high=efi_hii_config_hex(text[i*2]),low=efi_hii_config_hex(text[i*2+1]);
		if(high<0||low<0){
			free(path);
			return EFI_INVALID_PARAMETER;
		}
		path[i]=(uint8_t)(high<<4|low);
	}
	size_t checked=0;
	if(efi_path_validate(path,bytes,&checked,NULL)||checked!=bytes){
		free(path);
		return EFI_INVALID_PARAMETER;
	}
	*out=path;
	*size=bytes;
	return EFI_SUCCESS;
}

static bool value_valid(const char16*text,size_t units){
	if(!units||units>EFI_HII_CONFIG_UNIT_LIMIT)return false;
	for(size_t i=0;i<units;i++)if(efi_hii_config_hex(text[i])<0)return false;
	return true;
}

static char16*copy_string(const char16*text){
	if(!text)return NULL;
	size_t units=wcslen(text)+1;
	char16*copy=malloc(units*sizeof(*copy));
	if(copy)memcpy(copy,text,units*sizeof(*copy));
	return copy;
}

static keyword_element*element_add(keyword_operation*operation){
	if(operation->count==EFI_HII_KEYWORD_ELEMENT_LIMIT)return NULL;
	__atomic_add_fetch(&operation->state->keyword_elements,1,__ATOMIC_RELAXED);
	return &operation->elements[operation->count++];
}

static void element_free(keyword_operation*operation,keyword_element*element){
	free(element->namespace);
	free(element->keyword);
	if(element->value)crypto_memzero(element->value,wcslen(element->value)*sizeof(char16));
	free(element->value);
	free(element->path);
	free(element->store_name);
	free(element->var_name);
	if(element->request.text)crypto_memzero(element->request.text,element->request.units*sizeof(char16));
	free(element->request.text);
	free(element->response_value);
	memzero(element,sizeof(*element));
	__atomic_sub_fetch(&operation->state->keyword_elements,1,__ATOMIC_RELAXED);
}

size_t efi_hii_keyword_element_count(efi_hii_database*state){
	return state?__atomic_load_n(&state->keyword_elements,__ATOMIC_RELAXED):0;
}

static efi_hii_ifr_question*question_find_title(efi_hii_ifr*ifr,efi_string_id title){
	for(list*s=list_first(ifr->sets);s;s=list_next(s)){
		container_val(set,s,efi_hii_ifr_set,node);
		for(list*f=list_first(set->forms);f;f=list_next(f)){
			container_val(form,f,efi_hii_ifr_form,node);
			for(list*q=list_first(form->questions);q;q=list_next(q)){
				container_val(question,q,efi_hii_ifr_question,node);
				if(question->title==title&&question->store&&(question->width||question->buffer))return question;
			}
		}
	}
	return NULL;
}

static efi_hii_ifr_set*question_owner_set(efi_hii_ifr*ifr,efi_hii_ifr_question*target){
	for(list*s=list_first(ifr->sets);s;s=list_next(s)){
		container_val(set,s,efi_hii_ifr_set,node);
		for(list*f=list_first(set->forms);f;f=list_next(f)){
			container_val(form,f,efi_hii_ifr_form,node);
			for(list*q=list_first(form->questions);q;q=list_next(q)){
				container_val(question,q,efi_hii_ifr_question,node);
				if(question==target)return set;
			}
		}
	}
	return NULL;
}

static efi_status store_metadata(keyword_element*element,const efi_hii_ifr_store*store){
	element->store_guid=store->guid;
	element->store_size=store->size;
	element->store_attributes=store->attributes;
	element->store_kind=store->kind;
	element->name_value=store->kind==EFI_HII_VARSTORE_NAME_VALUE;
	if(store->name){
		element->store_name=copy_string(store->name);
		if(!element->store_name)return EFI_OUT_OF_RESOURCES;
	}
	return EFI_SUCCESS;
}

static efi_status question_metadata(
	keyword_element*element,efi_hii_list*record,efi_hii_ifr_set*set,efi_hii_ifr_question*question,
	const char*namespace
){
	efi_hii_ifr_store*store=efi_hii_ifr_store_find(set,question->store);
	if(!store)return EFI_NOT_FOUND;
	size_t path_size=0;
	const uint8_t*path=efi_hii_config_record_path(record,&path_size);
	if(!path||!path_size)return EFI_NOT_FOUND;
	if(element->path&&(path_size!=element->path_size||memcmp(path,element->path,path_size)))
		return EFI_NOT_FOUND;
	element->record=record;
	element->offset=question->offset;
	element->width=question->buffer?question->buffer_size:question->width;
	element->opcode=question->opcode;
	element->readonly=!!(question->flags&EFI_IFR_FLAG_READ_ONLY);
	free(element->namespace);
	element->namespace=strdup(namespace);
	free(element->path);
	element->path=malloc(path_size);
	if(!element->namespace||!element->path)return EFI_OUT_OF_RESOURCES;
	memcpy(element->path,path,path_size);
	element->path_size=path_size;
	if(question->var_name){
		element->var_name=copy_string(question->var_name);
		if(!element->var_name)return EFI_OUT_OF_RESOURCES;
	}
	return store_metadata(element,store);
}

static efi_status keyword_resolve(
	efi_hii_database*state,keyword_element*element,uint32_t*progress_error
){
	bool namespace_found=false,keyword_found=false;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		efi_hii_ifr ifr={0};
		if(efi_hii_ifr_parse(record->bytes,record->size,&ifr)!=EFI_SUCCESS){
			efi_hii_ifr_free(&ifr);
			continue;
		}
		efi_hii_strings strings={0};
		efi_status status=efi_hii_strings_parse(record->bytes,record->size,&strings);
		if(status!=EFI_SUCCESS){
			efi_hii_strings_free(&strings);
			goto next_ifr;
		}
		for(list*p=list_first(strings.packages);p&&status==EFI_SUCCESS;p=list_next(p)){
			container_val(package,p,efi_hii_string_package,node);
			if(!namespace_match(package->languages,element->namespace))continue;
			namespace_found=true;
			for(size_t id=1;id<=package->capacity;id++){
				efi_hii_string_entry*entry=efi_hii_string_resolve(package,id);
				if(!entry||!entry->text||wcscmp(entry->text,element->keyword))continue;
				keyword_found=true;
				efi_hii_ifr_question*question=question_find_title(&ifr,id);
				efi_hii_ifr_set*set=question?question_owner_set(&ifr,question):NULL;
				if(question&&set)status=question_metadata(
					element,record,set,question,package->languages
				);
				else status=EFI_NOT_FOUND;
				efi_hii_ifr_free(&ifr);
				efi_hii_strings_free(&strings);
				if(!question||!set){
					*progress_error=KEYWORD_HANDLER_KEYWORD_NOT_FOUND;
					return EFI_NOT_FOUND;
				}
				if(status==EFI_SUCCESS)return EFI_SUCCESS;
				if(status==EFI_NOT_FOUND)*progress_error=KEYWORD_HANDLER_KEYWORD_NOT_FOUND;
				else *progress_error=KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR;
				return status;
			}
		}
		efi_hii_strings_free(&strings);
next_ifr:
		efi_hii_ifr_free(&ifr);
	}
	if(!namespace_found)*progress_error=KEYWORD_HANDLER_NAMESPACE_ID_NOT_FOUND;
	else if(!keyword_found)*progress_error=KEYWORD_HANDLER_KEYWORD_NOT_FOUND;
	else *progress_error=KEYWORD_HANDLER_KEYWORD_NOT_FOUND;
	return EFI_NOT_FOUND;
}

static efi_status append_hex(efi_hii_config_buffer*buffer,size_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[sizeof(value)*2];
	size_t count=0;
	do{
		text[ARRAY_SIZE(text)-++count]=digits[value&15];
		value>>=4;
	}while(value);
	return efi_hii_config_append(buffer,text+ARRAY_SIZE(text)-count,count);
}

static efi_status append_path(efi_hii_config_buffer*buffer,const uint8_t*path,size_t size){
	static const char16 digits[]=L"0123456789abcdef";
	for(size_t i=0;i<size;i++){
		char16 text[]={digits[path[i]>>4],digits[path[i]&15]};
		efi_status status=efi_hii_config_append(buffer,text,2);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

static efi_status append_ascii(efi_hii_config_buffer*buffer,const char*text){
	for(size_t i=0;text[i];i++){
		char16 character=(uint8_t)text[i];
		efi_status status=efi_hii_config_append(buffer,&character,1);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

static efi_status keyword_request(keyword_element*element,bool writing){
	efi_hii_ifr_store store={
		.kind=element->store_kind,.guid=element->store_guid,.size=element->store_size,
		.attributes=element->store_attributes,.name=element->store_name,
	};
	efi_status status=efi_hii_config_header_build(
		&element->request,&store,element->path,element->path_size
	);
	if(status!=EFI_SUCCESS)return status;
	if(element->name_value){
		if(!element->var_name||!element->var_name[0])return EFI_INVALID_PARAMETER;
		status=efi_hii_config_append(&element->request,L"&",1);
		if(status==EFI_SUCCESS)status=efi_hii_config_append(
			&element->request,element->var_name,wcslen(element->var_name)
		);
		if(status==EFI_SUCCESS&&writing)status=efi_hii_config_append(&element->request,L"=",1);
	}else{
		status=efi_hii_config_append(&element->request,L"&OFFSET=",8);
		if(status==EFI_SUCCESS)status=append_hex(&element->request,element->offset);
		if(status==EFI_SUCCESS)status=efi_hii_config_append(&element->request,L"&WIDTH=",7);
		if(status==EFI_SUCCESS)status=append_hex(&element->request,element->width);
		if(status==EFI_SUCCESS&&writing)status=efi_hii_config_append(&element->request,L"&VALUE=",7);
	}
	if(status==EFI_SUCCESS&&writing)status=efi_hii_config_append(
		&element->request,element->value,wcslen(element->value)
	);
	return status;
}

static efi_status keyword_validate_filters(keyword_element*element){
	if((element->filters&KEYWORD_FILTER_READ_ONLY)&&!element->readonly)return EFI_INVALID_PARAMETER;
	if((element->filters&KEYWORD_FILTER_READ_WRITE)&&element->readonly)return EFI_INVALID_PARAMETER;
	bool numeric=element->opcode==EFI_IFR_NUMERIC_OP||element->opcode==EFI_IFR_ONE_OF_OP||
		element->opcode==EFI_IFR_CHECKBOX_OP;
	if((element->filters&(KEYWORD_FILTER_BUFFER|KEYWORD_FILTER_NUMERIC))&&
		(((element->filters&KEYWORD_FILTER_BUFFER)&&numeric)||
		((element->filters&KEYWORD_FILTER_NUMERIC)&&!numeric)))return EFI_INVALID_PARAMETER;
	if(element->numeric_width&&(!numeric||element->width!=element->numeric_width))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status keyword_resolve_and_build(
	keyword_operation*operation,keyword_element*element,bool writing,uint32_t*progress_error
){
	efi_status status=keyword_resolve(operation->state,element,progress_error);
	if(status!=EFI_SUCCESS)return status;
	if(writing){
		if(element->readonly){
			*progress_error=KEYWORD_HANDLER_ACCESS_NOT_PERMITTED;
			return EFI_ACCESS_DENIED;
		}
		if(element->filters&KEYWORD_FILTER_READ_ONLY){
			*progress_error=KEYWORD_HANDLER_INCOMPATIBLE_VALUE_DETECTED;
			return EFI_INVALID_PARAMETER;
		}
		if(!element->value||!value_valid(element->value,wcslen(element->value)))
			return EFI_INVALID_PARAMETER;
	}else{
		status=keyword_validate_filters(element);
		if(status!=EFI_SUCCESS){
			*progress_error=KEYWORD_HANDLER_INCOMPATIBLE_VALUE_DETECTED;
			return status;
		}
	}
	status=keyword_request(element,writing);
	if(status!=EFI_SUCCESS)return status;
	if(!writing)return EFI_SUCCESS;
	efi_hii_config_header header={0};
	size_t error=0;
	status=efi_hii_config_header_read(
		element->request.text,element->request.units,0,&header,&error
	);
	if(status!=EFI_SUCCESS)goto done;
	if(element->name_value){
		size_t digits=wcslen(element->value);
		if(!digits||digits>element->width*2)status=EFI_INVALID_PARAMETER;
	}else{
		efi_hii_config_range range;
		status=efi_hii_config_range_read(
			element->request.text,header.end,header.content,true,&range
		);
		if(status==EFI_SUCCESS&&(range.end!=header.end||range.offset!=element->offset||
			range.width!=element->width))status=EFI_INVALID_PARAMETER;
	}
done:
	efi_hii_config_header_free(&header);
	return status;
}

static efi_status parse_set(keyword_operation*operation,uint32_t*progress_error){
	const char16*text=operation->keyword_string;
	size_t units=operation->units,at=0;
	bool first=true;
	while(at<units){
		size_t progress=at;
		if(!first){
			if(text[at]!='&')return EFI_INVALID_PARAMETER;
			at++;
		}
		keyword_element*element=element_add(operation);
		if(!element)return EFI_OUT_OF_RESOURCES;
		element->progress=progress;
		size_t start=0,end=0;
		if(!field(text,units,at,L"NAMESPACE=",&start,&end))return EFI_INVALID_PARAMETER;
		efi_status status=namespace_copy(text+start,end-start,&element->namespace);
		if(status!=EFI_SUCCESS)return status;
		at=end;
		if(prefix(text,units,at,L"&PATH=")){
			at++;
			if(!field(text,units,at,L"PATH=",&start,&end))return EFI_INVALID_PARAMETER;
			status=path_copy(text+start,end-start,&element->path,&element->path_size);
			if(status!=EFI_SUCCESS)return status;
			at=end;
		}
		if(!prefix(text,units,at,L"&KEYWORD="))return EFI_INVALID_PARAMETER;
		at++;
		if(!field(text,units,at,L"KEYWORD=",&start,&end)||end==start||
			end-start>EFI_HII_KEYWORD_UNIT_LIMIT)return EFI_INVALID_PARAMETER;
		element->keyword=text_copy(text+start,end-start);
		if(!element->keyword)return EFI_OUT_OF_RESOURCES;
		for(size_t i=0;i<end-start;i++)if(element->keyword[i]=='&'||element->keyword[i]=='=')
			return EFI_INVALID_PARAMETER;
		at=end;
		if(!prefix(text,units,at,L"&VALUE="))return EFI_INVALID_PARAMETER;
		at++;
		if(!field(text,units,at,L"VALUE=",&start,&end)||!value_valid(text+start,end-start))
			return EFI_INVALID_PARAMETER;
		element->value=text_copy(text+start,end-start);
		if(!element->value)return EFI_OUT_OF_RESOURCES;
		at=end;
		if(prefix(text,units,at,L"&READONLY")){
			at+=wcslen(L"&READONLY");
			if(at<units&&text[at]!='&')return EFI_INVALID_PARAMETER;
			element->filters|=KEYWORD_FILTER_READ_ONLY;
		}
		if(at<units&&!prefix(text,units,at,L"&NAMESPACE="))return EFI_INVALID_PARAMETER;
		status=keyword_resolve_and_build(operation,element,true,progress_error);
		if(status!=EFI_SUCCESS){
			if(status==EFI_INVALID_PARAMETER&&*progress_error==KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR)
				*progress_error=KEYWORD_HANDLER_MALFORMED_STRING;
			return status;
		}
		first=false;
	}
	return operation->count?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

static efi_status parse_filter(keyword_element*element,const char16*text,size_t units){
	static const char16 read_only[]=L"ReadOnly";
	static const char16 read_write[]=L"ReadWrite";
	static const char16 buffer[]=L"Buffer";
	static const char16 numeric[]=L"Numeric";
	if(units==ARRAY_SIZE(read_only)-1&&!memcmp(text,read_only,(units)*sizeof(*text)))
		element->filters|=KEYWORD_FILTER_READ_ONLY;
	else if(units==ARRAY_SIZE(read_write)-1&&!memcmp(text,read_write,units*sizeof(*text)))
		element->filters|=KEYWORD_FILTER_READ_WRITE;
	else if(units==ARRAY_SIZE(buffer)-1&&!memcmp(text,buffer,units*sizeof(*text)))
		element->filters|=KEYWORD_FILTER_BUFFER;
	else if(units==ARRAY_SIZE(numeric)-1&&!memcmp(text,numeric,units*sizeof(*text)))
		element->filters|=KEYWORD_FILTER_NUMERIC;
	else if(units==ARRAY_SIZE(numeric)+1&&!memcmp(
		text,numeric,(ARRAY_SIZE(numeric)-1)*sizeof(*text))&&text[ARRAY_SIZE(numeric)-1]==':'){
		uint8_t width=text[ARRAY_SIZE(numeric)]-'0';
		if(width!=1&&width!=2&&width!=4&&width!=8)return EFI_INVALID_PARAMETER;
		element->filters|=KEYWORD_FILTER_NUMERIC;
		element->numeric_width=width;
	}else return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status parse_get_element(
	keyword_operation*operation,size_t*at,const char*namespace,size_t element_start,
	uint32_t*progress_error
){
	const char16*text=operation->keyword_string;
	size_t units=operation->units,start=0,end=0;
	if(*at>=units)return EFI_INVALID_PARAMETER;
	keyword_element*element=element_add(operation);
	if(!element)return EFI_OUT_OF_RESOURCES;
	element->progress=element_start;
	if(namespace){
		element->namespace=strdup(namespace);
		if(!element->namespace)return EFI_OUT_OF_RESOURCES;
	}
	if(prefix(text,units,*at,L"PATH=")){
		if(!field(text,units,*at,L"PATH=",&start,&end))return EFI_INVALID_PARAMETER;
		efi_status status=path_copy(text+start,end-start,&element->path,&element->path_size);
		if(status!=EFI_SUCCESS)return status;
		*at=end;
		if(*at<units&&text[*at]=='&')(*at)++;
	}
	if(!field(text,units,*at,L"KEYWORD=",&start,&end)||end==start||
		end-start>EFI_HII_KEYWORD_UNIT_LIMIT)return EFI_INVALID_PARAMETER;
	element->keyword=text_copy(text+start,end-start);
	if(!element->keyword)return EFI_OUT_OF_RESOURCES;
	*at=end;
	while(*at<units&&text[*at]=='&'){
		size_t token=*at+1;
		if(prefix(text,units,token,L"PATH=")||prefix(text,units,token,L"KEYWORD="))break;
		size_t token_start=token;
		while(token<units&&text[token]!='&')token++;
		if(token==token_start)return EFI_INVALID_PARAMETER;
		efi_status status=parse_filter(element,text+token_start,token-token_start);
		if(status!=EFI_SUCCESS){
			element->progress=token_start;
			*progress_error=KEYWORD_HANDLER_MALFORMED_STRING;
			return status;
		}
		*at=token;
	}
	efi_status status=keyword_resolve_and_build(operation,element,false,progress_error);
	return status;
}

static efi_status parse_get(keyword_operation*operation,const char*namespace,uint32_t*progress_error){
	if(!operation->keyword_string){
		size_t count=0;
		bool namespace_found=false;
		efi_status status=EFI_SUCCESS;
		for(list*l=list_first(operation->state->lists);l;l=list_next(l)){
			container_val(record,l,efi_hii_list,node);
			if(!record->live)continue;
			efi_hii_ifr ifr={0};
			if(efi_hii_ifr_parse(record->bytes,record->size,&ifr)!=EFI_SUCCESS){
				efi_hii_ifr_free(&ifr);
				continue;
			}
			efi_hii_strings strings={0};
			if(efi_hii_strings_parse(record->bytes,record->size,&strings)!=EFI_SUCCESS){
				efi_hii_ifr_free(&ifr);
				continue;
			}
			size_t path_size=0;
			const uint8_t*path=efi_hii_config_record_path(record,&path_size);
			if(!path||!path_size){
				efi_hii_strings_free(&strings);
				efi_hii_ifr_free(&ifr);
				continue;
			}
			for(list*p=list_first(strings.packages);p&&status!=EFI_OUT_OF_RESOURCES;p=list_next(p)){
				container_val(package,p,efi_hii_string_package,node);
				if(!namespace_match(package->languages,namespace))continue;
				namespace_found=true;
				for(size_t id=1;id<=package->capacity&&status!=EFI_OUT_OF_RESOURCES;id++){
					efi_hii_string_entry*entry=efi_hii_string_resolve(package,id);
					if(!entry||!entry->text)continue;
					efi_hii_ifr_question*question=question_find_title(&ifr,id);
					if(!question)continue;
					efi_hii_ifr_set*set=question_owner_set(&ifr,question);
					if(!set)continue;
					keyword_element*element=element_add(operation);
					if(!element){status=EFI_OUT_OF_RESOURCES;break;}
					element->path=malloc(path_size);
					if(!element->path){
						element_free(operation,element);
						operation->count--;
						status=EFI_OUT_OF_RESOURCES;
						break;
					}
					memcpy(element->path,path,path_size);
					element->path_size=path_size;
					element->keyword=copy_string(entry->text);
					if(!element->keyword){
						element_free(operation,element);
						operation->count--;
						status=EFI_OUT_OF_RESOURCES;
						break;
					}
					efi_status build=question_metadata(
						element,record,set,question,package->languages
					);
					if(build==EFI_SUCCESS)build=keyword_request(element,false);
					if(build==EFI_OUT_OF_RESOURCES){
						element_free(operation,element);
						operation->count--;
						status=build;
						break;
					}
					if(build!=EFI_SUCCESS){
						element_free(operation,element);
						operation->count--;
						continue;
					}
					count++;
				}
			}
			efi_hii_strings_free(&strings);
			efi_hii_ifr_free(&ifr);
			if(status!=EFI_SUCCESS)return status;
		}
		if(!count){
			*progress_error=namespace_found?KEYWORD_HANDLER_KEYWORD_NOT_FOUND:
				KEYWORD_HANDLER_NAMESPACE_ID_NOT_FOUND;
			return EFI_NOT_FOUND;
		}
		return EFI_SUCCESS;
	}
	size_t at=0;
	bool first=true;
	while(at<operation->units){
		size_t before=operation->count,element_start=at;
		if(!first){
			if(operation->keyword_string[at]!='&')return EFI_INVALID_PARAMETER;
			element_start=at;
			at++;
		}
		efi_status status=parse_get_element(
			operation,&at,namespace,element_start,progress_error
		);
		if(status!=EFI_SUCCESS){
			operation->failure=status;
			operation->failure_index=operation->count>before?
				operation->elements[operation->count-1].progress:element_start;
			operation->progress_error=*progress_error;
			if(operation->count>before)element_free(
				operation,&operation->elements[operation->count-1]
			);
			operation->count=before;
			return status;
		}
		first=false;
	}
	return operation->count?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

static efi_status response_range(
	const char16*text,size_t units,const efi_hii_config_header*header,keyword_element*element
){
	(void)units;
	efi_hii_config_range range;
	efi_status status=efi_hii_config_range_read(text,header->end,header->content,true,&range);
	if(status!=EFI_SUCCESS||range.end!=header->end||range.offset!=element->offset||range.width!=element->width)
		return EFI_INVALID_PARAMETER;
	if(!range.digits||range.digits>element->width*2)return EFI_INVALID_PARAMETER;
	element->response_value=text_copy(text+range.value,range.digits);
	if(!element->response_value)return EFI_OUT_OF_RESOURCES;
	element->response_units=range.digits;
	return EFI_SUCCESS;
}

static efi_status response_name(
	const char16*text,size_t units,const efi_hii_config_header*header,keyword_element*element
){
	(void)units;
	if(header->content>=header->end||text[header->content]!='&')return EFI_INVALID_PARAMETER;
	size_t at=header->content+1,start=at;
	while(at<header->end&&text[at]!='=')at++;
	if(at==start||at==header->end||text[at]!='=')return EFI_INVALID_PARAMETER;
	size_t name=at-start;
	if(!element->var_name||name!=wcslen(element->var_name)||
		memcmp(text+start,element->var_name,name*sizeof(*text)))return EFI_INVALID_PARAMETER;
	start=++at;
	while(at<header->end&&text[at]!='&')at++;
	if(at!=header->end||at==start||at-start>element->width*2)return EFI_INVALID_PARAMETER;
	for(size_t i=start;i<at;i++)if(efi_hii_config_hex(text[i])<0)return EFI_INVALID_PARAMETER;
	element->response_value=text_copy(text+start,at-start);
	if(!element->response_value)return EFI_OUT_OF_RESOURCES;
	element->response_units=at-start;
	return EFI_SUCCESS;
}

static efi_status response_parse(
	const char16*text,size_t units,keyword_element*element
){
	efi_hii_config_header header={0};
	size_t error=0;
	efi_status status=efi_hii_config_header_read(text,units,0,&header,&error);
	if(status!=EFI_SUCCESS)goto done;
	bool name_matches=element->store_name?!wcscmp(header.name,element->store_name):
		!header.name[0];
	if(header.alternate||memcmp(&header.guid,&element->store_guid,sizeof(efi_guid))||!name_matches||
		header.path_size!=element->path_size||memcmp(header.path,element->path,header.path_size)){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	status=element->name_value?response_name(text,units,&header,element):
		response_range(text,units,&header,element);
done:
	efi_hii_config_header_free(&header);
	return status;
}

static efi_status response_append(keyword_operation*operation,keyword_element*element){
	if(!element->response_value||!element->response_units)return EFI_INVALID_PARAMETER;
	efi_status status=EFI_SUCCESS;
	if(operation->results.units)status=efi_hii_config_append(&operation->results,L"&",1);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(&operation->results,L"NAMESPACE=",10);
	if(status==EFI_SUCCESS)status=append_ascii(&operation->results,element->namespace);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(&operation->results,L"&PATH=",6);
	if(status==EFI_SUCCESS)status=append_path(&operation->results,element->path,element->path_size);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(&operation->results,L"&KEYWORD=",9);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(
		&operation->results,element->keyword,wcslen(element->keyword)
	);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(&operation->results,L"&VALUE=",7);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(
		&operation->results,element->response_value,element->response_units
	);
	if(status==EFI_SUCCESS&&element->readonly)status=efi_hii_config_append(
		&operation->results,L"&READONLY",9
	);
	return status;
}

static efi_status internal_config(efi_hii_database*state,keyword_element*element,bool writing){
	if(element->store_kind!=EFI_HII_VARSTORE_EFI||!element->store_name||!element->store_size)
		return EFI_UNSUPPORTED;
	efi_hii_config_header header={0};
	size_t error=0;
	efi_status status=efi_hii_config_header_read(
		element->request.text,element->request.units,0,&header,&error
	);
	if(status!=EFI_SUCCESS)goto done;
	efi_hii_config_buffer result={0};
	status=efi_hii_config_variable(
		state,element->request.text,0,&header,writing,&result,&error
	);
	if(status==EFI_SUCCESS&&!writing)status=response_parse(result.text,result.units,element);
	if(result.text)crypto_memzero(result.text,result.units*sizeof(char16));
	free(result.text);
done:
	efi_hii_config_header_free(&header);
	return status;
}

static bool keyword_element_external(efi_domain*domain,keyword_element*element){
	efi_protocol_view view;
	return element&&element->record&&element->record->driver&&
		efi_protocol_view_get(domain,element->record->driver,&access_guid,&view)==EFI_SUCCESS;
}

static void keyword_classify(keyword_operation*operation){
	for(size_t i=0;i<operation->count;i++)
		operation->elements[i].external=keyword_element_external(
			operation->state->domain,&operation->elements[i]
		);
}

static efi_status keyword_failure_status(efi_status status,uint32_t*progress_error){
	*progress_error=KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR;
	if(status==EFI_OUT_OF_RESOURCES)return EFI_OUT_OF_RESOURCES;
	if(status==EFI_WRITE_PROTECTED||status==EFI_ACCESS_DENIED){
		*progress_error=KEYWORD_HANDLER_ACCESS_NOT_PERMITTED;
		return EFI_ACCESS_DENIED;
	}
	return EFI_DEVICE_ERROR;
}

static efi_status upcall_start(efi_provider_call*call,keyword_operation*operation){
	keyword_element*element=&operation->elements[operation->index];
	if(!call||!element->record->driver)return EFI_UNSUPPORTED;
	efi_protocol_view view;
	if(efi_protocol_view_get(operation->state->domain,element->record->driver,&access_guid,&view)!=EFI_SUCCESS)
		return EFI_UNSUPPORTED;
	efi_hii_config_access_protocol access;
	if(mm_copy_from_user(operation->state->domain->mm,&access,view.interface,sizeof(access))||
		(!access.route_config&&operation->method==EFI_HII_KEYWORD_SET)||
		(!access.extract_config&&operation->method==EFI_HII_KEYWORD_GET))return EFI_UNSUPPORTED;
	efi_status status=efi_domain_allocate_region(
		operation->state->domain,efi_bs_data,(element->request.units+1)*sizeof(char16),VM_READ,&operation->request
	);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_region(
		operation->state->domain,efi_bs_data,2*sizeof(uintn_t),VM_READ|VM_WRITE,&operation->outputs
	);
	if(status==EFI_SUCCESS){
		memcpy(mm_pinned_data(operation->request->memory),element->request.text,
			element->request.units*sizeof(char16));
		((char16*)mm_pinned_data(operation->request->memory))[element->request.units]=0;
		memzero(mm_pinned_data(operation->outputs->memory),2*sizeof(uintn_t));
		uintn_t function=operation->method==EFI_HII_KEYWORD_SET?
			(uintn_t)access.route_config:(uintn_t)access.extract_config;
		efi_image_record*image=efi_provider_call_image_get(call,function);
		uintn_t arguments[]={view.interface,mm_pinned_phys(operation->request->memory),
			mm_pinned_phys(operation->outputs->memory),
			mm_pinned_phys(operation->outputs->memory)+sizeof(uintn_t)};
		status=image?efi_provider_call_upcall(call,image,function,arguments,
			operation->method==EFI_HII_KEYWORD_SET?3:4):EFI_ACCESS_DENIED;
		efi_image_unref(image);
	}
	return status;
}

static void upcall_release(keyword_operation*operation){
	efi_domain*domain=operation->state->domain;
	if(operation->outputs){
		uintn_t*outputs=mm_pinned_data(operation->outputs->memory);
		if(outputs[1])(void)efi_domain_free_pool(domain,outputs[1]);
		(void)efi_domain_release_region(domain,operation->outputs);
		operation->outputs=NULL;
	}
	if(operation->request)(void)efi_domain_release_region(domain,operation->request);
	operation->request=NULL;
}

static efi_status upcall_finish(keyword_operation*operation,efi_status status){
	keyword_element*element=&operation->elements[operation->index];
	uintn_t*outputs=mm_pinned_data(operation->outputs->memory);
	uintn_t base=mm_pinned_phys(operation->request->memory);
	if(status==EFI_SUCCESS&&outputs[0]!=base+element->request.units*sizeof(char16))
		status=EFI_INVALID_PARAMETER;
	if(status==EFI_SUCCESS&&operation->method==EFI_HII_KEYWORD_GET){
		char16*text=NULL;
		size_t units=0;
		status=efi_hii_config_read(operation->state,outputs[1],&text,&units);
		if(status==EFI_SUCCESS)status=response_parse(text,units,element);
		if(status==EFI_SUCCESS)status=response_append(operation,element);
		free(text);
	}
	upcall_release(operation);
	return status;
}

static efi_status operation_fail(
	keyword_operation*operation,size_t index,uint32_t progress_error,efi_status status
){
	operation->failure=status;
	operation->failure_index=index<operation->count?operation->elements[index].progress:operation->units;
	operation->progress_error=progress_error;
	return status;
}

static efi_status operation_complete(keyword_operation*operation){
	efi_domain*domain=operation->state->domain;
	efi_status status=operation->failure;
	if(!operation->failure&&operation->method==EFI_HII_KEYWORD_GET&&!operation->results.units){
		operation->progress_error=KEYWORD_HANDLER_KEYWORD_NOT_FOUND;
		operation->failure=status=EFI_NOT_FOUND;
	}
	if(operation->results.units){
		efi_status emitted=efi_hii_config_emit(
			operation->state,operation->results.text,operation->results.units,operation->results_address
		);
		if(emitted!=EFI_SUCCESS&&status==EFI_SUCCESS)status=operation->failure=emitted;
	}else if(operation->results_address&&mm_copy_to_user(domain->mm,operation->results_address,
		&(uintn_t){0},sizeof(uintn_t))){
		status=EFI_INVALID_PARAMETER;
	}
	uint32_t success_error=KEYWORD_HANDLER_NO_ERROR;
	uintn_t progress=operation->keyword_address;
	if(operation->keyword_address)progress+=(
		status==EFI_SUCCESS?operation->units:operation->failure_index
	)*sizeof(char16);
	if(mm_copy_to_user(domain->mm,operation->progress_address,&progress,sizeof(progress))||
		mm_copy_to_user(domain->mm,operation->error_address,
			status==EFI_SUCCESS?&success_error:&operation->progress_error,
			sizeof(uint32_t)))status=EFI_INVALID_PARAMETER;
	return status;
}

static efi_status operation_advance(efi_provider_call*call,keyword_operation*operation){
	while(operation->index<operation->count){
		keyword_element*element=&operation->elements[operation->index];
		if(!element->external&&element->store_kind!=EFI_HII_VARSTORE_EFI){
			operation_fail(operation,operation->index,
				KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR,EFI_UNSUPPORTED);
			return operation_complete(operation);
		}
		if(element->external){
			efi_status status=upcall_start(call,operation);
			if(status==EFI_SUCCESS)return EFI_NOT_READY;
			uint32_t progress_error=KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR;
			efi_status failure=keyword_failure_status(status,&progress_error);
			operation_fail(operation,operation->index,progress_error,failure);
			return operation_complete(operation);
		}
		efi_status status=internal_config(
			operation->state,element,operation->method==EFI_HII_KEYWORD_SET
		);
		if(status==EFI_SUCCESS&&operation->method==EFI_HII_KEYWORD_GET)
			status=response_append(operation,element);
		if(status!=EFI_SUCCESS){
			uint32_t progress_error=KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR;
			efi_status failure=keyword_failure_status(status,&progress_error);
			operation_fail(operation,operation->index,progress_error,failure);
			return operation_complete(operation);
		}
		operation->index++;
	}
	return operation_complete(operation);
}

static efi_status operation_resume(
	efi_provider_call*call,void*data,void*context,efi_status status
){
	(void)data;
	keyword_operation*operation=context;
	status=upcall_finish(operation,status);
	if(status!=EFI_SUCCESS){
		uint32_t progress_error=KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR;
		efi_status failure=keyword_failure_status(status,&progress_error);
		operation_fail(operation,operation->index,progress_error,failure);
		return operation_complete(operation);
	}
	operation->index++;
	return operation_advance(call,operation);
}

static void operation_release(efi_domain*domain,void*data,void*context){
	(void)domain;
	(void)data;
	keyword_operation*operation=context;
	if(!operation)return;
	upcall_release(operation);
	for(size_t i=0;i<operation->count;i++)element_free(operation,&operation->elements[i]);
	if(operation->results.text)crypto_memzero(
		operation->results.text,operation->results.units*sizeof(char16)
	);
	free(operation->results.text);
	free(operation->elements);
	free(operation->keyword_string);
	free(operation);
}

static const efi_provider_continuation_ops operation_ops={
	.resume=operation_resume,.release=operation_release,
};

static efi_status keyword_call(
	efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args
){
	efi_domain*domain=state->domain;
	if(!efi_hii_runtime_available(domain))return EFI_NOT_READY;
	bool setting=method==EFI_HII_KEYWORD_SET;
	if(setting){
		if(!args[1]||!efi_hii_output(state,args[2],sizeof(uintn_t))||
			!efi_hii_output(state,args[3],sizeof(uint32_t)))return EFI_INVALID_PARAMETER;
	}else if(!efi_hii_output(state,args[3],sizeof(uintn_t))||
		!efi_hii_output(state,args[4],sizeof(uint32_t))||
		!efi_hii_output(state,args[5],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	keyword_operation*operation=calloc(1,sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->elements=calloc(EFI_HII_KEYWORD_ELEMENT_LIMIT,sizeof(*operation->elements));
	if(!operation->elements){
		free(operation);
		return EFI_OUT_OF_RESOURCES;
	}
	operation->state=state;
	operation->method=method;
	operation->keyword_address=setting?args[1]:args[2];
	operation->progress_address=setting?args[2]:args[3];
	operation->error_address=setting?args[3]:args[4];
	operation->results_address=setting?0:args[5];
	operation->progress_error=KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR;
	uint32_t error=KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR;
	efi_status status=EFI_SUCCESS;
	char*namespace=NULL;
	if(setting){
		status=efi_hii_config_read(
			state,operation->keyword_address,&operation->keyword_string,&operation->units
		);
		if(status==EFI_SUCCESS&&!operation->units)status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS)status=parse_set(operation,&error);
	}else{
		if(args[1]){
			char16*name=NULL;
			size_t units=0;
			status=efi_hii_config_read(state,args[1],&name,&units);
			size_t start=0,end=0;
			if(status==EFI_SUCCESS&&!field(name,units,0,L"NAMESPACE=",&start,&end))
				status=EFI_INVALID_PARAMETER;
			if(status==EFI_SUCCESS)status=namespace_copy(name+start,end-start,&namespace);
			free(name);
		}
		if(status==EFI_SUCCESS&&args[2]){
			status=efi_hii_config_read(
				state,args[2],&operation->keyword_string,&operation->units
			);
			if(status==EFI_SUCCESS&&!operation->units)status=EFI_INVALID_PARAMETER;
		}
		if(status==EFI_SUCCESS)status=parse_get(operation,namespace,&error);
	}
	keyword_classify(operation);
	free(namespace);
	if(status==EFI_INVALID_PARAMETER&&error==KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR)
		error=KEYWORD_HANDLER_MALFORMED_STRING;
	if(status!=EFI_SUCCESS){
		if(operation->failure==EFI_SUCCESS){
			operation->failure=status;
			operation->failure_index=operation->count?
				operation->elements[operation->count-1].progress:0;
		}
		operation->progress_error=error;
		if(!setting&&operation->count){
			if(call){
				status=efi_provider_call_bind(call,&operation_ops,operation);
				if(status!=EFI_SUCCESS){
					operation_release(domain,state,operation);
					return status;
				}
				return operation_advance(call,operation);
			}
			status=operation_advance(NULL,operation);
			operation_release(domain,state,operation);
			return status;
		}
		operation_complete(operation);
		operation_release(domain,state,operation);
		return status;
	}
	if(call){
		status=efi_provider_call_bind(call,&operation_ops,operation);
		if(status!=EFI_SUCCESS){
			operation_release(domain,state,operation);
			return status;
		}
	}
	status=operation_advance(call,operation);
	if(!call)operation_release(domain,state,operation);
	return status;
}

efi_status efi_hii_keyword_method(
	efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args
){
	if(!state||!args||(method!=EFI_HII_KEYWORD_SET&&method!=EFI_HII_KEYWORD_GET))
		return EFI_INVALID_PARAMETER;
	return keyword_call(call,state,method,args);
}
