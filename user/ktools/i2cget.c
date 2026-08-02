/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ktools.h"
#include<linux/i2c-dev.h>

extern bool ktool_i2c_parse(const char*,uint32_t,uint32_t*);
extern bool ktool_i2c_address(const char*,bool,uint16_t*);
extern int ktool_i2c_open(const char*);
extern int ktool_i2c_slave(int,uint16_t,bool);
extern int ktool_i2c_pec(int,bool);
extern int ktool_i2c_smbus(int,uint8_t,uint8_t,uint32_t,union i2c_smbus_data*);
extern int ktool_i2c_confirm(bool,const char*);
extern void ktool_i2c_failure(const char*);

static void i2cget_usage(void){
	puts("Usage: i2cget [-f] [-y] [-a] I2CBUS CHIP-ADDRESS "
	     "[DATA-ADDRESS [MODE [LENGTH]]]");
}

int i2cget_main(int argc,char**argv){
	union i2c_smbus_data data={0};
	bool force=false,yes=false,all=false,pec=false;
	uint32_t command=0,length=32;
	uint16_t address;
	const char*mode=NULL;
	char type;
	int at=1,fd=-1,result=1;
	while(at<argc&&argv[at][0]=='-'&&argv[at][1]){
		const char*option=argv[at++];
		if(!strcmp(option,"--"))break;
		if(!strcmp(option,"-h")||!strcmp(option,"--help")){
			i2cget_usage();return 0;
		}
		if(!strcmp(option,"-V")||!strcmp(option,"--version")){
			puts("i2cget (ktools) 1.0");return 0;
		}
		for(option++;*option;option++)switch(*option){
			case 'f':force=true;break;
			case 'y':yes=true;break;
			case 'a':all=true;break;
			default:i2cget_usage();return 1;
		}
	}
	if(argc-at<2||argc-at>5||
	   !ktool_i2c_address(argv[at+1],all,&address)){
		i2cget_usage();return 1;
	}
	if(argc-at>=3&&!ktool_i2c_parse(argv[at+2],0xff,&command)){
		ktool_error("invalid data address '%s'",argv[at+2]);return 1;
	}
	mode=argc-at>=4?argv[at+3]:NULL;
	type=mode?mode[0]:(argc-at>=3?'b':'r');
	if(mode&&mode[1]){
		if(mode[1]!='p'||mode[2]){ktool_error("invalid mode '%s'",mode);return 1;}
		pec=true;
	}
	if(argc-at==5&&(!ktool_i2c_parse(argv[at+4],32,&length)||!length)){
		ktool_error("invalid block length '%s'",argv[at+4]);return 1;
	}
	if((type=='r'&&argc-at!=2)||!strchr("rbwcsi",type)||
	   (argc-at==5&&type!='i')||(type=='i'&&pec)){
		ktool_error("invalid mode or argument count");return 1;
	}
	if(ktool_i2c_confirm(yes,"Continue with read")<0)return 1;
	if((fd=ktool_i2c_open(argv[at]))<0||
	   ktool_i2c_slave(fd,address,force)<0||
	   (pec&&ktool_i2c_pec(fd,true)<0))goto fail;
	if(type=='r')result=ktool_i2c_smbus(fd,I2C_SMBUS_READ,0,I2C_SMBUS_BYTE,&data);
	else if(type=='c'){
		result=ktool_i2c_smbus(fd,I2C_SMBUS_WRITE,(uint8_t)command,
			I2C_SMBUS_BYTE,NULL);
		if(!result)result=ktool_i2c_smbus(fd,I2C_SMBUS_READ,0,
			I2C_SMBUS_BYTE,&data);
	}else if(type=='b')result=ktool_i2c_smbus(fd,I2C_SMBUS_READ,
		(uint8_t)command,I2C_SMBUS_BYTE_DATA,&data);
	else if(type=='w')result=ktool_i2c_smbus(fd,I2C_SMBUS_READ,
		(uint8_t)command,I2C_SMBUS_WORD_DATA,&data);
	else{
		data.block[0]=(uint8_t)length;
		result=ktool_i2c_smbus(fd,I2C_SMBUS_READ,(uint8_t)command,
			type=='s'?I2C_SMBUS_BLOCK_DATA:I2C_SMBUS_I2C_BLOCK_DATA,&data);
	}
	if(result<0)goto fail;
	if(type=='w')printf("0x%04x\n",data.word);
	else if(type=='s'||type=='i'){
		uint32_t count=type=='s'?data.block[0]:length;
		for(uint32_t i=0;i<count;i++)printf("0x%02x%s",data.block[i+1],
			i+1==count?"\n":" ");
	}else printf("0x%02x\n",data.byte);
	result=0;
	goto out;
	fail:ktool_i2c_failure("I2C read failed");
	out:if(fd>=0)close(fd);return result;
}
