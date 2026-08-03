/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ls.h"
#include<fnmatch.h>
#include<getopt.h>
#include<limits.h>

typedef struct name_list{
	char**items;
	size_t count;
	size_t capacity;
}name_list;

typedef struct visited_directory{
	char*path;
}visited_directory;

typedef struct visited_list{
	visited_directory*items;
	size_t count,capacity;
}visited_list;

static int names_add(name_list*list,const char*name){
	char*copy;
	if(list->count==list->capacity){
		char**items;
		size_t capacity=list->capacity?list->capacity*2:16;
		if(capacity<list->capacity||capacity>SIZE_MAX/sizeof(*items)){
			errno=ENOMEM;return -1;
		}
		items=realloc(list->items,capacity*sizeof(*items));
		if(!items){errno=ENOMEM;return -1;}
		list->items=items;
		list->capacity=capacity;
	}
	if(!(copy=strdup(name))){errno=ENOMEM;return -1;}
	list->items[list->count++]=copy;
	return 0;
}

static void names_free(name_list*list){
	for(size_t i=0;i<list->count;i++)free(list->items[i]);
	free(list->items);
}

int ls_entry_stat(
	const char*directory,const char*lookup,const ls_options*options,
	char path[2048],struct stat*st
){
	if(directory){
		if(join_path(path,2048,directory,lookup)<0)return -1;
	}else{
		if(strlen(lookup)>=2048){errno=ENAMETOOLONG;return -1;}
		strlcpy(path,lookup,2048);
	}
	if(options->follow_all||(!directory&&options->follow_command_line))
		return stat(path,st);
	return lstat(path,st);
}

static int compare_time(const struct stat*a,const struct stat*b,ls_time which){
	int64_t as,bs;
	uint64_t an,bn;
	if(which==LS_TIME_ACCESS){as=a->st_atime;an=a->st_atime_nsec;bs=b->st_atime;bn=b->st_atime_nsec;}
	else if(which==LS_TIME_CHANGE){as=a->st_ctime;an=a->st_ctime_nsec;bs=b->st_ctime;bn=b->st_ctime_nsec;}
	else{as=a->st_mtime;an=a->st_mtime_nsec;bs=b->st_mtime;bn=b->st_mtime_nsec;}
	if(as!=bs)return as>bs?-1:1;
	return an>bn?-1:an<bn?1:0;
}

static const char*extension(const char*name){
	const char*base=base_name(name),*dot=strrchr(base,'.');
	return dot?dot+1:"";
}

static size_t name_width(const char*name){
	size_t length=strlen(name),at=0,width=0;
	while(at<length){
		uint32_t codepoint;
		bool valid;
		size_t used=utf8_decode(name+at,length-at,&codepoint,&valid);
		int columns=valid?unicode_width(codepoint):1;
		width+=columns>0?(size_t)columns:0;at+=used;
	}
	return width;
}

static int name_compare(
	const char*directory,const char*left,const char*right,const ls_options*options
){
	struct stat a,b;
	char path[2048];
	bool have_a=false,have_b=false;
	int result=0;
	if(options->group_directories||options->sort==LS_SORT_SIZE||
	   options->sort==LS_SORT_TIME){
		have_a=ls_entry_stat(directory,left,options,path,&a)==0;
		have_b=ls_entry_stat(directory,right,options,path,&b)==0;
	}
	if(options->group_directories&&have_a&&have_b&&
	   S_ISDIR(a.st_mode)!=S_ISDIR(b.st_mode))
		return S_ISDIR(a.st_mode)?-1:1;
	else switch(options->sort){
		case LS_SORT_NONE:result=0;break;
		case LS_SORT_SIZE:
			if(have_a&&have_b&&a.st_size!=b.st_size)result=a.st_size>b.st_size?-1:1;
			break;
		case LS_SORT_TIME:
			if(have_a&&have_b)result=compare_time(&a,&b,options->time);
			break;
		case LS_SORT_VERSION:result=strverscmp(left,right);break;
		case LS_SORT_EXTENSION:
			result=strcmp(extension(left),extension(right));
			break;
		case LS_SORT_WIDTH:{
			size_t left_width=name_width(left),right_width=name_width(right);
			result=left_width<right_width?-1:left_width>right_width?1:0;
			break;
		}
		case LS_SORT_NAME:break;
	}
	if(!result&&options->sort!=LS_SORT_NONE)result=strcmp(left,right);
	return options->reverse?-result:result;
}

