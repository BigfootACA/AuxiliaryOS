/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<crc.h>
#include<getopt.h>

static int crc32_file(const char*path,bool show_name){
	unsigned char buffer[2048];
	uint32_t value=0;
	int fd=!path||!strcmp(path,"-")?0:open(path,O_RDONLY);
	if(fd<0){perror_msg(path);return 1;}
	for(;;){
		ssize_t length=read(fd,buffer,sizeof(buffer));
		if(length<0&&errno==EINTR)continue;
		if(length<0){perror_msg(path);if(fd)close(fd);return 1;}
		if(!length)break;
		value=crc32_update(value,buffer,(size_t)length);
	}
	if(fd&&close(fd)<0){perror_msg(path);return 1;}
	if(show_name){
		if(printf("%08x %s\n",value,path)<0){perror_msg(NULL);return 1;}
	}else if(printf("%08x\n",value)<0){perror_msg(NULL);return 1;}
	return 0;
}

int crc32_main(int argc,char**argv){
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"",NULL,NULL))!=-1)return 1;
	if(optind==argc)return crc32_file(NULL,false);
	for(;optind<argc;optind++)if(crc32_file(argv[optind],true)!=0)status=1;
	return status;
}
