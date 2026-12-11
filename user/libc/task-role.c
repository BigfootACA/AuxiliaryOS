/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<task-role.h>
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>

static int task_credentials(pid_t pid,ipcbus_result*result,int*bus_out){
	char path[64];
	int bus;
	if(pid<=0||!result||!bus_out){errno=EINVAL;return -1;}
	if(snprintf(path,sizeof(path),"/kernel/task/%d",(int)pid)<0||
		(size_t)snprintf(path,sizeof(path),"/kernel/task/%d",(int)pid)>=sizeof(path)){
		errno=ENAMETOOLONG;
		return -1;
	}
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