static void names_sort(name_list*list,const char*directory,const ls_options*options){
	if(options->sort==LS_SORT_NONE&&!options->reverse&&!options->group_directories)return;
	for(size_t i=1;i<list->count;i++){
		char*item=list->items[i];
		size_t at=i;
		while(at>0&&name_compare(directory,list->items[at-1],item,options)>0){
			list->items[at]=list->items[at-1];
			at--;
		}
		list->items[at]=item;
	}
	if(options->sort==LS_SORT_NONE&&options->reverse)
		for(size_t a=0,b=list->count?list->count-1:0;a<b;a++,b--){
			char*item=list->items[a];list->items[a]=list->items[b];list->items[b]=item;
		}
}

static bool matches_patterns(const char*name,const char*const*patterns,size_t count){
	for(size_t i=0;i<count;i++)if(fnmatch(patterns[i],name,0)==0)return true;
	return false;
}

static int read_names(int fd,name_list*names,const ls_options*options){
	char buf[2048];
	ssize_t n,off;
	if(options->all){
		if(names_add(names,".")<0||names_add(names,"..")<0)return -1;
	}
	while((n=getdents64(fd,buf,sizeof(buf)))>0){
		for(off=0;off<n;){
			struct linux_dirent64*d=(void*)(buf+off);
			off+=d->reclen;
			if(!strcmp(d->name,".")||!strcmp(d->name,".."))continue;
			if(d->name[0]=='.'&&!options->all&&!options->almost_all)continue;
			if(options->ignore_backups&&d->name[strlen(d->name)-1]=='~')continue;
			if(matches_patterns(d->name,options->ignore_patterns,options->ignore_count))continue;
			if(!options->all&&!options->almost_all&&
			   matches_patterns(d->name,options->hide_patterns,options->hide_count))continue;
			if(names_add(names,d->name)<0)return -1;
		}
	}
	return n<0?-1:0;
}

static int visited_add(visited_list*visited,const char*path){
	visited_directory*items;
	char*resolved=NULL;
	size_t length;
	if(canonicalize_existing_path(path,&resolved,&length)<0)return -1;
	(void)length;
	for(size_t i=0;i<visited->count;i++)if(!strcmp(visited->items[i].path,resolved)){
		free(resolved);return 0;
	}
	if(visited->count==visited->capacity){
		size_t capacity=visited->capacity?visited->capacity*2:16;
		items=realloc(visited->items,capacity*sizeof(*items));
		if(!items){free(resolved);return -1;}
		visited->items=items;visited->capacity=capacity;
	}
	visited->items[visited->count++]=(visited_directory){resolved};
	return 1;
}

static unsigned long long directory_blocks(
	const char*path,const name_list*names,const ls_options*options
){
	unsigned long long blocks=0;
	for(size_t i=0;i<names->count;i++){
		char full[2048];
		struct stat st;
		if(!strcmp(names->items[i],".")||!strcmp(names->items[i],".."))continue;
		if(ls_entry_stat(path,names->items[i],options,full,&st)==0&&st.st_blocks>0){
			unsigned long long add=(unsigned long long)st.st_blocks;
			blocks=blocks>ULONG_LONG_MAX-add?ULONG_LONG_MAX:blocks+add;
		}
	}
	if(blocks>ULONG_LONG_MAX/512)return ULONG_LONG_MAX;
	blocks*=512;
	if(options->human)return blocks;
	return blocks/options->block_size+(blocks%options->block_size!=0);
}

