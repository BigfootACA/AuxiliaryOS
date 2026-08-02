/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

typedef struct size_spec{
	char modifier;
	uint64_t amount;
}size_spec;

static bool parse_size(const char*text,size_spec*out){
	static const char prefixes[]="KMGTPEZYRQ";
	uint64_t value,multiplier=1,unit=1024;
	unsigned power=0;
	char*end;
	const char*prefix;
	char modifier=0;
	if(!text||!*text)return false;
	if(strchr("+-<>/%",*text))modifier=*text++;
	if(!*text||*text<'0'||*text>'9')return false;
	errno=0;
	value=strtoull(text,&end,10);
	if(errno||end==text)return false;
	if(*end){
		char name=*end++;
		if(name=='k')name='K';
		if(!(prefix=strchr(prefixes,name)))return false;
		power=(unsigned)(prefix-prefixes)+1;
		if(!strcmp(end,"B"))unit=1000,end++;
		else if(!strcmp(end,"iB"))end+=2;
		if(*end)return false;
		if(!value)multiplier=0;
		else while(power--){
			if(multiplier>UINT64_MAX/unit)return false;
			multiplier*=unit;
		}
	}
	if(multiplier&&value>UINT64_MAX/multiplier)return false;
	out->modifier=modifier;
	out->amount=value*multiplier;
	return true;
}

static bool scaled_amount(uint64_t amount,uint64_t scale,uint64_t*out){
	if(scale&&amount>UINT64_MAX/scale)return false;
	*out=amount*scale;
	return true;
}

static bool final_size(uint64_t base,uint64_t amount,char modifier,off_t*out){
	uint64_t result;
	switch(modifier){
		case '+':if(amount>INT64_MAX-base)return false;result=base+amount;break;
		case '-':result=amount>base?0:base-amount;break;
		case '<':result=MIN(base,amount);break;
		case '>':result=MAX(base,amount);break;
		case '/':if(!amount)return false;result=base-base%amount;break;
		case '%':
			if(!amount)return false;
			if(base%amount&&amount-base%amount>INT64_MAX-base)return false;
			result=base+(base%amount?amount-base%amount:0);
			break;
		default:result=amount;break;
	}
	if(result>INT64_MAX)return false;
	*out=(off_t)result;
	return true;
}

int truncate_main(int argc,char**argv){
	const char*size_text=NULL,*reference=NULL;
	size_spec spec={0};
	struct stat reference_stat;
	bool no_create=false,io_blocks=false,have_size=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"cor:s:",NULL,NULL))!=-1)switch(option){
		case 'c':no_create=true;break;
		case 'o':io_blocks=true;break;
		case 'r':reference=optarg;break;
		case 's':size_text=optarg;have_size=true;break;
		default:return 1;
	}
	if(!have_size&&!reference){
		error_msg("you must specify a size");
		return 1;
	}
	if(have_size&&!parse_size(size_text,&spec)){
		error_msg("invalid number '%s'",size_text);
		return 1;
	}
	if(reference&&stat(reference,&reference_stat)<0){perror_msg(reference);return 1;}
	if(optind==argc){
		error_msg("missing file operand");
		return 1;
	}
	for(;optind<argc;optind++){
		struct stat st;
		uint64_t base,amount=spec.amount,scale=1;
		off_t size;
		int fd=open(argv[optind],O_WRONLY|(no_create?0:O_CREAT),0666);
		if(fd<0){
			if(no_create&&errno==ENOENT)continue;
			perror_msg(argv[optind]);
			status=1;
			continue;
		}
		if(fstat(fd,&st)<0){perror_msg(argv[optind]);close(fd);status=1;continue;}
		base=reference?(uint64_t)reference_stat.st_size:(uint64_t)st.st_size;
		if(io_blocks&&have_size)scale=(uint64_t)(st.st_blksize>0?st.st_blksize:512);
		if((have_size&&!scaled_amount(spec.amount,scale,&amount))||
		   !final_size(base,have_size?amount:base,have_size?spec.modifier:0,&size)){
			error_msg("size is too large for '%s'",argv[optind]);close(fd);status=1;continue;
		}
		if(ftruncate(fd,size)<0){
			int saved=errno;
			close(fd);
			errno=saved;
			perror_msg(argv[optind]);
			status=1;
		}else if(close(fd)<0){
			perror_msg(argv[optind]);
			status=1;
		}
	}
	return status;
}
