/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>
#include<regex.h>

typedef enum nl_number_format{
	NL_FORMAT_LEFT,
	NL_FORMAT_RIGHT,
	NL_FORMAT_ZERO,
}nl_number_format;

typedef struct nl_style{
	char kind;
	regex_t expression;
	bool compiled;
}nl_style;

typedef enum nl_section{
	NL_SECTION_HEADER,
	NL_SECTION_BODY,
	NL_SECTION_FOOTER,
}nl_section;

typedef struct nl_options{
	nl_style header,body,footer;
	long long number,first,increment;
	size_t width,join_blank,blank_count;
	const char*separator,*delimiter;
	char short_delimiter[3];
	size_t delimiter_length;
	nl_number_format format;
	nl_section section;
	bool no_renumber;
	bool increment_pending;
}nl_options;

static int nl_signed(const char*value,long long*out){
	long long number;
	if(!value||!parse_ll(value,&number)){
		error_msg("invalid number '%s'",value?:"");return -1;
	}
	*out=number;return 0;
}

static int nl_unsigned(const char*value,size_t*out,bool nonzero){
	unsigned long long number;
	if(!value||!parse_ull(value,&number,10)||number>(unsigned long long)SIZE_MAX||
	   (nonzero&&!number)){
		error_msg("invalid number '%s'",value?:"");return -1;
	}
	*out=(size_t)number;return 0;
}

static int set_style(nl_style*style,const char*value){
	regex_t expression;
	if(!value||!*value){error_msg("invalid line numbering style '%s'",value?:"");return -1;}
	if(value[0]=='p'){
		int result=regcomp(&expression,value+1,REG_NOSUB);
		if(result){error_msg("invalid regular expression '%s'",value+1);return -1;}
	}else if(value[1]||!strchr("atn",value[0])){
		error_msg("invalid line numbering style '%s'",value);return -1;
	}
	if(style->compiled)regfree(&style->expression);
	style->kind=value[0];
	style->compiled=value[0]=='p';
	if(style->compiled)style->expression=expression;
	return 0;
}

static int parse_nl(int argc,char**argv,int*at,nl_options*o){
	static const struct option long_options[]={
		{"body-numbering",required_argument,NULL,'b'},
		{"section-delimiter",required_argument,NULL,'d'},
		{"footer-numbering",required_argument,NULL,'f'},
		{"header-numbering",required_argument,NULL,'h'},
		{"line-increment",required_argument,NULL,'i'},
		{"join-blank-lines",required_argument,NULL,'l'},
		{"number-format",required_argument,NULL,'n'},
		{"no-renumber",no_argument,NULL,'p'},
		{"number-separator",required_argument,NULL,'s'},
		{"starting-line-number",required_argument,NULL,'v'},
		{"number-width",required_argument,NULL,'w'},
		{"help",no_argument,NULL,256},{"version",no_argument,NULL,257},{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"b:d:f:h:i:l:n:ps:v:w:",long_options,NULL))!=-1)
		switch(option){
			case 'b':if(set_style(&o->body,optarg)<0)return -1;break;
			case 'd':
				if(optarg[0]&&!optarg[1]){
					o->short_delimiter[0]=optarg[0];o->short_delimiter[1]=':';
					o->short_delimiter[2]=0;o->delimiter=o->short_delimiter;
				}else o->delimiter=optarg;
				o->delimiter_length=strlen(o->delimiter);break;
			case 'f':if(set_style(&o->footer,optarg)<0)return -1;break;
			case 'h':if(set_style(&o->header,optarg)<0)return -1;break;
			case 'i':if(nl_signed(optarg,&o->increment)<0)return -1;break;
			case 'l':if(nl_unsigned(optarg,&o->join_blank,false)<0)return -1;break;
			case 'n':
				if(!strcmp(optarg,"ln"))o->format=NL_FORMAT_LEFT;
				else if(!strcmp(optarg,"rn"))o->format=NL_FORMAT_RIGHT;
				else if(!strcmp(optarg,"rz"))o->format=NL_FORMAT_ZERO;
				else{error_msg("invalid line number format '%s'",optarg);return -1;}
				break;
			case 'p':o->no_renumber=true;break;
			case 's':o->separator=optarg;break;
			case 'v':if(nl_signed(optarg,&o->first)<0)return -1;o->number=o->first;break;
			case 'w':if(nl_unsigned(optarg,&o->width,true)<0)return -1;break;
			case 256:return toolbox_print_help("nl")==0?1:-1;
			case 257:return toolbox_print_version("nl")==0?1:-1;
			default:return -1;
		}
	*at=optind;return 0;
}