static int list_directory(
	const char*path,const ls_options*options,visited_list*visited,bool header
){
	name_list names={0};
	int fd,status=0;
	if(options->recursive&&options->follow_all){
		int added=visited_add(visited,path);
		if(added<0)return -1;
		if(!added){
			error_msg("not listing already-listed directory '%s'",path);
			return 1;
		}
	}
	fd=open(path,O_RDONLY|O_DIRECTORY);
	if(fd<0)return -1;
	if(read_names(fd,&names,options)<0){close(fd);names_free(&names);return -1;}
	close(fd);
	names_sort(&names,path,options);
	if(header&&printf("%s:\n",path)<0)status=1;
	if(!status&&(options->format==LS_FORMAT_LONG||options->blocks)){
		unsigned long long blocks=directory_blocks(path,&names,options);
		if(options->human){
			char value[32];
			ls_format_size(blocks,options,value,sizeof(value));
			if(printf("total %s%c",value,options->zero?'\0':'\n')<0)status=1;
		}else if(printf(
			"total %llu%s%c",blocks,options->block_suffix?:"",options->zero?'\0':'\n'
		)<0)status=1;
	}
	if(!status){
		int result=ls_print_names(path,names.items,names.count,options);
		if(result<0){perror_msg(NULL);status=1;}else status|=result;
	}
	if(options->recursive)for(size_t i=0;i<names.count;i++){
		char child[2048];
		struct stat st;
		int result;
		if(!strcmp(names.items[i],".")||!strcmp(names.items[i],".."))continue;
		if(ls_entry_stat(path,names.items[i],options,child,&st)<0||!S_ISDIR(st.st_mode))continue;
		if(full_write(1,"\n",1)<0){status=1;break;}
		result=list_directory(child,options,visited,true);
		if(result<0){perror_msg(child);status=1;}else status|=result;
	}
	names_free(&names);
	return status;
}

static int set_format(ls_options*options,const char*value){
	if(!strcmp(value,"single-column"))options->format=LS_FORMAT_SINGLE;
	else if(!strcmp(value,"vertical"))options->format=LS_FORMAT_VERTICAL;
	else if(!strcmp(value,"horizontal")||!strcmp(value,"across"))options->format=LS_FORMAT_HORIZONTAL;
	else if(!strcmp(value,"commas"))options->format=LS_FORMAT_COMMAS;
	else if(!strcmp(value,"long")||!strcmp(value,"verbose"))options->format=LS_FORMAT_LONG;
	else{error_msg("invalid format '%s'",value);return -1;}
	return 0;
}

static int set_width(ls_options*options,const char*value){
	unsigned long long width;
	if(!parse_ull(value,&width,10)||width>(unsigned long long)SIZE_MAX){
		error_msg("invalid width '%s'",value);return -1;
	}
	options->width=(size_t)width;options->width_set=true;return 0;
}

static int set_when(const char*option,const char*value,bool*enabled){
	if(!value||!strcmp(value,"always")||!strcmp(value,"yes")||!strcmp(value,"force"))*enabled=true;
	else if(!strcmp(value,"never")||!strcmp(value,"no")||!strcmp(value,"none"))*enabled=false;
	else if(!strcmp(value,"auto")||!strcmp(value,"tty")||!strcmp(value,"if-tty"))*enabled=isatty(1);
	else{error_msg("invalid argument '%s' for '--%s'",value,option);return -1;}
	return 0;
}

static int set_sort(ls_options*options,const char*value){
	if(!strcmp(value,"none"))options->sort=LS_SORT_NONE;
	else if(!strcmp(value,"size"))options->sort=LS_SORT_SIZE;
	else if(!strcmp(value,"time"))options->sort=LS_SORT_TIME;
	else if(!strcmp(value,"version"))options->sort=LS_SORT_VERSION;
	else if(!strcmp(value,"extension"))options->sort=LS_SORT_EXTENSION;
	else if(!strcmp(value,"width"))options->sort=LS_SORT_WIDTH;
	else if(!strcmp(value,"name"))options->sort=LS_SORT_NAME;
	else{error_msg("invalid sort value '%s'",value);return -1;}
	return 0;
}

