/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/types.h>
#include<unistd.h>

int fsbench_main(int argc,char**argv);

static char*value(const char*name,const char*fallback){
	static char line[8192];
	FILE*file=fopen("/proc/cmdline","r");
	char*key,*end;
	size_t length;
	if(!file)return fallback?strdup(fallback):NULL;
	if(!fgets(line,sizeof(line),file)){
		fclose(file);
		return fallback?strdup(fallback):NULL;
	}
	fclose(file);
	line[strcspn(line,"\r\n")]=0;
	key=line;
	length=strlen(name);
	while(key&&*key){
		while(*key==' ')key++;
		end=strchr(key,' ');
		if(end)*end=0;
		if(!strncmp(key,name,length)&&key[length]=='='){
			char*result=strdup(key+length+1);
			if(result)return result;
			break;
		}
		key=end?end+1:NULL;
	}
	return fallback?strdup(fallback):NULL;
}

static int run(const char*filesystem,const char*drive,const char*mountpoint,const char*offset){
	if(mkdir(mountpoint,0755)<0&&errno!=EEXIST)return 1;
	char mount_options[64];
	unsigned long flags=0;
	if(offset)snprintf(mount_options,sizeof(mount_options),"offset=%s",offset);
	else mount_options[0]=0;
	if(!strcmp(filesystem,"erofs"))flags=MS_RDONLY;
	if(mount(drive,mountpoint,filesystem,flags,offset?mount_options:NULL)<0){
		fprintf(stderr,"fsbench: mount %s on %s failed: %s\n",
			drive,mountpoint,strerror(errno));
		return 1;
	}
	char*fsbench[]={"fsbench","--filesystem",(char*)filesystem,
		!strcmp(filesystem,"erofs")?(char*)"--read-only":(char*)mountpoint,
		!strcmp(filesystem,"erofs")?(char*)mountpoint:NULL,NULL};
	int status=fsbench_main(!strcmp(filesystem,"erofs")?5:4,fsbench);
	(void)umount(mountpoint);
	return status;
}

int main(void){
	char*filesystem=value("fsbench_fs","unknown");
	char*drive=value("fsbench_drive","/dev/vda1");
	char*mountpoint=value("fsbench_mount","/mnt");
	char*offset=value("fsbench_offset",NULL);
	int status=filesystem&&drive&&mountpoint?
		run(filesystem,drive,mountpoint,offset):1;
	free(filesystem);free(drive);free(mountpoint);free(offset);
	return status;
}
