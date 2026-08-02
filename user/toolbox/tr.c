/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct byte_set{
	unsigned char*values;
	size_t count,capacity;
	bool member[256];
}byte_set;

static int append_byte(byte_set*set,unsigned value){
	if(value>255)return -1;
	if(set->count==set->capacity){
		size_t capacity=set->capacity?set->capacity*2:64;
		unsigned char*values;
		if(capacity<set->capacity){errno=ENOMEM;return -1;}
		values=realloc(set->values,capacity);
		if(!values){errno=ENOMEM;return -1;}
		set->values=values;
		set->capacity=capacity;
	}
	set->values[set->count++]=(unsigned char)value;
	set->member[value]=true;
	return 0;
}

static void free_set(byte_set*set){
	free(set->values);
	set->values=NULL;
	set->count=set->capacity=0;
}

static int escaped_byte(const char**at,unsigned*out){
	const char*p=*at;
	unsigned value=0;
	int digits=0;
	if(*p!='\\'){
		*out=(unsigned char)*p;
		*at=p+1;
		return 0;
	}
	p++;
	if(*p>='0'&&*p<='7'){
		while(digits<3&&*p>='0'&&*p<='7')value=value*8+(unsigned)(*p++-'0'),digits++;
		if(value>255)return -1;
		*out=value;*at=p;return 0;
	}
	if(!*p)return -1;
	switch(*p){
		case 'a':value='\a';break;
		case 'b':value='\b';break;
		case 'f':value='\f';break;
		case 'n':value='\n';break;
		case 'r':value='\r';break;
		case 't':value='\t';break;
		case 'v':value='\v';break;
		default:value=(unsigned char)*p;break;
	}
	*out=value;*at=p+1;return 0;
}

static bool class_byte(const char*name,unsigned char c){
	if(!strcmp(name,"alnum"))return isalnum(c);
	if(!strcmp(name,"alpha"))return isalpha(c);
	if(!strcmp(name,"blank"))return c==' '||c=='\t';
	if(!strcmp(name,"cntrl"))return iscntrl(c);
	if(!strcmp(name,"digit"))return isdigit(c);
	if(!strcmp(name,"graph"))return isgraph(c);
	if(!strcmp(name,"lower"))return islower(c);
	if(!strcmp(name,"print"))return isprint(c);
	if(!strcmp(name,"punct"))return ispunct(c);
	if(!strcmp(name,"space"))return isspace(c);
	if(!strcmp(name,"upper"))return isupper(c);
	if(!strcmp(name,"xdigit"))return isxdigit(c);
	return false;
}

static int append_class(byte_set*set,const char*start,size_t len){
	char name[16];
	unsigned i;
	size_t before=set->count;
	if(len==0||len>=sizeof(name))return -1;
	memcpy(name,start,len),name[len]=0;
	for(i=0;i<256;i++)if(class_byte(name,(unsigned char)i)&&append_byte(set,i)<0)return -1;
	if(set->count==before)return -1;
	return 0;
}

static int append_repeat(byte_set*set,unsigned value,size_t count){
	while(count--)if(append_byte(set,value)<0)return -1;
	return 0;
}

static int parse_set(const char*text,byte_set*set,size_t expand_to){
	const char*p=text;
	while(*p){
		unsigned first,last;
		const char*save;
		if(p[0]=='['&&p[1]==':'){
			const char*end=strstr(p+2,":]");
			if(!end||append_class(set,p+2,(size_t)(end-p-2))<0)return -1;
			p=end+2;continue;
		}
		if(p[0]=='['&&p[1]=='='){
			const char*end=strstr(p+2,"=]"),*value=p+2;
			if(!end||escaped_byte(&value,&first)<0||value!=end||
			   append_byte(set,first)<0)return -1;
			p=end+2;continue;
		}
		if(p[0]=='['){
			const char*value=p+1,*repeat;
			if(escaped_byte(&value,&first)==0&&*value=='*'){
				char*end;
				unsigned long long count;
				repeat=value+1;
				if(*repeat==']')count=expand_to>set->count?expand_to-set->count:0;
				else{
					errno=0;
					count=strtoull(repeat,&end,*repeat=='0'?8:10);
					if(errno||end==repeat||*end!=']'||count>(size_t)-1)return -1;
					if(!count)count=expand_to>set->count?expand_to-set->count:0;
					repeat=end;
				}
				if(append_repeat(set,first,(size_t)count)<0)return -1;
				p=repeat+1;continue;
			}
		}
		if(escaped_byte(&p,&first)<0)return -1;
		save=p;
		if(*p=='-'&&p[1]){
			p++;
			if(escaped_byte(&p,&last)<0||last<first)return -1;
			while(first<=last)if(append_byte(set,first++)<0)return -1;
		}else{
			p=save;
			if(append_byte(set,first)<0)return -1;
		}
	}
	return 0;
}

