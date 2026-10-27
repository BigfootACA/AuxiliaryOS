/* scanf conversions over an in-memory string. */
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdlib.h>
#include<stdio.h>
#include<ctype.h>
#include<limits.h>
#include<inttypes.h>

enum scan_length{
	SCAN_DEFAULT,SCAN_HH,SCAN_H,SCAN_L,SCAN_LL,SCAN_J,SCAN_Z,SCAN_T,SCAN_LD
};

static void assign_signed(va_list*arguments,enum scan_length length,long long value){
	switch(length){
	case SCAN_HH:*va_arg(*arguments,signed char*)=(signed char)value;break;
	case SCAN_H:*va_arg(*arguments,short*)=(short)value;break;
	case SCAN_L:*va_arg(*arguments,long*)=(long)value;break;
	case SCAN_LL:*va_arg(*arguments,long long*)=value;break;
	case SCAN_J:*va_arg(*arguments,intmax_t*)=(intmax_t)value;break;
	case SCAN_Z:*va_arg(*arguments,ssize_t*)=(ssize_t)value;break;
	case SCAN_T:*va_arg(*arguments,ptrdiff_t*)=(ptrdiff_t)value;break;
	default:*va_arg(*arguments,int*)=(int)value;break;
	}
}

static void assign_unsigned(
	va_list*arguments,enum scan_length length,unsigned long long value
){
	switch(length){
	case SCAN_HH:*va_arg(*arguments,unsigned char*)=(unsigned char)value;break;
	case SCAN_H:*va_arg(*arguments,unsigned short*)=(unsigned short)value;break;
	case SCAN_L:*va_arg(*arguments,unsigned long*)=(unsigned long)value;break;
	case SCAN_LL:*va_arg(*arguments,unsigned long long*)=value;break;
	case SCAN_J:*va_arg(*arguments,uintmax_t*)=(uintmax_t)value;break;
	case SCAN_Z:*va_arg(*arguments,size_t*)=(size_t)value;break;
	case SCAN_T:*va_arg(*arguments,uintptr_t*)=(uintptr_t)value;break;
	default:*va_arg(*arguments,unsigned*)=(unsigned)value;break;
	}
}

static char*bounded_number(const char*input,int width,const char**source){
	char*copy;
	size_t length=0;
	if(width==INT_MAX){*source=input;return NULL;}
	while(length<(size_t)width&&input[length])length++;
	if(!(copy=malloc(length+1)))return (char*)-1;
	for(size_t index=0;index<length;index++)copy[index]=input[index];
	copy[length]=0;
	*source=copy;
	return copy;
}

static int scan(
	const char*restrict text,const char*restrict format,va_list*arguments
){
	const char*input=text,*conversion_input,*end;
	int assigned=0,input_failure=0;
	if(!text||!format)return EOF;
	while(*format){
		int suppress=0,width=INT_MAX;
		enum scan_length length=SCAN_DEFAULT;
		char conversion;
		if(isspace((unsigned char)*format)){
			while(isspace((unsigned char)*format))format++;
			while(isspace((unsigned char)*input))input++;
			continue;
		}
		if(*format!='%'){
			if(*input!=*format)break;
			input++;format++;continue;
		}
		format++;
		if(*format=='%'){
			if(*input!='%')break;
			input++;format++;continue;
		}
		if(*format=='*'){suppress=1;format++;}
		if(isdigit((unsigned char)*format)){
			width=0;
			while(isdigit((unsigned char)*format)){
				if(width<INT_MAX/10)width=width*10+(*format-'0');
				else width=INT_MAX;
				format++;
			}
			if(width==0)break;
		}
		if(*format=='h'){
			format++;length=*format=='h'?(format++,SCAN_HH):SCAN_H;
		}else if(*format=='l'){
			format++;length=*format=='l'?(format++,SCAN_LL):SCAN_L;
		}else if(*format=='j'){format++;length=SCAN_J;
		}else if(*format=='z'){format++;length=SCAN_Z;
		}else if(*format=='t'){format++;length=SCAN_T;
		}else if(*format=='L'){format++;length=SCAN_LD;}
		conversion=*format++;
		if(!conversion)break;
		if(conversion!='c'&&conversion!='n')
			while(isspace((unsigned char)*input))input++;
		if(conversion=='n'){
			if(!suppress)assign_signed(arguments,length,(long long)(input-text));
			continue;
		}
		if(conversion=='c'){
			int count=width==INT_MAX?1:width;
			char*destination=suppress?NULL:va_arg(*arguments,char*);
			for(int index=0;index<count;index++){
				if(!*input){input_failure=1;break;}
				if(destination)destination[index]=*input;
				input++;
			}
			if(input_failure)break;
			if(!suppress)assigned++;
			continue;
		}
		if(conversion=='s'){
			int count=0;
			char*destination=suppress?NULL:va_arg(*arguments,char*);
			while(*input&&!isspace((unsigned char)*input)&&count<width){
				if(destination)destination[count]=*input;
				input++;count++;
			}
			if(!count){input_failure=! *input;break;}
			if(destination)destination[count]=0;
			if(!suppress)assigned++;
			continue;
		}
		if(conversion=='d'||conversion=='i'||conversion=='u'||
		   conversion=='o'||conversion=='x'||conversion=='X'){
			char*allocated;
			int base=conversion=='i'?0:(conversion=='o'?8:
				((conversion=='x'||conversion=='X')?16:10));
			allocated=bounded_number(input,width,&conversion_input);
			if(allocated==(char*)-1)return assigned?assigned:EOF;
			if(conversion=='d'||conversion=='i'){
				long long value=strtoll(conversion_input,(char**)&end,base);
				if(end==conversion_input){free(allocated);input_failure=! *input;break;}
				input+=(size_t)(end-conversion_input);
				if(!suppress){assign_signed(arguments,length,value);assigned++;}
			}else{
				unsigned long long value=strtoull(conversion_input,(char**)&end,base);
				if(end==conversion_input){free(allocated);input_failure=! *input;break;}
				input+=(size_t)(end-conversion_input);
				if(!suppress){assign_unsigned(arguments,length,value);assigned++;}
			}
			free(allocated);
			continue;
		}
		if(conversion=='a'||conversion=='A'||conversion=='e'||conversion=='E'||
		   conversion=='f'||conversion=='F'||conversion=='g'||conversion=='G'){
			char*allocated=bounded_number(input,width,&conversion_input);
			long double value;
			if(allocated==(char*)-1)return assigned?assigned:EOF;
			value=strtold(conversion_input,(char**)&end);
			if(end==conversion_input){free(allocated);input_failure=! *input;break;}
			input+=(size_t)(end-conversion_input);
			if(!suppress){
				if(length==SCAN_LD)*va_arg(*arguments,long double*)=value;
				else if(length==SCAN_L)*va_arg(*arguments,double*)=(double)value;
				else *va_arg(*arguments,float*)=(float)value;
				assigned++;
			}
			free(allocated);
			continue;
		}
		break;
	}
	return input_failure&&!assigned?EOF:assigned;
}

int vsscanf(const char*restrict text,const char*restrict format,va_list source){
	va_list arguments;
	int result;
	va_copy(arguments,source);
	result=scan(text,format,&arguments);
	va_end(arguments);
	return result;
}

int sscanf(const char*restrict text,const char*restrict format,...){
	va_list arguments;
	int result;
	va_start(arguments,format);
	result=vsscanf(text,format,arguments);
	va_end(arguments);
	return result;
}
