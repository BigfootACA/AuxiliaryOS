/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/types.h>
#include<unistd.h>
#include<ipcbus.h>

int fsbench_main(int argc,char**argv);

static char*value(const char*line,const char*name,const char*fallback){
	char*key,*end;
	size_t length;
	char*copy=strdup(line);
	if(!copy)return NULL;
	key=copy;
	length=strlen(name);
	while(key&&*key){
		while(*key==' ')key++;
		end=strchr(key,' ');
		if(end)*end=0;
		if(!strncmp(key,name,length)&&key[length]=='='){
			char*result=strdup(key+length+1);
			free(copy);
			return result;
		}
		key=end?end+1:NULL;
	}
	free(copy);
	return fallback?strdup(fallback):NULL;
}

static int run(const char*filesystem,const char*drive,const char*mountpoint,
	const char*offset,const char*metadata_files){
	if(mkdir(mountpoint,0755)<0&&errno!=EEXIST)return 1;
	char mount_options[64];
	unsigned long flags=0;
	if(!strcmp(filesystem,"erofs")){
		flags=MS_RDONLY;
		/* EROFS is an optionless optical driver; read-only is a flag. */
		mount_options[0]=0;
	}else if(offset)snprintf(mount_options,sizeof(mount_options),"rw,offset=%s",offset);
	else strlcpy(mount_options,"rw",sizeof(mount_options));
	if(mount(drive,mountpoint,filesystem,flags,
		!strcmp(filesystem,"erofs")?NULL:mount_options)<0){
		fprintf(stderr,"fsbench: mount %s on %s failed: %s\n",
			drive,mountpoint,strerror(errno));
		return 1;
	}
	char*fsbench[]={"fsbench","--filesystem",(char*)filesystem,
		!strcmp(filesystem,"erofs")?(char*)"--read-only":(char*)mountpoint,
		!strcmp(filesystem,"erofs")?(char*)mountpoint:NULL,
		NULL,NULL,NULL};
	int argc=!strcmp(filesystem,"erofs")?5:4;
	if(metadata_files){
		fsbench[argc++]=(char*)"--metadata-files";
		fsbench[argc++]=(char*)metadata_files;
	}
	int status=fsbench_main(argc,fsbench);
	(void)umount(mountpoint);
	return status;
}

int main(void){
	ipcbus_result reply={0};
	int bus=ipcbus_create();
	if(bus<0)return 1;
	if(ipcbus_read_property(bus,"/kernel/boot","CommandLine",&reply)<0){
		ipcbus_destroy(bus);
		return 1;
	}
	const char*line=ipcbus_view_string(reply.value,NULL);
	char*filesystem=line?value(line,"fsbench_fs","unknown"):NULL;
	char*drive=line?value(line,"fsbench_drive","/dev/vda1"):NULL;
	char*mountpoint=line?value(line,"fsbench_mount","/mnt"):NULL;
	char*offset=line?value(line,"fsbench_offset",NULL):NULL;
	char*metadata_files=line?value(line,"fsbench_metadata_files",NULL):NULL;
	ipcbus_result_release(bus,&reply);
	ipcbus_destroy(bus);
	int status=filesystem&&drive&&mountpoint?
		run(filesystem,drive,mountpoint,offset,metadata_files):1;
	free(filesystem);free(drive);free(mountpoint);free(offset);
	free(metadata_files);
	return status;
}
