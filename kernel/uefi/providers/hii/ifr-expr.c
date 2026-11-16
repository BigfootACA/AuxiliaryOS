/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ifr-private.h"
#include<stdc/wctype.h>
#include<kernel/crypt/crypto.h>

static void value_undefined(efi_hii_ifr_value*value){
	memzero(value,sizeof(*value));
	value->type=EFI_IFR_TYPE_UNDEFINED;
}

static void value_number(efi_hii_ifr_value*value,uint64_t number){
	value_undefined(value);
	value->type=EFI_IFR_TYPE_NUM_SIZE_64;
	value->number=number;
}

static void value_boolean(efi_hii_ifr_value*value,bool boolean){
	value_undefined(value);
	value->type=EFI_IFR_TYPE_BOOLEAN;
	value->number=!!boolean;
}

static bool value_string(efi_hii_ifr_value*value,const char16*text,size_t units){
	value_undefined(value);
	if(!text)return false;
	if(units>EFI_HII_IFR_STRING_LIMIT)return false;
	char16*copy=malloc((units+1)*sizeof(*copy));
	if(!copy)return false;
	memcpy(copy,text,units*sizeof(*copy));
	copy[units]=0;
	value->type=EFI_IFR_TYPE_STRING;
	value->text=copy;
	value->units=units;
	value->owned=true;
	return true;
}

void efi_hii_ifr_value_free(efi_hii_ifr_value*value){
	if(!value)return;
	if(value->owned&&value->text)
		crypto_memzero(value->text,(value->units+1)*sizeof(char16));
	if(value->owned)free(value->text);
	memzero(value,sizeof(*value));
}

static uint64_t question_number(const efi_hii_ifr_question*question){
	size_t width=MIN(question->width,sizeof(uint64_t));
	uint64_t value=0;
	if(width)memcpy(&value,&question->value,width);
	return value;
}

static bool question_value(const efi_hii_ifr_question*question,efi_hii_ifr_value*value){
	if(!question)return false;
	if(question->text){
		size_t units=wcsnlen(question->text,question->width/sizeof(char16));
		return value_string(value,question->text,units);
	}
	value_number(value,question_number(question));
	return true;
}

static bool value_truth(const efi_hii_ifr_value*value){
	if(value->type==EFI_IFR_TYPE_STRING)return value->text&&value->text[0];
	if(value->type==EFI_IFR_TYPE_UNDEFINED||value->type==EFI_IFR_TYPE_OTHER)return false;
	return value->number!=0;
}

static bool parse_uint(const char16*text,size_t units,uint64_t*out){
	if(!units)return false;
	unsigned base=10;
	size_t at=0;
	if(units>=2&&text[0]=='0'&&(text[1]=='x'||text[1]=='X')){
		base=16;
		at=2;
	}else if(units>=2&&text[0]=='0'&&(text[1]=='b'||text[1]=='B')){
		base=2;
		at=2;
	}
	if(at==units)return false;
	uint64_t value=0;
	for(;at<units;at++){
		unsigned digit;
		char16 character=text[at];
		if(character>='0'&&character<='9')digit=character-'0';
		else if(character>='a'&&character<='f')digit=character-'a'+10;
		else if(character>='A'&&character<='F')digit=character-'A'+10;
		else return false;
		if(digit>=base||value>(UINT64_MAX-digit)/base)return false;
		value=value*base+digit;
	}
	*out=value;
	return true;
}

static bool value_number_get(const efi_hii_ifr_value*value,uint64_t*out){
	if(value->type==EFI_IFR_TYPE_STRING){
		size_t units=value->units;
		if(units&&value->text[units-1]==0)units--;
		return parse_uint(value->text,units,out);
	}
	if(value->type==EFI_IFR_TYPE_UNDEFINED||value->type==EFI_IFR_TYPE_OTHER)return false;
	*out=value->number;
	return true;
}

static bool number_string(uint64_t number,uint8_t format,efi_hii_ifr_value*value){
	static const char16 lower[]=L"0123456789abcdef";
	static const char16 upper[]=L"0123456789ABCDEF";
	char16 text[32];
	size_t at=ARRAY_SIZE(text),units=0;
	bool negative=format==1&&(number&(UINT64_C(1)<<63));
	if(negative)number=0-number;
	unsigned base=(format&2)?16:10;
	const char16*digits=format==3?upper:lower;
	do{
		text[--at]=digits[number%base];
		number/=base;
		units++;
	}while(number);
	if(negative)text[--at]='-';
	return value_string(value,text+at,units+negative);
}

