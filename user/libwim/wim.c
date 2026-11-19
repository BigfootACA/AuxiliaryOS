/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>
#include"wim.h"

#ifndef WIM_IMAGEX_PATH
#define WIM_IMAGEX_PATH "/usr/bin/wimlib-imagex"
#endif

void wim_apply_request_init(wim_apply_request*request){
	if(!request)return;
	*request=(wim_apply_request){
		.image=1,
		.check=true,
		.strict_acls=true,
		.repair_links=false,
	};
}

static bool valid_path(const char*path){
	return path&&path[0]&&path[0]=='/'&&!strchr(path,'\n');
}

/* Exit codes from the pinned imagex distribution's wimlib_error_code. */
static int imagex_error(int status){
	if(!WIFEXITED(status))return EINTR;
	switch(WEXITSTATUS(status)){
		case 0:return 0;
		case 1:return EBUSY; /* WIM already locked */
		case 12:return EPERM;
		case 18:case 24:return EINVAL;
		case 39:return ENOMEM;
		case 8:case 49:case 55:return ENOENT;
		case 68:return EOPNOTSUPP;
		case 71:return EROFS;
		case 126:case 127:return ENOEXEC;
		default:return EIO;
	}
}

static void capture_diagnostic(int fd,char*text,size_t size){
	char buffer[512];
	size_t used=0;
	for(;;){
		ssize_t count=read(fd,buffer,sizeof(buffer));
		if(count<0&&errno==EINTR)continue;
		if(count<=0)break;
		size_t copy=(size_t)count;
		if(copy>size-1-used)copy=size-1-used;
		memcpy(text+used,buffer,copy);
		used+=copy;
	}
	text[used]='\0';
}

int wim_apply(const wim_apply_request*request,wim_apply_result*result){
	struct stat target;
	char image[24];
	char*args[12];
	unsigned count=0;
	pid_t child;
	int errors[2],status,r;
	if(result&&!result->mounted)memset(result,0,sizeof(*result));
	if(geteuid()!=0)return EPERM;
	if(result&&result->mounted)return EBUSY;
	if(!request||!result||!valid_path(request->source)||
		!valid_path(request->target)||!request->image||
		(request->ref&&!valid_path(request->ref)))
		return EINVAL;
	if(stat(request->target,&target))return errno;
	if(!S_ISBLK(target.st_mode))return ENOTBLK;
	if(snprintf(image,sizeof(image),"%u",request->image)<0)return EINVAL;
	args[count++]=WIM_IMAGEX_PATH;
	args[count++]="apply";
	args[count++]=(char*)request->source;
	args[count++]=image;
	args[count++]=(char*)request->target;
	if(request->check)args[count++]="--check";
	if(request->strict_acls)args[count++]="--strict-acls";
	args[count++]=request->repair_links?"--rpfix":"--norpfix";
	if(request->ref){
		args[count++]="--ref";
		args[count++]=(char*)request->ref;
	}
	args[count]=NULL;
	if(pipe2(errors,O_CLOEXEC))return errno;
	child=fork();
	if(child<0){
		r=errno;
		close(errors[0]);
		close(errors[1]);
		return r;
	}
	if(!child){
		close(errors[0]);
		if(errors[1]==STDERR_FILENO){
			if(fcntl(STDERR_FILENO,F_SETFD,0)<0)_exit(126);
		}else{
			if(dup2(errors[1],STDERR_FILENO)<0)_exit(126);
			close(errors[1]);
		}
		execv(WIM_IMAGEX_PATH,args);
		_exit(127);
	}
	close(errors[1]);
	capture_diagnostic(errors[0],result->diagnostic,sizeof(result->diagnostic));
	close(errors[0]);
	while(waitpid(child,&status,0)<0){
		if(errno!=EINTR)return errno;
	}
	result->child_reaped=true;
	result->status=status;
	if((r=imagex_error(status)))return r;
	result->target_device=target.st_rdev;
	result->applied=true;
	return 0;
}

int wim_mount_output(
	wim_apply_result*result,const char*source,const char*mountpoint,
	const char*filesystem,unsigned long flags,const char*options
){
	struct stat info;
	size_t length;
	if(geteuid()!=0)return EPERM;
	if(!result||!result->applied||result->mounted||!valid_path(source)||
		!valid_path(mountpoint)||!filesystem||!filesystem[0])return EINVAL;
	length=strlen(mountpoint);
	if(length>=sizeof(result->mountpoint))return ENAMETOOLONG;
	if(stat(source,&info))return errno;
	if(!S_ISBLK(info.st_mode))return ENOTBLK;
	if(info.st_rdev!=result->target_device)return EXDEV;
	if(stat(mountpoint,&info))return errno;
	if(!S_ISDIR(info.st_mode))return ENOTDIR;
	if(mount(source,mountpoint,filesystem,flags,options))return errno;
	memcpy(result->mountpoint,mountpoint,length+1);
	result->mounted=true;
	return 0;
}

int wim_unmount_output(wim_apply_result*result){
	if(geteuid()!=0)return EPERM;
	if(!result||!result->mounted||!result->mountpoint[0])return EINVAL;
	if(umount(result->mountpoint))return errno;
	result->mounted=false;
	result->mountpoint[0]='\0';
	return 0;
}
