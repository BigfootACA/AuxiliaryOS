/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<regex.h>

typedef struct grep_options{
	bool invert;
	bool number;
	bool ignore_case;
	bool count;
	bool quiet;
	bool no_messages;
	bool fixed;
	bool line_regexp;
	bool extended;
	bool with_name;
	bool no_name;
}grep_options;

static bool char_equal(char a,char b,bool ignore_case){
	if(ignore_case)return tolower((unsigned char)a)==tolower((unsigned char)b);
	return a==b;
}

static bool fixed_match(const char*pattern,const char*text,bool ignore_case){
	size_t n=strlen(pattern);
	if(!n)return true;
	for(;*text;text++){
		size_t i;
		for(i=0;i<n&&text[i]&&char_equal(pattern[i],text[i],ignore_case);i++);
		if(i==n)return true;
	}
	return false;
}

static bool fixed_line_match(
	const char*pattern,const char*text,bool ignore_case
){
	size_t length=strlen(pattern);
	if(strlen(text)!=length)return false;
	for(size_t at=0;at<length;at++)if(!char_equal(
		pattern[at],text[at],ignore_case
	))return false;
	return true;
}

static int grep_output(const char*format,...){
	va_list arguments;
	char*text=NULL;
	int length,status;
	va_start(arguments,format);
	length=vasprintf(&text,format,arguments);
	va_end(arguments);
	if(length<0||!text)return -1;
	status=full_write(1,text,(size_t)length);
	free(text);
	return status;
}

static int grep_file(
	const char*path,const char*const patterns[],size_t pattern_count,
	const regex_t expressions[],const grep_options*options,bool prefix,
	bool*selected,int*match_error
){
	char*buf,*line,*p;
	size_t len,line_no=1,matches=0;
	buf=read_all(path,&len);
	if(!buf)return -1;
	line=buf;
	for(p=buf;p<=buf+len;p++)if(p==buf+len||*p=='\n'){
		char saved=*p;
		bool hit;
		if(p==line&&p==buf+len)break;
		*p=0;
		hit=false;
		{
			size_t pattern_at;
			for(pattern_at=0;pattern_at<pattern_count&&!hit;pattern_at++){
				int result;
				if(options->fixed){
					hit=options->line_regexp?
					fixed_line_match(patterns[pattern_at],line,options->ignore_case):
					fixed_match(patterns[pattern_at],line,options->ignore_case);
					continue;
				}
				if(options->line_regexp){
					regmatch_t match;

					result=regexec(&expressions[pattern_at],line,1,&match,0);
					hit=result==REG_OK&&match.rm_so==0&&
						match.rm_eo==(regoff_t)strlen(line);
				}else{
					result=regexec(&expressions[pattern_at],line,0,NULL,0);
					hit=result==REG_OK;
				}
				if(result!=REG_OK&&result!=REG_NOMATCH){
					*match_error=result;free(buf);return -3;
				}
			}
		}
		hit=options->invert?!hit:hit;
		if(hit){
			matches++;*selected=true;
			if(options->quiet){free(buf);return 1;}
			if(!options->count){
				if((prefix&&grep_output("%s:",!path||!strcmp(path,"-")?
				   "(standard input)":path)<0)||
				   (options->number&&grep_output("%zu:",line_no)<0)||
				   full_write(1,line,strlen(line))<0||full_write(1,"\n",1)<0){
					free(buf);return -2;
				}
			}
		}
		*p=saved;
		line=p+1;line_no++;
	}
	if(options->count){
		if((prefix&&grep_output("%s:",!path||!strcmp(path,"-")?
		   "(standard input)":path)<0)||grep_output("%zu\n",matches)<0){
			free(buf);return -2;
		}
	}
	free(buf);
	return 0;
}

