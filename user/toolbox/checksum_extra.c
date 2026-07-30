/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<crc.h>

static int crc32_file(const char*path,bool show_name){
	char*buf;
	size_t len;
	uint32_t value;
	buf=read_all(path,&len);
	if(!buf){perror_msg(path);return 1;}
	value=crc32(buf,len);
	free(buf);
	if(show_name)return printf("%08x %s\n",value,path)<0?1:0;
	return printf("%08x\n",value)<0?1:0;
}

int crc32_main(int argc,char**argv){
	bool operands=false;
	int i=1,status=0;
	if(i<argc&&option_end(argv[i]))i++;
	else if(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		error_msg("unrecognized option: %s",argv[i]+1);
		return 1;
	}
	operands=i<argc;
	if(!operands)return crc32_file(NULL,false);
	for(;i<argc;i++)if(crc32_file(argv[i],true)!=0)status=1;
	return status;
}
