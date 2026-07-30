/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static int tac_file(const char*path){
	char*data;
	size_t length,end;
	data=read_all(path,&length);
	if(!data)return -1;
	end=length;
	while(end){
		size_t start=end;
		if(start&&data[start-1]=='\n')start--;
		while(start&&data[start-1]!='\n')start--;
		if(full_write(1,data+start,end-start)<0){free(data);return -2;}
		end=start;
	}
	free(data);
	return 0;
}

int tac_main(int argc,char**argv){
	int i=1,status=0;
	if(i<argc&&option_end(argv[i]))i++;
	else if(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		error_msg("invalid option -- '%s'",argv[i]);return 1;
	}
	if(i==argc){
		int result=tac_file(NULL);
		if(result<0)perror_msg(result==-2?"standard output":NULL);
		return result<0?1:0;
	}
	for(;i<argc;i++){
		int result=tac_file(argv[i]);
		if(result<0){perror_msg(result==-2?"standard output":argv[i]);status=1;}
		if(result==-2)break;
	}
	return status;
}
