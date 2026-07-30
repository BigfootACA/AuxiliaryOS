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

static int parse_set(const char*text,byte_set*set){
	const char*p=text;
	while(*p){
		unsigned first,last;
		const char*save;
		if(p[0]=='['&&p[1]==':'){
			const char*end=strstr(p+2,":]");
			if(!end||append_class(set,p+2,(size_t)(end-p-2))<0)return -1;
			p=end+2;continue;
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
	bool complement=false,remove=false,squeeze=false,have_second=false;
	unsigned char translate[256],last=0;
	bool squeeze_set[256]={0},have_last=false;
	char buf[1024],out[1024];
	int i=1,j,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='c'||argv[i][j]=='C')complement=true;
			else if(argv[i][j]=='d')remove=true;
			else if(argv[i][j]=='s')squeeze=true;
			else{error_msg("invalid option -- '%c'",argv[i][j]);return 1;}
		}
		i++;
	}
	if(i>=argc){error_msg("missing operand");return 1;}
	if(parse_set(argv[i++],&first)<0){error_msg("invalid character set");status=1;goto done;}
	if(i<argc){
		have_second=true;
		if(parse_set(argv[i++],&second)<0){error_msg("invalid character set");status=1;goto done;}
	}
	if(i<argc){error_msg("extra operand '%s'",argv[i]);status=1;goto done;}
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
				translate[i]=second.values[MIN(pos,second.count-1)];
				pos++;
			}
		}else for(pos=0;pos<first.count;pos++)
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
