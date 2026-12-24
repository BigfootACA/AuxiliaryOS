/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "battery.h"
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DESKTOP_SHELL_BATTERY_DIRECTORY_BUFFER 2048U

/* The Linux getdents64 record; the libc has no readdir. */
typedef struct desktop_shell_battery_dirent{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}desktop_shell_battery_dirent;

typedef struct desktop_shell_battery_sum{
	long long charge_now;
	long long charge_full;
	long long capacity;
	unsigned capacity_count;
	bool charging;
}desktop_shell_battery_sum;

/* One attribute of one supply, without its trailing newline. */
static int desktop_shell_battery_attribute(
	const char *root,const char *supply,const char *name,char *value,size_t size
){
	char path[512];
	ssize_t length;
	int fd,written,saved;
	written=snprintf(path,sizeof(path),"%s/%s/%s",root,supply,name);
	if(written<0||(size_t)written>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	length=read(fd,value,size-1U);
	saved=errno;
	(void)close(fd);
	if(length<0){errno=saved;return -1;}
	while(length>0&&(value[length-1]=='\n'||value[length-1]=='\r'))length--;
	value[length]=0;
	return 0;
}

static int desktop_shell_battery_number(
	const char *root,const char *supply,const char *name,long long *number
){
	char value[64],*end;
	if(desktop_shell_battery_attribute(root,supply,name,value,sizeof(value))<0)return -1;
	errno=0;
	*number=strtoll(value,&end,10);
	if(errno||end==value||*end){errno=EINVAL;return -1;}
	return 0;
}

static void desktop_shell_battery_add(
	const char *root,const char *supply,desktop_shell_battery_sum *sum
){
	char type[32],status[32];
	long long now,full,capacity;
	if(desktop_shell_battery_attribute(root,supply,"type",type,sizeof(type))<0||
		strcmp(type,"Battery"))return;
	if(desktop_shell_battery_attribute(root,supply,"status",status,sizeof(status))==0&&
		!strcmp(status,"Charging"))sum->charging=true;
	if(desktop_shell_battery_number(root,supply,"charge_now",&now)==0&&
		desktop_shell_battery_number(root,supply,"charge_full",&full)==0&&full>0&&now>=0){
		sum->charge_now+=now;
		sum->charge_full+=full;
	}else if(desktop_shell_battery_number(root,supply,"capacity",&capacity)==0&&
		capacity>=0&&capacity<=100){
		sum->capacity+=capacity;
		sum->capacity_count++;
	}
}

int desktop_shell_battery_read(const char *root,desktop_shell_battery *battery){
	const size_t minimum=offsetof(desktop_shell_battery_dirent,name)+1U;
	desktop_shell_battery_sum sum={0};
	char *buffer;
	ssize_t length;
	int fd,saved=0;
	if(!battery){errno=EINVAL;return -1;}
	*battery=(desktop_shell_battery){0};
	if(!root)root=DESKTOP_SHELL_POWER_SUPPLY_ROOT;
	if((fd=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	if(!(buffer=malloc(DESKTOP_SHELL_BATTERY_DIRECTORY_BUFFER))){
		(void)close(fd);
		errno=ENOMEM;
		return -1;
	}
	while((length=getdents64(fd,buffer,DESKTOP_SHELL_BATTERY_DIRECTORY_BUFFER))!=0){
		if(length<0){
			if(errno==EINTR)continue;
			saved=errno;
			break;
		}
		for(size_t offset=0;offset+minimum<=(size_t)length;){
			desktop_shell_battery_dirent *entry=(void *)(buffer+offset);
			size_t space;
			if(entry->record_length<minimum||entry->record_length>(size_t)length-offset){
				saved=EIO;
				break;
			}
			offset+=entry->record_length;
			space=entry->record_length-offsetof(desktop_shell_battery_dirent,name);
			if(!memchr(entry->name,'\0',space)||entry->name[0]=='.')continue;
			desktop_shell_battery_add(root,entry->name,&sum);
		}
		if(saved)break;
	}
	free(buffer);
	(void)close(fd);
	if(saved){errno=saved;return -1;}
	battery->charging=sum.charging;
	if(sum.charge_full>0){
		long long percent=(sum.charge_now*100+sum.charge_full/2)/sum.charge_full;
		/* Packs that report by charge and packs that report only a level average evenly. */
		if(sum.capacity_count)percent=(percent+sum.capacity)/(long long)(sum.capacity_count+1U);
		battery->percent=(uint32_t)(percent>100?100:percent);
		battery->present=true;
	}else if(sum.capacity_count){
		battery->percent=(uint32_t)(sum.capacity/sum.capacity_count);
		battery->present=true;
	}
	return 0;
}

int desktop_shell_battery_watch(int bus,ipcbus_event_cb changed,void *userdata){
	return ipcbus_watch_property(bus,"/system/power","Battery",changed,userdata);
}
