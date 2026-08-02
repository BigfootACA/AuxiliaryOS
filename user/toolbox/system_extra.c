/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static int print_line(const char*text){
	if(full_write(1,text,strlen(text))<0||full_write(1,"\n",1)<0){
		perror_msg(NULL);
		return -1;
	}
	return 0;
}

static int print_record(const char*text,char terminator){
	if(full_write(1,text,strlen(text))<0||full_write(1,&terminator,1)<0){
		perror_msg(NULL);
		return -1;
	}
	return 0;
}

int arch_main(int argc,char**argv){
	struct utsname uts;
	(void)argc;
	(void)argv;
	if(uname(&uts)<0){perror_msg(NULL);return 1;}
	return print_line(uts.machine)<0?1:0;
}

int printenv_main(int argc,char**argv){
	char**names;
	bool zero=false,parsing=true;
	size_t count=0;
	int i,status=0;
	if(!(names=calloc((size_t)argc,sizeof(*names)))){perror_msg(NULL);return 1;}
	for(i=1;i<argc;i++){
		if(parsing&&option_end(argv[i])){parsing=false;continue;}
		if(parsing&&argv[i][0]=='-'&&argv[i][1]){
			for(int at=1;argv[i][at];at++)if(argv[i][at]=='0')zero=true;
			else{error_msg("invalid option -- '%c'",argv[i][at]);status=1;goto out;}
			continue;
		}
		names[count++]=argv[i];
	}
	if(!count){
		for(i=0;environ&&environ[i];i++)
			if(print_record(environ[i],zero?'\0':'\n')<0){status=1;goto out;}
		goto out;
	}
	for(size_t at=0;at<count;at++){
		const char*value=env_get(environ,names[at]);
		if(!value){status=1;continue;}
		if(print_record(value,zero?'\0':'\n')<0){status=1;break;}
	}
	out:
	free(names);
	return status;
}

static bool executable_file(const char*path){
	struct stat st;
	return stat(path,&st)==0&&S_ISREG(st.st_mode)&&(st.st_mode&0111);
}

static int make_candidate(
	char*out,size_t size,const char*dir,size_t dir_len,const char*command
){
	size_t command_len=strlen(command);
	if(dir_len==0){dir=".";dir_len=1;}
	if(dir_len+command_len+2>size)return -1;
	memcpy(out,dir,dir_len);
	out[dir_len]='/';
	memcpy(out+dir_len+1,command,command_len+1);
	return 0;
}

static int which_one(const char*command,bool all,bool*found){
	const char*path,*end;
	char candidate[2048];
	*found=false;
	if(strchr(command,'/')){
		if(!executable_file(command))return 0;
		*found=true;
		return print_line(command);
	}
	path=env_get(environ,"PATH");
	if(!path)path="/bin:/sbin";
	for(;;){
		end=strchrnul(path,':');
		if(make_candidate(
			candidate,sizeof(candidate),path,(size_t)(end-path),command
		)==0&&executable_file(candidate)){
			*found=true;
			if(print_line(candidate)<0)return -1;
			if(!all)return 0;
		}
		if(!*end)break;
		path=end+1;
	}
	return 0;
}

int which_main(int argc,char**argv){
	bool all=false,found;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++)if(argv[i][j]!='a'){
			error_msg("invalid option -- '%c'",argv[i][j]);
			return 1;
		}
		all=true;
		i++;
	}
	if(i==argc){error_msg("usage: which [-a] COMMAND...");return 1;}
	for(;i<argc;i++){
		if(which_one(argv[i],all,&found)<0)return 1;
		if(!found)status=1;
	}
	return status;
}
