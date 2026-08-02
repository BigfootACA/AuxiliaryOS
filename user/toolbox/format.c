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

static int write_output(const void*data,size_t length){
	if(full_write(1,data,length)>=0)return 0;
	perror_msg(NULL);
	return -1;
}

static int emit_escape(const char**text,bool*stop,bool format_octal){
	const char*s=*text;
	unsigned value;
	int digit,count,first;
	char ch;
	if(*s!='\\'){*text=s+1;return write_output(s,1);}
	s++;
	if(!*s){*text=s;return write_output("\\",1);}
	first=(unsigned char)*s++;
	if(format_octal&&first>='0'&&first<='7'){
		value=(unsigned)(first-'0');count=1;
		while(count<3&&*s>='0'&&*s<='7'){
			value=value*8+(unsigned)(*s-'0');s++;count++;
		}
		ch=(char)value;
		goto output;
	}
	switch(first){
		case 'a':ch='\a';break;
		case 'b':ch='\b';break;
		case 'e':case 'E':ch=27;break;
		case 'f':ch='\f';break;
		case 'n':ch='\n';break;
		case 'r':ch='\r';break;
		case 't':ch='\t';break;
		case 'v':ch='\v';break;
		case '\\':ch='\\';break;
		case '"':ch='"';break;
		case 'c':*stop=true;*text=s;return 0;
		case 'x':
			value=0;count=0;
			while(count<2&&(digit=hex_digit(*s))>=0){value=value*16+(unsigned)digit;s++;count++;}
			if(!count){ch='x';break;}
			ch=(char)value;break;
		case '0':
			value=0;count=0;
			while(count<3&&*s>='0'&&*s<='7'){value=value*8+(unsigned)(*s-'0');s++;count++;}
			ch=(char)value;break;
		default:
			ch=(char)first;*text=s;
			if(write_output("\\",1)<0)return -1;
			return write_output(&ch,1);
	}
	output:
	*text=s;
	return write_output(&ch,1);
}

static int emit_escaped_string(const char*s,bool*stop,bool format_octal){
	while(*s&&!*stop)if(emit_escape(&s,stop,format_octal)<0)return -1;
	return 0;
}

int echo_main(int argc,char**argv){
	bool newline=true,escapes=false,first=true,stop=false;
	int i=1;
	if(argc==2&&!strcmp(argv[1],"--help"))
		return toolbox_print_help("echo")<0?1:0;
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
		if(!first&&write_output(" ",1)<0)return 1;
		if(escapes){if(emit_escaped_string(argv[i],&stop,false)<0)return 1;}
		else if(write_output(argv[i],strlen(argv[i]))<0)return 1;
		first=false;
	}
	if(newline&&!stop&&write_output("\n",1)<0)return 1;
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

static int write_signed(const char*spec,long long value){
	ssize_t length,actual;
	char*buffer;
	if((length=snprintf(NULL,0,spec,value))<0)return -1;
	if(!(buffer=malloc((size_t)length+1))){perror_msg(NULL);return -1;}
	actual=snprintf(buffer,(size_t)length+1,spec,value);
	if(actual!=length){free(buffer);errno=EIO;perror_msg(NULL);return -1;}
	actual=write_output(buffer,(size_t)length);
	free(buffer);
	return actual<0?-1:0;
}

static int write_unsigned(const char*spec,unsigned long long value){
	ssize_t length,actual;
	char*buffer;
	if((length=snprintf(NULL,0,spec,value))<0)return -1;
	if(!(buffer=malloc((size_t)length+1))){perror_msg(NULL);return -1;}
	actual=snprintf(buffer,(size_t)length+1,spec,value);
	if(actual!=length){free(buffer);errno=EIO;perror_msg(NULL);return -1;}
	actual=write_output(buffer,(size_t)length);
	free(buffer);
	return actual<0?-1:0;
}

