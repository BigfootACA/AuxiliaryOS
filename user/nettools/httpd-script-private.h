/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_HTTPD_SCRIPT_PRIVATE_H
#define NETTOOLS_HTTPD_SCRIPT_PRIVATE_H

#include"httpd.h"
#include<errno.h>
#include"../script/script.h"

typedef struct httpd_script_context{
	ipcbus_value*request;
	ipcbus_value*response;
	const httpd_route*route;
	uint64_t deadline;
}httpd_script_context;

typedef struct httpd_script_job{
	char path[HTTPD_MAX_PATH];
	char engine[16];
	char file[HTTPD_MAX_FILE];
	size_t permission_count;
	char permissions[HTTPD_MAX_PERMISSIONS][HTTPD_MAX_PATH];
	uint64_t timeout_ms,memory_bytes,max_response,deadline;
	size_t request_limit;
	uid_t uid;
	gid_t gid;
	bool set_uid,set_gid,trusted;
}httpd_script_job;

bool httpd_script_text(const ipcbus_value*value,const char**text,size_t*length);

static inline int httpd_script_read_error(int error,uint64_t deadline,uint64_t now){
	return now>=deadline&&(error==EPIPE||error==ECONNRESET)?ETIMEDOUT:error;
}

static inline bool httpd_script_permission(const httpd_route*route,const char*path){
	if(!route||!path||path[0]!='/')return false;
	for(const char*part=path;*part;){
		const char*end;
		size_t length;
		while(*part=='/')part++;
		if(!*part)break;
		end=strchr(part,'/');
		length=end?(size_t)(end-part):strlen(part);
		if(length==2&&part[0]=='.'&&part[1]=='.')return false;
		if(!end)break;
		part=end+1;
	}
	for(size_t i=0;i<route->permission_count;i++){
		size_t length=strlen(route->permissions[i]);
		if(!strncmp(path,route->permissions[i],length)&&
			(path[length]==0||path[length]=='/'||route->permissions[i][length-1]=='/'))return true;
	}
	return false;
}

#endif
