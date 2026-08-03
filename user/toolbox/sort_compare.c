/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sort.h"

typedef struct sort_span{
	const char*data;
	size_t len;
}sort_span;

typedef struct sort_decimal{
	sort_span integer;
	sort_span fraction;
	size_t end;
	bool negative;
	bool valid;
}sort_decimal;

static int raw_compare(sort_span left,sort_span right){
	size_t common=MIN(left.len,right.len);
	int result=common?memcmp(left.data,right.data,common):0;
	if(result)return result<0?-1:1;
	return left.len<right.len?-1:left.len>right.len?1:0;
}

static size_t field_start(sort_span span,unsigned field,const sort_options*options){
	size_t at=0;
	unsigned current=1;
	if(field<=1)return 0;
	if(options->has_separator){
		while(at<span.len&&current<field)
			if((unsigned char)span.data[at++]==options->separator)current++;
		return current==field?at:span.len;
	}
	while(at<span.len&&current<field){
		while(at<span.len&&!isblank((unsigned char)span.data[at]))at++;
		while(at<span.len&&isblank((unsigned char)span.data[at]))at++;
		current++;
	}
	return at;
}

static size_t field_end(sort_span span,unsigned field,const sort_options*options){
	size_t at=field_start(span,field,options);
	if(options->has_separator){
		while(at<span.len&&(unsigned char)span.data[at]!=options->separator)at++;
		return at;
	}
	while(at<span.len&&!isblank((unsigned char)span.data[at]))at++;
	return at;
}

static sort_span key_span(
	sort_span record,const sort_key*key,const sort_options*options
){
	size_t start=field_start(record,key->start_field,options),end;
	if(key->start_char>1)start=MIN(record.len,start+key->start_char-1);
	end=key->end_field?field_end(record,key->end_field,options):record.len;
	if(key->end_char){
		size_t base=field_start(record,key->end_field,options);
		end=MIN(end,base+key->end_char);
	}
	if(end<start)end=start;
	return (sort_span){record.data+start,end-start};
}

static void trim_blanks(sort_span*span){
	while(span->len&&isblank((unsigned char)*span->data)){
		span->data++;
		span->len--;
	}
}

static bool next_filtered(sort_span span,size_t*at,unsigned flags,unsigned char*out){
	while(*at<span.len){
		unsigned char ch=(unsigned char)span.data[(*at)++];
		if((flags&SORT_PRINTABLE)&&!isprint(ch))continue;
		if((flags&SORT_DICTIONARY)&&!isalnum(ch)&&!isblank(ch))continue;
		if(flags&SORT_FOLD)ch=(unsigned char)toupper(ch);
		*out=ch;
		return true;
	}
	return false;
}

static int lexical_compare(sort_span left,sort_span right,unsigned flags){
	size_t a=0,b=0;
	unsigned char ca=0,cb=0;
	bool ha,hb;
	if(flags&SORT_BLANKS){trim_blanks(&left);trim_blanks(&right);}
	for(;;){
		ha=next_filtered(left,&a,flags,&ca);
		hb=next_filtered(right,&b,flags,&cb);
		if(!ha||!hb)return ha?1:hb?-1:0;
		if(ca!=cb)return ca<cb?-1:1;
	}
}

static sort_decimal decimal_parts(sort_span span){
	sort_decimal number={0};
	size_t at=0,start;
	while(at<span.len&&isblank((unsigned char)span.data[at]))at++;
	if(at<span.len&&span.data[at]=='-'){
		number.negative=true;
		at++;
	}
	start=at;
	while(at<span.len&&isdigit((unsigned char)span.data[at]))at++;
	number.integer=(sort_span){span.data+start,at-start};
	number.valid=at>start;
	if(at<span.len&&span.data[at]=='.'){
		at++;
		start=at;
		while(at<span.len&&isdigit((unsigned char)span.data[at]))at++;
		number.fraction=(sort_span){span.data+start,at-start};
		if(at>start)number.valid=true;
	}
	number.end=at;
	if(!number.valid){
		number.negative=false;
		number.integer.len=0;
		number.fraction.len=0;
		return number;
	}
	while(number.integer.len&&number.integer.data[0]=='0'){
		number.integer.data++;
		number.integer.len--;
	}
	while(number.fraction.len&&
	      number.fraction.data[number.fraction.len-1]=='0')
		number.fraction.len--;
	if(!number.integer.len&&!number.fraction.len)number.negative=false;
	return number;
}

