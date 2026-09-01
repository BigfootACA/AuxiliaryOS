/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<limits.h>
#include<math.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

typedef struct calculator_parser calculator_parser;

#define CALCULATOR_BUFFER_INITIAL_CAPACITY 32U

struct calculator_parser{
	const char*cursor;
	calculator_error error;
};

const calculator_button_definition calculator_buttons[CALCULATOR_BUTTON_COUNT]={
	{"C",CALCULATOR_ACTION_CLEAR},
	{"(",CALCULATOR_ACTION_LEFT_PAREN},
	{")",CALCULATOR_ACTION_RIGHT_PAREN},
	{"<-",CALCULATOR_ACTION_BACKSPACE},
	{"7",CALCULATOR_ACTION_DIGIT_7},
	{"8",CALCULATOR_ACTION_DIGIT_8},
	{"9",CALCULATOR_ACTION_DIGIT_9},
	{"/",CALCULATOR_ACTION_DIVIDE},
	{"4",CALCULATOR_ACTION_DIGIT_4},
	{"5",CALCULATOR_ACTION_DIGIT_5},
	{"6",CALCULATOR_ACTION_DIGIT_6},
	{"x",CALCULATOR_ACTION_MULTIPLY},
	{"1",CALCULATOR_ACTION_DIGIT_1},
	{"2",CALCULATOR_ACTION_DIGIT_2},
	{"3",CALCULATOR_ACTION_DIGIT_3},
	{"-",CALCULATOR_ACTION_SUBTRACT},
	{"0",CALCULATOR_ACTION_DIGIT_0},
	{".",CALCULATOR_ACTION_DECIMAL},
	{"=",CALCULATOR_ACTION_EQUALS},
	{"+",CALCULATOR_ACTION_ADD},
};

const char*calculator_error_text(calculator_error error){
	switch(error){
	case CALCULATOR_ERROR_NONE:return "";
	case CALCULATOR_ERROR_SYNTAX:return "Invalid expression";
	case CALCULATOR_ERROR_DIVIDE_BY_ZERO:return "Cannot divide by zero";
	case CALCULATOR_ERROR_RANGE:return "Result out of range";
	}
	return "Error";
}

const char*calculator_model_expression(const calculator_model*model){
	return model&&model->expression?model->expression:"";
}

const char*calculator_model_history(const calculator_model*model){
	return model&&model->history?model->history:"";
}

static void calculator_model_refresh(calculator_model*model){
	const char*expression=calculator_model_expression(model);
	const char*text=expression[0]?expression:"0";
	size_t length=strlen(text);
	if(length>=sizeof(model->display))text+=length-(sizeof(model->display)-1U);
	strlcpy(model->display,text,sizeof(model->display));
	model->dirty=true;
}

static void calculator_model_reset(calculator_model*model){
	model->expression_length=0;
	if(model->expression)model->expression[0]=0;
	model->history_length=0;
	if(model->history)model->history[0]=0;
	model->error=CALCULATOR_ERROR_NONE;
	model->evaluated=false;
	strlcpy(model->display,"0",sizeof(model->display));
	model->dirty=true;
}

void calculator_model_init(calculator_model*model){
	if(!model)return;
	memset(model,0,sizeof(*model));
	calculator_model_reset(model);
}

void calculator_model_destroy(calculator_model*model){
	if(!model)return;
	free(model->expression);
	free(model->history);
	memset(model,0,sizeof(*model));
}

static int calculator_model_clear(calculator_model*model){
	bool changed=model->expression_length||model->history_length||model->error||model->evaluated||strcmp(model->display,"0");
	calculator_model_reset(model);
	return changed?1:0;
}

static int calculator_buffer_reserve(char**buffer,size_t*capacity,size_t used,size_t required){
	size_t next;
	char*grown;
	if(required==SIZE_MAX){errno=EOVERFLOW;return -1;}
	required++;
	if(*capacity>=required)return 0;
	next=*capacity?:CALCULATOR_BUFFER_INITIAL_CAPACITY;
	while(next<required){
		if(next>SIZE_MAX/2){next=required;break;}
		next*=2;
	}
	if(!(grown=malloc(next))){errno=ENOMEM;return -1;}
	if(*buffer)memcpy(grown,*buffer,used+1);
	else grown[0]=0;
	free(*buffer);
	*buffer=grown;
	*capacity=next;
	return 0;
}

static void calculator_model_write_history(calculator_model*model){
	memcpy(model->history,calculator_model_expression(model),model->expression_length);
	model->history[model->expression_length]=' ';
	model->history[model->expression_length+1]='=';
	model->history[model->expression_length+2]=0;
	model->history_length=model->expression_length+2;
}

static int calculator_model_set_error(calculator_model*model,calculator_error error){
	if(model->expression_length>SIZE_MAX-2){errno=EOVERFLOW;return -1;}
	if(calculator_buffer_reserve(
		&model->history,&model->history_capacity,
		model->history_length,model->expression_length+2
	)<0)return -1;
	calculator_model_write_history(model);
	strlcpy(model->display,calculator_error_text(error),sizeof(model->display));
	model->error=error;
	model->evaluated=false;
	model->dirty=true;
	return 1;
}

