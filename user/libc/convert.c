/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include<stddef.h>
#include<stdlib.h>
#include<stdint.h>
#include<inttypes.h>
#include<ctype.h>
#include<string.h>
#include<errno.h>
#include<math.h>
#include<float.h>

int atoi(const char*s){return (int)strtol(s,NULL,10);}
long atol(const char*s){return strtol(s,NULL,10);}
long long atoll(const char*s){return strtoll(s,NULL,10);}
int abs(int value){return value<0?-value:value;}
long labs(long value){return value<0?-value:value;}
long long llabs(long long value){return value<0?-value:value;}

static int keyword(const char*text,const char*word,const char**end){
	const char*at=text;
	while(*word){
		if(tolower((unsigned char)*at++)!=tolower((unsigned char)*word++))return 0;
	}
	*end=at;
	return 1;
}

static long double scale10(long double value,int exponent){
	unsigned magnitude;
	long double factor=10.0L;
	if(exponent<0)magnitude=(unsigned)(-(exponent+1))+1U;
	else magnitude=(unsigned)exponent;
	while(magnitude){
		if(magnitude&1U)value=exponent<0?value/factor:value*factor;
		magnitude>>=1;
		if(magnitude)factor*=factor;
	}
	return value;
}

long double strtold(const char*restrict text,char**restrict end){
	const char*start=text,*at,*special_end,*exponent_start;
	long double value=0.0L,fraction=0.1L,result;
	int negative=0,exponent=0,exponent_negative=0,digits=0;
	if(!text){errno=EINVAL;if(end)*end=NULL;return 0.0L;}
	while(isspace((unsigned char)*text))text++;
	at=text;
	if(*at=='+'||*at=='-')negative=*at++=='-';
	if(keyword(at,"infinity",&special_end)||keyword(at,"inf",&special_end)){
		if(end)*end=(char*)special_end;
		return negative?-INFINITY:INFINITY;
	}
	if(keyword(at,"nan",&special_end)){
		at=special_end;
		if(*at=='('){
			const char*close=strchr(at+1,')');
			if(close)at=close+1;
		}
		if(end)*end=(char*)at;
		return negative?-NAN:NAN;
	}
	while(isdigit((unsigned char)*at)){
		value=value*10.0L+(long double)(*at++-'0');
		digits=1;
	}
	if(*at=='.'){
		at++;
		while(isdigit((unsigned char)*at)){
			value+=(long double)(*at++-'0')*fraction;
			fraction*=0.1L;
			digits=1;
		}
	}
	if(!digits){if(end)*end=(char*)start;return 0.0L;}
	if(*at=='e'||*at=='E'){
		exponent_start=at++;
		if(*at=='+'||*at=='-')exponent_negative=*at++=='-';
		if(!isdigit((unsigned char)*at))at=exponent_start;
		else{
			while(isdigit((unsigned char)*at)){
				if(exponent<10000)exponent=exponent*10+(*at-'0');
				at++;
			}
			if(exponent_negative)exponent=-exponent;
		}
	}
	result=scale10(value,exponent);
	if(negative)result=-result;
	if(isinf(result)||(result==0.0L&&value!=0.0L))errno=ERANGE;
	if(end)*end=(char*)at;
	return result;
}

static double scale10d(double value,int exponent){
	unsigned magnitude;
	double factor=10.0;
	if(exponent<0)magnitude=(unsigned)(-(exponent+1))+1U;
	else magnitude=(unsigned)exponent;
	while(magnitude){
		if(magnitude&1U)value=exponent<0?value/factor:value*factor;
		magnitude>>=1;
		if(magnitude)factor*=factor;
	}
	return value;
}

double strtod(const char*restrict text,char**restrict end){
	const char*start=text,*at,*special_end,*exponent_start;
	double value=0.0,fraction=0.1,result;
	int negative=0,exponent=0,exponent_negative=0,digits=0;
	if(!text){errno=EINVAL;if(end)*end=NULL;return 0.0;}
	while(isspace((unsigned char)*text))text++;
	at=text;
	if(*at=='+'||*at=='-')negative=*at++=='-';
	if(keyword(at,"infinity",&special_end)||keyword(at,"inf",&special_end)){
		if(end)*end=(char*)special_end;
		return negative?-INFINITY:INFINITY;
	}
	if(keyword(at,"nan",&special_end)){
		at=special_end;
		if(*at=='('){
			const char*close=strchr(at+1,')');
			if(close)at=close+1;
		}
		if(end)*end=(char*)at;
		return negative?-NAN:NAN;
	}
	while(isdigit((unsigned char)*at)){
		value=value*10.0+(double)(*at++-'0');
		digits=1;
	}
	if(*at=='.'){
		at++;
		while(isdigit((unsigned char)*at)){
			value+=(double)(*at++-'0')*fraction;
			fraction*=0.1;
			digits=1;
		}
	}
	if(!digits){if(end)*end=(char*)start;return 0.0;}
	if(*at=='e'||*at=='E'){
		exponent_start=at++;
		if(*at=='+'||*at=='-')exponent_negative=*at++=='-';
		if(!isdigit((unsigned char)*at))at=exponent_start;
		else{
			while(isdigit((unsigned char)*at)){
				if(exponent<10000)exponent=exponent*10+(*at-'0');
				at++;
			}
			if(exponent_negative)exponent=-exponent;
		}
	}
	result=scale10d(value,exponent);
	if(negative)result=-result;
	if(isinf(result)||(result==0.0&&value!=0.0))errno=ERANGE;
	if(end)*end=(char*)at;
	return result;
}

float strtof(const char*restrict text,char**restrict end){
	double value=strtod(text,end);
	float result=(float)value;
	if((value>FLT_MAX||value<-FLT_MAX)||(result==0.0F&&value!=0.0))errno=ERANGE;
	return result;
}

double atof(const char*text){ return strtod(text,NULL); }

intmax_t strtoimax(const char*restrict text,char**restrict end,int base){
	return (intmax_t)strtoll(text,end,base);
}

uintmax_t strtoumax(const char*restrict text,char**restrict end,int base){
	return (uintmax_t)strtoull(text,end,base);
}
