/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct ls_options{
	bool all;
	bool almost_all;
	bool long_format;
	bool directory;
	bool classify;
}ls_options;

typedef struct name_list{
	char**items;
	size_t count;
	size_t capacity;
}name_list;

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

static int names_add(name_list*list,const char*name){
	char*copy;
	if(list->count==list->capacity){
		char**items;
		list->capacity=list->capacity?list->capacity*2:16;
		items=realloc(list->items,list->capacity*sizeof(*items));
		if(!items){errno=ENOMEM;return -1;}
		list->items=items;
	}
	if(!(copy=strdup(name))){errno=ENOMEM;return -1;}
	list->items[list->count++]=copy;
	return 0;
}

static void names_sort(name_list*list){
	size_t i;
	for(i=1;i<list->count;i++){
		char*item=list->items[i];
		size_t at=i;
		while(at>0&&strcmp(list->items[at-1],item)>0){
			list->items[at]=list->items[at-1];
			at--;
		}
		list->items[at]=item;
	}
}

static void names_free(name_list*list){
	size_t i;
	for(i=0;i<list->count;i++)free(list->items[i]);
	free(list->items);
}

static char suffix_for(mode_t mode){
	if(S_ISDIR(mode))return '/';
	if(S_ISLNK(mode))return '@';
	if(S_ISFIFO(mode))return '|';
	if(mode&0111)return '*';
	return 0;
}

static int print_entry(
	const char*directory,const char*display,const char*lookup,const ls_options*options
){
	char full[2048],mode[11],target[1024];
	struct stat st;
	ssize_t n;
	if(directory){
		if(join_path(full,sizeof(full),directory,lookup)<0)return -1;
	}else{
		if(strlen(lookup)>=sizeof(full)){errno=ENAMETOOLONG;return -1;}
		strlcpy(full,lookup,sizeof(full));
	}
	if(lstat(full,&st)<0)return -1;
	if(options->long_format){
		mode_string(st.st_mode,mode);
		printf("%s %3u root root %8lld Jan  1  1970 %s",mode,st.st_nlink,st.st_size,display);
		if(S_ISLNK(st.st_mode)&&(n=readlink(full,target,sizeof(target)-1))>=0){
			target[n]=0;
			printf(" -> %s",target);
		}
	}else put(display);
	if(options->classify){
		char suffix=suffix_for(st.st_mode);
		if(suffix)putchar(suffix);
	}
	put("\n");
	return 0;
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
			if(d->name[0]=='.'&&!options->all&&!options->almost_all)continue;
			if(options->almost_all&&(!strcmp(d->name,".")||!strcmp(d->name,"..")))continue;
			if(names_add(names,d->name)<0)return -1;
		}
	}
	return n<0?-1:0;
}

static int list_directory(const char*path,const ls_options*options){
	name_list names={0};
	int fd=open(path,O_RDONLY|O_DIRECTORY),status=0;
	size_t i;
	if(fd<0)return -1;
	if(read_names(fd,&names,options)<0){close(fd);names_free(&names);return -1;}
	close(fd);
	names_sort(&names);
	if(options->long_format){
		unsigned long long blocks=0;
		for(i=0;i<names.count;i++){
			char full[2048];
			struct stat st;
			if(!strcmp(names.items[i],".")||!strcmp(names.items[i],".."))continue;
			if(join_path(full,sizeof(full),path,names.items[i])==0&&lstat(full,&st)==0)
				blocks+=(unsigned long long)st.st_blocks;
		}
		printf("total %llu\n",(blocks+1)/2);
	}
	for(i=0;i<names.count;i++)if(print_entry(path,names.items[i],names.items[i],options)<0){
		perror_msg(names.items[i]);status=1;
	}
	names_free(&names);
	return status?1:0;
}

static int parse_options(int argc,char**argv,int*index,ls_options*options){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++)switch(argv[i][j]){
			case 'a':options->all=true;break;
			case 'A':options->almost_all=true;break;
			case 'l':options->long_format=true;break;
			case 'd':options->directory=true;break;
			case 'F':options->classify=true;break;
			case '1':break;
			default:error_msg("invalid option -- '%c'",argv[i][j]);return -1;
		}
		i++;
	}
	*index=i;
	return 0;
}

int ls_main(int argc,char**argv){
	ls_options options={0};
	char*default_paths[]={"."};
	char**paths;
	bool*directories,*valid,printed=false;
	int i,status=0,operands,index;
	if(parse_options(argc,argv,&i,&options)<0)return 1;
	operands=argc-i;
	if(!operands){
		paths=default_paths;
		operands=1;
	}else paths=argv+i;
	if(!(directories=calloc((size_t)operands,sizeof(*directories)))||
	   !(valid=calloc((size_t)operands,sizeof(*valid)))){
		free(directories);free(valid);perror_msg(NULL);return 1;
	}
	for(index=0;index<operands;index++){
		struct stat st;
		if(lstat(paths[index],&st)<0){perror_msg(paths[index]);status=1;continue;}
		valid[index]=true;
		directories[index]=S_ISDIR(st.st_mode)&&!options.directory;
	}
	for(index=0;index<operands;index++)if(valid[index]&&!directories[index]){
		if(print_entry(NULL,paths[index],paths[index],&options)<0){
			perror_msg(paths[index]);status=1;
		}else printed=true;
	}
	for(index=0;index<operands;index++)if(valid[index]&&directories[index]){
		int result;
		if(printed)put("\n");
		if(operands>1)printf("%s:\n",paths[index]);
		result=list_directory(paths[index],&options);
		if(result<0){
			perror_msg(paths[index]);status=1;
		}else{
			status|=result;
			printed=true;
		}
	}
	free(directories);
	free(valid);
	return status;
}
