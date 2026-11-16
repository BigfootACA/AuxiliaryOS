/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ifr-private.h"
#include<kernel/crypt/crypto.h>

typedef struct ifr_parser{
	efi_hii_ifr*ifr;
	const efi_hii_strings*strings;
	unsigned options;
	unsigned defaults;
	unsigned conditions;
	unsigned expressions;
}ifr_parser;

static void expr_free(efi_hii_ifr_expr*expr);

static void condition_free(efi_hii_ifr_condition*condition){
	if(!condition)return;
	expr_free(condition->expr);
	free(condition);
}

static void conditions_free(list**conditions){
	while(*conditions){
		container_val(condition,list_first(*conditions),efi_hii_ifr_condition,node);
		list_obj_strip(conditions,&condition->node);
		condition_free(condition);
	}
}

static void default_free(efi_hii_ifr_default*value){
	if(!value)return;
	expr_free(value->expr);
	if(value->text)crypto_memzero(value->text,(value->units+1)*sizeof(char16));
	free(value->text);
	if(value->buffer)crypto_memzero(value->buffer,value->buffer_size);
	free(value->buffer);
	free(value);
}

static void defaults_free(list**defaults){
	while(*defaults){
		container_val(value,list_first(*defaults),efi_hii_ifr_default,node);
		list_obj_strip(defaults,&value->node);
		default_free(value);
	}
}

static void option_free(efi_hii_ifr_option*option){
	if(!option)return;
	conditions_free(&option->conditions);
	free(option);
}

static void question_free(efi_hii_ifr_question*question){
	if(!question)return;
	while(question->options){
		container_val(option,list_first(question->options),efi_hii_ifr_option,node);
		list_obj_strip(&question->options,&option->node);
		option_free(option);
	}
	defaults_free(&question->defaults);
	conditions_free(&question->conditions);
	free(question->var_name);
	if(question->opcode==EFI_IFR_PASSWORD_OP&&question->text)
		crypto_memzero(question->text,question->width);
	free(question->text);
	free(question->buffer);
	free(question);
}

static void expr_free(efi_hii_ifr_expr*expr){
	if(!expr)return;
	while(expr->children){
		container_val(child,list_first(expr->children),efi_hii_ifr_expr,node);
		list_obj_strip(&expr->children,&child->node);
		expr_free(child);
	}
	free(expr->values);
	free(expr->text);
	free(expr);
}

static void rule_free(efi_hii_ifr_rule*rule){
	if(!rule)return;
	expr_free(rule->expr);
	free(rule);
}

