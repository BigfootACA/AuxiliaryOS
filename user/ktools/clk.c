/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>

static void clk_usage(void){
	puts("Usage: clk [summary] [OPTION]... [CLOCK]\n"
	     "Display clock rates and use counts from /sys/kernel/clk.\n\n"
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

int clk_main(int argc,char**argv){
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
			case 'h':clk_usage();return 0;
			default:clk_usage();return 1;
		}
	if(optind<argc&&!strcmp(argv[optind],"summary"))optind++;
	if(optind<argc)requested=argv[optind++];
	if(optind!=argc){clk_usage();return 1;}
	char**names;
	size_t count=0;
	if(!(names=ktool_sysfs_list("/sys/kernel/clk",NULL,&count))){
		if(errno==ENOENT&&!requested)return 0;
		ktool_perror("/sys/kernel/clk");return 1;
	}
	for(size_t i=0;i<count;i++){
		char dir[KTOOL_PATH_MAX],*parent;
		char rate_text[32],enable_text[32],prepare_text[32];
		long long enable,prepare,rate;
		if(requested&&strcmp(names[i],requested))continue;
		if(snprintf(dir,sizeof(dir),"/sys/kernel/clk/%s",names[i])>=(int)sizeof(dir)){
			ktool_error("clock '%s': path too long",names[i]);
			incomplete=true;
			continue;
		}
		if(read_number(dir,"rate",&rate)<0){
			strlcpy(rate_text,"unavailable",sizeof(rate_text));
			incomplete=true;
		}else snprintf(rate_text,sizeof(rate_text),"%lld",rate);
		if(read_number(dir,"enable_count",&enable)<0){
			strlcpy(enable_text,"unavailable",sizeof(enable_text));
			incomplete=true;
		}else snprintf(enable_text,sizeof(enable_text),"%lld",enable);
		if(read_number(dir,"prepare_count",&prepare)<0){
			strlcpy(prepare_text,"unavailable",sizeof(prepare_text));
			incomplete=true;
		}else snprintf(prepare_text,sizeof(prepare_text),"%lld",prepare);
		parent=read_text(dir,"parent");
		if(!parent)incomplete=true;
		if(headings&&!listed)
			puts("CLOCK                              ENABLE PREPARE         RATE PARENT");
		printf("%-32s %6s %7s %12s %s\n",names[i],enable_text,prepare_text,
			rate_text,parent?:"unavailable");
		listed=true;
		free(parent);
	}
	ktool_sysfs_free_list(names,count);
	if(requested&&!listed){ktool_error("clock '%s' not found",requested);return 1;}
	return incomplete?1:0;
}
