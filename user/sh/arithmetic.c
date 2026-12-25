/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* POSIX integer arithmetic expansion. */
#include"sh.h"
#include<limits.h>

typedef struct arithmetic{
	const char*text;
	size_t position;
	char*error;
	size_t error_size;
	unsigned int variable_depth;
}arithmetic;

static bool parse_assignment(arithmetic*parser,bool evaluate,long long*value);

static bool space(char c){
	return c==' '||c=='\t'||c=='\n'||c=='\r';
}

static void skip_space(arithmetic*parser){
	while(space(parser->text[parser->position]))parser->position++;
}

static bool fail(arithmetic*parser,const char*message){
	if(!parser->error[0]&&parser->error_size)
		snprintf(parser->error,parser->error_size,"%s",message);
	return false;
}

static bool take(arithmetic*parser,const char*operator){
	size_t length=strlen(operator);
	skip_space(parser);
	if(strncmp(parser->text+parser->position,operator,length))return false;
	parser->position+=length;
	return true;
}

static bool take_bitwise(arithmetic*parser,char operator){
	skip_space(parser);
	if(parser->text[parser->position]!=operator)return false;
	if(parser->text[parser->position+1]==operator)return false;
	parser->position++;
	return true;
}

static bool name_start(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';
}

static bool name_char(char c){
	return name_start(c)||(c>='0'&&c<='9');
}

static bool arithmetic_variable(
	arithmetic*parser,const char*name,size_t length,bool evaluate,
	long long*value
){
	char key[128],error[128]={0};
	const char*text;
	char*expanded;
	arithmetic nested;
	if(!evaluate){
		*value=0;
		return true;
	}
	if(length>=sizeof(key))return fail(parser,"variable name too long");
	memcpy(key,name,length);
	key[length]=0;
	text=sh_get_var(key);
	if(!*text){
		*value=0;
		return true;
	}
	if(parser->variable_depth>=16)
		return fail(parser,"recursive variable reference");
	if(!(expanded=sh_expand_word(text)))
		return fail(parser,"variable expansion failed");
	nested=(arithmetic){
		.text=expanded,.error=error,.error_size=sizeof(error),
		.variable_depth=parser->variable_depth+1,
	};
	if(!parse_assignment(&nested,true,value)||*error){
		free(expanded);
		return fail(parser,error[0]?error:"invalid variable value");
	}
	skip_space(&nested);
	if(nested.text[nested.position]){
		free(expanded);
		return fail(parser,"trailing characters in variable value");
	}
	free(expanded);
	return true;
}

static bool parse_primary(arithmetic*parser,bool evaluate,long long*value){
	unsigned long long number;
	char*end;
	size_t start;
	skip_space(parser);
	if(parser->text[parser->position]>='0'&&
	   parser->text[parser->position]<='9'){
		errno=0;
		number=strtoull(
			parser->text+parser->position,&end,0
		);
		if(end==parser->text+parser->position)
			return fail(parser,"invalid number");
		parser->position=(size_t)(end-parser->text);
		*value=errno==ERANGE?(long long)LLONG_MAX:(long long)number;
		return true;
	}
	if(name_start(parser->text[parser->position])){
		start=parser->position++;
		while(name_char(parser->text[parser->position]))parser->position++;
		return arithmetic_variable(
			parser,parser->text+start,parser->position-start,
			evaluate,value
		);
	}
	if(take(parser,"(")){
		if(!parse_assignment(parser,evaluate,value))return false;
		if(!take(parser,")"))return fail(parser,"missing ')'");
		return true;
	}
	return fail(parser,"expected a number, variable or '('");
}

static bool parse_unary(arithmetic*parser,bool evaluate,long long*value){
	unsigned long long bits;
	if(take(parser,"+"))return parse_unary(parser,evaluate,value);
	if(take(parser,"-")){
		if(!parse_unary(parser,evaluate,value))return false;
		if(evaluate){
			bits=(unsigned long long)*value;
			*value=(long long)(0-bits);
		}
		return true;
	}
	if(take(parser,"~")){
		if(!parse_unary(parser,evaluate,value))return false;
		if(evaluate)*value=~(long long)*value;
		return true;
	}
	if(take(parser,"!")){
		if(!parse_unary(parser,evaluate,value))return false;
		if(evaluate)*value=!*value;
		return true;
	}
	return parse_primary(parser,evaluate,value);
}

