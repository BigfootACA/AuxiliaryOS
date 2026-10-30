/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../nettools.h"
#include"netctl.h"

static int exit_code(int error){
	if(error<0)error=-error;
	switch(error){
	case EACCES:case EPERM:return 3;
	case ENOENT:return 4;
	case EOPNOTSUPP:case ENODEV:case EAGAIN:return 5;
	case ETIMEDOUT:return 6;
	case ESTALE:case EBUSY:case EEXIST:return 7;
	default:return 1;
	}
}

void netctl_output(const netctl_options*options,const cJSON*value){
	char*text=options->json?cJSON_PrintUnformatted((cJSON*)value):
		cJSON_Print((cJSON*)value);
	if(!text){fprintf(stderr,"netctl: out of memory\n");return;}
	puts(text);free(text);
}

int netctl_fail(const netctl_options*options,int error,const char*message){
	if(error<0)error=-error;
	if(options->json){
		cJSON*root=cJSON_CreateObject(),*detail=cJSON_CreateObject();
		if(root&&detail){
			cJSON_AddNumberToObject(detail,"code",error);
			cJSON_AddStringToObject(detail,"name",net_error_name(error));
			cJSON_AddStringToObject(detail,"message",message?:strerror(error));
			cJSON_AddItemToObject(root,"error",detail);
			netctl_output(options,root);
		}
		cJSON_Delete(root);
	}else fprintf(stderr,"netctl: %s\n",message?:strerror(error));
	return exit_code(error);
}
