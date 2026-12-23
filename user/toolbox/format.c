/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

#define FORMAT_OUTPUT_SIZE 4096U

static char format_output[FORMAT_OUTPUT_SIZE];
static size_t format_output_used;
static bool format_failed;
static int error_output_error;

static int hex_digit(int ch){
	if(ch>='0'&&ch<='9')return ch-'0';
	if(ch>='a'&&ch<='f')return ch-'a'+10;
	if(ch>='A'&&ch<='F')return ch-'A'+10;
	return -1;
}

static int flush_output(void){
	size_t written;
	if(!format_output_used)return 0;
	if(full_write_with_progress(1,format_output,format_output_used,&written)<0){
		format_output_used-=written;
		if(format_output_used)memmove(format_output,format_output+written,format_output_used);
		format_failed=true;
		error_output_error=errno;
		perror_msg(NULL);
		return -1;
	}
	format_output_used=0;
	return 0;
}

static void report_error(const char*fmt,...){
	va_list va;
	char*message;
	int n;
	if(format_failed){
		format_output_used=0;
		format_failed=false;
	}
	(void)flush_output();
	va_start(va,fmt);
	n=vasprintf(&message,fmt,va);
	va_end(va);
	if(n>=0&&message)error_msg("%s",message);
	free(message);
}

int error_output_last_error(void){return error_output_error;}

static int write_output(const void*data,size_t length){
	const char*input=data;
	while(length){
		size_t space;
		if(!format_output_used&&length>=sizeof(format_output)){
			size_t written;
			if(full_write_with_progress(1,input,length,&written)<0){
				error_output_error=errno;
				perror_msg(NULL);
				return -1;
			}
			return 0;
		}
		space=sizeof(format_output)-format_output_used;
		if(space>length)space=length;
		memcpy(format_output+format_output_used,input,space);
		format_output_used+=space;
		input+=space;
		length-=space;
		if(format_output_used==sizeof(format_output)&&flush_output()<0)
			return -1;
	}
	return 0;
}

static int emit_utf8(unsigned value){
	unsigned char output[4];
	size_t length;
	if(value<=0x7f)output[0]=(unsigned char)value,length=1;
	else if(value<=0x7ff){
		output[0]=(unsigned char)(0xc0|(value>>6));
		output[1]=(unsigned char)(0x80|(value&0x3f));length=2;
	}else if(value<=0xffff&&(value<0xd800||value>0xdfff)){
		output[0]=(unsigned char)(0xe0|(value>>12));
		output[1]=(unsigned char)(0x80|((value>>6)&0x3f));
		output[2]=(unsigned char)(0x80|(value&0x3f));length=3;
	}else if(value>=0x10000&&value<=0x10ffff){
		output[0]=(unsigned char)(0xf0|(value>>18));
		output[1]=(unsigned char)(0x80|((value>>12)&0x3f));
		output[2]=(unsigned char)(0x80|((value>>6)&0x3f));
		output[3]=(unsigned char)(0x80|(value&0x3f));length=4;
	}else{
		report_error("invalid Unicode character U+%X",value);return 1;
	}
	return write_output(output,length);
}

static int emit_escape(
	const char**text,bool*stop,bool format_octal,bool extended
){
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
			if(!count){
				if(extended){
					report_error("missing hexadecimal number in escape");*stop=true;return 1;
				}
				ch='x';break;
			}
			ch=(char)value;break;
		case 'u':case 'U':
			if(!extended){
				ch=(char)first;*text=s;
				if(write_output("\\",1)<0)return -1;
				return write_output(&ch,1);
			}
			value=0;count=first=='u'?4:8;
			for(int at=0;at<count;at++){
				digit=hex_digit(*s++);
				if(digit<0){
					report_error("missing hexadecimal number in escape");*stop=true;return 1;
				}
				value=value*16+(unsigned)digit;
			}
			*text=s;
			{
				int result=emit_utf8(value);
				if(result>0)*stop=true;
				return result;
			}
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

static int emit_escaped_string(
	const char*s,bool*stop,bool format_octal,bool extended
){
	while(*s&&!*stop){
		int result=emit_escape(&s,stop,format_octal,extended);
		if(result)return result;
	}
	return 0;
}

int echo_main(int argc,char**argv){
	bool newline=true,escapes=false,first=true,stop=false;
	int i=1,status=0;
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
		if(!first&&write_output(" ",1)<0){status=1;break;}
		if(escapes){
			if(emit_escaped_string(argv[i],&stop,false,false)<0){
				flush_output();
				status=1;
				break;
			}
		}else if(write_output(argv[i],strlen(argv[i]))<0){
			flush_output();
			status=1;
			break;
		}
		first=false;
	}
	if(!status&&newline&&!stop&&write_output("\n",1)<0){
		flush_output();
		status=1;
	}
	if(flush_output()<0)status=1;
	return status;
}

