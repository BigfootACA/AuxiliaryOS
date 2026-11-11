/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../user/abootimg/abootimg-image.h"
#include"../user/acpi/acpi-table.h"
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/resource.h>
#include<sys/wait.h>
#include<unistd.h>

static int fixture(const char*path,const void*data,size_t size){
	int fd=open(path,O_CREAT|O_TRUNC|O_WRONLY,0600);
	if(fd<0)return -1;
	if(write(fd,data,size)!=(ssize_t)size){close(fd);return -1;}
	return close(fd);
}

static int test(const char*destination,const char*source,unsigned operation){
	char buffer[16]={0};
	int status,fd;
	pid_t child;
	if(fixture(destination,"original",8)<0)return 1;
	child=fork();
	if(!child){
		struct rlimit limit={1,1};
		abootimg_image image;
		char error[128];
		int result;
		signal(SIGXFSZ,SIG_IGN);
		if(setrlimit(RLIMIT_FSIZE,&limit)<0)_exit(2);
		abootimg_image_init(&image);
		image.kernel.data=(unsigned char*)"kernel contents";
		image.kernel.size=strlen((const char*)image.kernel.data);
		if(operation==0)
			result=abootimg_image_save_file(destination,&image,error,sizeof(error));
		else if(operation==1)
			result=abootimg_image_extract(&image,destination,NULL,NULL,NULL,NULL,error,sizeof(error));
		else result=acpi_table_save(source,destination,error,sizeof(error));
		_exit(result<0?0:3);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))return 1;
	if((fd=open(destination,O_RDONLY))<0)return 1;
	ssize_t size=read(fd,buffer,sizeof(buffer));
	close(fd);
	return size!=8||memcmp(buffer,"original",8);
}

int main(int argc,char**argv){
	unsigned char table[64]={0};
	char directory[1024],destination[1024],source[1024];
	unsigned failures=0;
	if(argc!=2||snprintf(directory,sizeof(directory),"%s/atomic-test.XXXXXX",argv[1])>=
		(int)sizeof(directory)||!mkdtemp(directory))return 2;
	if(snprintf(destination,sizeof(destination),"%s/dest",directory)>=
		(int)sizeof(destination)||snprintf(source,sizeof(source),"%s/source",directory)>=
		(int)sizeof(source)){rmdir(directory);return 2;}
	memcpy(table,"DSDT",4);
	table[4]=64;
	if(fixture(source,table,sizeof(table))<0){rmdir(directory);return 2;}
	for(unsigned index=0;index<3;index++){
		if(test(destination,source,index)){
			printf("FAIL atomic operation %u\n",index);
			failures++;
		}
	}
	unlink(source),unlink(destination);
	rmdir(directory);
	if(!failures)puts("atomic app save tests passed");
	return failures?1:0;
}
