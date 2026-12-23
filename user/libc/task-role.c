/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<task-role.h>
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>
#include<fcntl.h>
#include<stdlib.h>
#include<unistd.h>

int task_lookup_path_bus(int bus,pid_t pid,char*path,size_t size){
	if(bus<0||pid<=0||!path||!size){errno=EINVAL;return -1;}
	if(pid==getpid()){
		ipcbus_result*self=calloc(1,sizeof(*self));
		if(!self){errno=ENOMEM;return -1;}
		int r=ipcbus_call_method(bus,"/kernel/task","Self",NULL,self);
		int status=self->status;
		const char*value=r<0||self->status<0?NULL:
			ipcbus_view_string(ipcbus_view_get(self->value,"path"),NULL);
		if(!value){
			ipcbus_result_release(bus,self);
			free(self);
			if(!r&&status<0)errno=(int)-status;
			return -1;
		}
		if(strlcpy(path,value,size)>=size){
			ipcbus_result_release(bus,self);
			free(self);
			errno=ENAMETOOLONG;
			return -1;
		}
		ipcbus_result_release(bus,self);
		free(self);
		return 0;
	}
	ipcbus_writer request;
	ipcbus_result reply={0};
	ipcbus_writer_init(&request,NULL,0);
	ipcbus_write_map_begin(&request);
	ipcbus_write_key(&request,"pid");ipcbus_write_int(&request,pid);
	ipcbus_write_map_end(&request);
	int r=ipcbus_call_method_writer(bus,"/kernel/task","Lookup",&request,&reply);
	ipcbus_writer_fini(&request);
	if(r<0||reply.status<0){
		int saved=r<0?errno:(int)-reply.status;
		if(!r)ipcbus_result_release(bus,&reply);
		errno=saved?:ESRCH;
		return -1;
	}
	const char*value=ipcbus_view_string(ipcbus_view_get(reply.value,"path"),NULL);
	if(!value||strlcpy(path,value,size)>=size){
		ipcbus_result_release(bus,&reply);
		errno=value?ENAMETOOLONG:EPROTO;
		return -1;
	}
	ipcbus_result_release(bus,&reply);
	return 0;
}

int task_lookup_start_bus(int bus,pid_t pid,uint64_t*start_ns){
	ipcbus_writer request;
	ipcbus_result reply={0};
	int64_t start;
	int r;
	if(bus<0||pid<=0||!start_ns){errno=EINVAL;return -1;}
	ipcbus_writer_init(&request,NULL,0);
	ipcbus_write_map_begin(&request);
	ipcbus_write_key(&request,"pid");ipcbus_write_int(&request,pid);
	ipcbus_write_map_end(&request);
	r=ipcbus_call_method_writer(bus,"/kernel/task","Lookup",&request,&reply);
	ipcbus_writer_fini(&request);
	if(r<0)return -1;
	if(reply.status<0)r=(int)-reply.status;
	else if(!ipcbus_view_int(ipcbus_view_get(reply.value,"start_ns"),&start)||start<=0)r=EPROTO;
	else *start_ns=(uint64_t)start;
	ipcbus_result_release(bus,&reply);
	if(r){errno=r;return -1;}
	return 0;
}

int task_lookup_path(pid_t pid,char*path,size_t size){
	int bus=ipcbus_create();
	int result;
	if(bus<0)return -1;
	result=task_lookup_path_bus(bus,pid,path,size);
	ipcbus_destroy(bus);
	return result;
}

static int task_credentials(pid_t pid,ipcbus_result*result,int*bus_out){
	char path[64];
	int bus;
	if(pid<=0||!result||!bus_out){errno=EINVAL;return -1;}
	if(task_lookup_path(pid,path,sizeof(path))<0)return -1;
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