static int decimal_magnitude_compare(
	const sort_decimal*left,const sort_decimal*right
){
	int result;
	size_t at,common;
	if(left->integer.len!=right->integer.len)
		return left->integer.len<right->integer.len?-1:1;
	common=left->integer.len;
	result=common?memcmp(left->integer.data,right->integer.data,common):0;
	if(result)return result<0?-1:1;
	common=MAX(left->fraction.len,right->fraction.len);
	for(at=0;at<common;at++){
		unsigned char a=at<left->fraction.len?
			(unsigned char)left->fraction.data[at]:'0';
		unsigned char b=at<right->fraction.len?
			(unsigned char)right->fraction.data[at]:'0';
		if(a!=b)return a<b?-1:1;
	}
	return 0;
}

static int decimal_compare(sort_span left,sort_span right){
	sort_decimal a=decimal_parts(left),b=decimal_parts(right);
	int result;
	if(a.negative!=b.negative)return a.negative?-1:1;
	result=decimal_magnitude_compare(&a,&b);
	return a.negative?-result:result;
}

static double span_number(sort_span span){
	double value=0.0,fraction=0.1,power=1.0;
	int sign=1,exponent=0,exponent_sign=1;
	size_t at=0;
	while(at<span.len&&isblank((unsigned char)span.data[at]))at++;
	if(at<span.len&&(span.data[at]=='+'||span.data[at]=='-'))
		sign=span.data[at++]=='-'?-1:1;
	while(at<span.len&&isdigit((unsigned char)span.data[at]))
		value=value*10.0+(double)(span.data[at++]-'0');
	if(at<span.len&&span.data[at]=='.'){
		at++;
		while(at<span.len&&isdigit((unsigned char)span.data[at])){
			value+=(double)(span.data[at++]-'0')*fraction;
			fraction*=0.1;
		}
	}
	if(at<span.len&&(span.data[at]=='e'||span.data[at]=='E')){
		at++;
		if(at<span.len&&(span.data[at]=='+'||span.data[at]=='-'))
			exponent_sign=span.data[at++]=='-'?-1:1;
		while(at<span.len&&isdigit((unsigned char)span.data[at])&&exponent<308)
			exponent=exponent*10+(span.data[at++]-'0');
		while(exponent-->0)power=exponent_sign>0?power*10.0:power/10.0;
	}
	return (double)sign*value*power;
}

static int month_number(sort_span span){
	static const char*months[]={
		"JAN","FEB","MAR","APR","MAY","JUN",
		"JUL","AUG","SEP","OCT","NOV","DEC"
	};
	size_t i;
	trim_blanks(&span);
	if(span.len<3)return 0;
	for(i=0;i<ARRAY_SIZE(months);i++)
		if(!strncasecmp(span.data,months[i],3))return (int)i+1;
	return 0;
}

static int human_rank(sort_span span,const sort_decimal*number){
	static const char suffixes[]="KMGTPEZYRQ";
	size_t at=number->end;
	if(!number->valid||(!number->integer.len&&!number->fraction.len))return 0;
	if(at<span.len){
		unsigned char suffix=(unsigned char)span.data[at];
		const char*found;
		if(suffix=='k')suffix='K';
		found=strchr(suffixes,suffix);
		if(found)return (int)(found-suffixes)+1;
	}
	return 0;
}

static unsigned char span_at(sort_span span,size_t at){
	return at<span.len?(unsigned char)span.data[at]:0;
}