static bool compare_values(const efi_hii_ifr_value*left,const efi_hii_ifr_value*right,int*result){
	if(left->type==EFI_IFR_TYPE_STRING&&right->type==EFI_IFR_TYPE_STRING){
		int order=wcscmp(left->text,right->text);
		*result=order<0?-1:order>0?1:0;
		return true;
	}
	uint64_t a=0,b=0;
	if(!value_number_get(left,&a)||!value_number_get(right,&b))return false;
	*result=a<b?-1:a>b?1:0;
	return true;
}

static bool eval_child(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,unsigned index,efi_hii_ifr_value*value){
	list*l=list_first(expr->children);
	while(l&&index--)l=list_next(l);
	if(!l)return false;
	return efi_hii_ifr_expr_eval(eval,container_of(l,efi_hii_ifr_expr,node),value);
}

static bool pattern_match(const char16*pattern,const char16*text){
	size_t pattern_units=wcslen(pattern),text_units=wcslen(text);
	size_t p=0,t=0,star=SIZE_MAX,mark=0;
	while(t<text_units){
		if(p<pattern_units&&(pattern[p]=='?'||pattern[p]==text[t])){
			p++;
			t++;
		}else if(p<pattern_units&&pattern[p]=='*'){
			star=p++;
			mark=t;
		}else if(star!=SIZE_MAX){
			p=star+1;
			t=++mark;
		}else return false;
	}
	while(p<pattern_units&&pattern[p]=='*')p++;
	return p==pattern_units;
}

static bool string_contains(const efi_hii_ifr_value*value,char16 character){
	for(size_t i=0;i<value->units;i++)if(value->text[i]==character)return true;
	return false;
}

static bool child_number(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,unsigned index,uint64_t*out){
	efi_hii_ifr_value value;
	if(!eval_child(eval,expr,index,&value))return false;
	bool success=value_number_get(&value,out);
	efi_hii_ifr_value_free(&value);
	return success;
}

static bool child_string(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,unsigned index,efi_hii_ifr_value*out){
	if(!eval_child(eval,expr,index,out))return false;
	if(out->type!=EFI_IFR_TYPE_STRING){
		efi_hii_ifr_value_free(out);
		return false;
	}
	return true;
}

static bool eval_rule(efi_hii_ifr_eval*eval,uint8_t id,efi_hii_ifr_value*value){
	if(!eval->set)return false;
	for(list*l=list_first(eval->set->rules);l;l=list_next(l)){
		container_val(rule,l,efi_hii_ifr_rule,node);
		if(rule->id==id)return efi_hii_ifr_expr_eval(eval,rule->expr,value);
	}
	return false;
}

static size_t expr_type_width(uint8_t type){
	static const uint8_t widths[]={1,2,4,8,1,3,4,2,0,0,0,0,sizeof(efi_hii_ref)};
	return type<ARRAY_SIZE(widths)?widths[type]:0;
}

static efi_hii_ifr_store*eval_store(efi_hii_ifr_eval*eval,uint16_t id){
	if(!eval->set||!id)return NULL;
	efi_hii_ifr_store*store=efi_hii_ifr_store_find(eval->set,id);
	return store&&store->data?store:NULL;
}

static bool eval_get(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,efi_hii_ifr_value*value){
	efi_hii_ifr_store*store=eval_store(eval,expr->varstore);
	size_t width=expr_type_width(expr->var_type);
	if(!store||!width||width>sizeof(uint64_t)||expr->var_info>store->size||
		width>store->size-expr->var_info)return false;
	uint64_t number=0;
	memcpy(&number,store->data+expr->var_info,width);
	value_number(value,number);
	return true;
}

static bool eval_set(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,efi_hii_ifr_value*value){
	efi_hii_ifr_store*store=eval_store(eval,expr->varstore);
	size_t width=expr_type_width(expr->var_type);
	uint64_t number=0;
	if(!store||!width||width>sizeof(uint64_t)||expr->var_info>store->size||
		width>store->size-expr->var_info||!child_number(eval,expr,0,&number))return false;
	memcpy(store->data+expr->var_info,&number,width);
	value_number(value,number);
	return true;
}