static bool calculator_action_is_digit(calculator_action action){
	return action>=CALCULATOR_ACTION_DIGIT_0&&action<=CALCULATOR_ACTION_DIGIT_9;
}

static bool calculator_character_is_operator(char value){
	return value=='+'||value=='-'||value=='*'||value=='/';
}

static int calculator_model_append(calculator_model*model,const char*text){
	size_t append=strlen(text);
	if(append>SIZE_MAX-model->expression_length){errno=EOVERFLOW;return -1;}
	if(calculator_buffer_reserve(
		&model->expression,&model->expression_capacity,
		model->expression_length,model->expression_length+append
	)<0)return -1;
	memcpy(model->expression+model->expression_length,text,append+1);
	model->expression_length+=append;
	calculator_model_refresh(model);
	return 1;
}

static void calculator_model_prepare_new_entry(calculator_model*model,calculator_action action){
	bool starts_value=calculator_action_is_digit(action)||action==CALCULATOR_ACTION_DECIMAL||
		action==CALCULATOR_ACTION_LEFT_PAREN;
	if(model->error!=CALCULATOR_ERROR_NONE){
		if(starts_value||action==CALCULATOR_ACTION_SUBTRACT)
			calculator_model_reset(model);
		return;
	}
	if(!model->evaluated)return;
	model->evaluated=false;
	model->history_length=0;
	if(model->history)model->history[0]=0;
	if(starts_value){
		model->expression_length=0;
		if(model->expression)model->expression[0]=0;
		calculator_model_refresh(model);
	}
}

static int calculator_model_digit(calculator_model*model,calculator_action action){
	char text[3]={0};
	text[0]=(char)('0'+action-CALCULATOR_ACTION_DIGIT_0);
	if(model->expression_length&&model->expression[model->expression_length-1]==')')text[1]=text[0],text[0]='*';
	return calculator_model_append(model,text);
}

static int calculator_model_decimal(calculator_model*model){
	size_t index=model->expression_length;
	while(index){
		char value=model->expression[index-1];
		if(value=='.')return 0;
		if(calculator_character_is_operator(value)||value=='('||value==')')break;
		index--;
	}
	if(!model->expression_length||calculator_character_is_operator(model->expression[model->expression_length-1])||
		model->expression[model->expression_length-1]=='(')return calculator_model_append(model,"0.");
	if(model->expression[model->expression_length-1]==')')return calculator_model_append(model,"*0.");
	return calculator_model_append(model,".");
}

static int calculator_model_operator(calculator_model*model,calculator_action action){
	static const char operators[]={'+','-','*','/'};
	char text[2]={operators[action-CALCULATOR_ACTION_ADD],0};
	char last;
	if(!model->expression_length)return action==CALCULATOR_ACTION_SUBTRACT?calculator_model_append(model,text):0;
	last=model->expression[model->expression_length-1];
	if(last=='(')return action==CALCULATOR_ACTION_SUBTRACT?calculator_model_append(model,text):0;
	if(calculator_character_is_operator(last)){
		if(action==CALCULATOR_ACTION_SUBTRACT&&last!='-')return calculator_model_append(model,text);
		if(last=='-'&&model->expression_length>1&&calculator_character_is_operator(model->expression[model->expression_length-2])){
			model->expression[model->expression_length-2]=text[0];
			model->expression[--model->expression_length]=0;
		}else model->expression[model->expression_length-1]=text[0];
		calculator_model_refresh(model);
		return 1;
	}
	return calculator_model_append(model,text);
}

static int calculator_parenthesis_balance(const char*expression){
	int balance=0;
	for(;*expression;expression++){
		if(*expression=='(')balance++;
		else if(*expression==')')balance--;
	}
	return balance;
}

static int calculator_model_left_parenthesis(calculator_model*model){
	if(model->expression_length&&(model->expression[model->expression_length-1]==')'||
		(model->expression[model->expression_length-1]>='0'&&model->expression[model->expression_length-1]<='9')))
		return calculator_model_append(model,"*(");
	return calculator_model_append(model,"(");
}

static int calculator_model_right_parenthesis(calculator_model*model){
	if(!model->expression_length||calculator_parenthesis_balance(model->expression)<=0||
		calculator_character_is_operator(model->expression[model->expression_length-1])||
		model->expression[model->expression_length-1]=='(')return 0;
	return calculator_model_append(model,")");
}

static double calculator_parse_expression(calculator_parser*parser);

static double calculator_parse_primary(calculator_parser*parser){
	char*end;
	double value;
	if(parser->error)return 0;
	if(*parser->cursor=='('){
		parser->cursor++;
		value=calculator_parse_expression(parser);
		if(parser->error)return 0;
		if(*parser->cursor!=')'){
			parser->error=CALCULATOR_ERROR_SYNTAX;
			return 0;
		}
		parser->cursor++;
		return value;
	}
	errno=0;
	value=strtod(parser->cursor,&end);
	if(end==parser->cursor){
		parser->error=CALCULATOR_ERROR_SYNTAX;
		return 0;
	}
	if(errno==ERANGE||!isfinite(value)){
		parser->error=CALCULATOR_ERROR_RANGE;
		return 0;
	}
	parser->cursor=end;
	return value;
}

