/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS paths and names. The validator is also built for the host fuzz
 * test, so it only uses the C library.
 */
#include<errno.h>
#include<string.h>
#include<kernel/ipc/ipcbus-name.h>

static bool path_char(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.';
}

int ipcbus_check_names(const char*path,const char*name){
	size_t len=0,depth=0;
	if(!path||path[0]!='/')return EINVAL;
	// as a key holds them, whoever passes them, the kernel's own callers too
	if(strnlen(path,IPCBUS_PATH_MAX)>=IPCBUS_PATH_MAX||!name||strnlen(name,IPCBUS_NAME_MAX)>=IPCBUS_NAME_MAX)return EINVAL;
	for(const char*c=path+1;;c++){
		if(*c=='/'||!*c){
			const char*start=c-len;
			if(!len&&*c)return EINVAL;
			if(!len&&c!=path+1)return EINVAL;
			if((len==1&&start[0]=='.')||(len==2&&start[0]=='.'&&start[1]=='.'))return EINVAL;
			// no deeper than a name's charge allows for
			if(len&&++depth>IPCBUS_PATH_DEPTH_MAX)return EINVAL;
			if(!*c)break;
			len=0;
			continue;
		}
		if(!path_char(*c))return EINVAL;
		len++;
	}
	if(!name||!name[0])return EINVAL;
	for(const char*c=name;*c;c++)if(!path_char(*c))return EINVAL;
	if(!strcmp(name,".")||!strcmp(name,".."))return EINVAL;
	return 0;
}

int ipcbus_check_path(const char*path){
	return ipcbus_check_names(path,"_");
}

bool ipcbus_kernel_name(const char*path){
	return path&&!strncmp(path,"/kernel",7)&&(!path[7]||path[7]=='/');
}