static bool eval_question_ref(efi_hii_ifr_eval*eval,efi_question_id id,efi_hii_ifr_value*value){
	if(!eval->set||!id)return false;
	return question_value(efi_hii_ifr_question_find(eval->set,id),value);
}

static bool eval_string_op(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,efi_hii_ifr_value*value){
	uint8_t opcode=expr->opcode;
	if(opcode==EFI_IFR_CATENATE_OP){
		efi_hii_ifr_value left={0},right={0};
		if(!child_string(eval,expr,0,&left)||!child_string(eval,expr,1,&right)){
			efi_hii_ifr_value_free(&left);
			return false;
		}
		size_t units=left.units+right.units;
		bool ok=units<=EFI_HII_IFR_STRING_LIMIT;
		if(ok){
			char16*text=malloc((units+1)*sizeof(*text));
			if(!text)ok=false;
			else{
				memcpy(text,left.text,left.units*sizeof(*text));
				memcpy(text+left.units,right.text,right.units*sizeof(*text));
				text[units]=0;
				value->type=EFI_IFR_TYPE_STRING;
				value->text=text;
				value->units=units;
				value->owned=true;
			}
		}
		efi_hii_ifr_value_free(&left);
		efi_hii_ifr_value_free(&right);
		return ok;
	}
	if(opcode==EFI_IFR_MID_OP){
		efi_hii_ifr_value text={0};
		uint64_t index,units;
		if(!child_string(eval,expr,0,&text))return false;
		if(!child_number(eval,expr,1,&index)||!child_number(eval,expr,2,&units)){
			efi_hii_ifr_value_free(&text);
			return false;
		}
		if(index>text.units)index=text.units;
		if(units>text.units-index)units=text.units-index;
		bool ok=value_string(value,text.text+index,units);
		efi_hii_ifr_value_free(&text);
		return ok;
	}
	if(opcode==EFI_IFR_FIND_OP){
		efi_hii_ifr_value text={0},needle={0};
		uint64_t index;
		if(!child_string(eval,expr,0,&text)||!child_string(eval,expr,1,&needle)||
			!child_number(eval,expr,2,&index)){
			efi_hii_ifr_value_free(&text);
			efi_hii_ifr_value_free(&needle);
			return false;
		}
		uint64_t found=UINT64_MAX;
		if(index<=text.units&&needle.units<=text.units-index){
			for(size_t at=index;at+needle.units<=text.units;at++){
				size_t i=0;
				while(i<needle.units){
					char16 a=text.text[at+i],b=needle.text[i];
					if(expr->format&1)a=towlower(a),b=towlower(b);
					if(a!=b)break;
					i++;
				}
				if(i==needle.units){
					found=at;
					break;
				}
			}
		}
		value_number(value,found);
		efi_hii_ifr_value_free(&text);
		efi_hii_ifr_value_free(&needle);
		return true;
	}
	if(opcode==EFI_IFR_SPAN_OP){
		efi_hii_ifr_value text={0},charset={0};
		uint64_t index;
		if(!child_string(eval,expr,0,&text)||!child_string(eval,expr,1,&charset)||
			!child_number(eval,expr,2,&index)){
			efi_hii_ifr_value_free(&text);
			efi_hii_ifr_value_free(&charset);
			return false;
		}
		uint64_t found=UINT64_MAX;
		for(size_t at=MIN(index,text.units);at<text.units;at++){
			bool present=false;
			for(size_t i=0;i<charset.units;i++)if(text.text[at]==charset.text[i])present=true;
			if(present!=(expr->format&1)){
				found=at;
				break;
			}
		}
		value_number(value,found);
		efi_hii_ifr_value_free(&text);
		efi_hii_ifr_value_free(&charset);
		return true;
	}
	if(opcode==EFI_IFR_TOKEN_OP){
		efi_hii_ifr_value text={0},delimiter={0};
		uint64_t index;
		if(!child_string(eval,expr,0,&text)||!child_string(eval,expr,1,&delimiter)||
			!child_number(eval,expr,2,&index)||!delimiter.units){
			efi_hii_ifr_value_free(&text);
			efi_hii_ifr_value_free(&delimiter);
			return false;
		}
		size_t at=0;
		for(;;){
			while(at<text.units&&string_contains(&delimiter,text.text[at]))at++;
			size_t start=at;
			while(at<text.units&&!string_contains(&delimiter,text.text[at]))at++;
			if(!index--){
				bool ok=value_string(value,text.text+start,at-start);
				efi_hii_ifr_value_free(&text);
				efi_hii_ifr_value_free(&delimiter);
				return ok;
			}
			if(at==text.units)break;
		}
		value_undefined(value);
		efi_hii_ifr_value_free(&text);
		efi_hii_ifr_value_free(&delimiter);
		return false;
	}
	return false;
}

