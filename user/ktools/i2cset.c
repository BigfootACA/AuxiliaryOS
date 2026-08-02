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

static void i2cset_usage(void){
	puts("Usage: i2cset [-f] [-y] [-m MASK] [-r] [-a] I2CBUS "
	     "CHIP-ADDRESS DATA-ADDRESS [VALUE] ... [MODE]");
}

static int smbus_value(int fd,uint8_t rw,uint8_t command,char type,
	union i2c_smbus_data*data){
	uint32_t size=type=='c'?I2C_SMBUS_BYTE:type=='b'?I2C_SMBUS_BYTE_DATA:
		type=='w'?I2C_SMBUS_WORD_DATA:type=='s'?I2C_SMBUS_BLOCK_DATA:
		I2C_SMBUS_I2C_BLOCK_DATA;
	return ktool_i2c_smbus(fd,(uint8_t)rw,command,size,type=='c'?NULL:data);
}

int i2cset_main(int argc,char**argv){
	union i2c_smbus_data data={0},verify={0};
	bool force=false,yes=false,all=false,readback=false,pec=false,have_mask=false;
	uint32_t command,address32,mask=0,values[32];
	uint16_t address;
	const char*mode=NULL;
	char type;
	int at=1,positional,count,fd=-1,result=1;
	while(at<argc&&argv[at][0]=='-'&&argv[at][1]){
		const char*option=argv[at++];
		if(!strcmp(option,"--"))break;
		if(!strcmp(option,"-h")||!strcmp(option,"--help")){
			i2cset_usage();return 0;
		}
		if(!strcmp(option,"-V")||!strcmp(option,"--version")){
			puts("i2cset (ktools) 1.0");return 0;
		}
		if(!strcmp(option,"-m")){
			if(at>=argc||!ktool_i2c_parse(argv[at++],0xffff,&mask)){
				ktool_error("invalid mask");return 1;
			}
			have_mask=true;continue;
		}
		for(option++;*option;option++)switch(*option){
			case 'f':force=true;break;
			case 'y':yes=true;break;
			case 'a':all=true;break;
			case 'r':readback=true;break;
			default:i2cset_usage();return 1;
		}
	}
	positional=argc-at;
	if(positional<3||!ktool_i2c_address(argv[at+1],all,&address)||
	   !ktool_i2c_parse(argv[at+2],0xff,&command)){
		i2cset_usage();return 1;
	}
	mode=positional>3?argv[argc-1]:NULL;
	if(mode&&(!strchr("cbwsi",mode[0])||
	   (mode[1]&&!(mode[1]=='p'&&!mode[2]))))mode=NULL;
	type=mode?mode[0]:(positional==3?'c':'b');
	pec=mode&&mode[1]=='p';
	count=positional-3-(mode?1:0);
	if((type=='c'&&count)||(type!='c'&&!count)||
	   ((type=='b'||type=='w')&&count!=1)||count>32||
	   (pec&&type=='i')||(have_mask&&type!='b'&&type!='w')||
	   (have_mask&&type=='b'&&mask>0xff)){
		ktool_error("invalid value count or mode");return 1;
	}
	if(readback&&(type=='c'||type=='s'||type=='i')){
		ktool_error("readback is only supported for byte and word modes");
		return 1;
	}
	for(int i=0;i<count;i++)if(!ktool_i2c_parse(argv[at+3+i],
	   type=='w'?0xffff:0xff,&values[i])){
		ktool_error("invalid value '%s'",argv[at+3+i]);return 1;
	}
	if(ktool_i2c_confirm(yes,"Continue with write")<0)return 1;
	if((fd=ktool_i2c_open(argv[at]))<0||ktool_i2c_slave(fd,address,force)<0||
	   (pec&&ktool_i2c_pec(fd,true)<0))goto fail;
	if(type=='b')data.byte=(uint8_t)values[0];
	else if(type=='w')data.word=(uint16_t)values[0];
	else if(type=='s'||type=='i'){
		data.block[0]=(uint8_t)count;
		for(int i=0;i<count;i++)data.block[i+1]=(uint8_t)values[i];
	}
	if(have_mask){
		if(smbus_value(fd,I2C_SMBUS_READ,(uint8_t)command,type,&verify)<0)
			goto fail;
		if(type=='b')data.byte=(verify.byte&~mask)|(data.byte&mask);
		else data.word=(verify.word&~mask)|(data.word&mask);
	}
	if(smbus_value(fd,I2C_SMBUS_WRITE,(uint8_t)command,type,&data)<0)goto fail;
	if(readback){
		if(smbus_value(fd,I2C_SMBUS_READ,(uint8_t)command,type,&verify)<0)
			goto fail;
		address32=type=='w'?verify.word:verify.byte;
		if(address32!=(type=='w'?data.word:data.byte)){
			ktool_error("readback mismatch: wrote 0x%x, read 0x%x",
				type=='w'?data.word:data.byte,address32);
			goto out;
		}
	}
	result=0;goto out;
	fail:ktool_i2c_failure("I2C write failed");
	out:if(fd>=0)close(fd);return result;
}
