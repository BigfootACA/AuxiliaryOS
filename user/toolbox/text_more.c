/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

typedef struct tab_stops{
	unsigned values[64];
	size_t count;
	unsigned repeat;
}tab_stops;

static bool tab_stops_parse(const char*text,tab_stops*stops){
	char*copy,*save=NULL,*item;
	unsigned previous=0;
	if(!text||!(copy=strdup(text)))return false;
	for(item=strtok_r(copy,", ",&save);item;item=strtok_r(NULL,", ",&save)){
		unsigned long long value;
		bool repeat=*item=='/'||*item=='+';
		if(repeat)item++;
		if(!*item||!parse_ull(item,&value,10)||!value||value>UINT_MAX){
			free(copy);return false;
		}
		if(repeat){stops->repeat=(unsigned)value;continue;}
		if(stops->count>=ARRAY_SIZE(stops->values)||value<=previous){
			free(copy);return false;
		}
		stops->values[stops->count++]=(unsigned)value;
		previous=(unsigned)value;
	}
	free(copy);
	if(!stops->count&&!stops->repeat)stops->repeat=8;
	return true;
}

static unsigned next_tab_stop(const tab_stops*stops,unsigned column){
	for(size_t i=0;i<stops->count;i++)if(stops->values[i]>column)return stops->values[i];
	if(stops->repeat){
		unsigned base=stops->count?stops->values[stops->count-1]:0;
		if(column<base)return base;
		return base+((column-base)/stops->repeat+1)*stops->repeat;
	}
	return column+1;
}

static int expand_fd(int fd,const tab_stops*stops,bool initial){
	unsigned char input[2048];
	unsigned column=0;
	bool leading=true;
	for(;;){
		ssize_t got=read(fd,input,sizeof(input));
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got)return 0;
		for(ssize_t i=0;i<got;i++){
			unsigned char byte=input[i];
			if(byte=='\t'&&(!initial||leading)){
				unsigned stop=next_tab_stop(stops,column),spaces=stop-column;
				while(spaces--)if(full_write(1," ",1)<0)return -1;
				column=stop;
			}else{
				if(full_write(1,&byte,1)<0)return -1;
				if(byte=='\n'||byte=='\r')column=0,leading=true;
				else if(byte=='\b'){if(column)column--;}
				else{column++;if(byte!=' '&&byte!='\t')leading=false;}
			}
		}
	}
}

int expand_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,1},
		{"initial",no_argument,NULL,'i'},
		{"tabs",required_argument,NULL,'t'},
		{NULL,0,NULL,0},
	};
	tab_stops stops={.repeat=8};
	bool initial=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"it:",long_options,NULL))!=-1)switch(option){
		case 'i':initial=true;break;
		case 't':
			memset(&stops,0,sizeof(stops));
			if(!tab_stops_parse(optarg,&stops)){error_msg("invalid tab size '%s'",optarg);return 1;}
			break;
		case 1:return toolbox_print_help("expand")<0?1:0;
		default:return 1;
	}
	if(optind==argc)return expand_fd(STDIN_FILENO,&stops,initial)<0?(perror_msg(NULL),1):0;
	for(;optind<argc;optind++){
		int fd=!strcmp(argv[optind],"-")?STDIN_FILENO:open(argv[optind],O_RDONLY);
		if(fd<0){perror_msg(argv[optind]);status=1;continue;}
		if(expand_fd(fd,&stops,initial)<0){perror_msg(argv[optind]);status=1;}
		if(fd!=STDIN_FILENO&&close(fd)<0){perror_msg(argv[optind]);status=1;}
	}
	return status;
}

static int emit_blanks(unsigned start,unsigned end,const tab_stops*stops){
	while(start<end){
		unsigned next=next_tab_stop(stops,start);
		if(next<=end&&next-start>1){
			if(full_write(1,"\t",1)<0)return -1;
			start=next;
		}else{
			if(full_write(1," ",1)<0)return -1;
			start++;
		}
	}
	return 0;
}