void efi_hii_ifr_free(efi_hii_ifr*ifr){
	if(!ifr)return;
	while(ifr->sets){
		container_val(set,list_first(ifr->sets),efi_hii_ifr_set,node);
		list_obj_strip(&ifr->sets,&set->node);
		while(set->stores){
			container_val(store,list_first(set->stores),efi_hii_ifr_store,node);
			list_obj_strip(&set->stores,&store->node);
			free(store->name);
			if(store->data)crypto_memzero(store->data,store->size);
			free(store->data);
			free(store);
		}
		while(set->forms){
			container_val(form,list_first(set->forms),efi_hii_ifr_form,node);
			list_obj_strip(&set->forms,&form->node);
			while(form->questions){
				container_val(question,list_first(form->questions),efi_hii_ifr_question,node);
				list_obj_strip(&form->questions,&question->node);
				question_free(question);
			}
			conditions_free(&form->conditions);
			free(form);
		}
		while(set->rules){
			container_val(rule,list_first(set->rules),efi_hii_ifr_rule,node);
			list_obj_strip(&set->rules,&rule->node);
			rule_free(rule);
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

efi_hii_ifr_question*efi_hii_ifr_question_find_any(const efi_hii_ifr*ifr,efi_question_id id){
	for(list*s=list_first(ifr->sets);s;s=list_next(s)){
		container_val(set,s,efi_hii_ifr_set,node);
		efi_hii_ifr_question*question=efi_hii_ifr_question_find(set,id);
		if(question)return question;
	}
	return NULL;
}

static bool charge(ifr_parser*parser,size_t size){
	if(size>EFI_HII_IFR_METADATA_LIMIT-parser->ifr->metadata)return false;
	parser->ifr->metadata+=size;
	return true;
}

static void*meta_alloc(ifr_parser*parser,size_t size,bool zero){
	if(!size||!charge(parser,size))return NULL;
	return zero?zalloc(size):malloc(size);
}

static char16*text_copy(ifr_parser*parser,const char16*text,size_t units){
	if(units>EFI_HII_IFR_STRING_LIMIT)return NULL;
	char16*copy=meta_alloc(parser,(units+1)*sizeof(*copy),false);
	if(!copy)return NULL;
	memcpy(copy,text,units*sizeof(*copy));
	copy[units]=0;
	return copy;
}

static efi_hii_string_entry*string_find(ifr_parser*parser,efi_string_id id){
	if(!parser->strings)return NULL;
	for(list*l=list_first(parser->strings->packages);l;l=list_next(l)){
		container_val(package,l,efi_hii_string_package,node);
		efi_hii_string_entry*entry=efi_hii_string_resolve(package,id);
		if(entry)return entry;
	}
	return NULL;
}

static efi_status string_copy(ifr_parser*parser,efi_string_id id,char16**out,size_t*units){
	efi_hii_string_entry*entry=string_find(parser,id);
	if(!entry)return EFI_NOT_FOUND;
	if(entry->units>EFI_HII_IFR_STRING_LIMIT)return EFI_OUT_OF_RESOURCES;
	char16*copy=text_copy(parser,entry->text,entry->units);
	if(!copy)return EFI_OUT_OF_RESOURCES;
	*out=copy;
	if(units)*units=entry->units;
	return EFI_SUCCESS;
}

static size_t type_width(uint8_t type){
	static const uint8_t widths[]={1,2,4,8,1,3,4,2,0,0,0,0,sizeof(efi_hii_ref)};
	return type<ARRAY_SIZE(widths)?widths[type]:0;
}

static uint64_t type_value(const void*bytes,size_t width){
	uint64_t value=0;
	if(width<=sizeof(value))memcpy(&value,bytes,width);
	return value;
}

static unsigned expr_child_count(list*l){
	unsigned count=0;
	for(;l;l=list_next(l))count++;
	return count;
}

static bool opcode_leaf(uint8_t opcode){
	switch(opcode){
		case EFI_IFR_EQ_ID_VAL_OP:case EFI_IFR_EQ_ID_ID_OP:case EFI_IFR_EQ_ID_VAL_LIST_OP:
		case EFI_IFR_RULE_REF_OP:case EFI_IFR_QUESTION_REF1_OP:
		case EFI_IFR_UINT8_OP:case EFI_IFR_UINT16_OP:case EFI_IFR_UINT32_OP:case EFI_IFR_UINT64_OP:
		case EFI_IFR_TRUE_OP:case EFI_IFR_FALSE_OP:case EFI_IFR_ZERO_OP:case EFI_IFR_ONE_OP:
		case EFI_IFR_ONES_OP:case EFI_IFR_UNDEFINED_OP:case EFI_IFR_STRING_REF1_OP:
		case EFI_IFR_THIS_OP:case EFI_IFR_GET_OP:case EFI_IFR_READ_OP:case EFI_IFR_DUP_OP:
		case EFI_IFR_VERSION_OP:case EFI_IFR_SECURITY_OP:case EFI_IFR_GUID_OP:
			return true;
		default:return false;
	}
}

static int opcode_arity(uint8_t opcode){
	switch(opcode){
		case EFI_IFR_NOT_OP:case EFI_IFR_BITWISE_NOT_OP:case EFI_IFR_TO_UINT_OP:
		case EFI_IFR_TO_STRING_OP:case EFI_IFR_TO_BOOLEAN_OP:case EFI_IFR_TO_LOWER_OP:
		case EFI_IFR_TO_UPPER_OP:case EFI_IFR_LENGTH_OP:case EFI_IFR_VALUE_OP:
		case EFI_IFR_QUESTION_REF2_OP:case EFI_IFR_SET_OP:case EFI_IFR_WRITE_OP:
			return 1;
		case EFI_IFR_AND_OP:case EFI_IFR_OR_OP:case EFI_IFR_EQUAL_OP:case EFI_IFR_NOT_EQUAL_OP:
		case EFI_IFR_GREATER_THAN_OP:case EFI_IFR_GREATER_EQUAL_OP:case EFI_IFR_LESS_THAN_OP:
		case EFI_IFR_LESS_EQUAL_OP:case EFI_IFR_BITWISE_AND_OP:case EFI_IFR_BITWISE_OR_OP:
		case EFI_IFR_SHIFT_LEFT_OP:case EFI_IFR_SHIFT_RIGHT_OP:case EFI_IFR_ADD_OP:
		case EFI_IFR_SUBTRACT_OP:case EFI_IFR_MULTIPLY_OP:case EFI_IFR_DIVIDE_OP:
		case EFI_IFR_MODULO_OP:case EFI_IFR_CATENATE_OP:case EFI_IFR_MATCH_OP:
		case EFI_IFR_MATCH2_OP:
			return 2;
		case EFI_IFR_CONDITIONAL_OP:case EFI_IFR_MID_OP:case EFI_IFR_FIND_OP:
		case EFI_IFR_TOKEN_OP:case EFI_IFR_SPAN_OP:
			return 3;
		case EFI_IFR_QUESTION_REF3_OP:case EFI_IFR_STRING_REF2_OP:
			return -2;
		case EFI_IFR_MAP_OP:return -3;
		default:return opcode_leaf(opcode)?0:-1;
	}
}

static efi_status expr_parse(ifr_parser*parser,const uint8_t*bytes,size_t size,size_t*at,unsigned depth,efi_hii_ifr_expr**out);

static efi_status expr_payload(ifr_parser*parser,efi_hii_ifr_expr*expr,const uint8_t*bytes,size_t size){
	uint8_t opcode=expr->opcode;
	if(opcode==EFI_IFR_UINT8_OP){
		efi_ifr_uint8 value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		expr->value=value.value;
	}else if(opcode==EFI_IFR_UINT16_OP){
		efi_ifr_uint16 value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		expr->value=value.value;
	}else if(opcode==EFI_IFR_UINT32_OP){
		efi_ifr_uint32 value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		expr->value=value.value;
	}else if(opcode==EFI_IFR_UINT64_OP){
		efi_ifr_uint64 value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		expr->value=value.value;
	}else if(opcode==EFI_IFR_EQ_ID_VAL_OP){
		efi_ifr_eq_id_val value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(!value.question_id)return EFI_INVALID_PARAMETER;
		expr->id=value.question_id;
		expr->value=value.value;
	}else if(opcode==EFI_IFR_EQ_ID_ID_OP){
		efi_ifr_eq_id_id value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(!value.question_id1||!value.question_id2)return EFI_INVALID_PARAMETER;
		expr->id=value.question_id1;
		expr->id2=value.question_id2;
	}else if(opcode==EFI_IFR_EQ_ID_VAL_LIST_OP){
		efi_ifr_eq_id_val_list value;
		if(size<sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,offsetof(efi_ifr_eq_id_val_list,values));
		if(!value.question_id||!value.count||
			size!=offsetof(efi_ifr_eq_id_val_list,values)+(size_t)value.count*sizeof(uint16_t))
			return EFI_INVALID_PARAMETER;
		expr->values=meta_alloc(parser,value.count*sizeof(*expr->values),false);
		if(!expr->values)return EFI_OUT_OF_RESOURCES;
		memcpy(expr->values,bytes+offsetof(efi_ifr_eq_id_val_list,values),value.count*sizeof(*expr->values));
		expr->id=value.question_id;
		expr->value_count=value.count;
	}else if(opcode==EFI_IFR_QUESTION_REF1_OP){
		efi_ifr_question_ref1 value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(!value.question_id)return EFI_INVALID_PARAMETER;
		expr->id=value.question_id;
	}else if(opcode==EFI_IFR_RULE_REF_OP){
		efi_ifr_rule_ref value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(!value.rule_id)return EFI_INVALID_PARAMETER;
		expr->id=value.rule_id;
	}else if(opcode==EFI_IFR_STRING_REF1_OP){
		efi_ifr_string_ref1 value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(!value.string_id)return EFI_INVALID_PARAMETER;
		expr->id=value.string_id;
		if(string_copy(parser,value.string_id,&expr->text,&expr->units)!=EFI_SUCCESS)
			expr->text=NULL,expr->units=0;
	}else if(opcode==EFI_IFR_TO_STRING_OP){
		efi_ifr_to_string value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(value.format&~UINT8_C(0x0b))return EFI_INVALID_PARAMETER;
		expr->format=value.format;
	}else if(opcode==EFI_IFR_FIND_OP){
		efi_ifr_find value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(value.format>1)return EFI_INVALID_PARAMETER;
		expr->format=value.format;
	}else if(opcode==EFI_IFR_SPAN_OP){
		efi_ifr_span value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(value.flags>1)return EFI_INVALID_PARAMETER;
		expr->format=value.flags;
	}else if(opcode==EFI_IFR_GET_OP||opcode==EFI_IFR_SET_OP){
		efi_ifr_get_set value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
		if(!value.varstore_id||value.varstore_type>EFI_IFR_TYPE_REF)return EFI_INVALID_PARAMETER;
		expr->varstore=value.varstore_id;
		expr->var_info=value.varstore_info.var_offset;
		expr->var_type=value.varstore_type;
	}else if(opcode==EFI_IFR_SECURITY_OP){
		efi_ifr_security value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
	}else if(opcode==EFI_IFR_GUID_OP){
		efi_ifr_guid value;
		if(size<sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
	}else if(opcode==EFI_IFR_MATCH2_OP){
		efi_ifr_guid value;
		if(size!=sizeof(value))return EFI_INVALID_PARAMETER;
		memcpy(&value,bytes,sizeof(value));
	}else if(opcode==EFI_IFR_VERSION_OP||opcode==EFI_IFR_THIS_OP||opcode==EFI_IFR_TRUE_OP||
		opcode==EFI_IFR_FALSE_OP||opcode==EFI_IFR_ZERO_OP||opcode==EFI_IFR_ONE_OP||
		opcode==EFI_IFR_ONES_OP||opcode==EFI_IFR_UNDEFINED_OP||opcode==EFI_IFR_DUP_OP||
		opcode==EFI_IFR_READ_OP||opcode==EFI_IFR_QUESTION_REF2_OP||
		opcode==EFI_IFR_QUESTION_REF3_OP||opcode==EFI_IFR_STRING_REF2_OP){
		if(size!=sizeof(efi_ifr_op_header))return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static efi_status expr_parse(ifr_parser*parser,const uint8_t*bytes,size_t size,size_t*at,unsigned depth,efi_hii_ifr_expr**out){
	if(depth>=EFI_HII_IFR_SCOPE_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(*at>size||size-*at<sizeof(efi_ifr_op_header))return EFI_INVALID_PARAMETER;
	efi_ifr_op_header header;
	memcpy(&header,bytes+*at,sizeof(header));
	if(header.length<sizeof(header)||header.length>size-*at)return EFI_INVALID_PARAMETER;
	if(++parser->ifr->opcodes>EFI_HII_IFR_OPCODE_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(++parser->expressions>EFI_HII_IFR_EXPR_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_hii_ifr_expr*expr=meta_alloc(parser,sizeof(*expr),true);
	if(!expr)return EFI_OUT_OF_RESOURCES;
	expr->opcode=header.opcode;
	efi_status status=expr_payload(parser,expr,bytes+*at,header.length);
	if(status!=EFI_SUCCESS){
		expr_free(expr);
		return status;
	}
	size_t position=*at+header.length;
	int arity=opcode_arity(header.opcode);
	if(arity==-1){
		expr_free(expr);
		return EFI_INVALID_PARAMETER;
	}
	if(header.scope){
		if(arity==0){
			expr_free(expr);
			return EFI_INVALID_PARAMETER;
		}
		for(;;){
			if(position>size||size-position<sizeof(efi_ifr_op_header)){
				expr_free(expr);
				return EFI_INVALID_PARAMETER;
			}
			efi_ifr_op_header next;
			memcpy(&next,bytes+position,sizeof(next));
			if(next.opcode==EFI_IFR_END_OP){
				if(next.scope||next.length!=sizeof(next)){
					expr_free(expr);
					return EFI_INVALID_PARAMETER;
				}
				position+=next.length;
				break;
			}
			efi_hii_ifr_expr*child=NULL;
			status=expr_parse(parser,bytes,size,&position,depth+1,&child);
			if(status!=EFI_SUCCESS){
				expr_free(expr);
				return status;
			}
			if(list_obj_add(&expr->children,&child->node)){
				expr_free(child);
				expr_free(expr);
				return EFI_OUT_OF_RESOURCES;
			}
		}
	}else if(arity!=0&&arity!=-2&&arity!=-3){
		expr_free(expr);
		return EFI_INVALID_PARAMETER;
	}
	unsigned children=expr_child_count(expr->children);
	if(arity>0&&children!=(unsigned)arity){
		expr_free(expr);
		return EFI_INVALID_PARAMETER;
	}
	if(arity==-2&&children>1){
		expr_free(expr);
		return EFI_INVALID_PARAMETER;
	}
	if(arity==-3&&(!children||(children&1))){
		expr_free(expr);
		return EFI_INVALID_PARAMETER;
	}
	*at=position;
	*out=expr;
	return EFI_SUCCESS;
}

static efi_status expression_end(ifr_parser*parser,const uint8_t*bytes,size_t size,size_t*at,efi_hii_ifr_expr**out){
	efi_status status=expr_parse(parser,bytes,size,at,0,out);
	if(status!=EFI_SUCCESS)return status;
	if(*at>size||size-*at<sizeof(efi_ifr_op_header))return EFI_INVALID_PARAMETER;
	efi_ifr_op_header end;
	memcpy(&end,bytes+*at,sizeof(end));
	if(end.opcode!=EFI_IFR_END_OP||end.scope||end.length!=sizeof(end))return EFI_INVALID_PARAMETER;
	*at+=end.length;
	return EFI_SUCCESS;
}

static efi_status condition_parse(
	ifr_parser*parser,const uint8_t*bytes,size_t size,size_t*at,uint8_t opcode,size_t opcode_size,
	efi_hii_ifr_question*question,efi_hii_ifr_form*form
){
	efi_hii_ifr_condition_kind kind;
	efi_string_id error=0;
	uint8_t timeout=0;
	if(opcode==EFI_IFR_SUPPRESS_IF_OP)kind=EFI_HII_IFR_SUPPRESS;
	else if(opcode==EFI_IFR_GRAY_OUT_IF_OP)kind=EFI_HII_IFR_GRAY_OUT;
	else if(opcode==EFI_IFR_DISABLE_IF_OP)kind=EFI_HII_IFR_DISABLE;
	else if(opcode==EFI_IFR_INCONSISTENT_IF_OP)kind=EFI_HII_IFR_INCONSISTENT;
	else if(opcode==EFI_IFR_NO_SUBMIT_IF_OP)kind=EFI_HII_IFR_NO_SUBMIT;
	else if(opcode==EFI_IFR_WARNING_IF_OP)kind=EFI_HII_IFR_WARNING;
	else return EFI_INVALID_PARAMETER;
	if(opcode_size==sizeof(efi_ifr_op_header)){
		if(kind!=EFI_HII_IFR_SUPPRESS&&kind!=EFI_HII_IFR_GRAY_OUT&&kind!=EFI_HII_IFR_DISABLE)
			return EFI_INVALID_PARAMETER;
	}else if(opcode_size==sizeof(efi_ifr_condition)){
		efi_ifr_condition value;
		memcpy(&value,bytes+*at,sizeof(value));
		error=value.error;
		if(kind==EFI_HII_IFR_WARNING)return EFI_INVALID_PARAMETER;
	}else if(opcode_size==sizeof(efi_ifr_warning)&&kind==EFI_HII_IFR_WARNING){
		efi_ifr_warning value;
		memcpy(&value,bytes+*at,sizeof(value));
		error=value.warning;
		timeout=value.timeout;
	}else return EFI_INVALID_PARAMETER;
	efi_ifr_op_header header;
	memcpy(&header,bytes+*at,sizeof(header));
	if(!header.scope)return EFI_INVALID_PARAMETER;
	if(++parser->conditions>EFI_HII_IFR_CONDITION_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_hii_ifr_condition*condition=meta_alloc(parser,sizeof(*condition),true);
	if(!condition)return EFI_OUT_OF_RESOURCES;
	condition->kind=kind;
	condition->error=error;
	condition->timeout=timeout;
	size_t position=*at+opcode_size;
	efi_status status=expression_end(parser,bytes,size,&position,&condition->expr);
	if(status!=EFI_SUCCESS){
		condition_free(condition);
		return status;
	}
	list**target=question?&question->conditions:&form->conditions;
	if(list_obj_add(target,&condition->node)){
		condition_free(condition);
		return EFI_OUT_OF_RESOURCES;
	}
	*at=position;
	return EFI_SUCCESS;
}

static efi_status rule_parse(ifr_parser*parser,const uint8_t*bytes,size_t size,size_t*at,efi_hii_ifr_set*set){
	if(*at>size||size-*at<sizeof(efi_ifr_rule))return EFI_INVALID_PARAMETER;
	efi_ifr_rule value;
	memcpy(&value,bytes+*at,sizeof(value));
	if(!value.header.scope||value.header.length!=sizeof(value)||!value.rule_id)return EFI_INVALID_PARAMETER;
	for(list*l=list_first(set->rules);l;l=list_next(l)){
		container_val(rule,l,efi_hii_ifr_rule,node);
		if(rule->id==value.rule_id)return EFI_INVALID_PARAMETER;
	}
	efi_hii_ifr_rule*rule=meta_alloc(parser,sizeof(*rule),true);
	if(!rule)return EFI_OUT_OF_RESOURCES;
	rule->id=value.rule_id;
	size_t position=*at+value.header.length;
	efi_status status=expression_end(parser,bytes,size,&position,&rule->expr);
	if(status!=EFI_SUCCESS){
		rule_free(rule);
		return status;
	}
	if(list_obj_add(&set->rules,&rule->node)){
		rule_free(rule);
		return EFI_OUT_OF_RESOURCES;
	}
	*at=position;
	return EFI_SUCCESS;
}

static efi_status store_parse(ifr_parser*parser,efi_hii_ifr_set*set,const uint8_t*bytes,size_t size){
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
				((value.attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&!(value.attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS)))
				return EFI_INVALID_PARAMETER;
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
		value.name=meta_alloc(parser,(size-name)*sizeof(char16),true);
		if(!value.name)return EFI_OUT_OF_RESOURCES;
		for(size_t i=name;i<size-1;i++)value.name[i-name]=bytes[i];
	}
	efi_hii_ifr_store*store=meta_alloc(parser,sizeof(*store),false);
	if(!store){
		free(value.name);
		return EFI_OUT_OF_RESOURCES;
	}
	*store=value;
	if(list_obj_add(&set->stores,&store->node)){
		free(value.name);
		free(store);
		return EFI_OUT_OF_RESOURCES;
	}
	return EFI_SUCCESS;
}

static bool question_store_valid(efi_hii_ifr_set*set,efi_hii_ifr_question*question){
	if(!question->store)return question->opcode==EFI_IFR_ACTION_OP||
		question->opcode==EFI_IFR_REF_OP||!!(question->flags&EFI_IFR_FLAG_CALLBACK);
	efi_hii_ifr_store*store=efi_hii_ifr_store_find(set,question->store);
	if(!store)return false;
	if(store->kind==EFI_HII_VARSTORE_NAME_VALUE)return question->name_value&&question->var_name;
	size_t width=question->opcode==EFI_IFR_ORDERED_LIST_OP&&question->buffer_size?
		question->buffer_size:question->width;
	if(!width)return true;
	return question->offset<=store->size&&width<=store->size-question->offset;
}

static efi_status question_parse(
	ifr_parser*parser,efi_hii_ifr_set*set,efi_hii_ifr_form*form,const uint8_t*bytes,size_t size,
	efi_hii_ifr_question**out
){
	efi_ifr_question_header common;
	size_t fixed=sizeof(efi_ifr_op_header)+sizeof(common);
	if(size<fixed)return EFI_INVALID_PARAMETER;
	memcpy(&common,bytes+sizeof(efi_ifr_op_header),sizeof(common));
	if(!common.question_id||efi_hii_ifr_question_find(set,common.question_id))return EFI_INVALID_PARAMETER;
	if(common.flags&~UINT8_C(0xf5))return EFI_INVALID_PARAMETER;
	efi_hii_ifr_store*store=common.varstore_id?efi_hii_ifr_store_find(set,common.varstore_id):NULL;
	if(common.varstore_id&&!store)return EFI_INVALID_PARAMETER;
	efi_hii_ifr_question*question=meta_alloc(parser,sizeof(*question),true);
	if(!question)return EFI_OUT_OF_RESOURCES;
	question->opcode=bytes[0];
	question->title=common.header.prompt;
	question->help=common.header.help;
	question->id=common.question_id;
	question->store=common.varstore_id;
	question->flags=common.flags;
	if(store&&store->kind==EFI_HII_VARSTORE_NAME_VALUE){
		question->name_value=true;
		question->offset=0;
		efi_status status=string_copy(parser,common.varstore_info.var_name,&question->var_name,NULL);
		if(status!=EFI_SUCCESS&&status!=EFI_NOT_FOUND)goto invalid;
	}else question->offset=common.varstore_info.var_offset;
	if(list_obj_add(&form->questions,&question->node))goto invalid;
	if(bytes[0]==EFI_IFR_ONE_OF_OP||bytes[0]==EFI_IFR_NUMERIC_OP){
		if(size<fixed+1)goto invalid;
		uint8_t flags=bytes[fixed];
		uint8_t selector=flags&EFI_IFR_NUMERIC_SIZE;
		static const uint8_t widths[]={1,2,4,8};
		if(flags&~UINT8_C(0x33))goto invalid;
		question->width=widths[selector];
		if(size!=fixed+1+question->width*3)goto invalid;
		const uint8_t*value=bytes+fixed+1;
		question->minimum=type_value(value,question->width);
		question->maximum=type_value(value+question->width,question->width);
		question->step=type_value(value+question->width*2,question->width);
		if(question->maximum<question->minimum||!question->step)goto invalid;
		question->default_value=question->minimum;
	}else if(bytes[0]==EFI_IFR_CHECKBOX_OP){
		if(size!=fixed+1||(bytes[fixed]&~UINT8_C(0x03)))goto invalid;
		question->width=1;
		question->default_value=!!(bytes[fixed]&EFI_IFR_CHECKBOX_DEFAULT);
		question->has_default=!!(bytes[fixed]&(EFI_IFR_CHECKBOX_DEFAULT|EFI_IFR_CHECKBOX_DEFAULT_MFG));
	}else if(bytes[0]==EFI_IFR_STRING_OP){
		efi_ifr_string string;
		if(size!=sizeof(string))goto invalid;
		memcpy(&string,bytes,sizeof(string));
		if(string.flags&~EFI_IFR_STRING_MULTI_LINE||string.minimum>string.maximum||
			string.maximum>EFI_HII_IFR_STRING_LIMIT||!string.maximum)goto invalid;
		question->min_units=string.minimum;
		question->max_units=string.maximum;
		question->extra_flags=string.flags;
		question->width=(string.maximum+1)*sizeof(char16);
		question->text=meta_alloc(parser,question->width,true);
		if(!question->text)goto invalid;
	}else if(bytes[0]==EFI_IFR_PASSWORD_OP){
		efi_ifr_password password;
		if(size!=sizeof(password))goto invalid;
		memcpy(&password,bytes,sizeof(password));
		if(!password.maximum||password.minimum>password.maximum||
			password.maximum>EFI_HII_IFR_STRING_LIMIT)goto invalid;
		question->min_units=password.minimum;
		question->max_units=password.maximum;
		question->width=(password.maximum+1)*sizeof(char16);
		question->text=meta_alloc(parser,question->width,true);
		if(!question->text)goto invalid;
	}else if(bytes[0]==EFI_IFR_DATE_OP){
		if(size!=sizeof(efi_ifr_date)||(bytes[fixed]&~UINT8_C(0x37)))goto invalid;
		question->width=sizeof(efi_hii_date);
		question->extra_flags=bytes[fixed];
	}else if(bytes[0]==EFI_IFR_TIME_OP){
		if(size!=sizeof(efi_ifr_time)||(bytes[fixed]&~UINT8_C(0x37)))goto invalid;
		question->width=sizeof(efi_hii_time);
		question->extra_flags=bytes[fixed];
	}else if(bytes[0]==EFI_IFR_ORDERED_LIST_OP){
		efi_ifr_ordered_list list;
		if(size!=sizeof(list))goto invalid;
		memcpy(&list,bytes,sizeof(list));
		if(!list.max_containers||(list.flags&~UINT8_C(0x03)))goto invalid;
		question->max_units=list.max_containers;
		question->extra_flags=list.flags;
	}else if(bytes[0]==EFI_IFR_REF_OP){
		efi_ifr_ref reference;
		size_t second=sizeof(reference)+sizeof(efi_question_id);
		size_t third=second+sizeof(efi_guid);
		size_t fourth=third+sizeof(efi_string_id);
		if(size!=sizeof(efi_ifr_question_header)+sizeof(efi_ifr_op_header)&&
			size!=sizeof(reference)&&size!=second&&size!=third&&size!=fourth)goto invalid;
		if(size>=sizeof(reference)){
			memcpy(&reference,bytes,sizeof(reference));
			question->navigation=reference.form_id;
		}
		if(size>=second)memcpy(&question->navigation_question,bytes+sizeof(reference),sizeof(efi_question_id));
		if(size>=third){
			memcpy(&question->navigation_set,bytes+second,sizeof(efi_guid));
			question->navigation_set_valid=true;
		}
	}else if(bytes[0]==EFI_IFR_ACTION_OP){
		if(size!=sizeof(efi_ifr_op_header)+sizeof(common)&&size!=sizeof(efi_ifr_action))goto invalid;
	}else goto invalid;
	if(!question_store_valid(set,question))goto invalid;
	*out=question;
	return EFI_SUCCESS;
invalid:
	list_obj_strip(&form->questions,&question->node);
	question_free(question);
	return EFI_INVALID_PARAMETER;
}

static efi_status option_default(ifr_parser*parser,efi_hii_ifr_question*question,efi_hii_ifr_option*option){
	uint16_t id=(option->flags&EFI_IFR_OPTION_DEFAULT)?EFI_HII_DEFAULT_CLASS_STANDARD:
		EFI_HII_DEFAULT_CLASS_MANUFACTURING;
	for(list*l=list_first(question->defaults);l;l=list_next(l)){
		container_val(value,l,efi_hii_ifr_default,node);
		if(value->id==id)return EFI_SUCCESS;
	}
	efi_hii_ifr_default*value=meta_alloc(parser,sizeof(*value),true);
	if(!value)return EFI_OUT_OF_RESOURCES;
	value->id=id;
	value->type=option->type;
	value->value=option->value;
	if(list_obj_add(&question->defaults,&value->node)){
		default_free(value);
		return EFI_OUT_OF_RESOURCES;
	}
	return EFI_SUCCESS;
}

static efi_status option_parse(ifr_parser*parser,efi_hii_ifr_set*set,efi_hii_ifr_question*question,const uint8_t*bytes,size_t size){
	efi_ifr_one_of_option header={0};
	if(!question||(question->opcode!=EFI_IFR_ONE_OF_OP&&question->opcode!=EFI_IFR_ORDERED_LIST_OP))
		return EFI_INVALID_PARAMETER;
	if(size<offsetof(efi_ifr_one_of_option,value))return EFI_INVALID_PARAMETER;
	memcpy(&header,bytes,offsetof(efi_ifr_one_of_option,value));
	if(!header.option||(header.flags&~UINT8_C(0x30)))return EFI_INVALID_PARAMETER;
	size_t width=header.type==EFI_IFR_TYPE_BUFFER?size-offsetof(efi_ifr_one_of_option,value):
		type_width(header.type);
	if(!width||size!=offsetof(efi_ifr_one_of_option,value)+width)return EFI_INVALID_PARAMETER;
	if(header.type==EFI_IFR_TYPE_BUFFER&&question->opcode!=EFI_IFR_ORDERED_LIST_OP)return EFI_INVALID_PARAMETER;
	if(question->opcode==EFI_IFR_ONE_OF_OP){
		if(header.type<=EFI_IFR_TYPE_NUM_SIZE_64){
			if(width!=question->width)return EFI_INVALID_PARAMETER;
		}else if(header.type!=EFI_IFR_TYPE_BOOLEAN&&header.type!=EFI_IFR_TYPE_TIME&&
			header.type!=EFI_IFR_TYPE_DATE&&header.type!=EFI_IFR_TYPE_STRING&&
			header.type!=EFI_IFR_TYPE_REF)return EFI_INVALID_PARAMETER;
	}
	if(question->opcode==EFI_IFR_ORDERED_LIST_OP){
		if(header.type>EFI_IFR_TYPE_NUM_SIZE_64)return EFI_INVALID_PARAMETER;
		if(question->width&&question->width!=width)return EFI_INVALID_PARAMETER;
		question->width=width;
		question->buffer_size=(size_t)question->max_units*width;
		if(!question->buffer_size)return EFI_INVALID_PARAMETER;
		if(!question->buffer){
			question->buffer=meta_alloc(parser,question->buffer_size,true);
			if(!question->buffer)return EFI_OUT_OF_RESOURCES;
		}
		if(!question_store_valid(set,question))return EFI_INVALID_PARAMETER;
	}
	if(++parser->options>EFI_HII_IFR_OPTION_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_hii_ifr_option*option=meta_alloc(parser,sizeof(*option),true);
	if(!option)return EFI_OUT_OF_RESOURCES;
	option->title=header.option;
	option->flags=header.flags;
	option->type=header.type;
	memcpy(&option->value,bytes+offsetof(efi_ifr_one_of_option,value),MIN(width,sizeof(option->value)));
	if(list_obj_add(&question->options,&option->node)){
		option_free(option);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_status status=option_default(parser,question,option);
	if(status!=EFI_SUCCESS)return status;
	if((header.flags&EFI_IFR_OPTION_DEFAULT)&&!question->has_default){
		question->default_value=type_value(&option->value,MIN(width,sizeof(option->value)));
		question->has_default=true;
	}
	return EFI_SUCCESS;
}

static efi_status default_value(ifr_parser*parser,efi_hii_ifr_question*question,efi_hii_ifr_default*value,const uint8_t*bytes,size_t width){
	if(value->type==EFI_IFR_TYPE_STRING){
		if(width!=type_width(EFI_IFR_TYPE_STRING))return EFI_INVALID_PARAMETER;
		efi_string_id id=0;
		memcpy(&id,bytes,sizeof(id));
		if(id)string_copy(parser,id,&value->text,&value->units);
	}else if(value->type==EFI_IFR_TYPE_BUFFER){
		if(!width||width>EFI_HII_IFR_STRING_LIMIT)return EFI_INVALID_PARAMETER;
		value->buffer=meta_alloc(parser,width,false);
		if(!value->buffer)return EFI_OUT_OF_RESOURCES;
		memcpy(value->buffer,bytes,width);
		value->buffer_size=width;
	}else if(width!=type_width(value->type)||!width)return EFI_INVALID_PARAMETER;
	memcpy(&value->value,bytes,MIN(width,sizeof(value->value)));
	if(value->id!=EFI_HII_DEFAULT_CLASS_STANDARD)return EFI_SUCCESS;
	if((question->opcode==EFI_IFR_ONE_OF_OP||question->opcode==EFI_IFR_NUMERIC_OP)&&width!=question->width)
		return EFI_INVALID_PARAMETER;
	if(question->opcode==EFI_IFR_CHECKBOX_OP){
		if(value->type!=EFI_IFR_TYPE_BOOLEAN)return EFI_INVALID_PARAMETER;
		question->default_value=!!type_value(bytes,width);
	}else if(question->opcode==EFI_IFR_ONE_OF_OP||question->opcode==EFI_IFR_NUMERIC_OP)
		question->default_value=type_value(bytes,width);
	else if(question->opcode==EFI_IFR_ORDERED_LIST_OP&&question->buffer&&width==question->buffer_size)
		memcpy(question->buffer,bytes,width);
	question->has_default=true;
	return EFI_SUCCESS;
}

static efi_status default_parse(ifr_parser*parser,efi_hii_ifr_question*question,const uint8_t*bytes,size_t size,size_t*at,size_t stream_size){
	if(!question||size<sizeof(efi_ifr_default_2)||*at>stream_size||size>stream_size-*at)
		return EFI_INVALID_PARAMETER;
	efi_ifr_default_2 header;
	memcpy(&header,bytes+*at,sizeof(header));
	if(header.type>EFI_IFR_TYPE_REF)return EFI_INVALID_PARAMETER;
	if(++parser->defaults>EFI_HII_IFR_DEFAULT_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_hii_ifr_default*value=meta_alloc(parser,sizeof(*value),true);
	if(!value)return EFI_OUT_OF_RESOURCES;
	value->id=header.default_id;
	value->type=header.type;
	size_t width=header.type==EFI_IFR_TYPE_BUFFER?size-sizeof(header):type_width(header.type);
	efi_status status=EFI_SUCCESS;
	if(header.header.scope){
		if(size!=sizeof(header)){
			default_free(value);
			return EFI_INVALID_PARAMETER;
		}
		size_t position=*at+size;
		if(position>stream_size||stream_size-position<sizeof(efi_ifr_op_header)){
			default_free(value);
			return EFI_INVALID_PARAMETER;
		}
		efi_ifr_op_header child;
		memcpy(&child,bytes+position,sizeof(child));
		if(child.opcode!=EFI_IFR_VALUE_OP||!child.scope||child.length!=sizeof(child)){
			default_free(value);
			return EFI_INVALID_PARAMETER;
		}
		status=expression_end(parser,bytes,stream_size,&position,&value->expr);
		if(status!=EFI_SUCCESS){
			default_free(value);
			return status;
		}
		*at=position;
	}else{
		if(size!=sizeof(header)+width||!width){
			default_free(value);
			return EFI_INVALID_PARAMETER;
		}
		status=default_value(parser,question,value,bytes+*at+sizeof(header),width);
		if(status!=EFI_SUCCESS){
			default_free(value);
			return status;
		}
		*at+=size;
	}
	for(list*l=list_first(question->defaults);l;l=list_next(l)){
		container_val(other,l,efi_hii_ifr_default,node);
		if(other->id!=header.default_id)continue;
		list_obj_strip(&question->defaults,&other->node);
		default_free(other);
		break;
	}
	if(list_obj_add(&question->defaults,&value->node)){
		default_free(value);
		return EFI_OUT_OF_RESOURCES;
	}
	return EFI_SUCCESS;
}

typedef struct ifr_scope_context{
	efi_hii_ifr_set*set;
	efi_hii_ifr_form*form;
	efi_hii_ifr_question*question;
}ifr_scope_context;

static efi_status stream_parse(ifr_parser*parser,const uint8_t*bytes,size_t size){
	ifr_scope_context active={0},parents[EFI_HII_IFR_SCOPE_LIMIT];
	unsigned depth=0;
	for(size_t at=sizeof(efi_hii_package_header);at<size;){
		if(size-at<sizeof(efi_ifr_op_header))return EFI_INVALID_PARAMETER;
		efi_ifr_op_header header;
		memcpy(&header,bytes+at,sizeof(header));
		if(header.length<sizeof(header)||header.length>size-at)return EFI_INVALID_PARAMETER;
		if(++parser->ifr->opcodes>EFI_HII_IFR_OPCODE_LIMIT)return EFI_OUT_OF_RESOURCES;
		if(header.opcode==EFI_IFR_END_OP){
			if(header.scope||header.length!=sizeof(header)||!depth)return EFI_INVALID_PARAMETER;
			active=parents[--depth];
			at+=header.length;
			continue;
		}
		ifr_scope_context previous=active;
		efi_status status=EFI_SUCCESS;
		bool consumed=false;
		switch(header.opcode){
			case EFI_IFR_FORM_SET_OP:{
				if(active.set||active.form||active.question||!header.scope||header.length<sizeof(efi_ifr_form_set))
					return EFI_INVALID_PARAMETER;
				efi_ifr_form_set value;
				memcpy(&value,bytes+at,sizeof(value));
				unsigned count=value.flags&3;
				if(value.flags&~3U||header.length!=sizeof(value)+count*sizeof(efi_guid))return EFI_INVALID_PARAMETER;
				for(list*l=list_first(parser->ifr->sets);l;l=list_next(l)){
					container_val(other,l,efi_hii_ifr_set,node);
					if(!memcmp(&other->guid,&value.guid,sizeof(value.guid)))return EFI_INVALID_PARAMETER;
				}
				efi_hii_ifr_set*set=meta_alloc(parser,sizeof(*set),true);
				if(!set)return EFI_OUT_OF_RESOURCES;
				memcpy(&set->guid,value.guid,sizeof(set->guid));
				set->title=value.title;
				set->help=value.help;
				set->class_count=count;
				memcpy(set->classes,bytes+at+sizeof(value),count*sizeof(efi_guid));
				if(list_obj_add(&parser->ifr->sets,&set->node)){
					free(set);
					return EFI_OUT_OF_RESOURCES;
				}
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
				efi_hii_ifr_form*form=meta_alloc(parser,sizeof(*form),true);
				if(!form)return EFI_OUT_OF_RESOURCES;
				form->id=value.id;
				form->title=value.title;
				if(list_obj_add(&active.set->forms,&form->node)){
					free(form);
					return EFI_OUT_OF_RESOURCES;
				}
				active.form=form;
				break;
			}
			case EFI_IFR_FORM_MAP_OP:{
				if(!active.set||active.form||active.question||!header.scope||header.length<sizeof(efi_ifr_form_map))
					return EFI_INVALID_PARAMETER;
				efi_ifr_form_map value;
				memcpy(&value,bytes+at,sizeof(value));
				if(!value.id||(header.length-sizeof(value))%sizeof(efi_ifr_form_map_method))
					return EFI_INVALID_PARAMETER;
				for(list*l=list_first(active.set->forms);l;l=list_next(l)){
					container_val(other,l,efi_hii_ifr_form,node);
					if(other->id==value.id)return EFI_INVALID_PARAMETER;
				}
				efi_hii_ifr_form*form=meta_alloc(parser,sizeof(*form),true);
				if(!form)return EFI_OUT_OF_RESOURCES;
				form->id=value.id;
				if(list_obj_add(&active.set->forms,&form->node)){
					free(form);
					return EFI_OUT_OF_RESOURCES;
				}
				active.form=form;
				break;
			}
			case EFI_IFR_ONE_OF_OP:case EFI_IFR_CHECKBOX_OP:case EFI_IFR_NUMERIC_OP:
			case EFI_IFR_PASSWORD_OP:case EFI_IFR_ACTION_OP:case EFI_IFR_STRING_OP:
			case EFI_IFR_DATE_OP:case EFI_IFR_TIME_OP:case EFI_IFR_ORDERED_LIST_OP:
			case EFI_IFR_REF_OP:{
				if(!active.set||!active.form||active.question)return EFI_INVALID_PARAMETER;
				efi_hii_ifr_question*question=NULL;
				status=question_parse(parser,active.set,active.form,bytes+at,header.length,&question);
				if(status==EFI_SUCCESS&&header.scope)active.question=question;
				break;
			}
			case EFI_IFR_ONE_OF_OPTION_OP:
				if(!active.question||header.scope)return EFI_INVALID_PARAMETER;
				status=option_parse(parser,active.set,active.question,bytes+at,header.length);
				break;
			case EFI_IFR_DEFAULT_OP:
				if(!active.question)return EFI_INVALID_PARAMETER;
				status=default_parse(parser,active.question,bytes,header.length,&at,size);
				consumed=true;
				break;
			case EFI_IFR_VARSTORE_OP:case EFI_IFR_VARSTORE_EFI_OP:case EFI_IFR_VARSTORE_NAME_VALUE_OP:
				if(!active.set||active.form||active.question||header.scope)return EFI_INVALID_PARAMETER;
				status=store_parse(parser,active.set,bytes+at,header.length);
				break;
			case EFI_IFR_VARSTORE_DEVICE_OP:
				if(!active.set||active.form||active.question||header.scope||header.length!=4)
					return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_DEFAULTSTORE_OP:
				if(!active.set||active.question||header.scope||header.length!=6)return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_RULE_OP:
				if(!active.set||active.question)return EFI_INVALID_PARAMETER;
				status=rule_parse(parser,bytes,size,&at,active.set);
				consumed=true;
				break;
			case EFI_IFR_SUPPRESS_IF_OP:case EFI_IFR_GRAY_OUT_IF_OP:case EFI_IFR_DISABLE_IF_OP:
			case EFI_IFR_INCONSISTENT_IF_OP:case EFI_IFR_NO_SUBMIT_IF_OP:case EFI_IFR_WARNING_IF_OP:
				if(!active.form)return EFI_INVALID_PARAMETER;
				status=condition_parse(parser,bytes,size,&at,header.opcode,header.length,active.question,active.form);
				consumed=true;
				break;
			case EFI_IFR_SUBTITLE_OP:
				if(!active.form||active.question||header.scope||header.length!=sizeof(efi_ifr_subtitle))return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_TEXT_OP:
				if(!active.form||active.question||header.scope||header.length!=sizeof(efi_ifr_text))return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_IMAGE_OP:
				if(!active.form||active.question||header.scope||header.length!=sizeof(efi_ifr_image))return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_LOCKED_OP:case EFI_IFR_MODAL_TAG_OP:
				if(!active.form||active.question||header.scope||header.length!=sizeof(efi_ifr_op_header))return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_REFRESH_OP:
				if(!active.form||active.question||header.scope||header.length!=3)return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_ANIMATION_OP:
				if(!active.form||active.question||header.scope||header.length!=4)return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_SECURITY_OP:
				if(!active.form||active.question||header.scope||header.length!=sizeof(efi_ifr_security))return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_REFRESH_ID_OP:
				if(!active.form||active.question||header.scope||header.length!=sizeof(efi_ifr_guid))return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_GUID_OP:
				if(!active.form||active.question||header.scope||header.length<sizeof(efi_ifr_guid))return EFI_INVALID_PARAMETER;
				break;
			case EFI_IFR_RESET_BUTTON_OP:
				if(!active.form||active.question||header.scope||header.length!=6)return EFI_INVALID_PARAMETER;
				break;
			default:return EFI_INVALID_PARAMETER;
		}
		if(status!=EFI_SUCCESS)return status;
		if(consumed)continue;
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
	efi_hii_strings strings={0};
	efi_status status=efi_hii_strings_parse(bytes,size,&strings);
	if(status!=EFI_SUCCESS)return status;
	ifr_parser parser={.ifr=ifr,.strings=&strings};
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		if(efi_hii_package_type(bytes+at)!=EFI_HII_PACKAGE_FORMS)continue;
		status=stream_parse(&parser,bytes+at,efi_hii_package_size(bytes+at));
		if(status!=EFI_SUCCESS)break;
	}
	efi_hii_strings_free(&strings);
	if(status!=EFI_SUCCESS)efi_hii_ifr_free(ifr);
	return status;
}
