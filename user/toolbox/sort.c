/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sort.h"
#include<getopt.h>

typedef struct record_list{
	sort_record*items;
	size_t count,capacity;
}record_list;

static int add_record(record_list*list,const char*data,size_t len){
	sort_record*record;
	if(list->count==list->capacity){
		size_t capacity=list->capacity?list->capacity*2:64;
		sort_record*items=realloc(list->items,capacity*sizeof(*items));
		if(!items){errno=ENOMEM;return -1;}
		list->items=items;
		list->capacity=capacity;
	}
	record=&list->items[list->count];
	if(!(record->data=malloc(len+1))){errno=ENOMEM;return -1;}
	memcpy(record->data,data,len);
	record->data[len]=0;
	record->len=len;
	list->count++;
	return 0;
}

static int read_records(record_list*list,const char*path,unsigned char delimiter){
	char*data;
	size_t len,start=0,at;
	data=read_all(path,&len);
	if(!data)return -1;
	for(at=0;at<len;at++)if((unsigned char)data[at]==delimiter){
		if(add_record(list,data+start,at-start)<0){free(data);return -1;}
		start=at+1;
	}
	if(start<len&&add_record(list,data+start,len-start)<0){free(data);return -1;}
	free(data);
	return 0;
}

static bool parse_position(const char**value,unsigned*field,unsigned*character){
	unsigned long long number=0;
	const char*p=*value;
	if(!isdigit((unsigned char)*p))return false;
	while(isdigit((unsigned char)*p)){
		number=number*10+(unsigned)(*p++-'0');
		if(number>~0U)return false;
	}
	if(!number)return false;
	*field=(unsigned)number;
	*character=0;
	if(*p=='.'){
		p++;number=0;
		if(!isdigit((unsigned char)*p))return false;
		while(isdigit((unsigned char)*p)){
			number=number*10+(unsigned)(*p++-'0');
			if(number>~0U)return false;
		}
		if(!number)return false;
		*character=(unsigned)number;
	}
	*value=p;
	return true;
}

static bool set_flag(unsigned*flags,char option){
	switch(option){
		case'b':*flags|=SORT_BLANKS;break;
		case'd':*flags|=SORT_DICTIONARY;break;
		case'f':*flags|=SORT_FOLD;break;
		case'i':*flags|=SORT_PRINTABLE;break;
		case'r':*flags|=SORT_REVERSE;break;
		case'n':*flags=(*flags&~SORT_MODE_MASK)|SORT_NUMERIC;break;
		case'g':*flags=(*flags&~SORT_MODE_MASK)|SORT_GENERAL;break;
		case'h':*flags=(*flags&~SORT_MODE_MASK)|SORT_HUMAN;break;
		case'M':*flags=(*flags&~SORT_MODE_MASK)|SORT_MONTH;break;
		case'V':*flags=(*flags&~SORT_MODE_MASK)|SORT_VERSION;break;
		default:return false;
	}
	return true;
}

static int parse_key(sort_options*options,const char*value){
	sort_key*key;
	if(options->key_count==SORT_KEY_MAX){error_msg("too many keys");return -1;}
	key=&options->keys[options->key_count];
	memset(key,0,sizeof(*key));
	if(!parse_position(&value,&key->start_field,&key->start_char))goto invalid;
	while(*value&&*value!=',')if(!set_flag(&key->flags,*value++))goto invalid;
	if(*value==','){
		value++;
		if(!parse_position(&value,&key->end_field,&key->end_char))goto invalid;
		while(*value)if(!set_flag(&key->flags,*value++))goto invalid;
	}
	if(*value)goto invalid;
	options->key_count++;
	return 0;
invalid:
	error_msg("invalid key '%s'",value);
	return -1;
}

static int parse_options(int argc,char**argv,sort_options*options,int*first){
	static const struct option long_options[]={
		{"check",optional_argument,NULL,'c'},
		{"dictionary-order",no_argument,NULL,'d'},
		{"field-separator",required_argument,NULL,'t'},
		{"general-numeric-sort",no_argument,NULL,'g'},
		{"help",no_argument,NULL,1},
		{"human-numeric-sort",no_argument,NULL,'h'},
		{"ignore-case",no_argument,NULL,'f'},
		{"ignore-leading-blanks",no_argument,NULL,'b'},
		{"ignore-nonprinting",no_argument,NULL,'i'},
		{"key",required_argument,NULL,'k'},
		{"month-sort",no_argument,NULL,'M'},
		{"numeric-sort",no_argument,NULL,'n'},
		{"output",required_argument,NULL,'o'},
		{"reverse",no_argument,NULL,'r'},
		{"stable",no_argument,NULL,'s'},
		{"unique",no_argument,NULL,'u'},
		{"version-sort",no_argument,NULL,'V'},
		{"zero-terminated",no_argument,NULL,'z'},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(
		argc,argv,"bCcdfghik:Mno:rst:uVz",long_options,NULL
	))!=-1){
		if(set_flag(&options->flags,(char)option))continue;
		switch(option){
			case'C':
				if(options->check==SORT_CHECK_DIAGNOSE){
					error_msg("options '-cC' are incompatible");return -1;
				}
				options->check=SORT_CHECK_QUIET;
				break;
			case'c':{
				unsigned mode=SORT_CHECK_DIAGNOSE;
				if(optarg){
					size_t length=strlen(optarg);
					if(length&&(!strncmp("quiet",optarg,length)||
					   !strncmp("silent",optarg,length)))mode=SORT_CHECK_QUIET;
					else if(length&&!strncmp("diagnose-first",optarg,length))
						mode=SORT_CHECK_DIAGNOSE;
					else{
						error_msg("invalid argument '%s' for '--check'",optarg);
						return -2;
					}
				}
				if(options->check&&options->check!=mode){
					error_msg("options '-cC' are incompatible");return -1;
				}
				options->check=mode;
				break;
			}
			case's':options->stable=true;break;
			case'u':options->unique=true;break;
			case'z':options->zero=true;break;
			case'o':options->output=optarg;break;
			case't':
				if(!optarg[0]||optarg[1]){
					error_msg("multi-character tab '%s'",optarg);return -1;
				}
				options->separator=(unsigned char)optarg[0];
				options->has_separator=true;break;
			case'k':if(parse_key(options,optarg)<0)return -1;break;
			case 1:return toolbox_print_help("sort")<0?-2:1;
			default:return -1;
		}
	}
	if(options->check&&options->output){
		error_msg("check mode is incompatible with output");return -1;
	}
	*first=optind;
	return 0;
}

