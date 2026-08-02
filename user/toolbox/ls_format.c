/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ls.h"
#include<limits.h>

typedef struct entry_info{
	size_t index,width;
	char suffix;
}entry_info;

static int entry_stat(
	const char*directory,const char*lookup,char path[2048],struct stat*st
){
	if(directory){
		if(join_path(path,2048,directory,lookup)<0)return -1;
	}else{
		if(strlen(lookup)>=2048){errno=ENAMETOOLONG;return -1;}
		strlcpy(path,lookup,2048);
	}
	return lstat(path,st);
}

static char mode_type(mode_t mode){
	if(S_ISDIR(mode))return 'd';
	if(S_ISLNK(mode))return 'l';
	if(S_ISCHR(mode))return 'c';
	if(S_ISBLK(mode))return 'b';
	if(S_ISFIFO(mode))return 'p';
	return '-';
}

static void mode_string(mode_t mode,char out[11]){
	static const char bits[]="rwxrwxrwx";
	int i;
	out[0]=mode_type(mode);
	for(i=0;i<9;i++)out[i+1]=(mode&(0400>>i))?bits[i]:'-';
	out[10]=0;
}

static char suffix_for(mode_t mode){
	if(S_ISDIR(mode))return '/';
	if(S_ISLNK(mode))return '@';
	if(S_ISFIFO(mode))return '|';
	if(S_ISSOCK(mode))return '=';
	if(mode&0111)return '*';
	return 0;
}

static int print_long(
	const char*directory,const char*display,const char*lookup,const ls_options*options
){
	char path[2048],mode[11],target[1024];
	struct stat st;
	ssize_t n;
	char suffix=0;
	if(entry_stat(directory,lookup,path,&st)<0)return -1;
	mode_string(st.st_mode,mode);
	if(printf(
		"%s %3u root root %8lld Jan  1  1970 %s",
		mode,st.st_nlink,(long long)st.st_size,display
	)<0)return -1;
	if(S_ISLNK(st.st_mode)&&(n=readlink(path,target,sizeof(target)-1))>=0){
		target[n]=0;
		if(printf(" -> %s",target)<0)return -1;
	}
	if(options->classify)suffix=suffix_for(st.st_mode);
	if(suffix&&full_write(1,&suffix,1)<0)return -1;
	return full_write(1,"\n",1);
}

static size_t output_width(const ls_options*options){
	const char*columns;
	unsigned long long value;
	struct winsize size;
	if(options->width_set)return options->width?:SIZE_MAX;
	columns=env_get(environ,"COLUMNS");
	if(columns&&parse_ull(columns,&value,10)&&value<=(unsigned long long)SIZE_MAX)
		return (size_t)value;
	if(isatty(1)&&ioctl(1,TIOCGWINSZ,&size)==0&&size.ws_col)return size.ws_col;
	return 80;
}

static int write_spaces(size_t count){
	static const char spaces[]="                                ";
	while(count){
		size_t chunk=MIN(count,sizeof(spaces)-1);
		if(full_write(1,spaces,chunk)<0)return -1;
		count-=chunk;
	}
	return 0;
}

static int emit_entry(const char*name,const entry_info*entry){
	if(full_write(1,name,strlen(name))<0)return -1;
	if(entry->suffix&&full_write(1,&entry->suffix,1)<0)return -1;
	return 0;
}

static int print_columns(
	char**names,entry_info*entries,size_t count,size_t max_width,
	const ls_options*options
){
	size_t columns,rows,row,column,index,column_width;
	bool has_next;
	if(max_width>SIZE_MAX-2){errno=EOVERFLOW;return -1;}
	column_width=max_width+2;
	columns=column_width?output_width(options)/column_width:count;
	if(columns<1)columns=1;
	if(columns>count)columns=count;
	rows=count/columns+(count%columns!=0);
	for(row=0;row<rows;row++){
		for(column=0;column<columns;column++){
			index=options->format==LS_FORMAT_HORIZONTAL?
				row*columns+column:row+column*rows;
			if(index>=count)break;
			if(emit_entry(names[entries[index].index],&entries[index])<0)return -1;
			has_next=options->format==LS_FORMAT_HORIZONTAL?
				column+1<columns&&index+1<count:index+rows<count;
			if(has_next&&write_spaces(column_width-entries[index].width)<0)return -1;
		}
		if(full_write(1,"\n",1)<0)return -1;
	}
	return 0;
}

int ls_print_names(
	const char*directory,char**names,size_t count,const ls_options*options
){
	entry_info*entries;
	size_t i,used=0,max_width=0;
	int status=0;
	bool output_failed=false;
	if(options->format==LS_FORMAT_LONG){
		for(i=0;i<count;i++)if(print_long(directory,names[i],names[i],options)<0){
			perror_msg(names[i]);status=1;
		}
		return status;
	}
	if(!count)return 0;
	if(!(entries=calloc(count,sizeof(*entries))))return -1;
	for(i=0;i<count;i++){
		char suffix=0;
		size_t width=strlen(names[i]);
		if(options->classify){
			char path[2048];
			struct stat st;
			if(entry_stat(directory,names[i],path,&st)<0){
				perror_msg(names[i]);status=1;continue;
			}
			suffix=suffix_for(st.st_mode);
			if(suffix)width++;
		}
		entries[used++]=(entry_info){i,width,suffix};
		if(width>max_width)max_width=width;
	}
	if(options->format==LS_FORMAT_SINGLE){
		for(i=0;i<used;i++)if(emit_entry(names[entries[i].index],&entries[i])<0||
		   full_write(1,"\n",1)<0){status=1;output_failed=true;break;}
	}else if(used&&print_columns(names,entries,used,max_width,options)<0){
		status=1;output_failed=true;
	}
	if(output_failed)perror_msg(NULL);
	free(entries);
	return status;
}
