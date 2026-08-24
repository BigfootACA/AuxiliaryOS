/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-launcher.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<sys/stat.h>

static int launcher_posix_inspect(
	void*opaque,const char*path,gui_app_launcher_file_info*info
){
	struct stat status;
	ssize_t length;
	int fd,saved;
	(void)opaque;
	if(!path||!info){errno=EINVAL;return -1;}
	*info=(gui_app_launcher_file_info){0};
	if(stat(path,&status)<0)return -1;
	info->mode=status.st_mode;
	if(!S_ISREG(status.st_mode)||(status.st_mode&(S_IXUSR|S_IXGRP|S_IXOTH)))return 0;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	do length=read(fd,info->sample,sizeof(info->sample));while(length<0&&errno==EINTR);
	saved=errno;
	if(close(fd)<0&&length>=0)length=-1,saved=errno;
	if(length<0){errno=saved;return -1;}
	info->sample_size=(size_t)length;
	return 0;
}

static int launcher_posix_execute(
	void*opaque,const gui_app_launcher_request*request
){
	(void)opaque;
	if(!request||!request->program||!request->arguments[0]){errno=EINVAL;return -1;}
	return execv(request->program,request->arguments);
}

const gui_app_launcher_backend*gui_app_launcher_posix_backend(void){
	static const gui_app_launcher_backend backend={
		.inspect=launcher_posix_inspect,
		.execute=launcher_posix_execute,
	};
	return &backend;
}
