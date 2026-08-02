/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ktools.h"
#include<linux/i2c-dev.h>

bool ktool_i2c_parse(const char*text,uint32_t limit,uint32_t*out){
	uint64_t value;
	if(!ktool_parse_u64(text,&value,0)||value>limit)return false;
	if(out)*out=(uint32_t)value;
	return true;
}

bool ktool_i2c_address(const char*text,bool all,uint16_t*out){
	uint32_t value;
	if(!ktool_i2c_parse(text,0x7f,&value))return false;
	if(!all&&(value<0x08||value>0x77))return false;
	if(out)*out=(uint16_t)value;
	return true;
}

int ktool_i2c_open(const char*bus){
	char path[64];
	uint64_t number;
	int n;
	if(!bus||!*bus){errno=EINVAL;return -1;}
	if(strchr(bus,'/')){
		if(strlen(bus)>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
		strlcpy(path,bus,sizeof(path));
	}else if(!strncmp(bus,"i2c-",4)){
		n=(int)snprintf(path,sizeof(path),"/dev/%s",bus);
		if(n<0||(size_t)n>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	}else{
		if(!ktool_parse_u64(bus,&number,10)||number>0xfffff){
			errno=EINVAL;
			return -1;
		}
		n=(int)snprintf(path,sizeof(path),"/dev/i2c-%llu",
			(unsigned long long)number);
		if(n<0||(size_t)n>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	}
	return open(path,O_RDWR);
}

int ktool_i2c_slave(int fd,uint16_t address,bool force){
	return ioctl(fd,force?I2C_SLAVE_FORCE:I2C_SLAVE,(unsigned long)address);
}

int ktool_i2c_pec(int fd,bool enabled){
	return ioctl(fd,I2C_PEC,(unsigned long)enabled);
}

int ktool_i2c_smbus(
	int fd,uint8_t direction,uint8_t command,uint32_t size,
	union i2c_smbus_data*data
){
	struct i2c_smbus_ioctl_data request={
		.read_write=direction,.command=command,.size=size,.data=data,
	};
	return ioctl(fd,I2C_SMBUS,&request);
}

int ktool_i2c_rdwr(int fd,struct i2c_msg*messages,uint32_t count){
	struct i2c_rdwr_ioctl_data request={.msgs=messages,.nmsgs=count};
	int result=ioctl(fd,I2C_RDWR,&request);
	if(result<0)return -1;
	if((uint32_t)result!=count){errno=EIO;return -1;}
	return 0;
}

int ktool_i2c_confirm(bool yes,const char*operation){
	char answer=0,discard;
	ssize_t got;
	if(yes)return 0;
	printf("WARNING! This program can confuse your I2C bus, cause data loss "
	       "and worse!\n%s? [Y/n] ",operation?:"Continue");
	for(;;){
		got=read(0,&answer,1);
		if(got<0&&errno==EINTR)continue;
		break;
	}
	if(got<=0){
		if(!got)errno=ECANCELED;
		return -1;
	}
	if(got>0&&answer!='\n')while(read(0,&discard,1)>0&&discard!='\n');
	if(answer=='y'||answer=='Y'||answer=='\n')return 0;
	errno=ECANCELED;
	return -1;
}

void ktool_i2c_failure(const char*operation){
	int saved=errno;
	ktool_error("%s: %s",operation,strerror(saved));
}