static bool parse_multiplicative(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	unsigned long long left_bits,right_bits;
	if(!parse_unary(parser,evaluate,value))return false;
	while(true){
		if(take(parser,"*")){
			if(!parse_unary(parser,evaluate,&right))return false;
			if(evaluate){
				left_bits=(unsigned long long)*value;
				right_bits=(unsigned long long)right;
				*value=(long long)(left_bits*right_bits);
			}
		}else if(take(parser,"/")||take(parser,"%")){
			bool modulo=parser->text[parser->position-1]=='%';
			if(!parse_unary(parser,evaluate,&right))return false;
			if(!evaluate)continue;
			if(!right)return fail(parser,"division by zero");
			if(*value==LLONG_MIN&&right==-1)*value=LLONG_MIN;
			else *value=modulo?*value%right:*value/right;
		}else break;
	}
	return true;
}

static bool parse_additive(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	unsigned long long left_bits,right_bits;
	if(!parse_multiplicative(parser,evaluate,value))return false;
	while(true){
		if(take(parser,"+")){
			if(!parse_multiplicative(parser,evaluate,&right))return false;
			if(evaluate){
				left_bits=(unsigned long long)*value;
				right_bits=(unsigned long long)right;
				*value=(long long)(left_bits+right_bits);
			}
		}else if(take(parser,"-")){
			if(!parse_multiplicative(parser,evaluate,&right))return false;
			if(evaluate){
				left_bits=(unsigned long long)*value;
				right_bits=(unsigned long long)right;
				*value=(long long)(left_bits-right_bits);
			}
		}else break;
	}
	return true;
}

static bool parse_shift(arithmetic*parser,bool evaluate,long long*value){
	long long right;
	unsigned int shift;
	if(!parse_additive(parser,evaluate,value))return false;
	while(true){
		if(take(parser,"<<")){
			if(!parse_additive(parser,evaluate,&right))return false;
			if(evaluate){
				shift=(unsigned int)right&63U;
				*value=(long long)(
					(unsigned long long)*value<<shift
				);
			}
		}else if(take(parser,">>")){
			if(!parse_additive(parser,evaluate,&right))return false;
			if(evaluate){
				shift=(unsigned int)right&63U;
				*value=*value>>shift;
			}
		}else break;
	}
	return true;
}

static bool parse_relational(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	if(!parse_shift(parser,evaluate,value))return false;
	while(true){
		if(take(parser,"<=")){
			if(!parse_shift(parser,evaluate,&right))return false;
			if(evaluate)*value=*value<=right;
		}else if(take(parser,">=")){
			if(!parse_shift(parser,evaluate,&right))return false;
			if(evaluate)*value=*value>=right;
		}else if(take(parser,"<")){
			if(!parse_shift(parser,evaluate,&right))return false;
			if(evaluate)*value=*value<right;
		}else if(take(parser,">")){
			if(!parse_shift(parser,evaluate,&right))return false;
			if(evaluate)*value=*value>right;
		}else break;
	}
	return true;
}

static bool parse_equality(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	if(!parse_relational(parser,evaluate,value))return false;
	while(true){
		if(take(parser,"==")){
			if(!parse_relational(parser,evaluate,&right))return false;
			if(evaluate)*value=*value==right;
		}else if(take(parser,"!=")){
			if(!parse_relational(parser,evaluate,&right))return false;
			if(evaluate)*value=*value!=right;
		}else break;
	}
	return true;
}

static bool parse_bitand(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	if(!parse_equality(parser,evaluate,value))return false;
	while(take_bitwise(parser,'&')){
		if(!parse_equality(parser,evaluate,&right))return false;
		if(evaluate)*value&=right;
	}
	return true;
}

static bool parse_bitxor(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	if(!parse_bitand(parser,evaluate,value))return false;
	while(take(parser,"^")){
		if(!parse_bitand(parser,evaluate,&right))return false;
		if(evaluate)*value^=right;
	}
	return true;
}

static bool parse_bitor(arithmetic*parser,bool evaluate,long long*value){
	long long right;
	if(!parse_bitxor(parser,evaluate,value))return false;
	while(take_bitwise(parser,'|')){
		if(!parse_bitxor(parser,evaluate,&right))return false;
		if(evaluate)*value|=right;
	}
	return true;
}

static bool parse_logical_and(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	if(!parse_bitor(parser,evaluate,value))return false;
	while(take(parser,"&&")){
		if(!parse_bitor(parser,evaluate&&*value!=0,&right))return false;
		if(evaluate)*value=*value!=0&&right!=0;
	}
	return true;
}

static bool parse_logical_or(
	arithmetic*parser,bool evaluate,long long*value
){
	long long right;
	if(!parse_logical_and(parser,evaluate,value))return false;
	while(take(parser,"||")){
		if(!parse_logical_and(parser,evaluate&&*value==0,&right))return false;
		if(evaluate)*value=*value!=0||right!=0;
	}
	return true;
}

