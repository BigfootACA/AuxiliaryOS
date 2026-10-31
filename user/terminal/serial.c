/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<conf.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stddef.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define SERIAL_DIRECTORY_BUFFER 4096U
#define SERIAL_SETTING_SAVE_STATUS "/gui/serial/save_status"
#define SERIAL_SETTING_DEFAULT_SPEED "/gui/serial/default_speed"
#define SERIAL_SETTING_SPEED "/gui/serial/speed"
#define SERIAL_SETTING_DEFAULT_PORT "/gui/serial/default_port"
#define SERIAL_SETTING_PORT "/gui/serial/port"

/* The Linux getdents64 record; the libc has no readdir. */
typedef struct serial_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}serial_dirent64;

const unsigned terminal_serial_bauds[]={
	50,75,110,134,150,200,300,600,1200,1800,2400,4800,9600,19200,
	38400,57600,115200,230400,460800,500000,576000,921600,1000000,
	1152000,1500000,2000000,2500000,3000000,3500000,4000000,
};

const size_t terminal_serial_baud_count=
	sizeof(terminal_serial_bauds)/sizeof(terminal_serial_bauds[0]);

bool terminal_serial_baud_valid(unsigned baud){
	for(size_t index=0;index<terminal_serial_baud_count;index++)
		if(terminal_serial_bauds[index]==baud)return true;
	return false;
}

bool terminal_serial_port_valid(const char*path){
	size_t length;
	const char*name;
	if(!path||strncmp(path,"/dev/",5))return false;
	length=strlen(path);
	if(length<=5U||length>=TERMINAL_SERIAL_PATH_MAX)return false;
	name=path+5;
	return name[0]&&name[0]!='.'&&path[length-1U]!='/';
}

static speed_t serial_speed(unsigned baud){
	switch(baud){
	case 50:return B50;
	case 75:return B75;
	case 110:return B110;
	case 134:return B134;
	case 150:return B150;
	case 200:return B200;
	case 300:return B300;
	case 600:return B600;
	case 1200:return B1200;
	case 1800:return B1800;
	case 2400:return B2400;
	case 4800:return B4800;
	case 9600:return B9600;
	case 19200:return B19200;
	case 38400:return B38400;
	case 57600:return B57600;
	case 115200:return B115200;
	case 230400:return B230400;
	case 460800:return B460800;
	case 500000:return B500000;
	case 576000:return B576000;
	case 921600:return B921600;
	case 1000000:return B1000000;
	case 1152000:return B1152000;
	case 1500000:return B1500000;
	case 2000000:return B2000000;
	case 2500000:return B2500000;
	case 3000000:return B3000000;
	case 3500000:return B3500000;
	case 4000000:return B4000000;
	default:return 0;
	}
}

int terminal_serial_open(
	void*opaque,const char*path,unsigned baud,int*fd
){
	struct termios attributes;
	speed_t speed=serial_speed(baud);
	int descriptor;
	(void)opaque;
	if(!terminal_serial_port_valid(path)||!speed||!fd){
		errno=EINVAL;
		return -1;
	}
	descriptor=open(path,O_RDWR|O_NONBLOCK|O_CLOEXEC|O_NOCTTY);
	if(descriptor<0)return -1;
	if(tcgetattr(descriptor,&attributes)<0)goto fail;
	cfmakeraw(&attributes);
	attributes.c_cflag&=~(CBAUD|CRTSCTS|PARENB);
	attributes.c_cflag|=CS8|CREAD|CLOCAL|speed;
	attributes.c_iflag&=~(IXON|IXOFF|IXANY);
	if(tcsetattr(descriptor,TCSANOW,&attributes)<0)goto fail;
	*fd=descriptor;
	return 0;
fail:
	{
		int saved=errno;
		(void)close(descriptor);
		errno=saved;
		return -1;
	}
}

static int serial_port_compare(const void*left,const void*right){
	return strcmp(left,right);
}