static int merge_sort(record_list*list,const sort_options*options){
	sort_record*tmp;
	size_t width,start;
	if(list->count<2)return 0;
	if(!(tmp=malloc(list->count*sizeof(*tmp)))){errno=ENOMEM;return -1;}
	for(width=1;width<list->count;width*=2){
		for(start=0;start<list->count;start+=width*2){
			size_t a=start,b=MIN(start+width,list->count);
			size_t ae=b,be=MIN(start+width*2,list->count),out=start;
			while(a<ae&&b<be){
				int order=sort_record_compare(
					options,&list->items[a],&list->items[b],!options->unique
				);
				tmp[out++]=order<=0?list->items[a++]:list->items[b++];
			}
			while(a<ae)tmp[out++]=list->items[a++];
			while(b<be)tmp[out++]=list->items[b++];
		}
		memcpy(list->items,tmp,list->count*sizeof(*tmp));
		if(width>list->count/2)break;
	}
	free(tmp);
	return 0;
}

static void free_records(record_list*list){
	size_t i;
	for(i=0;i<list->count;i++)free(list->items[i].data);
	free(list->items);
}

static int check_records(
	const record_list*list,const sort_options*options,const char*path
){
	size_t i;
	for(i=1;i<list->count;i++){
		int order=sort_record_compare(options,&list->items[i-1],&list->items[i],true);
		if(order>0||(options->unique&&sort_record_compare(
			options,&list->items[i-1],&list->items[i],false
		)==0)){
			char message[64];
			int n;
			unsigned char delimiter=options->zero?0:'\n';
			if(options->check==SORT_CHECK_QUIET)return 1;
			n=(int)snprintf(
				message,sizeof(message),":%llu: disorder: ",
				(unsigned long long)i+1
			);
			if(full_write(2,applet_name,strlen(applet_name))<0||
			   full_write(2,": ",2)<0||
			   full_write(2,path?:"-",strlen(path?:"-"))<0||
			   full_write(2,message,(size_t)n)<0||
			   (list->items[i].len&&full_write(
				2,list->items[i].data,list->items[i].len
			   )<0)||full_write(2,&delimiter,1)<0)return -1;
			return 1;
		}
	}
	return 0;
}

static int write_records(const record_list*list,const sort_options*options){
	unsigned char delimiter=options->zero?0:'\n';
	int fd=1;
	size_t i;
	if(options->output){
		fd=open(options->output,O_WRONLY|O_CREAT|O_TRUNC,0666);
		if(fd<0)return -1;
	}
	for(i=0;i<list->count;i++){
		if(i&&options->unique&&sort_record_compare(
			options,&list->items[i-1],&list->items[i],false
		)==0)continue;
		if((list->items[i].len&&full_write(fd,list->items[i].data,list->items[i].len)<0)||
		   full_write(fd,&delimiter,1)<0)goto fail;
	}
	if(fd!=1&&close(fd)<0)return -1;
	return 0;
fail:
	if(fd!=1)close(fd);
	return -1;
}

int sort_main(int argc,char**argv){
	sort_options options={0};
	record_list records={0};
	unsigned char delimiter;
	int first,status=0,i;
	i=parse_options(argc,argv,&options,&first);
	if(i)return i==-2?1:i<0?2:0;
	if(options.check&&argc-first>1){
		error_msg("extra operand '%s' not allowed in check mode",argv[first+1]);
		return 2;
	}
	delimiter=options.zero?0:'\n';
	if(first==argc){
		if(read_records(&records,NULL,delimiter)<0){perror_msg(NULL);status=2;goto done;}
	}else for(i=first;i<argc;i++)if(read_records(&records,argv[i],delimiter)<0){
		perror_msg(argv[i]);status=2;goto done;
	}
	if(options.check){
		status=check_records(&records,&options,first<argc?argv[first]:NULL);
		if(status<0)status=2;
	}
	else if(merge_sort(&records,&options)<0||write_records(&records,&options)<0){
		perror_msg(options.output?:"standard output");status=2;
	}
done:
	free_records(&records);
	return status;
}
