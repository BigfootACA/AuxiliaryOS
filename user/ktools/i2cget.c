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
	     "[DATA-ADDRESS [MODE [LENGTH]]]\n"
	     "  -f, --force     force access to a busy device\n"
	     "  -y, --yes       skip the confirmation prompt\n"
	     "  -a, --all       allow reserved addresses\n"
	     "  -h, --help      display this help\n"
	     "  -V, --version   display version information\n"
	     "MODE is b, w, c, s, or i; append p for SMBus PEC where supported.");
}

static const struct option long_options[]={
	{"force",no_argument,NULL,'f'},
	{"yes",no_argument,NULL,'y'},
	{"all",no_argument,NULL,'a'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

int i2cget_main(int argc,char**argv){
	union i2c_smbus_data data={0};
	bool force=false,yes=false,all=false,pec=false;
	uint32_t command=0,length=32;
	uint16_t address;
	const char*mode=NULL;
	char type;
	int option,fd=-1,result=1;
	optind=0;
	while((option=getopt_long(argc,argv,"fyahV",long_options,NULL))>=0)switch(option){
		case 'f':force=true;break;
		case 'y':yes=true;break;
		case 'a':all=true;break;
		case 'h':i2cget_usage();return 0;
		case 'V':puts("i2cget (ktools) 1.0");return 0;
		default:i2cget_usage();return 1;
	}
	if(argc-optind<2||argc-optind>5||!ktool_i2c_address(argv[optind+1],all,&address)){
		i2cget_usage();return 1;
	}
	if(argc-optind>=3&&!ktool_i2c_parse(argv[optind+2],0xff,&command)){
		ktool_error("invalid data address '%s'",argv[optind+2]);return 1;
	}
	mode=argc-optind>=4?argv[optind+3]:NULL;
	type=mode?mode[0]:(argc-optind>=3?'b':'r');
	if(mode&&mode[1]){
		if(mode[1]!='p'||mode[2]){ktool_error("invalid mode '%s'",mode);return 1;}
		pec=true;
	}
	if(argc-optind==5&&(!ktool_i2c_parse(argv[optind+4],32,&length)||!length)){
		ktool_error("invalid block length '%s'",argv[optind+4]);return 1;
	}
	if((type=='r'&&argc-optind!=2)||!strchr("rbwcsi",type)||
	   (argc-optind==5&&type!='i')||(type=='i'&&pec)){
		ktool_error("invalid mode or argument count");return 1;
	}
	if(ktool_i2c_confirm(yes,"Continue with read")<0)return 1;
	if((fd=ktool_i2c_open(argv[optind]))<0||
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