static int set_indicator(ls_options*options,const char*value){
	if(!strcmp(value,"none"))options->indicator=LS_INDICATOR_NONE;
	else if(!strcmp(value,"slash"))options->indicator=LS_INDICATOR_SLASH;
	else if(!strcmp(value,"file-type"))options->indicator=LS_INDICATOR_FILE_TYPE;
	else if(!strcmp(value,"classify"))options->indicator=LS_INDICATOR_CLASSIFY;
	else{error_msg("invalid indicator style '%s'",value);return -1;}
	return 0;
}

static int set_quote(ls_options*options,const char*value){
	if(!strcmp(value,"literal"))options->quote=LS_QUOTE_LITERAL;
	else if(!strcmp(value,"escape"))options->quote=LS_QUOTE_ESCAPE;
	else if(!strcmp(value,"c")||!strcmp(value,"locale")||!strcmp(value,"clocale"))
		options->quote=LS_QUOTE_DOUBLE;
	else if(!strcmp(value,"shell"))options->quote=LS_QUOTE_SHELL;
	else if(!strcmp(value,"shell-always"))options->quote=LS_QUOTE_SHELL_ALWAYS;
	else if(!strcmp(value,"shell-escape"))options->quote=LS_QUOTE_SHELL_ESCAPE;
	else if(!strcmp(value,"shell-escape-always"))options->quote=LS_QUOTE_SHELL_ESCAPE_ALWAYS;
	else{error_msg("invalid quoting style '%s'",value);return -1;}
	return 0;
}

static int set_time(ls_options*options,const char*value){
	if(!strcmp(value,"atime")||!strcmp(value,"access")||!strcmp(value,"use"))options->time=LS_TIME_ACCESS;
	else if(!strcmp(value,"ctime")||!strcmp(value,"status"))options->time=LS_TIME_CHANGE;
	else if(!strcmp(value,"mtime")||!strcmp(value,"modification"))options->time=LS_TIME_MODIFY;
	else{error_msg("invalid time value '%s'",value);return -1;}
	return 0;
}

static bool block_size_value(
	const char*text,unsigned long long*out,const char**suffix
){
	static const char prefixes[]="KMGTPEZYRQ";
	char*end;
	unsigned long long value,factor=1,unit=1024;
	const char*prefix;
	unsigned power;
	if(!text||!*text)return false;
	*suffix=NULL;
	if(!strcmp(text,"human-readable")){*out=0;return true;}
	errno=0;
	if(isdigit((unsigned char)text[0]))value=strtoull(text,&end,10);
	else value=1,end=(char*)text,*suffix=text;
	if(errno)return false;
	if(!*end){*out=value;return value!=0;}
	if(*end=='k'&&end[1]=='B')prefix=prefixes,unit=1000,end+=2;
	else{
		if(!(prefix=strchr(prefixes,*end++)))return false;
		if(!strcmp(end,"B"))unit=1000,end++;
		else if(!strcmp(end,"iB"))end+=2;
	}
	power=(unsigned)(prefix-prefixes)+1;
	if(*end)return false;
	while(power--){if(factor>ULONG_LONG_MAX/unit)return false;factor*=unit;}
	if(!value||value>ULONG_LONG_MAX/factor)return false;
	*out=value*factor;return true;
}