static bool eval_string_convert(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,efi_hii_ifr_value*value){
	efi_hii_ifr_value child={0};
	if(!eval_child(eval,expr,0,&child))return false;
	bool success=false;
	if(expr->opcode==EFI_IFR_TO_STRING_OP){
		if(child.type==EFI_IFR_TYPE_STRING)success=value_string(value,child.text,child.units);
		else if(child.type==EFI_IFR_TYPE_BOOLEAN)
			success=value_string(value,child.number?L"true":L"false",child.number?4:5);
		else success=number_string(child.number,expr->format,value);
	}else if(expr->opcode==EFI_IFR_TO_UINT_OP){
		uint64_t number;
		if(value_number_get(&child,&number))value_number(value,number),success=true;
	}else if(expr->opcode==EFI_IFR_TO_BOOLEAN_OP){
		value_boolean(value,value_truth(&child));
		success=true;
	}else if(expr->opcode==EFI_IFR_TO_LOWER_OP||expr->opcode==EFI_IFR_TO_UPPER_OP){
		if(child.type==EFI_IFR_TYPE_STRING&&value_string(value,child.text,child.units)){
			bool upper=expr->opcode==EFI_IFR_TO_UPPER_OP;
			for(size_t i=0;i<value->units;i++)value->text[i]=upper?towupper(value->text[i]):towlower(value->text[i]);
			success=true;
		}
	}
	efi_hii_ifr_value_free(&child);
	return success;
}