static int unexpand_fd(int fd,const tab_stops*stops,bool all){
	unsigned char input[2048];
	unsigned column=0,blank_start=0;
	bool blanks=false,leading=true;
	for(;;){
		ssize_t got=read(fd,input,sizeof(input));
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got)break;
		for(ssize_t i=0;i<got;i++){
			unsigned char byte=input[i];
			if((byte==' '||byte=='\t')&&(all||leading)){
				if(!blanks)blank_start=column,blanks=true;
				column=byte==' '?column+1:next_tab_stop(stops,column);
				continue;
			}
			if(blanks&&emit_blanks(blank_start,column,stops)<0)return -1;
			blanks=false;
			if(full_write(1,&byte,1)<0)return -1;
			if(byte=='\n'||byte=='\r')column=0,leading=true;
			else{column++;leading=false;}
		}
	}
	return !blanks||emit_blanks(blank_start,column,stops)==0?0:-1;
}

int unexpand_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},
		{"first-only",no_argument,NULL,2},
		{"help",no_argument,NULL,1},
		{"tabs",required_argument,NULL,'t'},
		{NULL,0,NULL,0},
	};
	tab_stops stops={.repeat=8};
	bool all=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"at:",long_options,NULL))!=-1)switch(option){
		case 'a':all=true;break;
		case 't':
			memset(&stops,0,sizeof(stops));
			if(!tab_stops_parse(optarg,&stops)){error_msg("invalid tab size '%s'",optarg);return 1;}
			break;
		case 1:return toolbox_print_help("unexpand")<0?1:0;
		case 2:all=false;break;
		default:return 1;
	}
	if(optind==argc)return unexpand_fd(STDIN_FILENO,&stops,all)<0?(perror_msg(NULL),1):0;
	for(;optind<argc;optind++){
		int fd=!strcmp(argv[optind],"-")?STDIN_FILENO:open(argv[optind],O_RDONLY);
		if(fd<0){perror_msg(argv[optind]);status=1;continue;}
		if(unexpand_fd(fd,&stops,all)<0){perror_msg(argv[optind]);status=1;}
		if(fd!=STDIN_FILENO&&close(fd)<0){perror_msg(argv[optind]);status=1;}
	}
	return status;
}

typedef struct line_list{
	char**lines;
	size_t count,capacity;
}line_list;

typedef struct text_input_buffer{
	char*data;
	size_t length,capacity;
}text_input_buffer;

static int text_read_fd(int fd,text_input_buffer*buffer){
	for(;;){
		ssize_t got;
		if(buffer->capacity-buffer->length<2048){
			size_t capacity=buffer->capacity?buffer->capacity*2:4096;
			char*data=realloc(buffer->data,capacity+1);
			if(!data)return -1;
			buffer->data=data,buffer->capacity=capacity;
		}
		got=read(fd,buffer->data+buffer->length,buffer->capacity-buffer->length);
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got){buffer->data[buffer->length]=0;return 0;}
		buffer->length+=(size_t)got;
	}
}

static int line_list_add(line_list*list,const char*start,size_t length){
	char*line;
	if(list->count==list->capacity){
		size_t capacity=list->capacity?list->capacity*2:32;
		char**lines=realloc(list->lines,capacity*sizeof(*lines));
		if(!lines)return -1;
		list->lines=lines,list->capacity=capacity;
	}
	if(!(line=malloc(length+1)))return -1;
	memcpy(line,start,length),line[length]=0;
	list->lines[list->count++]=line;
	return 0;
}

static void line_list_free(line_list*list){
	for(size_t i=0;i<list->count;i++)free(list->lines[i]);
	free(list->lines);
}

static int read_lines(const char*path,char separator,line_list*list){
	char*data;
	size_t length;
	const char*start,*end;
	if(!strcmp(path,"-")){
		text_input_buffer buffer={0};
		if(text_read_fd(STDIN_FILENO,&buffer)<0)return -1;
		data=buffer.data,length=buffer.length;
	}else if(!(data=read_all(path,&length)))return -1;
	start=data;
	for(size_t at=0;at<=length;at++)if(at==length||data[at]==separator){
		end=data+at;
		if(end>start&&end[-1]=='\r'&&separator=='\n')end--;
		if(at<length||end>start)if(line_list_add(list,start,(size_t)(end-start))<0){
			free(data);return -1;
		}
		start=data+at+1;
	}
	free(data);return 0;
}