static int parse_options(int argc,char**argv,int*index,ls_options*o){
	enum{
		OPT_BLOCK_SIZE=256,OPT_COLOR,OPT_FILE_TYPE,OPT_FORMAT,OPT_FULL_TIME,
		OPT_GROUP_DIRS,OPT_HIDE,OPT_HYPERLINK,OPT_INDICATOR,OPT_IGNORE,OPT_QUOTE,
		OPT_SHOW_CONTROL,OPT_SI,OPT_SORT,OPT_TIME,OPT_TIME_STYLE,OPT_ZERO,
		OPT_DEREF_DIRS,OPT_HELP,OPT_VERSION,
	};
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},{"almost-all",no_argument,NULL,'A'},
		{"escape",no_argument,NULL,'b'},{"block-size",required_argument,NULL,OPT_BLOCK_SIZE},
		{"ignore-backups",no_argument,NULL,'B'},{"color",optional_argument,NULL,OPT_COLOR},
		{"directory",no_argument,NULL,'d'},{"classify",optional_argument,NULL,'F'},
		{"file-type",no_argument,NULL,OPT_FILE_TYPE},{"format",required_argument,NULL,OPT_FORMAT},
		{"full-time",no_argument,NULL,OPT_FULL_TIME},{"group-directories-first",no_argument,NULL,OPT_GROUP_DIRS},
		{"no-group",no_argument,NULL,'G'},{"human-readable",no_argument,NULL,'h'},
		{"si",no_argument,NULL,OPT_SI},{"dereference-command-line",no_argument,NULL,'H'},
		{"dereference-command-line-symlink-to-dir",no_argument,NULL,OPT_DEREF_DIRS},
		{"hide",required_argument,NULL,OPT_HIDE},{"hyperlink",optional_argument,NULL,OPT_HYPERLINK},
		{"indicator-style",required_argument,NULL,OPT_INDICATOR},
		{"inode",no_argument,NULL,'i'},{"ignore",required_argument,NULL,OPT_IGNORE},
		{"kibibytes",no_argument,NULL,'k'},{"dereference",no_argument,NULL,'L'},
		{"numeric-uid-gid",no_argument,NULL,'n'},{"literal",no_argument,NULL,'N'},
		{"hide-control-chars",no_argument,NULL,'q'},{"show-control-chars",no_argument,NULL,OPT_SHOW_CONTROL},
		{"quote-name",no_argument,NULL,'Q'},{"quoting-style",required_argument,NULL,OPT_QUOTE},
		{"reverse",no_argument,NULL,'r'},{"recursive",no_argument,NULL,'R'},
		{"size",no_argument,NULL,'s'},{"sort",required_argument,NULL,OPT_SORT},
		{"time",required_argument,NULL,OPT_TIME},{"time-style",required_argument,NULL,OPT_TIME_STYLE},
		{"width",required_argument,NULL,'w'},{"zero",no_argument,NULL,OPT_ZERO},
		{"help",no_argument,NULL,OPT_HELP},{"version",no_argument,NULL,OPT_VERSION},
		{NULL,0,NULL,0},
	};
	int option;
	bool explicit_sort=false,time_selected=false;
	optind=0;
	while((option=getopt_long(argc,argv,"1AaBbCcCdfFghHiI:kLlmnNoqQrRsStuUvw:xX",long_options,NULL))!=-1)
		switch(option){
			case 'a':o->all=true;o->almost_all=false;break;
			case 'A':o->almost_all=true;o->all=false;break;
			case 'b':o->quote=LS_QUOTE_ESCAPE;break;
			case 'B':o->ignore_backups=true;break;
			case 'c':o->time=LS_TIME_CHANGE;time_selected=true;break;
			case 'C':o->format=LS_FORMAT_VERTICAL;break;
			case 'd':o->directory=true;break;
			case 'f':o->all=true;o->almost_all=false;o->sort=LS_SORT_NONE;explicit_sort=true;break;
			case 'F':{
				bool enabled;
				if(set_when("classify",optarg,&enabled)<0)return -1;
				o->indicator=enabled?LS_INDICATOR_CLASSIFY:LS_INDICATOR_NONE;break;
			}
			case 'g':o->format=LS_FORMAT_LONG;o->show_owner=false;break;
			case 'G':o->show_group=false;break;
			case 'h':o->human=true;o->si=false;o->scale_sizes=false;o->block_suffix=NULL;break;
			case 'H':o->follow_all=false;o->follow_command_line=true;break;
			case 'i':o->inode=true;break;
			case 'I':o->ignore_patterns[o->ignore_count++]=optarg;break;
			case 'k':o->block_size=1024;o->block_suffix=NULL;o->human=false;o->scale_sizes=false;break;
			case 'l':o->format=LS_FORMAT_LONG;break;
			case 'L':o->follow_all=true;o->follow_command_line=true;break;
			case 'm':o->format=LS_FORMAT_COMMAS;break;
			case 'n':o->format=LS_FORMAT_LONG;o->numeric_ids=true;break;
			case 'N':o->quote=LS_QUOTE_LITERAL;break;
			case 'o':o->format=LS_FORMAT_LONG;o->show_group=false;break;
			case 'p':o->indicator=LS_INDICATOR_SLASH;break;
			case 'q':o->quote=LS_QUOTE_QUESTION;break;
			case 'Q':o->quote=LS_QUOTE_DOUBLE;break;
			case 'r':o->reverse=true;break;
			case 'R':o->recursive=true;break;
			case 's':o->blocks=true;break;
			case 'S':o->sort=LS_SORT_SIZE;explicit_sort=true;break;
			case 't':o->sort=LS_SORT_TIME;explicit_sort=true;break;
			case 'u':o->time=LS_TIME_ACCESS;time_selected=true;break;
			case 'U':o->sort=LS_SORT_NONE;explicit_sort=true;break;
			case 'v':o->sort=LS_SORT_VERSION;explicit_sort=true;break;
			case 'w':if(set_width(o,optarg)<0)return -1;break;
			case 'x':o->format=LS_FORMAT_HORIZONTAL;break;
			case 'X':o->sort=LS_SORT_EXTENSION;explicit_sort=true;break;
			case '1':if(o->format!=LS_FORMAT_LONG)o->format=LS_FORMAT_SINGLE;break;
			case OPT_BLOCK_SIZE:
				if(!block_size_value(optarg,&o->block_size,&o->block_suffix)){
					error_msg("invalid block size '%s'",optarg);return -1;
				}
				o->human=!o->block_size;o->scale_sizes=o->block_size!=0;
				break;
			case OPT_COLOR:if(set_when("color",optarg,&o->color)<0)return -1;break;
			case OPT_FILE_TYPE:o->indicator=LS_INDICATOR_FILE_TYPE;break;
			case OPT_FORMAT:if(set_format(o,optarg)<0)return -1;break;
			case OPT_FULL_TIME:o->format=LS_FORMAT_LONG;o->time_format="%Y-%m-%d %H:%M:%S.%N +0000";break;
			case OPT_GROUP_DIRS:o->group_directories=true;break;
			case OPT_HIDE:o->hide_patterns[o->hide_count++]=optarg;break;
			case OPT_HYPERLINK:if(set_when("hyperlink",optarg,&o->hyperlink)<0)return -1;break;
			case OPT_INDICATOR:if(set_indicator(o,optarg)<0)return -1;break;
			case OPT_IGNORE:o->ignore_patterns[o->ignore_count++]=optarg;break;
			case OPT_QUOTE:if(set_quote(o,optarg)<0)return -1;break;
			case OPT_SHOW_CONTROL:o->quote=LS_QUOTE_LITERAL;break;
			case OPT_SI:o->human=true;o->si=true;o->scale_sizes=false;o->block_suffix=NULL;break;
			case OPT_SORT:if(set_sort(o,optarg)<0)return -1;explicit_sort=true;break;
			case OPT_TIME:if(set_time(o,optarg)<0)return -1;break;
			case OPT_TIME_STYLE:
				if(!strcmp(optarg,"full-iso"))o->time_format="%Y-%m-%d %H:%M:%S.%N +0000";
				else if(!strcmp(optarg,"long-iso"))o->time_format="%Y-%m-%d %H:%M";
				else if(!strcmp(optarg,"iso"))o->time_format="%Y-%m-%d %H:%M";
				else if(!strcmp(optarg,"locale"))o->time_format="%b %e %H:%M";
				else if(optarg[0]=='+')o->time_format=optarg+1;
				else{error_msg("invalid time style '%s'",optarg);return -1;}
				break;
			case OPT_ZERO:
				o->zero=true;if(o->format!=LS_FORMAT_LONG)o->format=LS_FORMAT_SINGLE;
				o->quote=LS_QUOTE_LITERAL;o->color=false;o->hyperlink=false;break;
			case OPT_DEREF_DIRS:o->follow_all=false;o->follow_command_line=false;break;
			case OPT_HELP:return toolbox_print_help("ls")==0?1:-1;
			case OPT_VERSION:return toolbox_print_version("ls")==0?1:-1;
			default:return -1;
		}
	if(time_selected&&!explicit_sort&&o->format!=LS_FORMAT_LONG)o->sort=LS_SORT_TIME;
	*index=optind;return 0;
}

