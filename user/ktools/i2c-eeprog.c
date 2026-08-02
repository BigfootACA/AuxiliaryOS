/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ktools.h"
#include<linux/i2c-dev.h>

extern char**environ;
extern bool ktool_i2c_parse(const char*,uint32_t,uint32_t*);
extern bool ktool_i2c_address(const char*,bool,uint16_t*);
extern int ktool_i2c_open(const char*);
extern int ktool_i2c_rdwr(int,struct i2c_msg*,uint32_t);
extern int ktool_i2c_confirm(bool,const char*);
extern void ktool_i2c_failure(const char*);

static void usage(void){
	puts("Usage: eeprog [-fqxdh] [-16|-8] [-r addr[:count] | -w addr] "
	     "/dev/i2c-N i2c-address");
}

static const char*environment(const char*name){
	size_t length=strlen(name);
	for(size_t i=0;environ&&environ[i];i++)if(!strncmp(environ[i],name,length)&&
	   environ[i][length]=='=')return environ[i]+length+1;
	return NULL;
}

static bool read_range(const char*text,uint32_t*address,uint32_t*count){
	char copy[64],*colon;
	if(!text||strlen(text)>=sizeof(copy))return false;
	strlcpy(copy,text,sizeof(copy));colon=strchr(copy,':');
	if(colon)*colon++=0;
	if(!ktool_i2c_parse(copy,0xffffff,address))return false;
	*count=1;
	return !colon||(ktool_i2c_parse(colon,0xffffff,count)&&*count);
}

static int eeprom_transfer(int fd,uint16_t base,uint32_t offset,bool wide,
	uint8_t*data,uint16_t length,bool read_data){
	uint8_t command[2];uint16_t address=base;
	struct i2c_msg messages[2];
	int command_length=wide?2:1;
	if(wide)command[0]=(uint8_t)(offset>>8),command[1]=(uint8_t)offset;
	else command[0]=(uint8_t)offset,address=(uint16_t)(base+((offset>>8)&7));
	messages[0]=(struct i2c_msg){.addr=address,.len=(uint16_t)command_length,
		.buf=command};
	if(read_data){
		messages[1]=(struct i2c_msg){.addr=address,.flags=I2C_M_RD,
			.len=length,.buf=data};
		return ktool_i2c_rdwr(fd,messages,2);
	}
	uint8_t output[3]={command[0],command[1],*data};
	if(!wide)output[1]=*data;
	messages[0].len=(uint16_t)(command_length+1);messages[0].buf=output;
	return ktool_i2c_rdwr(fd,messages,1);
}

int eeprog_main(int argc,char**argv){
	bool force=false,quiet=false,hex=false,dummy=false,wide=false;
	bool reading=false,writing=false;
	const char*device=NULL,*address_text=NULL,*action=NULL;
	uint32_t start=0,count=0,address32;uint16_t address;
	int fd=-1,result=1;
	for(int at=1;at<argc;at++){
		const char*o=argv[at];
		if(!strcmp(o,"-h")||!strcmp(o,"--help")){usage();return 0;}
		if(!strcmp(o,"-16")){wide=true;continue;}
		if(!strcmp(o,"-8")){wide=false;continue;}
		if(!strcmp(o,"-r")||!strcmp(o,"-w")){
			if(++at>=argc||action){usage();return 1;}
			action=argv[at];reading=o[1]=='r';writing=!reading;continue;
		}
		if(o[0]=='-'&&o[1]){
			for(o++;*o;o++)switch(*o){case 'f':force=true;break;
				case 'q':quiet=true;break;case 'x':hex=true;break;
				case 'd':dummy=true;break;default:usage();return 1;}
			continue;
		}
		if(!device)device=o;else if(!address_text)address_text=o;
		else{usage();return 1;}
	}
	if(!device)device=environment("EEPROG_DEV");
	if(!address_text)address_text=environment("EEPROG_I2C_ADDR");
	if(!device||!address_text||!action||
	   !ktool_i2c_address(address_text,true,&address)){
		usage();return 1;
	}
	if(reading){if(!read_range(action,&start,&count)){
		ktool_error("invalid read range");return 1;}}
	else if(!ktool_i2c_parse(action,0xffffff,&start)){
		ktool_error("invalid write address");return 1;
	}
	address32=wide?0xffff:0x7ff;
	if(start>address32||(reading&&count-1>address32-start)){
		ktool_error("EEPROM address is outside the selected address mode");return 1;
	}
	if(writing&&ktool_i2c_confirm(force,"Continue with EEPROM write")<0)return 1;
	if(dummy){printf("would %s EEPROM at 0x%02x offset 0x%x%s\n",
		reading?"read":"write",address,start,reading?"":" from standard input");return 0;}
	if((fd=ktool_i2c_open(device))<0)goto fail;
	if(reading){
		uint8_t buffer[32];uint32_t done=0;
		while(done<count){
			uint16_t chunk=(uint16_t)MIN(sizeof(buffer),count-done);
			if(!wide)chunk=(uint16_t)MIN(chunk,0x100-((start+done)&0xff));
			if(eeprom_transfer(fd,address,start+done,wide,buffer,chunk,true)<0)goto fail;
			if(hex)for(uint16_t i=0;i<chunk;i++)printf("%02x%c",buffer[i],
				(done+i+1)%16&&done+i+1<count?' ':'\n');
			else if(ktool_write_all(1,buffer,chunk)<0)goto fail;
			done+=chunk;
		}
	}else{
		uint8_t value;uint32_t offset=start;
		for(;;){
			ssize_t got=read(0,&value,1);
			if(got<0&&errno==EINTR)continue;
			if(got<0)goto fail;
			if(!got)break;
			if(offset>address32){errno=EFBIG;goto fail;}
			if(eeprom_transfer(fd,address,offset++,wide,&value,1,false)<0)goto fail;
			usleep(10000);
		}
		if(!quiet)printf("wrote %u byte(s)\n",offset-start);
	}
	result=0;goto out;
	fail:ktool_i2c_failure(reading?"EEPROM read failed":"EEPROM write failed");
	out:if(fd>=0)close(fd);return result;
}
