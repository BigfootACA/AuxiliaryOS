/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

typedef struct grep_options{
	bool invert;
	bool number;
	bool ignore_case;
	bool count;
	bool quiet;
	bool no_messages;
	bool fixed;
	bool extended;
	bool with_name;
	bool no_name;
}grep_options;

static bool char_equal(char a,char b,bool ignore_case){
	if(ignore_case)return tolower((unsigned char)a)==tolower((unsigned char)b);
	return a==b;
}

static bool class_match(const char*pattern,char ch,bool ignore_case,size_t*used){
	bool invert=false,matched=false;
	size_t i=1;
	if(pattern[i]=='^'){invert=true;i++;}
	if(pattern[i]==']'){matched=char_equal(']',ch,ignore_case);i++;}
	while(pattern[i]&&pattern[i]!=']'){
		char first=pattern[i++],last=first;
		if(first=='\\'&&pattern[i])first=pattern[i++];
		if(pattern[i]=='-'&&pattern[i+1]&&pattern[i+1]!=']'){
			i++;last=pattern[i++];
			if(last=='\\'&&pattern[i])last=pattern[i++];
		}
		if(ignore_case){first=(char)tolower((unsigned char)first);last=(char)tolower((unsigned char)last);ch=(char)tolower((unsigned char)ch);}
		if(ch>=first&&ch<=last)matched=true;
	}
	if(pattern[i]==']')i++;
	*used=i;
	return invert?!matched:matched;
}

static bool atom_match(const char*pattern,char ch,bool ignore_case,size_t*used){
	if(!ch)return false;
	if(*pattern=='.'){*used=1;return true;}
	if(*pattern=='[')return class_match(pattern,ch,ignore_case,used);
	if(*pattern=='\\'&&pattern[1]){*used=2;return char_equal(pattern[1],ch,ignore_case);}
	*used=1;
	return char_equal(*pattern,ch,ignore_case);
}

static bool match_here(const char*pattern,const char*text,bool ignore_case,bool extended){
	size_t atom;
	char quantifier;
	if(!*pattern)return true;
	if(pattern[0]=='$'&&!pattern[1])return !*text;
	atom=1;
	if(pattern[0]=='['){
		while(pattern[atom]&&pattern[atom]!=']')atom++;
		if(pattern[atom]==']')atom++;
	}else if(pattern[0]=='\\'&&pattern[1])atom=2;
	quantifier=pattern[atom];
	if(quantifier=='*'||(extended&&quantifier=='+')){
		const char*at=text;
		while(*at&&atom_match(pattern,*at,ignore_case,&atom))at++;
		if(quantifier=='+'&&at==text)return false;
		for(;;){
			if(match_here(pattern+atom+1,at,ignore_case,extended))return true;
			if(at==text||(quantifier=='+'&&at==text+1))break;
			at--;
		}
		return false;
	}
	if(extended&&quantifier=='?'){
		if(*text&&atom_match(pattern,*text,ignore_case,&atom)&&
		   match_here(pattern+atom+1,text+1,ignore_case,extended))return true;
		return match_here(pattern+atom+1,text,ignore_case,extended);
	}
	if(!atom_match(pattern,*text,ignore_case,&atom))return false;
	return match_here(pattern+atom,text+1,ignore_case,extended);
}

static const char*alternation(const char*pattern){
	bool escaped=false,in_class=false;
	for(;*pattern;pattern++){
		if(escaped){escaped=false;continue;}
		if(*pattern=='\\'){escaped=true;continue;}
		if(*pattern=='[')in_class=true;
		else if(*pattern==']')in_class=false;
		else if(*pattern=='|'&&!in_class)return pattern;
	}
	return NULL;
}

static bool regex_match(const char*pattern,const char*text,bool ignore_case,bool extended){
	const char*split=extended?alternation(pattern):NULL;
	if(split){
		char*left=strndup(pattern,(size_t)(split-pattern));
		bool matched;
		if(!left)return false;
		matched=regex_match(left,text,ignore_case,true)||regex_match(split+1,text,ignore_case,true);
		free(left);
		return matched;
	}
	if(*pattern=='^')return match_here(pattern+1,text,ignore_case,extended);
	do{
		if(match_here(pattern,text,ignore_case,extended))return true;
	}while(*text++);
	return false;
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
	const grep_options*options,bool prefix,bool*selected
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
			for(pattern_at=0;pattern_at<pattern_count&&!hit;pattern_at++)
				hit=options->fixed?fixed_match(patterns[pattern_at],line,options->ignore_case):
					regex_match(patterns[pattern_at],line,options->ignore_case,options->extended);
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
	size_t pattern_count=0;
	bool selected=false;
	int i,option,status=0,files;
	optind=0;
	while((option=getopt_long(
		argc,argv,"EFGce:Hhinqsv",long_options,NULL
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
		case 1:return toolbox_print_help("grep")<0?2:0;
		case 2:options.ignore_case=false;break;
		default:return 2;
	}
	i=optind;
	if(!pattern_count){
		if(i>=argc){error_msg("missing pattern");return 2;}
		patterns[pattern_count++]=argv[i++];
	}
	files=argc-i;
	if(!files){
		int result=grep_file(NULL,patterns,pattern_count,&options,options.with_name,&selected);
		if(result<0){
			if(result==-2||!options.no_messages)perror_msg(NULL);
			return 2;
		}
		return selected?0:1;
	}
	for(;i<argc;i++){
		bool prefix=options.with_name||(!options.no_name&&files>1);
		int result=grep_file(argv[i],patterns,pattern_count,&options,prefix,&selected);
		if(result==1&&options.quiet)return 0;
		if(result<0){
			if(result==-2)perror_msg(NULL);
			else if(!options.no_messages)perror_msg(argv[i]);
			status=2;
		}
	}
	if(status)return status;
	return selected?0:1;
}