static char*join_field(char*line,unsigned field,char delimiter){
	char*at=line;
	unsigned current=1;
	if(delimiter){
		while(current<field){if(!(at=strchr(at,delimiter)))return (char*)"";at++,current++;}
		return at;
	}
	while(*at&&isspace((unsigned char)*at))at++;
	while(current<field){
		while(*at&&!isspace((unsigned char)*at))at++;
		while(*at&&isspace((unsigned char)*at))at++;
		if(!*at)return (char*)"";
		current++;
	}
	return at;
}

static size_t join_field_length(const char*field,char delimiter){
	const char*end=field;
	if(delimiter)while(*end&&*end!=delimiter)end++;
	else while(*end&&!isspace((unsigned char)*end))end++;
	return (size_t)(end-field);
}

static int compare_join_fields(char*a,char*b,unsigned field1,unsigned field2,
	char delimiter,bool ignore_case){
	char*fa=join_field(a,field1,delimiter),*fb=join_field(b,field2,delimiter);
	size_t la=join_field_length(fa,delimiter),lb=join_field_length(fb,delimiter),common=MIN(la,lb);
	int result=ignore_case?strncasecmp(fa,fb,common):strncmp(fa,fb,common);
	return result?:la<lb?-1:la>lb?1:0;
}

static int print_remaining_fields(const char*line,unsigned skip,char delimiter,
	char output_separator){
	unsigned current=1;
	const char*at=line;
	while(*at){
		const char*field,*end;
		if(!delimiter)while(*at&&isspace((unsigned char)*at))at++;
		field=at;
		if(delimiter)while(*at&&*at!=delimiter)at++;
		else while(*at&&!isspace((unsigned char)*at))at++;
		end=at;
		if(current!=skip){
			if(full_write(1,&output_separator,1)<0||
			   full_write(1,field,(size_t)(end-field))<0)return -1;
		}
		if(*at)at++;
		current++;
	}
	return 0;
}

static int print_joined(char*left,char*right,unsigned field1,unsigned field2,
	char delimiter,char record_separator){
	char*key=left?join_field(left,field1,delimiter):join_field(right,field2,delimiter);
	size_t key_length=join_field_length(key,delimiter);
	char output_separator=delimiter?:' ';
	if(full_write(1,key,key_length)<0||
	   (left&&print_remaining_fields(left,field1,delimiter,output_separator)<0)||
	   (right&&print_remaining_fields(right,field2,delimiter,output_separator)<0)||
	   full_write(1,&record_separator,1)<0)return -1;
	return 0;
}