static bool parse_conditional(
	arithmetic*parser,bool evaluate,long long*value
){
	long long condition,yes,no;
	if(!parse_logical_or(parser,evaluate,&condition))return false;
	if(!take(parser,"?")){
		*value=condition;
		return true;
	}
	if(!parse_assignment(parser,evaluate&&condition!=0,&yes))return false;
	if(!take(parser,":"))return fail(parser,"missing ':'");
	if(!parse_conditional(parser,evaluate&&condition==0,&no))return false;
	if(evaluate)*value=condition?yes:no;
	return true;
}

static bool assignment_lookahead(
	arithmetic*parser,size_t*name,size_t*length,
	size_t*operator_start,size_t*operator_end
){
	size_t at=parser->position;
	while(space(parser->text[at]))at++;
	if(!name_start(parser->text[at]))return false;
	*name=at++;
	while(name_char(parser->text[at]))at++;
	*length=at-*name;
	while(space(parser->text[at]))at++;
	if(parser->text[at]=='='&&parser->text[at+1]!='='){
		*operator_start=at;
		*operator_end=at+1;
		return true;
	}
	if((parser->text[at]=='<'||parser->text[at]=='>')&&
	   parser->text[at+1]==parser->text[at]&&parser->text[at+2]=='='){
		*operator_start=at;
		*operator_end=at+3;
		return true;
	}
	/* strchr() finds the NUL too, and there is nothing to read after it. */
	if(parser->text[at]&&strchr("*/%+-&^|",parser->text[at])&&parser->text[at+1]=='='){
		*operator_start=at;
		*operator_end=at+2;
		return true;
	}
	return false;
}

static bool parse_assignment(arithmetic*parser,bool evaluate,long long*value){
	size_t name,length,operator_start,operator_end;
	long long left,right;
	char operation[4];
	char key[128];
	size_t operator_length;
	if(!assignment_lookahead(
		parser,&name,&length,&operator_start,&operator_end
	))
		return parse_conditional(parser,evaluate,value);
	operator_length=operator_end-operator_start;
	if(operator_length>=sizeof(operation))
		return fail(parser,"invalid assignment operator");
	memcpy(operation,parser->text+operator_start,operator_length);
	operation[operator_length]=0;
	left=0;
	if(evaluate&&strcmp(operation,"=")&&
	   !arithmetic_variable(parser,parser->text+name,length,true,&left))
		return false;
	parser->position=operator_end;
	if(!parse_assignment(parser,evaluate,&right))return false;
	if(!evaluate){
		*value=0;
		return true;
	}
	if(length>=sizeof(key))return fail(parser,"variable name too long");
	if(!strcmp(operation,"="))left=right;
	else if(!strcmp(operation,"+="))left=(long long)(
		(unsigned long long)left+(unsigned long long)right
	);
	else if(!strcmp(operation,"-="))left=(long long)(
		(unsigned long long)left-(unsigned long long)right
	);
	else if(!strcmp(operation,"*="))left=(long long)(
		(unsigned long long)left*(unsigned long long)right
	);
	else if(!strcmp(operation,"/=")||!strcmp(operation,"%=")){
		if(!right)return fail(parser,"division by zero");
		if(left==LLONG_MIN&&right==-1)left=LLONG_MIN;
		else left=operation[0]=='%'?left%right:left/right;
	}else if(!strcmp(operation,"<<="))left=(long long)(
		(unsigned long long)left<<((unsigned int)right&63U)
	);
	else if(!strcmp(operation,">>="))left>>=(unsigned int)right&63U;
	else if(!strcmp(operation,"&="))left&=right;
	else if(!strcmp(operation,"^="))left^=right;
	else if(!strcmp(operation,"|="))left|=right;
	else return fail(parser,"invalid assignment operator");
	{
		char text[32];
		memcpy(key,parser->text+name,length);
		key[length]=0;
		snprintf(text,sizeof(text),"%lld",left);
		if(sh_set_var(key,text,false)<0)
			return fail(parser,"cannot assign variable");
	}
	*value=left;
	return true;
}

int sh_arith_eval(
	const char*expression,long long*value,char*error,size_t size
){
	arithmetic parser={
		.text=expression,.error=error,.error_size=size,
	};
	if(size)error[0]=0;
	skip_space(&parser);
	if(!expression[parser.position]){
		*value=0;
		return 0;
	}
	if(!parse_assignment(&parser,true,value))return -1;
	skip_space(&parser);
	if(expression[parser.position]){
		if(!error[0]&&size)snprintf(error,size,"unexpected character");
		return -1;
	}
	return 0;
}