int tr_main(int argc,char**argv){
	byte_set first={0},second={0};
	bool complement=false,remove=false,squeeze=false,truncate=false;
	bool have_second=false,parsing=true;
	char*operands[2];
	size_t operand_count=0;
	unsigned char translate[256],last=0;
	bool squeeze_set[256]={0},have_last=false;
	char buf[1024],out[1024];
	int i,status=0;
	for(i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){
			if(operand_count==ARRAY_SIZE(operands)){
				error_msg("extra operand '%s'",arg);return 1;
			}
			operands[operand_count++]=arg;
			continue;
		}
		for(int j=1;arg[j];j++){
			if(arg[j]=='c'||arg[j]=='C')complement=true;
			else if(arg[j]=='d')remove=true;
			else if(arg[j]=='s')squeeze=true;
			else if(arg[j]=='t')truncate=true;
			else{error_msg("invalid option -- '%c'",arg[j]);return 1;}
		}
	}
	if(!operand_count){error_msg("missing operand");return 1;}
	if(parse_set(operands[0],&first,0)<0){error_msg("invalid character set");status=1;goto done;}
	if(operand_count>1){
		have_second=true;
		if(parse_set(operands[1],&second,first.count)<0){error_msg("invalid character set");status=1;goto done;}
	}
	if(have_second&&!second.count){error_msg("STRING2 cannot be empty");status=1;goto done;}
	if(!remove&&!squeeze&&!have_second){
		error_msg("missing operand after '%s'",argv[argc-1]);status=1;goto done;
	}
	if(remove&&squeeze&&!have_second){
		error_msg("missing operand after '%s'",argv[argc-1]);status=1;goto done;
	}
	for(i=0;i<256;i++)translate[i]=(unsigned char)i;
	if(!remove&&second.count){
		size_t pos=0;
		if(complement){
			for(i=0;i<256;i++)if(!first.member[i]){
				if(truncate&&pos>=second.count)break;
				translate[i]=second.values[MIN(pos,second.count-1)];
				pos++;
			}
		}else for(pos=0;pos<first.count&&(!truncate||pos<second.count);pos++)
			translate[first.values[pos]]=second.values[MIN(pos,second.count-1)];
	}
	if(squeeze){
		byte_set*set=second.count?&second:&first;
		for(i=0;i<256;i++)squeeze_set[i]=
			!second.count&&complement?!set->member[i]:set->member[i];
	}
	for(;;){
		ssize_t n=read(0,buf,sizeof(buf));
		size_t used=0,k;
		if(n<0&&errno==EINTR)continue;
		if(n<0){perror_msg(NULL);status=1;break;}
		if(n==0)break;
		for(k=0;k<(size_t)n;k++){
			unsigned char in=(unsigned char)buf[k],value;
			if(remove&&(complement?!first.member[in]:first.member[in]))continue;
			value=translate[in];
			if(squeeze&&have_last&&value==last&&squeeze_set[value])continue;
			out[used++]=(char)value,last=value,have_last=true;
		}
		if(used&&full_write(1,out,used)<0){perror_msg(NULL);status=1;break;}
	}
done:
	free_set(&first);
	free_set(&second);
	return status;
}