static long long numeric_arg(const char*s,bool unsig,bool*valid){
	char*end;
	long long n;
	if((s[0]=='\''||s[0]=='"')&&s[1])return (unsigned char)s[1];
	errno=0;
	if(unsig)n=(long long)strtoull(s,&end,0);
	else n=strtoll(s,&end,0);
	if(errno||end==s||*end){
		report_error("%s: expected a numeric value",s);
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

static bool shell_safe(unsigned char ch){
	return isalnum(ch)||strchr("_@%+=:,./-",ch);
}

static int write_quoted(const char*spec,const char*value){
	char*quoted,*at;
	size_t length=0;
	bool safe=true;
	if(!value)value="";
	for(const unsigned char*p=(const unsigned char*)value;*p;p++){
		if(!shell_safe(*p))safe=false;
		length+=(*p=='\''?4:1);
	}
	if(safe&&*value)return write_string(spec,value);
	if(length>SIZE_MAX-3){errno=ENOMEM;perror_msg(NULL);return -1;}
	if(!(quoted=malloc(length+3))){perror_msg(NULL);return -1;}
	at=quoted;*at++='\'';
	for(const char*p=value;*p;p++){
		if(*p=='\''){
			memcpy(at,"'\\''",4);at+=4;
		}else *at++=*p;
	}
	*at++='\'';*at=0;
	{
		int result=write_string(spec,quoted);
		free(quoted);
		return result;
	}
}

static int emit_conversion(
	const char*prefix,char conversion,const char*arg,bool*stop
){
	char spec[64];
	size_t length=strlen(prefix);
	bool valid=true;
	long long value;
	int result;
	if(length+4>=sizeof(spec)){report_error("format is too long");return 1;}
	if(conversion=='b'){
		if(strcmp(prefix,"%")){
			report_error("invalid conversion specification for %%b");return 1;
		}
		return emit_escaped_string(arg?:"",stop,false,true);
	}
	memcpy(spec,prefix,length);
	if(strchr("di",conversion)){
		spec[length++]='l';spec[length++]='l';spec[length++]=conversion;spec[length]=0;
		value=numeric_arg(arg?:"0",false,&valid);
		result=write_signed(spec,value);
	}else if(strchr("ouxX",conversion)){
		spec[length++]='l';spec[length++]='l';spec[length++]=conversion;spec[length]=0;
		value=numeric_arg(arg?:"0",true,&valid);
		result=write_unsigned(spec,(unsigned long long)value);
	}else if(conversion=='s'){
		spec[length++]=conversion;spec[length]=0;
		result=write_string(spec,arg?:"");
	}else if(conversion=='c'){
		spec[length++]=conversion;spec[length]=0;
		result=write_character(spec,arg&&*arg?(unsigned char)*arg:0);
	}else if(conversion=='q'){
		spec[length++]='s';spec[length]=0;
		result=write_quoted(spec,arg?:"");
	}else{
		report_error("invalid conversion specification '%%%c'",conversion);
		return 1;
	}
	if(result<0)return -1;
	return valid?0:1;
}

static int append_decimal(char*output,size_t size,size_t*length,long long value){
	int written=snprintf(output+*length,size-*length,"%lld",value);
	if(written<0||(size_t)written>=size-*length){
		report_error("format is too long");return -1;
	}
	*length+=(size_t)written;
	return 0;
}

static int print_format(
	const char*format,int argc,char**argv,int*used,bool*converted,bool*stop
){
	const char*p=format;
	int status=0;
	while(*p&&!*stop){
		char prefix[64];
		char conversion;
		int result,width_status=0;
		size_t length=0;
		if(*p=='\\'){
			result=emit_escape(&p,stop,true,true);
			if(result)return result;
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
		prefix[length++]='%';p++;
		while(is_flag(*p)){
			if(length+1>=sizeof(prefix)){report_error("format is too long");return 1;}
			prefix[length++]=*p++;
		}
		if(*p=='*'){
			bool valid=true;
			long long width=numeric_arg(*used<argc?argv[*used]:"0",false,&valid);
			if(*used<argc)(*used)++;
			if(!valid)width_status=1;
			if(width<0){
				if(!memchr(prefix,'-',length))prefix[length++]='-';
				if(width==LONG_LONG_MIN){report_error("field width is too large");return 1;}
				width=-width;
			}
			if(width>INT_MAX){report_error("field width is too large");return 1;}
			if(append_decimal(prefix,sizeof(prefix),&length,width)<0)return 1;
			p++;
		}else while(isdigit((unsigned char)*p)){
					if(length+1>=sizeof(prefix)){report_error("format is too long");return 1;}
			prefix[length++]=*p++;
		}
		if(*p=='.'){
			p++;
			if(*p=='*'){
				bool valid=true;
				long long precision=numeric_arg(*used<argc?argv[*used]:"0",false,&valid);
				if(*used<argc)(*used)++;
				if(!valid)width_status=1;
				if(precision>=0){
					prefix[length++]='.';
					if(precision>INT_MAX){report_error("precision is too large");return 1;}
					if(append_decimal(prefix,sizeof(prefix),&length,precision)<0)return 1;
				}
				p++;
			}else{
				prefix[length++]='.';
				while(isdigit((unsigned char)*p)){
			if(length+1>=sizeof(prefix)){report_error("format is too long");return 1;}
					prefix[length++]=*p++;
				}
			}
		}
		prefix[length]=0;
		conversion=*p;
		if(!conversion){report_error("missing format character");return 1;}
		p++;
		*converted=true;
		result=emit_conversion(prefix,conversion,*used<argc?argv[*used]:NULL,stop);
		if(result<0)return -1;
		status|=result|width_status;
		if(*used<argc)(*used)++;
	}
	return status;
}

int printf_main(int argc,char**argv){
	const char*format;
	int used=2,status=0,before;
	bool converted=false,stop=false;
	if(argc<2){report_error("usage: printf FORMAT [ARGUMENT]...");return 1;}
	if(argc==2&&!strcmp(argv[1],"--help"))
		return toolbox_print_help("printf")<0?1:0;
	if(!strcmp(argv[1],"--")){
		if(argc<3){report_error("missing format operand");return 1;}
		format=argv[2];used=3;
	}else format=argv[1];
	do{
		int result;
		before=used;
		converted=false;
		result=print_format(format,argc,argv,&used,&converted,&stop);
		if(result<0){
			(void)flush_output();
			return 1;
		}
		status|=result;
		if(stop||!converted||used==before)break;
	}while(used<argc);
	if(flush_output()<0)return 1;
	return status;
}