static int version_compare(sort_span left,sort_span right){
	static const uint8_t next_state[]={
		0,3,9, 0,3,3, 0,6,6, 0,6,9
	};
	static const int8_t result_type[]={
		2,2,2, 2,3,2, 2,2,2,
		2,-1,-1, 1,3,3, 1,3,3,
		2,2,2, 2,2,2, 2,2,2,
		2,1,1, -1,2,2, -1,2,2
	};
	size_t p1=0,p2=0;
	unsigned char c1=span_at(left,p1++),c2=span_at(right,p2++);
	int state=(c1=='0')+(isdigit(c1)!=0),diff;
	while((diff=(int)c1-(int)c2)==0){
		if(!c1)return 0;
		state=next_state[state];
		c1=span_at(left,p1++);
		c2=span_at(right,p2++);
		state+=(c1=='0')+(isdigit(c1)!=0);
	}
	state=result_type[state*3+(c2=='0')+(isdigit(c2)!=0)];
	if(state==2)return diff;
	if(state==3){
		while(isdigit(span_at(left,p1++)))
			if(!isdigit(span_at(right,p2++)))return 1;
		return isdigit(span_at(right,p2))?-1:diff;
	}
	return state;
}

static int general_number(sort_span span,double*out){
	size_t at=0;
	bool negative=false;
	while(at<span.len&&isblank((unsigned char)span.data[at]))at++;
	if(at<span.len&&(span.data[at]=='+'||span.data[at]=='-')){
		negative=span.data[at]=='-';at++;
	}
	if(span.len-at>=3&&!strncasecmp(span.data+at,"nan",3))return -2;
	if(span.len-at>=3&&!strncasecmp(span.data+at,"inf",3))return negative?-1:1;
	if(at>=span.len||(!isdigit((unsigned char)span.data[at])&&
	   !(span.data[at]=='.'&&at+1<span.len&&isdigit((unsigned char)span.data[at+1]))))
		return -3;
	*out=span_number(span);
	return 0;
}

static int span_compare(sort_span left,sort_span right,unsigned flags){
	int result;
	if(flags&SORT_MONTH){
		int a=month_number(left),b=month_number(right);
		result=a<b?-1:a>b?1:0;
	}else if(flags&SORT_HUMAN){
		sort_decimal a=decimal_parts(left),b=decimal_parts(right);
		int ar=human_rank(left,&a),br=human_rank(right,&b);
		if(a.negative!=b.negative)result=a.negative?-1:1;
		else if(ar!=br)result=ar<br?-1:1;
		else result=decimal_magnitude_compare(&a,&b);
		if(a.negative&&b.negative)result=-result;
	}else if(flags&SORT_GENERAL){
		double a=0.0,b=0.0;
		int ak=general_number(left,&a),bk=general_number(right,&b);
		if(ak!=bk)result=ak<bk?-1:1;
		else result=ak?0:a<b?-1:a>b?1:0;
	}else if(flags&SORT_NUMERIC)result=decimal_compare(left,right);
	else if(flags&SORT_VERSION)result=version_compare(left,right);
	else result=lexical_compare(left,right,flags);
	return flags&SORT_REVERSE?-result:result;
}

int sort_record_compare(
	const sort_options*options,const sort_record*left,
	const sort_record*right,bool tie_break
){
	sort_span a={left->data,left->len},b={right->data,right->len};
	unsigned i;
	if(options->key_count)for(i=0;i<options->key_count;i++){
		const sort_key*key=&options->keys[i];
		unsigned flags=options->flags;
		if(key->flags&SORT_MODE_MASK)flags&=~SORT_MODE_MASK;
		flags|=key->flags;
		int result=span_compare(
			key_span(a,key,options),key_span(b,key,options),flags
		);
		if(result)return result;
	}else{
		int result=span_compare(a,b,options->flags);
		if(result)return result;
	}
	if(!tie_break||options->stable)return 0;
	{
		int result=raw_compare(a,b);
		return options->flags&SORT_REVERSE?-result:result;
	}
}