int join_main(int argc,char**argv){
	static const struct option long_options[]={
		{"header",no_argument,NULL,'H'},
		{"help",no_argument,NULL,1},
		{"ignore-case",no_argument,NULL,'i'},
		{"zero-terminated",no_argument,NULL,'z'},
		{NULL,0,NULL,0},
	};
	line_list left={0},right={0};
	unsigned field1=1,field2=1;
	bool ignore_case=false,show_unpaired1=false,show_unpaired2=false,only_unpaired=false;
	char delimiter=0,record_separator='\n';
	int option,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"1:2:a:ij:t:v:zH",long_options,NULL))!=-1)switch(option){
		case '1':field1=(unsigned)strtoul(optarg,NULL,10);if(!field1)return 1;break;
		case '2':field2=(unsigned)strtoul(optarg,NULL,10);if(!field2)return 1;break;
		case 'a':
			if(!strcmp(optarg,"1"))show_unpaired1=true;
			else if(!strcmp(optarg,"2"))show_unpaired2=true;
			else{error_msg("invalid file number '%s'",optarg);return 1;}
			break;
		case 'i':ignore_case=true;break;
		case 'j':field1=field2=(unsigned)strtoul(optarg,NULL,10);if(!field1)return 1;break;
		case 't':if(strlen(optarg)>1){error_msg("multi-character tab '%s'",optarg);return 1;}delimiter=*optarg;break;
		case 'v':
			only_unpaired=true;
			if(!strcmp(optarg,"1"))show_unpaired1=true;
			else if(!strcmp(optarg,"2"))show_unpaired2=true;
			else{error_msg("invalid file number '%s'",optarg);return 1;}
			break;
		case 'z':record_separator='\0';break;
		case 'H':break;
		case 1:return toolbox_print_help("join")<0?1:0;
		default:return 1;
	}
	if(argc-optind!=2){error_msg("missing operand");return 1;}
	if(!strcmp(argv[optind],"-")&&!strcmp(argv[optind+1],"-")){
		error_msg("both files cannot be standard input");return 1;
	}
	if(read_lines(argv[optind],record_separator,&left)<0){perror_msg(argv[optind]);goto out;}
	if(read_lines(argv[optind+1],record_separator,&right)<0){perror_msg(argv[optind+1]);goto out;}
	{
		size_t a=0,b=0;
		while(a<left.count||b<right.count){
			int comparison=a==left.count?1:b==right.count?-1:
				compare_join_fields(left.lines[a],right.lines[b],field1,field2,delimiter,ignore_case);
			if(comparison<0){
				if(show_unpaired1&&print_joined(left.lines[a],NULL,field1,field2,delimiter,record_separator)<0)goto io_error;
				a++;continue;
			}
			if(comparison>0){
				if(show_unpaired2&&print_joined(NULL,right.lines[b],field1,field2,delimiter,record_separator)<0)goto io_error;
				b++;continue;
			}
			{
				size_t ae=a+1,be=b+1;
				while(ae<left.count&&!compare_join_fields(left.lines[a],left.lines[ae],field1,field1,delimiter,ignore_case))ae++;
				while(be<right.count&&!compare_join_fields(right.lines[b],right.lines[be],field2,field2,delimiter,ignore_case))be++;
				if(!only_unpaired)for(size_t x=a;x<ae;x++)for(size_t y=b;y<be;y++)
					if(print_joined(left.lines[x],right.lines[y],field1,field2,delimiter,record_separator)<0)goto io_error;
				a=ae,b=be;
			}
		}
	}
	status=0;goto out;
	io_error:perror_msg(NULL);
	out:
	line_list_free(&left),line_list_free(&right);
	return status;
}

typedef enum split_mode{SPLIT_LINES,SPLIT_BYTES}split_mode;

static bool split_size(const char*text,uint64_t*out){
	char*end;
	uint64_t value,multiplier=1;
	if(!text||!*text||*text<'0'||*text>'9')return false;
	value=strtoull(text,&end,10);
	if(*end){
		switch(*end++){case 'K':case 'k':multiplier=1024;break;case 'M':multiplier=1024*1024;break;
		case 'G':multiplier=UINT64_C(1024)*1024*1024;break;default:return false;}
		if(*end=='B')end++;
		if(*end)return false;
	}
	if(!value||value>UINT64_MAX/multiplier)return false;
	*out=value*multiplier;return true;
}

static int suffix_name(char*out,size_t size,const char*prefix,uint64_t index,
	unsigned length,unsigned base,const char*extra){
	char suffix[64];
	size_t prefix_length=strlen(prefix),extra_length=strlen(extra);
	if(!length||length>=sizeof(suffix)||prefix_length+length+extra_length+1>size){errno=ENAMETOOLONG;return -1;}
	for(unsigned i=0;i<length;i++){
		unsigned digit=(unsigned)(index%base);
		if(base==26)suffix[length-i-1]=(char)('a'+digit);
		else suffix[length-i-1]=(char)(digit<10?'0'+digit:'a'+digit-10);
		index/=base;
	}
	if(index){errno=EOVERFLOW;return -1;}
	memcpy(out,prefix,prefix_length),memcpy(out+prefix_length,suffix,length);
	memcpy(out+prefix_length+length,extra,extra_length+1);
	return 0;
}

