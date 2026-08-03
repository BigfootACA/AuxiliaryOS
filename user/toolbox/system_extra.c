/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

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

typedef struct which_options{
	bool all,skip_dot,show_dot,skip_tilde,show_tilde;
}which_options;

static bool path_prefix(const char*path,size_t length,const char*prefix){
	size_t prefix_length=prefix?strlen(prefix):0;
	return prefix_length&&length>=prefix_length&&
		!memcmp(path,prefix,prefix_length)&&
		(length==prefix_length||path[prefix_length]=='/');
}

static int which_print(
	const char*candidate,const char*command,bool dot,const which_options*options
){
	char display[2048];
	const char*home=env_get(environ,"HOME");
	if(dot&&!options->show_dot){
		char*cwd=malloc(sizeof(display));
		if(!cwd)return -1;
		if(!getcwd(cwd,sizeof(display))||
		   join_path(display,sizeof(display),cwd,command)<0){free(cwd);return -1;}
		free(cwd);
		candidate=display;
	}
	if(options->show_tilde&&home&&strcmp(home,"/")&&
	   path_prefix(candidate,strlen(candidate),home)){
		if(full_write(1,"~",1)<0)return -1;
		return print_line(candidate+strlen(home));
	}
	return print_line(candidate);
}

static int which_one(
	const char*command,const which_options*options,bool*found
){
	const char*path,*end;
	char*candidate;
	*found=false;
	if(strchr(command,'/')){
		if(!executable_file(command))return 0;
		*found=true;
		return print_line(command);
	}
	if(!(candidate=malloc(2048)))return -1;
	path=env_get(environ,"PATH");
	if(!path)path="/bin:/sbin";
	for(;;){
		const char*home=env_get(environ,"HOME");
		size_t length;
		bool dot;
		end=strchrnul(path,':');
		length=(size_t)(end-path);
		dot=!length||(length==1&&path[0]=='.');
		if((options->skip_dot&&(!length||path[0]=='.'))||
		   (options->skip_tilde&&home&&strcmp(home,"/")&&
		    path_prefix(path,length,home)))goto next;
		if(make_candidate(
			candidate,2048,path,length,command
		)==0&&executable_file(candidate)){
			*found=true;
			if(which_print(candidate,command,dot,options)<0){free(candidate);return -1;}
			if(!options->all){free(candidate);return 0;}
		}
		next:
		if(!*end)break;
		path=end+1;
	}
	free(candidate);
	return 0;
}

int which_main(int argc,char**argv){
	static const struct option long_options[]={
		{"skip-dot",no_argument,NULL,1},
		{"show-dot",no_argument,NULL,2},
		{"skip-tilde",no_argument,NULL,3},
		{"show-tilde",no_argument,NULL,4},
		{NULL,0,NULL,0},
	};
	which_options options={0};
	bool found;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"a",long_options,NULL))!=-1)switch(option){
		case 'a':options.all=true;break;
		case 1:options.skip_dot=true;break;
		case 2:options.show_dot=true;break;
		case 3:options.skip_tilde=true;break;
		case 4:options.show_tilde=true;break;
		default:return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++){
		if(which_one(argv[optind],&options,&found)<0){perror_msg(NULL);return 1;}
		if(!found)status=1;
	}
	return status;
}
