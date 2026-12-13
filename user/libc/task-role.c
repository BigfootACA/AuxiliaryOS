/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<task-role.h>
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>
#include<fcntl.h>
#include<stdlib.h>
#include<unistd.h>

static int task_path(pid_t pid,char*path,size_t size){
	if(pid==getpid()){
		ipcbus_result*self=calloc(1,sizeof(*self));
		if(!self){errno=ENOMEM;return -1;}
		int bus=ipcbus_create();
		if(bus<0){free(self);return -1;}
		int r=ipcbus_call_method(bus,"/kernel/task","Self",NULL,self);
		int status=self->status;
		const char*value=r<0||self->status<0?NULL:
			ipcbus_view_string(ipcbus_view_get(self->value,"path"),NULL);
		if(!value){
			ipcbus_result_release(bus,self);
			ipcbus_destroy(bus);
			free(self);
			if(!r&&status<0)errno=(int)-status;
			return -1;
		}
		if(strlcpy(path,value,size)>=size){
			ipcbus_result_release(bus,self);
			ipcbus_destroy(bus);
			free(self);
			errno=ENAMETOOLONG;
			return -1;
		}
		ipcbus_result_release(bus,self);
		ipcbus_destroy(bus);
		free(self);
		return 0;
	}
	char status_path[64];
	if(snprintf(status_path,sizeof(status_path),"/proc/%d/status",(int)pid)<0||
		(size_t)snprintf(status_path,sizeof(status_path),"/proc/%d/status",(int)pid)>=sizeof(status_path)){
		errno=ENAMETOOLONG;
		return -1;
	}
	int fd=open(status_path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	char*text=malloc(4096);
	if(!text){close(fd);errno=ENOMEM;return -1;}
	ssize_t n=read(fd,text,4095);
	close(fd);
	if(n<=0){free(text);errno=ESRCH;return -1;}
	text[n]=0;
	char*line=strstr(text,"NStgid:\t");
	if(!line){free(text);errno=ESRCH;return -1;}
	char*end;
	long global=strtol(line+7,&end,10);
	if(global<=0||end==line+7){free(text);errno=ESRCH;return -1;}
	free(text);
	if(snprintf(path,size,"/kernel/task/%ld",global)<0||
		(size_t)snprintf(path,size,"/kernel/task/%ld",global)>=size){
		errno=ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static int task_credentials(pid_t pid,ipcbus_result*result,int*bus_out){
	char path[64];
	int bus;
	if(pid<=0||!result||!bus_out){errno=EINVAL;return -1;}
	if(task_path(pid,path,sizeof(path))<0)return -1;
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_read_property(bus,path,"Credentials",result)<0){
		int saved=errno;
		ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
	*bus_out=bus;
	return 0;
}

int task_role(pid_t pid){
	ipcbus_result result={0};
	int bus,role=TASK_ROLE_NONE;
	int64_t value;
	if(task_credentials(pid,&result,&bus)<0)return -1;
	if(ipcbus_view_int(ipcbus_view_get(result.value,"role"),&value)&&
		value>=TASK_ROLE_NONE&&value<=TASK_ROLE_ACCESSIBILITY)
		role=(int)value;
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return role;
}

int task_role_unit(pid_t pid,char*buffer,size_t size){
	ipcbus_result result={0};
	int bus;
	const char*unit;
	if(!buffer||!size){errno=EINVAL;return -1;}
	buffer[0]=0;
	if(task_credentials(pid,&result,&bus)<0)return -1;
	unit=ipcbus_view_string(ipcbus_view_get(result.value,"role_unit"),NULL);
	if(!unit){ipcbus_result_release(bus,&result);ipcbus_destroy(bus);errno=EPROTO;return -1;}
	if(strlcpy(buffer,unit,size)>=size){
		ipcbus_result_release(bus,&result);ipcbus_destroy(bus);errno=ENOSPC;return -1;
	}
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return 0;
}
