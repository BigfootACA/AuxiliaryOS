/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<assert.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>
#include"wim.h"

static uid_t euid;
static bool interrupt_wait=true,fail_unmount=true;
static unsigned mounts,unmounts;

uid_t __wrap_geteuid(void){return euid;}

int __wrap_stat(const char*path,struct stat*info){
	memset(info,0,sizeof(*info));
	if(!strcmp(path,"/target")||!strcmp(path,"/alias")){
		info->st_mode=S_IFBLK;
		info->st_rdev=1;
	}else if(!strcmp(path,"/wrong-device")){
		info->st_mode=S_IFBLK;
		info->st_rdev=2;
	}else if(!strcmp(path,"/mount"))info->st_mode=S_IFDIR;
	else if(!strcmp(path,"/regular"))info->st_mode=S_IFREG;
	else{errno=ENOENT;return -1;}
	return 0;
}

int __wrap_mount(const char*source,const char*path,const char*filesystem,
	unsigned long flags,const void*options){
	assert(!strcmp(source,"/alias")&&!strcmp(path,"/mount"));
	assert(!strcmp(filesystem,"ntfs")&&!flags&&!options);
	mounts++;
	return 0;
}

int __wrap_umount(const char*path){
	assert(!strcmp(path,"/mount"));
	unmounts++;
	if(fail_unmount){errno=EBUSY;return -1;}
	return 0;
}

pid_t __real_waitpid(pid_t child,int*status,int flags);
pid_t __wrap_waitpid(pid_t child,int*status,int flags){
	if(interrupt_wait){interrupt_wait=false;errno=EINTR;return -1;}
	return __real_waitpid(child,status,flags);
}

int main(int argc,char**argv){
	if(argc>1){
		assert(!strcmp(argv[1],"apply")&&!strcmp(argv[3],"1"));
		assert(!strcmp(argv[4],"/target"));
		if(!strcmp(argv[2],"/wim"))return 0;
		for(unsigned i=0;i<4096;i++)fputs("imagex diagnostic\n",stderr);
		return 18;
	}
	wim_apply_result result={0};
	wim_apply_request request;
	char mountpoint[]="/mount";
	wim_apply_request_init(&request);
	request.source="/wim";
	request.target="/target";
	assert(!wim_apply(&request,&result)&&result.applied&&!interrupt_wait);
	assert(result.child_reaped&&WIFEXITED(result.status));
	assert(wim_apply(NULL,&result)==EINVAL&&!result.applied&&!result.child_reaped);
	assert(wim_mount_output(&result,"/alias",mountpoint,"ntfs",0,NULL)==EINVAL);
	request.source="/invalid-image";
	assert(wim_apply(&request,&result)==EINVAL&&!result.applied&&result.child_reaped);
	assert(WEXITSTATUS(result.status)==18&&strstr(result.diagnostic,"imagex diagnostic"));
	assert(strlen(result.diagnostic)==sizeof(result.diagnostic)-1);
	request.source="/wim";
	assert(!wim_apply(&request,&result));
	euid=1000;
	assert(wim_apply(&request,&result)==EPERM&&!result.applied);
	assert(wim_mount_output(&result,"/alias",mountpoint,"ntfs",0,NULL)==EPERM);
	assert(wim_unmount_output(&result)==EPERM);
	euid=0;
	assert(!wim_apply(&request,&result));
	assert(wim_mount_output(&result,"/regular",mountpoint,"ntfs",0,NULL)==ENOTBLK);
	assert(wim_mount_output(&result,"/wrong-device",mountpoint,"ntfs",0,NULL)==EXDEV);
	assert(wim_mount_output(&result,"/alias","/absent","ntfs",0,NULL)==ENOENT);
	assert(wim_mount_output(&result,"/alias","/regular","ntfs",0,NULL)==ENOTDIR);
	assert(!wim_mount_output(&result,"/alias",mountpoint,"ntfs",0,NULL));
	assert(mounts==1&&result.mounted&&wim_apply(&request,&result)==EBUSY);
	mountpoint[1]='X';
	assert(wim_unmount_output(&result)==EBUSY&&result.mounted);
	fail_unmount=false;
	assert(!wim_unmount_output(&result)&&!result.mounted&&unmounts==2);
	puts("PASS libwim API lifecycle");
	return 0;
}
