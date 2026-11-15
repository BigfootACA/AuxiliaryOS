/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ifr-private.h"

void efi_hii_ifr_free(efi_hii_ifr*ifr){
	while(ifr->sets){
		container_val(set,list_first(ifr->sets),efi_hii_ifr_set,node);
		list_obj_strip(&ifr->sets,&set->node);
		while(set->stores){
			container_val(store,list_first(set->stores),efi_hii_ifr_store,node);
			list_obj_strip(&set->stores,&store->node);
			free(store->name);
			free(store);
		}
		while(set->forms){
			container_val(form,list_first(set->forms),efi_hii_ifr_form,node);
			list_obj_strip(&set->forms,&form->node);
			while(form->questions){
				container_val(question,list_first(form->questions),efi_hii_ifr_question,node);
				list_obj_strip(&form->questions,&question->node);
				while(question->options){
					container_val(option,list_first(question->options),efi_hii_ifr_option,node);
					list_obj_strip(&question->options,&option->node);
					free(option);
				}
				free(question->text);
				free(question);
			}
			free(form);
		}
		free(set);
	}
	memzero(ifr,sizeof(*ifr));
}

efi_hii_ifr_store*efi_hii_ifr_store_find(const efi_hii_ifr_set*set,efi_varstore_id id){
	for(list*l=list_first(set->stores);l;l=list_next(l)){
		container_val(store,l,efi_hii_ifr_store,node);
		if(store->id==id)return store;
	}
	return NULL;
}

efi_hii_ifr_question*efi_hii_ifr_question_find(const efi_hii_ifr_set*set,efi_question_id id){
	for(list*f=list_first(set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*l=list_first(form->questions);l;l=list_next(l)){
			container_val(question,l,efi_hii_ifr_question,node);
			if(question->id==id)return question;
		}
	}
	return NULL;
}

static bool charge(efi_hii_ifr*ifr,size_t size){
	if(size>EFI_HII_IFR_METADATA_LIMIT-ifr->metadata)return false;
	ifr->metadata+=size;
	return true;
}