static int nl_prefix(const nl_options*o,bool numbered){
	char number[64];
	int length;
	size_t padding;
	if(numbered){
		const char*digits;
		bool negative;
		length=snprintf(number,sizeof(number),"%lld",o->number);
		if(length<0||(size_t)length>=sizeof(number))return -1;
		padding=o->width>(size_t)length?o->width-(size_t)length:0;
		negative=number[0]=='-';
		digits=o->format==NL_FORMAT_ZERO&&negative?number+1:number;
		if(o->format==NL_FORMAT_ZERO){
			if(negative&&full_write(1,"-",1)<0)return -1;
			while(padding--)if(full_write(1,"0",1)<0)return -1;
		}else if(o->format==NL_FORMAT_RIGHT){
			while(padding--)if(full_write(1," ",1)<0)return -1;
		}
		if(full_write(1,digits,strlen(digits))<0)return -1;
		if(o->format==NL_FORMAT_LEFT)while(padding--)if(full_write(1," ",1)<0)return -1;
		return full_write(1,o->separator,strlen(o->separator));
	}
	padding=o->width+strlen(o->separator);
	while(padding--)if(full_write(1," ",1)<0)return -1;
	return 0;
}

static nl_style*current_style(nl_options*o){
	if(o->section==NL_SECTION_HEADER)return &o->header;
	if(o->section==NL_SECTION_FOOTER)return &o->footer;
	return &o->body;
}

static int section_marker(const nl_options*o,const char*line,size_t length){
	if(!o->delimiter_length)return 0;
	for(int repetitions=3;repetitions>=1;repetitions--){
		size_t expected=o->delimiter_length*(size_t)repetitions;
		if(length!=expected)continue;
		bool match=true;
		for(int i=0;i<repetitions;i++)if(memcmp(
			line+(size_t)i*o->delimiter_length,o->delimiter,o->delimiter_length
		)){match=false;break;}
		if(match)return repetitions;
	}
	return 0;
}

static bool should_number(nl_options*o,char*line,size_t length){
	nl_style*style=current_style(o);
	if(style->kind=='n')return false;
	if(style->kind=='t')return length!=0;
	if(style->kind=='p')return regexec(&style->expression,line,0,NULL,0)==0;
	if(length){o->blank_count=0;return true;}
	o->blank_count++;
	if(o->blank_count<o->join_blank)return false;
	o->blank_count=0;return true;
}

static int nl_buffer(nl_options*o,char*buf,size_t len){
	size_t at=0,start=0;
	while(at<=len){
		bool numbered;
		char saved=0;
		int marker;
		if(at<len&&buf[at]!='\n'){at++;continue;}
		if(at==len&&start==len)break;
		if(at<len){saved=buf[at];buf[at]=0;}
		marker=section_marker(o,buf+start,at-start);
		if(marker){
			o->section=marker==3?NL_SECTION_HEADER:
				marker==2?NL_SECTION_BODY:NL_SECTION_FOOTER;
			o->blank_count=0;
			if(!o->no_renumber)o->number=o->first;
			if(!o->no_renumber)o->increment_pending=false;
			if(full_write(1,"\n",1)<0)return -1;
		}else{
			numbered=should_number(o,buf+start,at-start);
			if(numbered&&o->increment_pending){
				if((o->increment>0&&o->number>LONG_LONG_MAX-o->increment)||
				   (o->increment<0&&o->number<LONG_LONG_MIN-o->increment)){
					error_msg("line number overflow");return -2;
				}
				o->number+=o->increment;
			}
			if(nl_prefix(o,numbered)<0||
			   (at>start&&full_write(1,buf+start,at-start)<0)||
			   full_write(1,"\n",1)<0)return -1;
			if(numbered)o->increment_pending=true;
		}
		if(at<len)buf[at]=saved;
		start=++at;
	}
	return 0;
}

static void free_options(nl_options*o){
	if(o->header.compiled)regfree(&o->header.expression);
	if(o->body.compiled)regfree(&o->body.expression);
	if(o->footer.compiled)regfree(&o->footer.expression);
}

int nl_main(int argc,char**argv){
	nl_options options={
		.header={.kind='n'},.body={.kind='t'},.footer={.kind='n'},
		.number=1,.first=1,.increment=1,.width=6,.join_blank=1,
		.separator="\t",.delimiter="\\:",.delimiter_length=2,
		.format=NL_FORMAT_RIGHT,.section=NL_SECTION_BODY,
	};
	int first,status=0,parsed=parse_nl(argc,argv,&first,&options);
	if(parsed){free_options(&options);return parsed<0?1:0;}
	if(first==argc){
		char*buf;size_t len;
		if(!(buf=read_all(NULL,&len))){perror_msg(NULL);status=1;}
		else{
			int result=nl_buffer(&options,buf,len);
			status=result<0;free(buf);if(result==-1)perror_msg(NULL);
		}
	}else for(int i=first;i<argc;i++){
		char*buf;size_t len;
		if(!(buf=read_all(argv[i],&len))){perror_msg(argv[i]);status=1;continue;}
		{
			int result=nl_buffer(&options,buf,len);
			if(result<0){if(result==-1)perror_msg(NULL);status=1;free(buf);break;}
		}
		free(buf);
	}
	free_options(&options);
	return status;
}