bool efi_hii_ifr_expr_eval(efi_hii_ifr_eval*eval,const efi_hii_ifr_expr*expr,efi_hii_ifr_value*value){
	value_undefined(value);
	if(!eval||!expr||eval->depth>=EFI_HII_IFR_SCOPE_LIMIT)return false;
	if(!eval->budget)return false;
	eval->budget--;
	eval->depth++;
	bool success=false;
	uint8_t opcode=expr->opcode;
	if(opcode==EFI_IFR_EQ_ID_VAL_OP){
		efi_hii_ifr_value question={0};
		uint64_t number;
		if(eval_question_ref(eval,expr->id,&question)&&value_number_get(&question,&number)){
			value_boolean(value,(number&UINT16_MAX)==expr->value);
			success=true;
		}
		efi_hii_ifr_value_free(&question);
	}else if(opcode==EFI_IFR_EQ_ID_ID_OP){
		efi_hii_ifr_value left={0},right={0};
		int result=0;
		if(eval_question_ref(eval,expr->id,&left)&&eval_question_ref(eval,expr->id2,&right)&&
			compare_values(&left,&right,&result)){
			value_boolean(value,result==0);
			success=true;
		}
		efi_hii_ifr_value_free(&left);
		efi_hii_ifr_value_free(&right);
	}else if(opcode==EFI_IFR_EQ_ID_VAL_LIST_OP){
		efi_hii_ifr_value question={0};
		uint64_t number=0,low=0;
		if(eval_question_ref(eval,expr->id,&question)&&value_number_get(&question,&number)){
			low=number&UINT16_MAX;
			bool found=false;
			for(size_t i=0;i<expr->value_count;i++)if(expr->values[i]==low)found=true;
			value_boolean(value,found);
			success=true;
		}
		efi_hii_ifr_value_free(&question);
	}else if(opcode==EFI_IFR_RULE_REF_OP){
		success=eval_rule(eval,expr->id,value);
	}else if(opcode==EFI_IFR_QUESTION_REF1_OP){
		success=eval_question_ref(eval,expr->id,value);
	}else if(opcode==EFI_IFR_STRING_REF1_OP){
		if(expr->text)success=value_string(value,expr->text,expr->units);
	}else if(opcode==EFI_IFR_THIS_OP){
		success=question_value(eval->current,value);
	}else if(opcode==EFI_IFR_STRING_REF2_OP){
		success=question_value(eval->current,value)&&value->type==EFI_IFR_TYPE_STRING;
	}else if(opcode==EFI_IFR_QUESTION_REF2_OP||opcode==EFI_IFR_QUESTION_REF3_OP){
		efi_question_id id=eval->current?eval->current->id:0;
		uint64_t child=0;
		if(expr->children&&child_number(eval,expr,0,&child))id=child;
		success=eval_question_ref(eval,id,value);
	}else if(opcode==EFI_IFR_UINT8_OP||opcode==EFI_IFR_UINT16_OP||opcode==EFI_IFR_UINT32_OP||
		opcode==EFI_IFR_UINT64_OP||opcode==EFI_IFR_ZERO_OP||opcode==EFI_IFR_ONE_OP||
		opcode==EFI_IFR_ONES_OP){
		uint64_t number=expr->value;
		if(opcode==EFI_IFR_ZERO_OP)number=0;
		else if(opcode==EFI_IFR_ONE_OP)number=1;
		else if(opcode==EFI_IFR_ONES_OP)number=UINT64_MAX;
		value_number(value,number);
		success=true;
	}else if(opcode==EFI_IFR_TRUE_OP||opcode==EFI_IFR_FALSE_OP){
		value_boolean(value,opcode==EFI_IFR_TRUE_OP);
		success=true;
	}else if(opcode==EFI_IFR_VERSION_OP){
		value_number(value,UINT32_C(0x00010002));
		success=true;
	}else if(opcode==EFI_IFR_AND_OP||opcode==EFI_IFR_OR_OP){
		efi_hii_ifr_value left={0},right={0};
		if(eval_child(eval,expr,0,&left)){
			bool truth=value_truth(&left);
			efi_hii_ifr_value_free(&left);
			if(opcode==EFI_IFR_AND_OP&&!truth){
				value_boolean(value,false);
				success=true;
			}else if(opcode==EFI_IFR_OR_OP&&truth){
				value_boolean(value,true);
				success=true;
			}else if(eval_child(eval,expr,1,&right)){
				value_boolean(value,value_truth(&right));
				efi_hii_ifr_value_free(&right);
				success=true;
			}
		}
	}else if(opcode==EFI_IFR_CONDITIONAL_OP){
		efi_hii_ifr_value condition={0};
		if(eval_child(eval,expr,0,&condition)){
			bool truth=value_truth(&condition);
			efi_hii_ifr_value_free(&condition);
			success=eval_child(eval,expr,truth?1:2,value);
		}
	}else if(opcode==EFI_IFR_NOT_OP){
		efi_hii_ifr_value child={0};
		if(eval_child(eval,expr,0,&child)){
			value_boolean(value,!value_truth(&child));
			efi_hii_ifr_value_free(&child);
			success=true;
		}
	}else if(opcode==EFI_IFR_VALUE_OP){
		success=eval_child(eval,expr,0,value);
	}else if(opcode==EFI_IFR_TO_UINT_OP||opcode==EFI_IFR_TO_STRING_OP||
		opcode==EFI_IFR_TO_BOOLEAN_OP||opcode==EFI_IFR_TO_LOWER_OP||
		opcode==EFI_IFR_TO_UPPER_OP){
		success=eval_string_convert(eval,expr,value);
	}else if(opcode==EFI_IFR_LENGTH_OP){
		efi_hii_ifr_value child={0};
		if(eval_child(eval,expr,0,&child)){
			value_number(value,child.type==EFI_IFR_TYPE_STRING?child.units:0);
			efi_hii_ifr_value_free(&child);
			success=true;
		}
	}else if(opcode==EFI_IFR_GET_OP){
		success=eval_get(eval,expr,value);
	}else if(opcode==EFI_IFR_SET_OP){
		success=eval_set(eval,expr,value);
	}else if(opcode==EFI_IFR_CATENATE_OP||opcode==EFI_IFR_MID_OP||opcode==EFI_IFR_FIND_OP||
		opcode==EFI_IFR_TOKEN_OP||opcode==EFI_IFR_SPAN_OP){
		success=eval_string_op(eval,expr,value);
	}else if(opcode==EFI_IFR_MATCH_OP||opcode==EFI_IFR_MATCH2_OP){
		efi_hii_ifr_value pattern={0},text={0};
		if(child_string(eval,expr,0,&pattern)&&child_string(eval,expr,1,&text)){
			value_boolean(value,pattern_match(pattern.text,text.text));
			success=true;
		}
		efi_hii_ifr_value_free(&pattern);
		efi_hii_ifr_value_free(&text);
	}else if(opcode==EFI_IFR_EQUAL_OP||opcode==EFI_IFR_NOT_EQUAL_OP||
		opcode==EFI_IFR_GREATER_THAN_OP||opcode==EFI_IFR_GREATER_EQUAL_OP||
		opcode==EFI_IFR_LESS_THAN_OP||opcode==EFI_IFR_LESS_EQUAL_OP){
		efi_hii_ifr_value left={0},right={0};
		int result=0;
		if(eval_child(eval,expr,0,&left)&&eval_child(eval,expr,1,&right)&&
			compare_values(&left,&right,&result)){
			if(opcode==EFI_IFR_EQUAL_OP)value_boolean(value,result==0);
			else if(opcode==EFI_IFR_NOT_EQUAL_OP)value_boolean(value,result!=0);
			else if(opcode==EFI_IFR_GREATER_THAN_OP)value_boolean(value,result>0);
			else if(opcode==EFI_IFR_GREATER_EQUAL_OP)value_boolean(value,result>=0);
			else if(opcode==EFI_IFR_LESS_THAN_OP)value_boolean(value,result<0);
			else value_boolean(value,result<=0);
			success=true;
		}
		efi_hii_ifr_value_free(&left);
		efi_hii_ifr_value_free(&right);
	}else if(opcode==EFI_IFR_ADD_OP||opcode==EFI_IFR_SUBTRACT_OP||
		opcode==EFI_IFR_MULTIPLY_OP||opcode==EFI_IFR_DIVIDE_OP||
		opcode==EFI_IFR_MODULO_OP||opcode==EFI_IFR_BITWISE_AND_OP||
		opcode==EFI_IFR_BITWISE_OR_OP||opcode==EFI_IFR_SHIFT_LEFT_OP||
		opcode==EFI_IFR_SHIFT_RIGHT_OP){
		uint64_t left,right;
		if(child_number(eval,expr,0,&left)&&child_number(eval,expr,1,&right)){
			uint64_t result=0;
			if(opcode==EFI_IFR_ADD_OP)result=left+right;
			else if(opcode==EFI_IFR_SUBTRACT_OP)result=left-right;
			else if(opcode==EFI_IFR_MULTIPLY_OP)result=left*right;
			else if(opcode==EFI_IFR_DIVIDE_OP)success=right!=0,result=success?left/right:0;
			else if(opcode==EFI_IFR_MODULO_OP)success=right!=0,result=success?left%right:0;
			else if(opcode==EFI_IFR_BITWISE_AND_OP)result=left&right;
			else if(opcode==EFI_IFR_BITWISE_OR_OP)result=left|right;
			else if(opcode==EFI_IFR_SHIFT_LEFT_OP)result=right>=64?0:left<<right;
			else result=right>=64?0:left>>right;
			if(opcode!=EFI_IFR_DIVIDE_OP&&opcode!=EFI_IFR_MODULO_OP)success=true;
			if(success)value_number(value,result);
		}
	}else if(opcode==EFI_IFR_BITWISE_NOT_OP){
		uint64_t child;
		if(child_number(eval,expr,0,&child)){
			value_number(value,~child);
			success=true;
		}
	}
	eval->depth--;
	if(!success)value_undefined(value);
	return success;
}