int grep_main(int argc,char**argv){
	static const struct option long_options[]={
		{"basic-regexp",no_argument,NULL,'G'},
		{"count",no_argument,NULL,'c'},
		{"extended-regexp",no_argument,NULL,'E'},
		{"fixed-strings",no_argument,NULL,'F'},
		{"help",no_argument,NULL,1},
		{"ignore-case",no_argument,NULL,'i'},
		{"invert-match",no_argument,NULL,'v'},
		{"line-regexp",no_argument,NULL,'x'},
		{"line-number",no_argument,NULL,'n'},
		{"no-filename",no_argument,NULL,'h'},
		{"no-ignore-case",no_argument,NULL,2},
		{"no-messages",no_argument,NULL,'s'},
		{"quiet",no_argument,NULL,'q'},
		{"regexp",required_argument,NULL,'e'},
		{"silent",no_argument,NULL,'q'},
		{"with-filename",no_argument,NULL,'H'},
		{NULL,0,NULL,0},
	};
	grep_options options={0};
	const char*patterns[64];
	regex_t*expressions=NULL;
	size_t pattern_count=0;
	size_t compiled=0;
	bool selected=false;
	int i,option,status=0,files,match_error=REG_OK;
	optind=0;
	while((option=getopt_long(
		argc,argv,"EFGce:Hhinqsvx",long_options,NULL
	))!=-1)switch(option){
		case 'E':options.extended=true;options.fixed=false;break;
		case 'F':options.fixed=true;options.extended=false;break;
		case 'G':options.fixed=false;options.extended=false;break;
		case 'c':options.count=true;break;
		case 'e':
			if(pattern_count>=ARRAY_SIZE(patterns)){
				error_msg("too many patterns");return 2;
			}
			patterns[pattern_count++]=optarg;
			break;
		case 'H':options.with_name=true;options.no_name=false;break;
		case 'h':options.no_name=true;options.with_name=false;break;
		case 'i':options.ignore_case=true;break;
		case 'n':options.number=true;break;
		case 'q':options.quiet=true;break;
		case 's':options.no_messages=true;break;
		case 'v':options.invert=true;break;
		case 'x':options.line_regexp=true;break;
		case 1:return toolbox_print_help("grep")<0?1:0;
		case 2:options.ignore_case=false;break;
		default:return 2;
	}
	i=optind;
	if(!pattern_count){
		if(i>=argc){error_msg("missing pattern");return 2;}
		patterns[pattern_count++]=argv[i++];
	}
	if(!options.fixed){
		int flags=(options.extended?REG_EXTENDED:0)|
			(options.ignore_case?REG_ICASE:0)|
			(!options.line_regexp?REG_NOSUB:0);
		expressions=calloc(pattern_count,sizeof(*expressions));
		if(!expressions){perror_msg(NULL);return 2;}
		for(compiled=0;compiled<pattern_count;compiled++){
			int result=regcomp(&expressions[compiled],patterns[compiled],flags);
			if(result!=REG_OK){
				char message[128];
				regerror(result,&expressions[compiled],message,sizeof(message));
				error_msg("%s",message);status=2;goto done;
			}
		}
	}
	files=argc-i;
	if(!files){
		int result=grep_file(
			NULL,patterns,pattern_count,expressions,&options,options.with_name,
			&selected,&match_error
		);
		if(result<0){
			if(result==-3){
				char message[128];
				regerror(match_error,NULL,message,sizeof(message));error_msg("%s",message);
			}else if(result==-2||!options.no_messages)perror_msg(NULL);
			status=2;
		}else status=selected?0:1;
		goto done;
	}
	for(;i<argc;i++){
		bool prefix=options.with_name||(!options.no_name&&files>1);
		int result=grep_file(
			argv[i],patterns,pattern_count,expressions,&options,prefix,&selected,
			&match_error
		);
		if(result==1&&options.quiet){status=0;goto done;}
		if(result<0){
			if(result==-3){
				char message[128];
				regerror(match_error,NULL,message,sizeof(message));error_msg("%s",message);
			}else if(result==-2)perror_msg(NULL);
			else if(!options.no_messages)perror_msg(argv[i]);
			status=2;
		}
	}
	if(!status)status=selected?0:1;
done:
	while(compiled)regfree(&expressions[--compiled]);
	free(expressions);
	return status;
}
