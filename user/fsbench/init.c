/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/types.h>
#include<unistd.h>

int fsbench_main(int argc,char**argv);

static const char*value(int argc,char**argv,const char*name,const char*fallback){
	size_t length=strlen(name);
	for(int i=1;i<argc;i++){
		if(!strncmp(argv[i],name,length)&&argv[i][length]=='=')return argv[i]+length+1;
	}
	return fallback;
}

static int run(const char*filesystem,const char*drive,const char*mountpoint,const char*offset){
	if(mkdir(mountpoint,0755)<0&&errno!=EEXIST)return 1;
	char mount_options[64];
	if(offset)snprintf(mount_options,sizeof(mount_options),"offset=%s",offset);
	else mount_options[0]=0;
	if(mount(drive,mountpoint,filesystem,0,offset?mount_options:NULL)<0)return 1;
	char*fsbench[]={"fsbench","--filesystem",(char*)filesystem,
		!strcmp(filesystem,"erofs")?(char*)"--read-only":(char*)mountpoint,
		!strcmp(filesystem,"erofs")?(char*)mountpoint:NULL,NULL};
	int status=fsbench_main(!strcmp(filesystem,"erofs")?5:4,fsbench);
	(void)umount(mountpoint);
	return status;
}

int main(int argc,char**argv){
	const char*filesystem=value(argc,argv,"fsbench_fs","unknown");
	const char*drive=value(argc,argv,"fsbench_drive","/dev/vda1");
	const char*mountpoint=value(argc,argv,"fsbench_mount","/mnt");
	const char*offset=value(argc,argv,"fsbench_offset",NULL);
	return run(filesystem,drive,mountpoint,offset);
}