static efi_status condition_eval(efi_hii_ifr_eval*eval,const efi_hii_ifr_condition*condition,bool*result){
	if(!condition->expr)return EFI_INVALID_PARAMETER;
	eval->depth=0;
	eval->budget=EFI_HII_IFR_EXPR_LIMIT;
	efi_hii_ifr_value value;
	bool success=efi_hii_ifr_expr_eval(eval,condition->expr,&value);
	if(success)*result=value_truth(&value);
	efi_hii_ifr_value_free(&value);
	return success?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

static efi_hii_ifr_display_state conditions_state(efi_hii_ifr_eval*eval,list*conditions){
	efi_hii_ifr_display_state state=EFI_HII_IFR_DISPLAY_NORMAL;
	for(list*l=list_first(conditions);l;l=list_next(l)){
		container_val(condition,l,efi_hii_ifr_condition,node);
		bool result=false;
		if(condition_eval(eval,condition,&result)!=EFI_SUCCESS)return EFI_HII_IFR_DISPLAY_DISABLE;
		if(!result)continue;
		if(condition->kind==EFI_HII_IFR_DISABLE)return EFI_HII_IFR_DISPLAY_DISABLE;
		if(condition->kind==EFI_HII_IFR_SUPPRESS)state=EFI_HII_IFR_DISPLAY_SUPPRESS;
		else if(condition->kind==EFI_HII_IFR_GRAY_OUT&&state==EFI_HII_IFR_DISPLAY_NORMAL)
			state=EFI_HII_IFR_DISPLAY_GRAY_OUT;
	}
	return state;
}

efi_hii_ifr_display_state efi_hii_ifr_question_state(efi_hii_ifr_eval*eval,const efi_hii_ifr_question*question){
	if(!eval||!question)return EFI_HII_IFR_DISPLAY_DISABLE;
	const efi_hii_ifr_question*previous=eval->current;
	eval->current=question;
	efi_hii_ifr_display_state form=eval->form?conditions_state(eval,eval->form->conditions):
		EFI_HII_IFR_DISPLAY_NORMAL;
	efi_hii_ifr_display_state state=conditions_state(eval,question->conditions);
	eval->current=previous;
	if(form==EFI_HII_IFR_DISPLAY_DISABLE||state==EFI_HII_IFR_DISPLAY_DISABLE)
		return EFI_HII_IFR_DISPLAY_DISABLE;
	if(form==EFI_HII_IFR_DISPLAY_SUPPRESS||state==EFI_HII_IFR_DISPLAY_SUPPRESS)
		return EFI_HII_IFR_DISPLAY_SUPPRESS;
	if(form==EFI_HII_IFR_DISPLAY_GRAY_OUT||state==EFI_HII_IFR_DISPLAY_GRAY_OUT)
		return EFI_HII_IFR_DISPLAY_GRAY_OUT;
	return EFI_HII_IFR_DISPLAY_NORMAL;
}

static efi_status conditions_problem(efi_hii_ifr_eval*eval,list*conditions,bool submit){
	for(list*l=list_first(conditions);l;l=list_next(l)){
		container_val(condition,l,efi_hii_ifr_condition,node);
		if(condition->kind==EFI_HII_IFR_WARNING)continue;
		if(!submit&&condition->kind==EFI_HII_IFR_NO_SUBMIT)continue;
		bool result=false;
		efi_status status=condition_eval(eval,condition,&result);
		if(status!=EFI_SUCCESS||result)return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

efi_status efi_hii_ifr_question_problem(efi_hii_ifr_eval*eval,const efi_hii_ifr_question*question,bool submit){
	if(!eval||!question)return EFI_INVALID_PARAMETER;
	const efi_hii_ifr_question*previous=eval->current;
	eval->current=question;
	efi_status status=conditions_problem(eval,question->conditions,submit);
	if(status==EFI_SUCCESS&&eval->form)status=conditions_problem(eval,eval->form->conditions,submit);
	eval->current=previous;
	return status;
}

efi_status efi_hii_ifr_form_problem(efi_hii_ifr_eval*eval,const efi_hii_ifr_form*form,bool submit){
	if(!eval||!form)return EFI_INVALID_PARAMETER;
	const efi_hii_ifr_form*previous=eval->form;
	const efi_hii_ifr_question*current=eval->current;
	eval->form=form;
	eval->current=NULL;
	efi_status status=conditions_problem(eval,form->conditions,submit);
	eval->form=previous;
	eval->current=current;
	return status;
}
