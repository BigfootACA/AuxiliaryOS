/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static int hex_digit(int ch){
	if(ch>='0'&&ch<='9')return ch-'0';
	if(ch>='a'&&ch<='f')return ch-'a'+10;
	if(ch>='A'&&ch<='F')return ch-'A'+10;
	return -1;
}

static bool emit_escape(const char**text,bool*stop){
	const char*s=*text;
	unsigned value;
	int digit,count;
	char ch;
	if(*s!='\\'){full_write(1,s,1);*text=s+1;return true;}
	s++;
	if(!*s){full_write(1,"\\",1);*text=s;return true;}
	switch(*s++){
		case 'a':ch='\a';break;
		case 'b':ch='\b';break;
		case 'e':case 'E':ch=27;break;
		case 'f':ch='\f';break;
		case 'n':ch='\n';break;
		case 'r':ch='\r';break;
		case 't':ch='\t';break;
		case 'v':ch='\v';break;
		case '\\':ch='\\';break;
		case 'c':*stop=true;*text=s;return true;
		case 'x':
			value=0;count=0;
			while(count<2&&(digit=hex_digit(*s))>=0){value=value*16+(unsigned)digit;s++;count++;}
			if(!count){ch='x';break;}
			ch=(char)value;break;
		case '0':
			value=0;count=0;
			while(count<3&&*s>='0'&&*s<='7'){value=value*8+(unsigned)(*s-'0');s++;count++;}
			ch=(char)value;break;
		default:ch=s[-1];full_write(1,"\\",1);break;
	}
	full_write(1,&ch,1);
	*text=s;
	return true;
}

static void emit_escaped_string(const char*s,bool*stop){
	while(*s&&!*stop)emit_escape(&s,stop);
}

int echo_main(int argc,char**argv){
	bool newline=true,escapes=false,first=true,stop=false;
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		bool valid=true;
		for(j=1;argv[i][j];j++)if(!strchr("neE",argv[i][j]))valid=false;
		if(!valid)break;
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='n')newline=false;
			else escapes=argv[i][j]=='e';
		}
		i++;
	}
	for(;i<argc&&!stop;i++){
		if(!first)full_write(1," ",1);
		if(escapes)emit_escaped_string(argv[i],&stop);
		else full_write(1,argv[i],strlen(argv[i]));
		first=false;
	}
	if(newline&&!stop)full_write(1,"\n",1);
	return 0;
}

static long long numeric_arg(const char*s,bool unsig,bool*valid){
	char*end;
	long long n;
	if((s[0]=='\''||s[0]=='"')&&s[1])return (unsigned char)s[1];
	errno=0;
	if(unsig)n=(long long)strtoull(s,&end,0);
	else n=strtoll(s,&end,0);
	if(errno||end==s||*end){
		error_msg("%s: expected a numeric value",s);
		*valid=false;
		return 0;
	}
	return n;
}

static bool is_flag(int ch){
	return ch=='#'||ch=='0'||ch=='-'||ch==' '||ch=='+';
}

static int emit_conversion(
	const char*start,const char*conv,char conversion,const char*arg,bool*stop
){
	char spec[64],buf[256];
	size_t prefix=(size_t)(conv-start);
	bool valid=true;
	long long value;
	int n;
	if(prefix+4>=sizeof(spec)){error_msg("format is too long");return 1;}
	if(conversion=='b'){
		emit_escaped_string(arg?:"",stop);
		return 0;
	}
	if(conversion=='c'){
		char ch;
		if(!arg||!*arg)return 0;
		ch=*arg;
		return full_write(1,&ch,1)<0?1:0;
	}
	memcpy(spec,start,prefix);
	if(strchr("di",conversion)){
		spec[prefix++]='l';spec[prefix++]='l';spec[prefix++]=conversion;spec[prefix]=0;
		value=numeric_arg(arg?:"0",false,&valid);
		n=(int)snprintf(buf,sizeof(buf),spec,value);
	}else if(strchr("ouxX",conversion)){
		spec[prefix++]='l';spec[prefix++]='l';spec[prefix++]=conversion;spec[prefix]=0;
		value=numeric_arg(arg?:"0",true,&valid);
		n=(int)snprintf(buf,sizeof(buf),spec,(unsigned long long)value);
	}else if(conversion=='s'){
		spec[prefix++]=conversion;spec[prefix]=0;
		n=(int)snprintf(buf,sizeof(buf),spec,arg?:"");
	}else{
		error_msg("invalid conversion specification '%%%c'",conversion);
		return 1;
	}
	if(n<0)return 1;
	if((size_t)n>=sizeof(buf))n=(int)sizeof(buf)-1;
	if(full_write(1,buf,(size_t)n)<0)return 1;
	return valid?0:1;
}

static int print_format(const char*format,int argc,char**argv,int*used,bool*converted){
	const char*p=format;
	int status=0;
	bool stop=false;
	while(*p&&!stop){
		const char*start,*conv;
		char conversion;
		if(*p=='\\'){emit_escape(&p,&stop);continue;}
		if(*p!='%'){full_write(1,p++,1);continue;}
		if(p[1]=='%'){full_write(1,"%",1);p+=2;continue;}
		start=p++;
		while(is_flag(*p))p++;
		while(isdigit((unsigned char)*p))p++;
		if(*p=='.'){
			p++;
			while(isdigit((unsigned char)*p))p++;
		}
		if(*p=='*'){
			error_msg("'*' width and precision are not supported");
			return 1;
		}
		conv=p;
		conversion=*p;
		if(!conversion){error_msg("missing format character");return 1;}
		p++;
		*converted=true;
		status|=emit_conversion(start,conv,conversion,*used<argc?argv[*used]:NULL,&stop);
		if(*used<argc)(*used)++;
	}
	return status;
}

int printf_main(int argc,char**argv){
	const char*format;
	int used=2,status=0,before;
	bool converted=false;
	if(argc<2){error_msg("usage: printf FORMAT [ARGUMENT]...");return 1;}
	if(!strcmp(argv[1],"--")){
		if(argc<3){error_msg("missing format operand");return 1;}
		format=argv[2];used=3;
	}else format=argv[1];
	do{
		before=used;
		converted=false;
		status|=print_format(format,argc,argv,&used,&converted);
		if(!converted||used==before)break;
	}while(used<argc);
	return status;
}
