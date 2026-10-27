/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>

static void regulator_usage(void){
	puts("Usage: regulator [status] [OPTION]... [NAME]...\n"
	     "Display regulator state from /sys/class/regulator.\n\n"
	     "  -n, --noheadings      omit the header\n"
	     "      --sysroot DIR     read sysfs below DIR\n"
	     "  -h, --help            display this help");
}

static char*read_text(const char*dir,const char*name){
	char path[KTOOL_PATH_MAX],*text,*end;
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return NULL;
	if(!(text=ktool_sysfs_read(path,NULL)))return NULL;
	end=text+strlen(text);
	while(end>text&&isspace((unsigned char)end[-1]))*--end=0;
	return text;
}

static int read_number(const char*dir,const char*name,long long*value){
	char path[KTOOL_PATH_MAX];
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return -1;
	return ktool_sysfs_read_ll(path,value);
}

int regulator_main(int argc,char**argv){
	static const struct option long_options[]={
		{"noheadings",no_argument,NULL,'n'},
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*requested=NULL;
	bool headings=true,listed=false,incomplete=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"nh",long_options,NULL))!=-1)
		switch(option){
			case 'n':headings=false;break;
			case 256:ktool_set_sysroot(optarg);break;
			case 'h':regulator_usage();return 0;
			default:regulator_usage();return 1;
		}
	if(optind<argc&&!strcmp(argv[optind],"status"))optind++;
	if(optind<argc)requested=argv[optind++];
	if(optind!=argc){regulator_usage();return 1;}
	char**names;
	size_t count=0;
	if(!(names=ktool_sysfs_list("/sys/class/regulator","regulator",&count))){
		if(errno==ENOENT&&!requested)return 0;
		ktool_perror("/sys/class/regulator");return 1;
	}
	for(size_t i=0;i<count;i++){
		char dir[KTOOL_PATH_MAX],*name,*state;
		char state_text[32],voltage[32],minimum[32],maximum[32],users[32];
		long long value;
		if(snprintf(dir,sizeof(dir),"/sys/class/regulator/%s",names[i])>=(int)sizeof(dir))continue;
		name=read_text(dir,"name");
		if(!name||!*name)incomplete=true;
		if(requested&&strcmp(name?:names[i],requested)){free(name);continue;}
		state=read_text(dir,"state");
		if(!state||!*state)incomplete=true;
		strlcpy(state_text,state&&*state?state:"unavailable",sizeof(state_text));
		if(read_number(dir,"microvolts",&value)<0){
			strlcpy(voltage,"unavailable",sizeof(voltage));
			incomplete=true;
		}else snprintf(voltage,sizeof(voltage),"%lld",value);
		if(read_number(dir,"min_microvolts",&value)<0){
			strlcpy(minimum,"unavailable",sizeof(minimum));
			incomplete=true;
		}else snprintf(minimum,sizeof(minimum),"%lld",value);
		if(read_number(dir,"max_microvolts",&value)<0){
			strlcpy(maximum,"unavailable",sizeof(maximum));
			incomplete=true;
		}else snprintf(maximum,sizeof(maximum),"%lld",value);
		if(read_number(dir,"num_users",&value)<0){
			strlcpy(users,"unavailable",sizeof(users));
			incomplete=true;
		}else snprintf(users,sizeof(users),"%lld",value);
		if(headings&&!listed)
			puts("NAME                             STATE        VOLTAGE       MIN       MAX USERS");
		printf("%-32s %-9s %10s %9s %9s %5s\n",
			name?:names[i],state_text,voltage,minimum,maximum,users);
		listed=true;
		free(name),free(state);
	}
	ktool_sysfs_free_list(names,count);
	if(requested&&!listed){ktool_error("regulator '%s' not found",requested);return 1;}
	return incomplete?1:0;
}