static int write_string(const char*spec,const char*value){
	ssize_t length,actual;
	char*buffer;
	if((length=snprintf(NULL,0,spec,value))<0)return -1;
	if(!(buffer=malloc((size_t)length+1))){perror_msg(NULL);return -1;}
	actual=snprintf(buffer,(size_t)length+1,spec,value);
	if(actual!=length){free(buffer);errno=EIO;perror_msg(NULL);return -1;}
	actual=write_output(buffer,(size_t)length);
	free(buffer);
	return actual<0?-1:0;
}

static int write_character(const char*spec,int value){
	ssize_t length,actual;
	char*buffer;
	if((length=snprintf(NULL,0,spec,value))<0)return -1;
	if(!(buffer=malloc((size_t)length+1))){perror_msg(NULL);return -1;}
	actual=snprintf(buffer,(size_t)length+1,spec,value);
	if(actual!=length){free(buffer);errno=EIO;perror_msg(NULL);return -1;}
	actual=write_output(buffer,(size_t)length);
	free(buffer);
	return actual<0?-1:0;
}

static int emit_conversion(
	const char*start,const char*conv,char conversion,const char*arg,bool*stop
){
	char spec[64];
	size_t prefix=(size_t)(conv-start);
	bool valid=true;
	long long value;
	int result;
	if(prefix+4>=sizeof(spec)){error_msg("format is too long");return 1;}
	if(conversion=='b'){
		return emit_escaped_string(arg?:"",stop,false);
	}
	memcpy(spec,start,prefix);
	if(strchr("di",conversion)){
		spec[prefix++]='l';spec[prefix++]='l';spec[prefix++]=conversion;spec[prefix]=0;
		value=numeric_arg(arg?:"0",false,&valid);
		result=write_signed(spec,value);
	}else if(strchr("ouxX",conversion)){
		spec[prefix++]='l';spec[prefix++]='l';spec[prefix++]=conversion;spec[prefix]=0;
		value=numeric_arg(arg?:"0",true,&valid);
		result=write_unsigned(spec,(unsigned long long)value);
	}else if(conversion=='s'){
		spec[prefix++]=conversion;spec[prefix]=0;
		result=write_string(spec,arg?:"");
	}else if(conversion=='c'){
		spec[prefix++]=conversion;spec[prefix]=0;
		result=write_character(spec,arg&&*arg?(unsigned char)*arg:0);
	}else{
		error_msg("invalid conversion specification '%%%c'",conversion);
		return 1;
	}
	if(result<0)return -1;
	return valid?0:1;
}

static int print_format(
	const char*format,int argc,char**argv,int*used,bool*converted,bool*stop
){
	const char*p=format;
	int status=0;
	while(*p&&!*stop){
		const char*start,*conv;
		char conversion;
		int result;
		if(*p=='\\'){
			if(emit_escape(&p,stop,true)<0)return -1;
			continue;
		}
		if(*p!='%'){
			if(write_output(p++,1)<0)return -1;
			continue;
		}
		if(p[1]=='%'){
			if(write_output("%",1)<0)return -1;
			p+=2;continue;
		}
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
		result=emit_conversion(start,conv,conversion,*used<argc?argv[*used]:NULL,stop);
		if(result<0)return -1;
		status|=result;
		if(*used<argc)(*used)++;
	}
	return status;
}

int printf_main(int argc,char**argv){
	const char*format;
	int used=2,status=0,before;
	bool converted=false,stop=false;
	if(argc<2){error_msg("usage: printf FORMAT [ARGUMENT]...");return 1;}
	if(argc==2&&!strcmp(argv[1],"--help"))
		return toolbox_print_help("printf")<0?1:0;
	if(!strcmp(argv[1],"--")){
		if(argc<3){error_msg("missing format operand");return 1;}
		format=argv[2];used=3;
	}else format=argv[1];
	do{
		int result;
		before=used;
		converted=false;
		result=print_format(format,argc,argv,&used,&converted,&stop);
		if(result<0)return 1;
		status|=result;
		if(stop||!converted||used==before)break;
	}while(used<argc);
	return status;
}
