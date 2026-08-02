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
extern int ktool_i2c_rdwr(int,struct i2c_msg*,uint32_t);
extern int ktool_i2c_confirm(bool,const char*);
extern void ktool_i2c_failure(const char*);

typedef struct transfer_message{
	struct i2c_msg msg;
	uint16_t capacity;
}transfer_message;

static void usage(void){
	puts("Usage: i2ctransfer [OPTIONS] I2CBUS DESC [DATA] [DESC [DATA]]...\n"
	     "  -a, --all       allow reserved addresses\n"
	     "  -b, --binary    write read data without text formatting\n"
	     "  -f, --force     force access to busy devices\n"
	     "  -h, --help      display this help\n"
	     "  -v, --verbose   describe every transferred message\n"
	     "  -V, --version   display version information\n"
	     "  -y, --yes       skip the confirmation prompt\n"
	     "DESC is {r|w}LENGTH[@address], where LENGTH is 0-65535 or '?'.\n"
	     "Write bytes may use =, +, -, or p suffix expansion.");
}

static const struct option long_options[]={
	{"all",no_argument,NULL,'a'},
	{"binary",no_argument,NULL,'b'},
	{"force",no_argument,NULL,'f'},
	{"help",no_argument,NULL,'h'},
	{"verbose",no_argument,NULL,'v'},
	{"version",no_argument,NULL,'V'},
	{"yes",no_argument,NULL,'y'},
	{NULL,0,NULL,0},
};

static bool descriptor(const char*text,bool all,uint16_t previous,
	transfer_message*out){
	char number[24];const char*at;size_t length;
	uint32_t count,address=previous;
	bool dynamic;
	if(!text||(*text!='r'&&*text!='w'))return false;
	at=strchr(text+1,'@');length=(size_t)((at?at:text+strlen(text))-(text+1));
	if(!length||length>=sizeof(number))return false;
	memcpy(number,text+1,length);number[length]=0;
	dynamic=!strcmp(number,"?");
	if(dynamic){if(*text!='r')return false;count=I2C_SMBUS_BLOCK_MAX+2;}
	else if(!ktool_i2c_parse(number,65535,&count))return false;
	if(at){
		uint16_t parsed;
		if(!ktool_i2c_address(at+1,all,&parsed))return false;
		address=parsed;
	}
	if(address>0x7f)return false;
	out->msg=(struct i2c_msg){.addr=(uint16_t)address,
		.flags=*text=='r'?I2C_M_RD:0,.len=(uint16_t)count};
	out->capacity=(uint16_t)count;
	if(dynamic)out->msg.flags|=I2C_M_RECV_LEN;
	if(count&&!(out->msg.buf=zalloc(count)))return false;
	if(dynamic)out->msg.buf[0]=1;
	return true;
}

static bool data_byte(const char*text,uint8_t*value,char*suffix){
	char copy[32];size_t len;
	uint32_t parsed;
	if(!text||(len=strlen(text))==0||len>=sizeof(copy))return false;
	*suffix=0;
	if(strchr("=+-p",text[len-1]))*suffix=text[--len];
	memcpy(copy,text,len);copy[len]=0;
	if(!ktool_i2c_parse(copy,0xff,&parsed))return false;
	*value=(uint8_t)parsed;return true;
}

static bool fill_write(transfer_message*item,int argc,char**argv,int*at){
	uint16_t used=0;uint8_t value;char suffix;
	while(used<item->msg.len){
		if(*at>=argc||strchr("rw",argv[*at][0]))return false;
		if(!data_byte(argv[(*at)++],&value,&suffix))return false;
		do{
			item->msg.buf[used++]=value;
			if(suffix=='+')value++;
			else if(suffix=='-')value--;
			else if(suffix=='p'){
				unsigned next=(unsigned)(value^0x1bU)+0x0dU;
				value=(uint8_t)((next<<1)|(next>>7&1U));
			}
		}while(suffix&&used<item->msg.len);
	}
	return true;
}

int i2ctransfer_main(int argc,char**argv){
	transfer_message items[I2C_RDWR_IOCTL_MAX_MSGS]={0};
	bool all=false,binary=false,force=false,verbose=false,yes=false;
	int option,at,count=0,fd=-1,result=1;
	optind=0;
	while((option=getopt_long(argc,argv,"abfhvVy",long_options,NULL))>=0)
		switch(option){
		case 'a':all=true;break;
		case 'b':binary=true;break;
		case 'f':force=true;break;
		case 'v':verbose=true;break;
		case 'y':yes=true;break;
		case 'h':usage();return 0;
		case 'V':puts("i2ctransfer (ktools) 1.0");return 0;
		default:usage();return 1;
	}
	if(binary)verbose=false;
	at=optind;
	if(argc-at<2){usage();return 1;}
	const char*bus=argv[at++];
	while(at<argc){
		uint16_t previous=count?items[count-1].msg.addr:0xffff;
		if(count==I2C_RDWR_IOCTL_MAX_MSGS||
		   !descriptor(argv[at++],all,previous,&items[count])){
			ktool_error("invalid transfer descriptor");goto out;
		}
		count++;
		if(!(items[count-1].msg.flags&I2C_M_RD)&&
		   !fill_write(&items[count-1],argc,argv,&at)){
			ktool_error("invalid or incomplete write data");goto out;
		}
	}
	if(ktool_i2c_confirm(yes,"Continue with transfer")<0)goto out;
	if((fd=ktool_i2c_open(bus))<0)goto fail;
	for(int i=0;i<count;i++)if(ktool_i2c_slave(fd,items[i].msg.addr,force)<0)
		goto fail;
	struct i2c_msg messages[I2C_RDWR_IOCTL_MAX_MSGS];
	for(int i=0;i<count;i++)messages[i]=items[i].msg;
	if(ktool_i2c_rdwr(fd,messages,(uint32_t)count)<0)goto fail;
	for(int i=0;i<count;i++){
		bool read_message=messages[i].flags&I2C_M_RD;
		uint16_t length=messages[i].len;
		if(messages[i].flags&I2C_M_RECV_LEN)
			length=(uint16_t)MIN(items[i].capacity,
				(uint16_t)(messages[i].buf[0]+1));
		if(!read_message&&!verbose)continue;
		if(binary&&read_message){
			if(ktool_write_all(1,messages[i].buf,length)<0)goto fail;
			continue;
		}
		if(verbose)printf("%s %u bytes to 0x%02x: ",
			read_message?"read":"write",length,messages[i].addr);
		for(uint16_t j=0;j<length;j++)printf("0x%02x%s",messages[i].buf[j],
			j+1==length?"\n":" ");
		if(!length)putchar('\n');
	}
	result=0;goto out;
	fail:ktool_i2c_failure("I2C transfer failed");
	out:if(fd>=0)close(fd);for(int i=0;i<count;i++)free(items[i].msg.buf);
	return result;
}