static double calculator_parse_unary(calculator_parser*parser){
	if(*parser->cursor=='+'){
		parser->cursor++;
		return calculator_parse_unary(parser);
	}
	if(*parser->cursor=='-'){
		parser->cursor++;
		return -calculator_parse_unary(parser);
	}
	return calculator_parse_primary(parser);
}

static double calculator_checked_result(calculator_parser*parser,double value){
	if(!isfinite(value))parser->error=CALCULATOR_ERROR_RANGE;
	return value;
}

static double calculator_parse_term(calculator_parser*parser){
	double left=calculator_parse_unary(parser);
	while(!parser->error&&(*parser->cursor=='*'||*parser->cursor=='/')){
		char operation=*parser->cursor++;
		double right=calculator_parse_unary(parser);
		if(parser->error)return 0;
		if(operation=='/'&&right==0.0){
			parser->error=CALCULATOR_ERROR_DIVIDE_BY_ZERO;
			return 0;
		}
		left=calculator_checked_result(parser,operation=='*'?left*right:left/right);
	}
	return left;
}

static double calculator_parse_expression(calculator_parser*parser){
	double left=calculator_parse_term(parser);
	while(!parser->error&&(*parser->cursor=='+'||*parser->cursor=='-')){
		char operation=*parser->cursor++;
		double right=calculator_parse_term(parser);
		if(parser->error)return 0;
		left=calculator_checked_result(parser,operation=='+'?left+right:left-right);
	}
	return left;
}

static int calculator_model_evaluate(calculator_model*model){
	calculator_parser parser={.cursor=calculator_model_expression(model)};
	double result;
	char display[CALCULATOR_DISPLAY_CAPACITY];
	size_t result_length;
	int written;
	if(!model->expression_length)return 0;
	result=calculator_parse_expression(&parser);
	if(!parser.error&&*parser.cursor)parser.error=CALCULATOR_ERROR_SYNTAX;
	if(parser.error)return calculator_model_set_error(model,parser.error);
	if(result==0.0)result=0.0;
	written=snprintf(display,sizeof(display),"%.12g",result);
	if(written<=0||(size_t)written>=sizeof(display))
		return calculator_model_set_error(model,CALCULATOR_ERROR_RANGE);
	result_length=(size_t)written;
	if(model->expression_length>SIZE_MAX-2){errno=EOVERFLOW;return -1;}
	if(calculator_buffer_reserve(
		&model->history,&model->history_capacity,
		model->history_length,model->expression_length+2
	)<0||calculator_buffer_reserve(
		&model->expression,&model->expression_capacity,
		model->expression_length,result_length
	)<0)return -1;
	calculator_model_write_history(model);
	memcpy(model->expression,display,result_length+1);
	model->expression_length=result_length;
	memcpy(model->display,display,result_length+1);
	model->error=CALCULATOR_ERROR_NONE;
	model->evaluated=true;
	model->dirty=true;
	return 1;
}

static int calculator_model_backspace(calculator_model*model){
	if(model->error!=CALCULATOR_ERROR_NONE){
		model->error=CALCULATOR_ERROR_NONE;
		model->history_length=0;
		if(model->history)model->history[0]=0;
	}
	model->evaluated=false;
	if(!model->expression_length){calculator_model_refresh(model);return 0;}
	model->expression[--model->expression_length]=0;
	calculator_model_refresh(model);
	return 1;
}

int calculator_model_apply(calculator_model*model,calculator_action action){
	if(!model||action>CALCULATOR_ACTION_BACKSPACE){errno=EINVAL;return -1;}
	if(action==CALCULATOR_ACTION_CLEAR)return calculator_model_clear(model);
	if(action==CALCULATOR_ACTION_BACKSPACE)return calculator_model_backspace(model);
	if(model->error!=CALCULATOR_ERROR_NONE&&
		!calculator_action_is_digit(action)&&action!=CALCULATOR_ACTION_DECIMAL&&
		action!=CALCULATOR_ACTION_LEFT_PAREN&&action!=CALCULATOR_ACTION_SUBTRACT)return 0;
	calculator_model_prepare_new_entry(model,action);
	if(calculator_action_is_digit(action))return calculator_model_digit(model,action);
	switch(action){
	case CALCULATOR_ACTION_DECIMAL:return calculator_model_decimal(model);
	case CALCULATOR_ACTION_ADD:case CALCULATOR_ACTION_SUBTRACT:
	case CALCULATOR_ACTION_MULTIPLY:case CALCULATOR_ACTION_DIVIDE:
		return calculator_model_operator(model,action);
	case CALCULATOR_ACTION_LEFT_PAREN:return calculator_model_left_parenthesis(model);
	case CALCULATOR_ACTION_RIGHT_PAREN:return model->evaluated?0:calculator_model_right_parenthesis(model);
	case CALCULATOR_ACTION_EQUALS:return model->evaluated?0:calculator_model_evaluate(model);
	default:errno=EINVAL;return -1;
	}
}
