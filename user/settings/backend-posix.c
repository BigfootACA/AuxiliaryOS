/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<arpa/inet.h>
#include<errno.h>
#include<ipcbus.h>
#include<net/if.h>
#include<stdio.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<sys/utsname.h>
#include<unistd.h>

#ifndef SETTINGS_SYSTEM_PATH
#define SETTINGS_SYSTEM_PATH "/kernel/system"
#endif

static void settings_copy_text(char*destination,size_t size,const char*source){
	if(!size)return;
	if(!source)source="";
	strncpy(destination,source,size-1);
	destination[size-1]=0;
}

static int settings_network_ioctl(
	int fd,unsigned long action,const char*name,struct ifreq*request
){
	memset(request,0,sizeof(*request));
	settings_copy_text(request->ifr_name,sizeof(request->ifr_name),name);
	return ioctl(fd,action,request);
}

static int settings_posix_network(void*opaque,settings_network_info*info){
	struct if_nameindex*names;
	int fd,saved=0;
	(void)opaque;
	if(!info){errno=EINVAL;return -1;}
	settings_network_info_reset(info);
	if((fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0))<0)return -1;
	if(!(names=if_nameindex())){saved=errno;close(fd);errno=saved;return -1;}
	for(struct if_nameindex*name=names;name->if_index&&name->if_name;name++){
		settings_network_interface*item;
		struct ifreq request;
		if(settings_network_info_reserve(info,info->count+1U)<0){
			saved=errno;
			break;
		}
		item=&info->interfaces[info->count++];
		item->index=name->if_index,item->mtu=-1;
		settings_copy_text(item->name,sizeof(item->name),name->if_name);
		if(settings_network_ioctl(fd,SIOCGIFFLAGS,item->name,&request)==0)
			item->flags=(unsigned)(uint16_t)request.ifr_flags;
		if(settings_network_ioctl(fd,SIOCGIFMTU,item->name,&request)==0)
			item->mtu=request.ifr_mtu;
		if(settings_network_ioctl(fd,SIOCGIFHWADDR,item->name,&request)==0){
			memcpy(item->mac,request.ifr_hwaddr.sa_data,sizeof(item->mac));
			item->mac_valid=true;
		}
		if(settings_network_ioctl(fd,SIOCGIFADDR,item->name,&request)==0&&
			request.ifr_addr.sa_family==AF_INET&&inet_ntop(
				AF_INET,&((struct sockaddr_in*)&request.ifr_addr)->sin_addr,
				item->ipv4,sizeof(item->ipv4)
			))item->address_valid=true;
		if(item->address_valid&&settings_network_ioctl(
			fd,SIOCGIFNETMASK,item->name,&request
		)==0&&request.ifr_netmask.sa_family==AF_INET)
			(void)inet_ntop(
				AF_INET,&((struct sockaddr_in*)&request.ifr_netmask)->sin_addr,
				item->netmask,sizeof(item->netmask)
			);
	}
	if_freenameindex(names);
	if(close(fd)<0&&!saved)saved=errno;
	if(saved){errno=saved;return -1;}
	return 0;
}

static void settings_parse_meminfo(settings_system_info*info){
	char line[192],name[32],unit[16];
	unsigned long long value;
	FILE*file=fopen("/proc/meminfo","r");
	if(!file)return;
	while(fgets(line,sizeof(line),file)){
		if(sscanf(line,"%31[^:]: %llu %15s",name,&value,unit)<2)continue;
		if(!strcmp(name,"MemTotal"))info->memory_total_kib=value;
		else if(!strcmp(name,"MemFree"))info->memory_free_kib=value;
		else if(!strcmp(name,"MemAvailable"))info->memory_available_kib=value;
	}
	(void)fclose(file);
}

static bool settings_read_memory_bus(settings_system_info*info){
	ipcbus_result result={0};
	int64_t total,free,available;
	int bus;
	bool valid=false;
	if((bus=ipcbus_create())<0)return false;
	result.timeout_ms=1000;
	if(ipcbus_read_property(bus,SETTINGS_SYSTEM_PATH,"Memory",&result)<0||
		result.status<0)goto done;
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"total_bytes"),&total)||
		!ipcbus_view_int(ipcbus_view_get(result.value,"free_bytes"),&free)||
		total<=0||free<0)goto done;
	info->memory_total_kib=(uint64_t)total/1024U;
	info->memory_free_kib=(uint64_t)free/1024U;
	if(ipcbus_view_int(ipcbus_view_get(result.value,"available_bytes"),&available)&&
		available>=0)info->memory_available_kib=(uint64_t)available/1024U;
	else info->memory_available_kib=info->memory_free_kib;
	valid=info->memory_total_kib!=0;
done:
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return valid;
}

static void settings_parse_cpuinfo(settings_system_info*info){
	char line[256];
	FILE*file=fopen("/proc/cpuinfo","r");
	if(!file)return;
	while(fgets(line,sizeof(line),file)){
		char*colon=strchr(line,':'),*value;
		if(!strncmp(line,"processor",9)&&colon)info->cpu_count++;
		if(info->cpu_name[0]||!colon)continue;
		if(strncmp(line,"model name",10)&&strncmp(line,"Hardware",8)&&
			strncmp(line,"Processor",9))continue;
		value=colon+1;
		while(*value==' '||*value=='\t')value++;
		value[strcspn(value,"\r\n")]=0;
		settings_copy_text(info->cpu_name,sizeof(info->cpu_name),value);
	}
	(void)fclose(file);
}

static int settings_posix_system(void*opaque,settings_system_info*info){
	struct utsname name;
	(void)opaque;
	if(!info){errno=EINVAL;return -1;}
	memset(info,0,sizeof(*info));
	if(uname(&name)<0)return -1;
	settings_copy_text(info->sysname,sizeof(info->sysname),name.sysname);
	settings_copy_text(info->nodename,sizeof(info->nodename),name.nodename);
	settings_copy_text(info->release,sizeof(info->release),name.release);
	settings_copy_text(info->version,sizeof(info->version),name.version);
	settings_copy_text(info->machine,sizeof(info->machine),name.machine);
	if(!settings_read_memory_bus(info))settings_parse_meminfo(info);
	settings_parse_cpuinfo(info);
	if(!info->cpu_count)info->cpu_count=1;
	return 0;
}

const settings_backend_ops settings_posix_backend={
	.network=settings_posix_network,
	.system=settings_posix_system,
};