int split_main(int argc,char**argv){
	static const struct option long_options[]={
		{"additional-suffix",required_argument,NULL,'S'},
		{"bytes",required_argument,NULL,'b'},
		{"help",no_argument,NULL,1},
		{"lines",required_argument,NULL,'l'},
		{"numeric-suffixes",no_argument,NULL,'d'},
		{"suffix-length",required_argument,NULL,'a'},
		{"verbose",no_argument,NULL,'v'},
		{"hex-suffixes",no_argument,NULL,'x'},
		{NULL,0,NULL,0},
	};
	split_mode mode=SPLIT_LINES;
	uint64_t limit=1000,index=0,used=0;
	unsigned suffix_length=2,base=26;
	const char*extra="",*input="-",*prefix="x";
	bool verbose=false;
	char*out_name=NULL,*buffer=NULL;
	int option,input_fd=-1,output_fd=-1,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"a:b:dl:xS:v",long_options,NULL))!=-1)switch(option){
		case 'a':suffix_length=(unsigned)strtoul(optarg,NULL,10);if(!suffix_length||suffix_length>32)return 1;break;
		case 'b':if(!split_size(optarg,&limit))return 1;mode=SPLIT_BYTES;break;
		case 'd':base=10;break;
		case 'l':if(!split_size(optarg,&limit))return 1;mode=SPLIT_LINES;break;
		case 'x':base=16;break;
		case 'S':extra=optarg;break;
		case 'v':verbose=true;break;
		case 1:return toolbox_print_help("split")<0?1:0;
		default:return 1;
	}
	if(argc-optind>2){error_msg("extra operand '%s'",argv[optind+2]);return 1;}
	if(optind<argc)input=argv[optind++];
	if(optind<argc)prefix=argv[optind];
	if(!(out_name=malloc(4096))||!(buffer=malloc(2048))){perror_msg(NULL);goto out;}
	input_fd=!strcmp(input,"-")?STDIN_FILENO:open(input,O_RDONLY);
	if(input_fd<0){perror_msg(input);goto out;}
	for(;;){
		ssize_t got=read(input_fd,buffer,2048);
		if(got<0&&errno==EINTR)continue;
		if(got<0){perror_msg(input);goto out;}
		if(!got)break;
		for(ssize_t at=0;at<got;){
			ssize_t take=got-at;
			if(output_fd<0){
				if(suffix_name(out_name,4096,prefix,index++,suffix_length,base,extra)<0){perror_msg(prefix);goto out;}
				if((output_fd=open(out_name,O_WRONLY|O_CREAT|O_TRUNC,0666))<0){perror_msg(out_name);goto out;}
				if(verbose){
					char*message;
					int length=asprintf(&message,"creating file '%s'\n",out_name);
					if(length<0||full_write(STDERR_FILENO,message,(size_t)length)<0){free(message);goto out;}
					free(message);
				}
			}
			if(mode==SPLIT_BYTES&&take>(ssize_t)(limit-used))take=(ssize_t)(limit-used);
			else if(mode==SPLIT_LINES){
				uint64_t lines=0;
				for(ssize_t i=0;i<take;i++)if(buffer[at+i]=='\n'&&++lines==limit-used){take=i+1;break;}
			}
			if(full_write(output_fd,buffer+at,(size_t)take)<0){perror_msg(out_name);goto out;}
			if(mode==SPLIT_BYTES)used+=(uint64_t)take;
			else for(ssize_t i=0;i<take;i++)if(buffer[at+i]=='\n')used++;
			at+=take;
			if(used>=limit){if(close(output_fd)<0){perror_msg(out_name);goto out;}output_fd=-1;used=0;}
		}
	}
	if(output_fd>=0&&close(output_fd)<0){output_fd=-1;perror_msg(out_name);goto out;}
	output_fd=-1;status=0;
	out:
	if(output_fd>=0)close(output_fd);
	if(input_fd>=0&&input_fd!=STDIN_FILENO)close(input_fd);
	free(out_name),free(buffer);
	return status;
}