size_t terminal_serial_ports(
	char ports[][TERMINAL_SERIAL_PATH_MAX],size_t capacity
){
	const size_t minimum=offsetof(serial_dirent64,name)+1U;
	struct stat status;
	uint8_t*buffer;
	ssize_t length;
	size_t count=0;
	int fd;
	if(!ports)return 0;
	if((fd=open("/dev",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return 0;
	if(!(buffer=malloc(SERIAL_DIRECTORY_BUFFER))){(void)close(fd);return 0;}
	for(;;){
		length=getdents64(fd,buffer,SERIAL_DIRECTORY_BUFFER);
		if(length<0)break;
		if(!length)break;
		for(size_t offset=0;offset+minimum<=(size_t)length;){
			serial_dirent64*entry=(void*)(buffer+offset);
			size_t name_space;
			char path[TERMINAL_SERIAL_PATH_MAX];
			if(entry->record_length<minimum||
			   entry->record_length>(size_t)length-offset)goto done;
			offset+=entry->record_length;
			name_space=entry->record_length-offsetof(serial_dirent64,name);
			if(!memchr(entry->name,'\0',name_space))goto done;
			if(strlen(entry->name)<4||strncmp(entry->name,"tty",3)||
			   isdigit((unsigned char)entry->name[3]))continue;
			if(snprintf(path,sizeof(path),"/dev/%s",entry->name)<0||
			   !terminal_serial_port_valid(path))continue;
			if(lstat(path,&status)<0||!S_ISCHR(status.st_mode))continue;
			if(count<capacity)
				strlcpy(ports[count],path,TERMINAL_SERIAL_PATH_MAX);
			count++;
		}
	}
done:
	free(buffer);
	(void)close(fd);
	if(count>capacity)count=capacity;
	qsort(ports,count,TERMINAL_SERIAL_PATH_MAX,serial_port_compare);
	return count;
}

void terminal_serial_settings_init(terminal_serial_settings*settings){
	if(!settings)return;
	memset(settings,0,sizeof(*settings));
	strlcpy(settings->port,TERMINAL_SERIAL_PORT_DEFAULT,sizeof(settings->port));
	settings->speed=TERMINAL_SERIAL_BAUD_DEFAULT;
	settings->save_status=true;
}

static bool serial_setting_int(int bus,const char*path,int64_t*value){
	ipcbus_value*setting=NULL;
	bool result=conf_get(bus,CONF_NAMESPACE_SYSTEM,path,&setting)==0&&
		ipcbus_value_as_int(setting,value);
	ipcbus_value_free(setting);
	return result;
}

static void serial_setting_string(int bus,const char*path,char*text,size_t size){
	ipcbus_value*setting=NULL;
	size_t length=0;
	const char*value;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,path,&setting)==0&&
	   (value=ipcbus_value_as_string(setting,&length))&&length&&length<size){
		memcpy(text,value,length);text[length]=0;
	}
	ipcbus_value_free(setting);
}

void terminal_serial_settings_load(terminal_serial_settings*settings){
	ipcbus_value*setting=NULL;
	int64_t number;
	bool save=true;
	int bus;
	if(!settings)return;
	terminal_serial_settings_init(settings);
	if((bus=ipcbus_create())<0)return;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,SERIAL_SETTING_SAVE_STATUS,&setting)==0)
		(void)ipcbus_value_as_bool(setting,&save);
	ipcbus_value_free(setting);
	settings->save_status=save;
	if(serial_setting_int(bus,SERIAL_SETTING_DEFAULT_SPEED,&number)&&
	   number>0&&number<=UINT32_MAX&&terminal_serial_baud_valid((unsigned)number))
		settings->speed=(unsigned)number;
	serial_setting_string(
		bus,SERIAL_SETTING_DEFAULT_PORT,settings->port,sizeof(settings->port)
	);
	if(save&&serial_setting_int(bus,SERIAL_SETTING_SPEED,&number)&&
	   number>0&&number<=UINT32_MAX&&terminal_serial_baud_valid((unsigned)number))
		settings->speed=(unsigned)number;
	if(save)serial_setting_string(
		bus,SERIAL_SETTING_PORT,settings->port,sizeof(settings->port)
	);
	if(!terminal_serial_port_valid(settings->port))
		strlcpy(settings->port,TERMINAL_SERIAL_PORT_DEFAULT,sizeof(settings->port));
	ipcbus_destroy(bus);
}

int terminal_serial_settings_save(const terminal_serial_settings*settings){
	ipcbus_value*value;
	int bus,result=0;
	if(!settings||!terminal_serial_port_valid(settings->port)||
	   !terminal_serial_baud_valid(settings->speed)){
		errno=EINVAL;
		return -1;
	}
	if(!settings->save_status)return 0;
	if((bus=ipcbus_create())<0)return -1;
	if((value=ipcbus_value_string(settings->port))){
		if(conf_set(bus,CONF_NAMESPACE_SYSTEM,SERIAL_SETTING_PORT,value)<0)result=-1;
		ipcbus_value_free(value);
	}else result=-1;
	if((value=ipcbus_value_int(settings->speed))){
		if(conf_set(bus,CONF_NAMESPACE_SYSTEM,SERIAL_SETTING_SPEED,value)<0)result=-1;
		ipcbus_value_free(value);
	}else result=-1;
	ipcbus_destroy(bus);
	return result;
}