int ls_main(int argc,char**argv){
	ls_options options={
		.format=isatty(1)?LS_FORMAT_VERTICAL:LS_FORMAT_SINGLE,
		.sort=LS_SORT_NAME,.time=LS_TIME_MODIFY,
		.indicator=LS_INDICATOR_NONE,
		.quote=isatty(1)?LS_QUOTE_SHELL_ESCAPE:LS_QUOTE_LITERAL,.block_size=1024,
		.time_format="%b %e %H:%M",.show_owner=true,.show_group=true,
	};
	name_list operands={0};
	visited_list visited={0};
	char**files=NULL;
	bool*directories=NULL,*valid=NULL,printed=false;
	size_t file_count=0;
	int first,status=0;
	if(!(options.ignore_patterns=calloc((size_t)argc,sizeof(char*)))||
	   !(options.hide_patterns=calloc((size_t)argc,sizeof(char*)))){
		perror_msg(NULL);free((void*)options.ignore_patterns);free((void*)options.hide_patterns);return 1;
	}
	{
		const char*style=env_get(environ,"QUOTING_STYLE");
		if(style)(void)set_quote(&options,style);
	}
	{
		int parsed=parse_options(argc,argv,&first,&options);
		if(parsed){status=parsed<0?1:0;goto out;}
	}
	if(first==argc){if(names_add(&operands,".")<0)goto memory_fail;}
	else for(int i=first;i<argc;i++)if(names_add(&operands,argv[i])<0)goto memory_fail;
	names_sort(&operands,NULL,&options);
	if(!(directories=calloc(operands.count,sizeof(*directories)))||
	   !(valid=calloc(operands.count,sizeof(*valid)))||
	   !(files=calloc(operands.count,sizeof(*files))))goto memory_fail;
	for(size_t i=0;i<operands.count;i++){
		struct stat st;
		if(lstat(operands.items[i],&st)<0){perror_msg(operands.items[i]);status=1;continue;}
		valid[i]=true;
		if(!options.directory&&stat(operands.items[i],&st)==0&&S_ISDIR(st.st_mode))directories[i]=true;
		else files[file_count++]=operands.items[i];
	}
	if(file_count){
		int result=ls_print_names(NULL,files,file_count,&options);
		if(result<0){perror_msg(NULL);status=1;}else status|=result;
		printed=true;
	}
	for(size_t i=0;i<operands.count;i++)if(valid[i]&&directories[i]){
		int result;
		bool header=operands.count>1||options.recursive;
		if(printed&&full_write(1,"\n",1)<0){status=1;break;}
		result=list_directory(operands.items[i],&options,&visited,header);
		if(result<0){perror_msg(operands.items[i]);status=1;}else status|=result;
		printed=true;
	}
	goto out;
memory_fail:
	perror_msg(NULL);status=1;
out:
	for(size_t i=0;i<visited.count;i++)free(visited.items[i].path);
	free(visited.items);free(files);free(directories);free(valid);names_free(&operands);
	free((void*)options.ignore_patterns);free((void*)options.hide_patterns);
	return status;
}