static efi_status store_parse(efi_hii_ifr*ifr,efi_hii_ifr_set*set,const uint8_t*bytes,size_t size){
	if(!set)return EFI_INVALID_PARAMETER;
	efi_hii_ifr_store value={0};
	size_t name=0;
	switch(bytes[0]){
		case EFI_IFR_VARSTORE_OP:{
			efi_ifr_varstore header;
			if(size<sizeof(header)+2)return EFI_INVALID_PARAMETER;
			memcpy(&header,bytes,sizeof(header));
			value.kind=EFI_HII_VARSTORE_BUFFER;
			value.id=header.id;
			memcpy(&value.guid,header.guid,sizeof(value.guid));
			value.size=header.size;
			name=sizeof(header);
			break;
		}
		case EFI_IFR_VARSTORE_EFI_OP:{
			efi_ifr_varstore_efi header;
			if(size<sizeof(header)+2)return EFI_INVALID_PARAMETER;
			memcpy(&header,bytes,sizeof(header));
			value.kind=EFI_HII_VARSTORE_EFI;
			value.id=header.id;
			value.guid=header.guid;
			value.size=header.size;
			value.attributes=header.attributes;
			if(value.attributes&~UINT32_C(0xff)||!(value.attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS)||
				((value.attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&!(value.attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS)))return EFI_INVALID_PARAMETER;
			name=sizeof(header);
			break;
		}
		case EFI_IFR_VARSTORE_NAME_VALUE_OP:{
			efi_ifr_varstore_name_value header;
			if(size!=sizeof(header))return EFI_INVALID_PARAMETER;
			memcpy(&header,bytes,sizeof(header));
			value.kind=EFI_HII_VARSTORE_NAME_VALUE;
			value.id=header.id;
			value.guid=header.guid;
			break;
		}
		default:return EFI_INVALID_PARAMETER;
	}
	if(!value.id||efi_hii_ifr_store_find(set,value.id)||(name&&!value.size))return EFI_INVALID_PARAMETER;
	if(name){
		if(bytes[size-1])return EFI_INVALID_PARAMETER;
		for(size_t i=name;i<size-1;i++)if(bytes[i]<0x20||bytes[i]>0x7e)return EFI_INVALID_PARAMETER;
		if(!charge(ifr,(size-name)*sizeof(char16)))return EFI_OUT_OF_RESOURCES;
		value.name=calloc(size-name,sizeof(char16));
		if(!value.name)return EFI_OUT_OF_RESOURCES;
		for(size_t i=name;i<size-1;i++)value.name[i-name]=bytes[i];
	}
	if(!charge(ifr,sizeof(value))){
		free(value.name);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_hii_ifr_store*store=malloc(sizeof(*store));
	if(!store){
		free(value.name);
		return EFI_OUT_OF_RESOURCES;
	}
	*store=value;
	list_obj_add(&set->stores,&store->node);
	return EFI_SUCCESS;
}

static size_t type_width(uint8_t type){
	static const uint8_t widths[]={1,2,4,8,1,3,4,2,sizeof(efi_hii_ref)};
	return type<ARRAY_SIZE(widths)?widths[type]:0;
}

static uint64_t type_value(const void*bytes,size_t width){
	uint64_t value=0;
	if(width<=sizeof(value))memcpy(&value,bytes,width);
	return value;
}

static void question_discard(efi_hii_ifr_form*form,efi_hii_ifr_question*question){
	list_obj_strip(&form->questions,&question->node);
	free(question->text);
	free(question);
}

static efi_status default_parse(
	efi_hii_ifr_question*question,const uint8_t*bytes,size_t size
){
	if(!question)return EFI_INVALID_PARAMETER;
	efi_ifr_default header={0};
	if(size<sizeof(efi_ifr_op_header)+2+1)return EFI_INVALID_PARAMETER;
	memcpy(&header,bytes,offsetof(efi_ifr_default,value));
	size_t width=type_width(header.type);
	if(!width||size!=sizeof(efi_ifr_op_header)+2+1+width)return EFI_INVALID_PARAMETER;
	if(header.default_id)return EFI_SUCCESS;
	const void*value=bytes+offsetof(efi_ifr_default,value);
	if(question->opcode==EFI_IFR_ONE_OF_OP||question->opcode==EFI_IFR_NUMERIC_OP){
		if(width!=question->width)return EFI_INVALID_PARAMETER;
		question->default_value=type_value(value,width);
		question->has_default=true;
	}else if(question->opcode==EFI_IFR_CHECKBOX_OP){
		if(header.type!=EFI_IFR_TYPE_BOOLEAN)return EFI_INVALID_PARAMETER;
		question->default_value=!!type_value(value,width);
		question->has_default=true;
	}
	return EFI_SUCCESS;
}

static efi_status question_parse(
	efi_hii_ifr*ifr,efi_hii_ifr_set*set,efi_hii_ifr_form*form,const uint8_t*bytes,size_t size
){
	efi_ifr_question_header common;
	size_t fixed=sizeof(efi_ifr_op_header)+sizeof(common);
	if(size<fixed)return EFI_INVALID_PARAMETER;
	memcpy(&common,bytes+sizeof(efi_ifr_op_header),sizeof(common));
	if(!form)return EFI_INVALID_PARAMETER;
	if(!common.question_id||efi_hii_ifr_question_find(set,common.question_id))return EFI_INVALID_PARAMETER;
	efi_hii_ifr_store*store=common.varstore_id?
		efi_hii_ifr_store_find(set,common.varstore_id):NULL;
	if(common.varstore_id&&!store)return EFI_INVALID_PARAMETER;
	if(!charge(ifr,sizeof(efi_hii_ifr_question)))return EFI_OUT_OF_RESOURCES;
	efi_hii_ifr_question*question=zalloc(sizeof(*question));
	if(!question)return EFI_OUT_OF_RESOURCES;
	question->opcode=bytes[0];
	question->title=common.header.prompt;
	question->help=common.header.help;
	question->id=common.question_id;
	question->store=common.varstore_id;
	question->offset=common.varstore_info.var_offset;
	question->flags=common.flags;
	list_obj_add(&form->questions,&question->node);
	if(bytes[0]==EFI_IFR_ONE_OF_OP||bytes[0]==EFI_IFR_NUMERIC_OP){
		if(size<fixed+1){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		uint8_t flags=bytes[fixed];
		uint8_t selector=flags&EFI_IFR_NUMERIC_SIZE;
		static const uint8_t widths[]={1,2,4,8};
		if(selector>EFI_IFR_NUMERIC_SIZE_8){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		question->width=widths[selector];
		if(size!=fixed+1+question->width*3){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		const uint8_t*value=bytes+fixed+1;
		question->minimum=type_value(value,question->width);
		question->maximum=type_value(value+question->width,question->width);
		question->step=type_value(value+question->width*2,question->width);
		if(question->maximum<question->minimum||!question->step){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		question->default_value=question->minimum;
	}else if(bytes[0]==EFI_IFR_CHECKBOX_OP){
		if(size!=fixed+1){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		question->width=1;
		question->default_value=!!(bytes[fixed]&EFI_IFR_CHECKBOX_DEFAULT);
	}else if(bytes[0]==EFI_IFR_STRING_OP){
		efi_ifr_string string;
		if(size!=sizeof(string)){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		memcpy(&string,bytes,sizeof(string));
		if(string.minimum>string.maximum||string.maximum>EFI_HII_IFR_STRING_LIMIT){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		question->min_units=string.minimum;
		question->max_units=string.maximum;
		question->width=(string.maximum+1)*sizeof(char16);
		question->text=zalloc(question->width);
		if(!question->text){
			question_discard(form,question);
			return EFI_OUT_OF_RESOURCES;
		}
	}else if(bytes[0]==EFI_IFR_PASSWORD_OP){
		efi_ifr_password password;
		if(size!=sizeof(password)){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		memcpy(&password,bytes,sizeof(password));
		if(!password.maximum||password.minimum>password.maximum||password.maximum>EFI_HII_IFR_STRING_LIMIT){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		question->min_units=password.minimum;
		question->max_units=password.maximum;
		question->width=(password.maximum+1)*sizeof(char16);
		question->text=zalloc(question->width);
		if(!question->text){
			question_discard(form,question);
			return EFI_OUT_OF_RESOURCES;
		}
	}else if(bytes[0]==EFI_IFR_REF_OP){
		efi_ifr_ref reference;
		if(size!=sizeof(reference)){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
		memcpy(&reference,bytes,sizeof(reference));
		question->navigation=reference.form_id;
	}else if(bytes[0]==EFI_IFR_ACTION_OP){
		if(size!=sizeof(efi_ifr_op_header)+sizeof(common)&&size!=sizeof(efi_ifr_action)){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
	}
	if(bytes[0]==EFI_IFR_ONE_OF_OP||bytes[0]==EFI_IFR_CHECKBOX_OP||
		bytes[0]==EFI_IFR_NUMERIC_OP||bytes[0]==EFI_IFR_PASSWORD_OP||
		bytes[0]==EFI_IFR_STRING_OP){
		if(!store||(store->kind!=EFI_HII_VARSTORE_NAME_VALUE&&question->width&&
			(question->offset>store->size||question->width>store->size-question->offset))){
			question_discard(form,question);
			return EFI_INVALID_PARAMETER;
		}
	}
	if(question->text&&!charge(ifr,question->width)){
		question_discard(form,question);
		return EFI_OUT_OF_RESOURCES;
	}
	return EFI_SUCCESS;
}

static efi_status option_parse(
	efi_hii_ifr*ifr,efi_hii_ifr_question*question,const uint8_t*bytes,size_t size
){
	efi_ifr_one_of_option header={0};
	if(!question||question->opcode!=EFI_IFR_ONE_OF_OP)return EFI_INVALID_PARAMETER;
	if(size<offsetof(efi_ifr_one_of_option,value))return EFI_INVALID_PARAMETER;
	memcpy(&header,bytes,offsetof(efi_ifr_one_of_option,value));
	if(!header.option)return EFI_INVALID_PARAMETER;
	size_t width=type_width(header.type);
	if(!width||size!=offsetof(efi_ifr_one_of_option,value)+width)return EFI_INVALID_PARAMETER;
	if(header.type<=EFI_IFR_TYPE_NUM_SIZE_64&&width!=question->width)return EFI_INVALID_PARAMETER;
	if(!charge(ifr,sizeof(efi_hii_ifr_option)))return EFI_OUT_OF_RESOURCES;
	efi_hii_ifr_option*option=zalloc(sizeof(*option));
	if(!option)return EFI_OUT_OF_RESOURCES;
	option->title=header.option;
	option->type=header.type;
	memcpy(&option->value,bytes+offsetof(efi_ifr_one_of_option,value),width);
	list_obj_add(&question->options,&option->node);
	if((header.flags&EFI_IFR_OPTION_DEFAULT)&&!question->has_default){
		question->default_value=type_value(&option->value,width);
		question->has_default=true;
	}
	return EFI_SUCCESS;
}

typedef struct ifr_scope_context{
	efi_hii_ifr_set*set;
	efi_hii_ifr_form*form;
	efi_hii_ifr_question*question;
}ifr_scope_context;

static efi_status stream_parse(efi_hii_ifr*ifr,const uint8_t*bytes,size_t size){
	ifr_scope_context active={0},parents[EFI_HII_IFR_SCOPE_LIMIT];
	unsigned depth=0;
	for(size_t at=sizeof(efi_hii_package_header);at<size;){
		if(size-at<sizeof(efi_ifr_op_header))return EFI_INVALID_PARAMETER;
		efi_ifr_op_header header;
		memcpy(&header,bytes+at,sizeof(header));
		if(header.length<sizeof(header)||header.length>size-at)return EFI_INVALID_PARAMETER;
		if(++ifr->opcodes>EFI_HII_IFR_OPCODE_LIMIT)return EFI_OUT_OF_RESOURCES;
		if(header.opcode==EFI_IFR_END_OP){
			if(header.scope||header.length!=sizeof(header)||!depth)return EFI_INVALID_PARAMETER;
			active=parents[--depth];
			at+=header.length;
			continue;
		}
		ifr_scope_context previous=active;
		efi_status status=EFI_SUCCESS;
		switch(header.opcode){
			case EFI_IFR_FORM_SET_OP:{
				if(active.set||active.form||active.question||!header.scope||header.length<sizeof(efi_ifr_form_set))
					return EFI_INVALID_PARAMETER;
				efi_ifr_form_set value;
				memcpy(&value,bytes+at,sizeof(value));
				unsigned count=value.flags&3;
				if(value.flags&~3U||header.length!=sizeof(value)+count*sizeof(efi_guid))return EFI_INVALID_PARAMETER;
				for(list*l=list_first(ifr->sets);l;l=list_next(l)){
					container_val(other,l,efi_hii_ifr_set,node);
					if(!memcmp(&other->guid,&value.guid,sizeof(value.guid)))return EFI_INVALID_PARAMETER;
				}
				if(!charge(ifr,sizeof(efi_hii_ifr_set)))return EFI_OUT_OF_RESOURCES;
				efi_hii_ifr_set*set=zalloc(sizeof(*set));
				if(!set)return EFI_OUT_OF_RESOURCES;
				memcpy(&set->guid,value.guid,sizeof(set->guid));
				set->title=value.title;
				set->help=value.help;
				set->class_count=count;
				memcpy(set->classes,bytes+at+sizeof(value),count*sizeof(efi_guid));
				list_obj_add(&ifr->sets,&set->node);
				active.set=set;
				break;
			}
			case EFI_IFR_FORM_OP:{
				if(!active.set||active.form||active.question||!header.scope||header.length!=sizeof(efi_ifr_form))
					return EFI_INVALID_PARAMETER;
				efi_ifr_form value;
				memcpy(&value,bytes+at,sizeof(value));
				if(!value.id)return EFI_INVALID_PARAMETER;
				for(list*l=list_first(active.set->forms);l;l=list_next(l)){
					container_val(other,l,efi_hii_ifr_form,node);
					if(other->id==value.id)return EFI_INVALID_PARAMETER;
				}
				if(!charge(ifr,sizeof(efi_hii_ifr_form)))return EFI_OUT_OF_RESOURCES;
				efi_hii_ifr_form*form=zalloc(sizeof(*form));
				if(!form)return EFI_OUT_OF_RESOURCES;
				form->id=value.id;
				form->title=value.title;
				list_obj_add(&active.set->forms,&form->node);
				active.form=form;
				break;
			}
			case EFI_IFR_ONE_OF_OP:case EFI_IFR_CHECKBOX_OP:case EFI_IFR_NUMERIC_OP:
			case EFI_IFR_PASSWORD_OP:case EFI_IFR_ACTION_OP:case EFI_IFR_STRING_OP:
			case EFI_IFR_REF_OP:
				if(!active.set||!active.form||active.question)return EFI_INVALID_PARAMETER;
				status=question_parse(ifr,active.set,active.form,bytes+at,header.length);
				if(status==EFI_SUCCESS&&header.scope){
					container_val(question,list_last(active.form->questions),efi_hii_ifr_question,node);
					active.question=question;
				}
				break;
			case EFI_IFR_ONE_OF_OPTION_OP:
				if(!active.question||header.scope)return EFI_INVALID_PARAMETER;
				status=option_parse(ifr,active.question,bytes+at,header.length);
				break;
			case EFI_IFR_DEFAULT_OP:
				if(!active.question||header.scope)return EFI_INVALID_PARAMETER;
				status=default_parse(active.question,bytes+at,header.length);
				break;
			case EFI_IFR_VARSTORE_OP:case EFI_IFR_VARSTORE_EFI_OP:case EFI_IFR_VARSTORE_NAME_VALUE_OP:
				if(!active.set||active.form||active.question||header.scope)return EFI_INVALID_PARAMETER;
				status=store_parse(ifr,active.set,bytes+at,header.length);
				break;
			default:break;
		}
		if(status!=EFI_SUCCESS)return status;
		if(header.scope){
			if(depth==EFI_HII_IFR_SCOPE_LIMIT)return EFI_OUT_OF_RESOURCES;
			parents[depth++]=previous;
		}
		at+=header.length;
	}
	return depth||active.set||active.form||active.question?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

efi_status efi_hii_ifr_parse(const uint8_t*bytes,size_t size,efi_hii_ifr*ifr){
	if(!bytes||!ifr)return EFI_INVALID_PARAMETER;
	memzero(ifr,sizeof(*ifr));
	size_t checked=0;
	if(!efi_hii_package_list_valid(bytes,size,&checked)||checked!=size)return EFI_INVALID_PARAMETER;
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		if(efi_hii_package_type(bytes+at)!=EFI_HII_PACKAGE_FORMS)continue;
		efi_status status=stream_parse(ifr,bytes+at,efi_hii_package_size(bytes+at));
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}
