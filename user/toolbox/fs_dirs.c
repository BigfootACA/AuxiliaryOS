/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

static int existing_dir(const char*path){
	struct stat st;
	return stat(path,&st)==0&&S_ISDIR(st.st_mode);
}

static int mkdir_path(const char*path,mode_t mode,bool parents,bool verbose){
	char work[2048];
	char*p;
	size_t length=strlen(path);
	if(length>=sizeof(work)){errno=ENAMETOOLONG;return -1;}
	strlcpy(work,path,sizeof(work));
	while(length>1&&work[length-1]=='/')work[--length]=0;
	if(parents)for(p=work+1;*p;p++)if(*p=='/'){
		*p=0;
		if(*work&&mkdir(work,0777)==0){
			if(verbose)printf("mkdir: created directory '%s'\n",work);
		}else if(errno!=EEXIST||!existing_dir(work))return -1;
		*p='/';
		while(p[1]=='/')p++;
	}
	if(mkdir(work,mode)==0){
		if(verbose)printf("mkdir: created directory '%s'\n",work);
		return 0;
	}
	if(parents&&errno==EEXIST&&existing_dir(work))return 0;
	return -1;
}

int mkdir_main(int argc,char**argv){
	bool parents=false,verbose=false;
	const char*mode_text=NULL;
	mode_t mode=0777;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"m:pv",NULL,NULL))!=-1)switch(option){
		case 'm':mode_text=optarg;break;
		case 'p':parents=true;break;
		case 'v':verbose=true;break;
		default:return 1;
	}
	if(mode_text&&!parse_file_mode(mode_text,0777,true,&mode)){
		error_msg("invalid mode '%s'",mode_text);return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++)if(mkdir_path(argv[optind],mode,parents,verbose)<0){
		perror_msg(argv[optind]);status=1;
	}
	return status;
}

static int rmdir_one(
	const char*path,bool verbose,bool ignore_nonempty,bool*removed
){
	if(verbose)printf("rmdir: removing directory, '%s'\n",path);
	if(rmdir(path)==0){*removed=true;return 0;}
	*removed=false;
	if(ignore_nonempty&&errno==ENOTEMPTY)return 0;
	return -1;
}

static int rmdir_parents(
	char*path,bool verbose,bool ignore_nonempty
){
	char*p=path+strlen(path);
	while(p>path){
		bool removed;
		while(p>path&&p[-1]=='/')*--p=0;
		if(!*path)break;
		if(rmdir_one(path,verbose,ignore_nonempty,&removed)<0){
			perror_msg(path);return 1;
		}
		if(!removed)return 0;
		while(p>path&&p[-1]!='/')p--;
	}
	return 0;
}

int rmdir_main(int argc,char**argv){
	bool parents=false,verbose=false,ignore_nonempty=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"Ipv",NULL,NULL))!=-1)switch(option){
		case 'I':ignore_nonempty=true;break;
		case 'p':parents=true;break;
		case 'v':verbose=true;break;
		default:return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++)if(parents){
		char path[2048];
		if(strlen(argv[optind])>=sizeof(path)){
			errno=ENAMETOOLONG;perror_msg(argv[optind]);status=1;continue;
		}
		strlcpy(path,argv[optind],sizeof(path));
		status|=rmdir_parents(path,verbose,ignore_nonempty);
	}else{
		bool removed;
		if(rmdir_one(argv[optind],verbose,ignore_nonempty,&removed)<0){
			perror_msg(argv[optind]);status=1;
		}
	}
	return status;
}
