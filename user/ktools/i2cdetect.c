/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ktools.h"
#include<linux/i2c-dev.h>

extern bool ktool_i2c_parse(const char*,uint32_t,uint32_t*);
extern int ktool_i2c_open(const char*);
extern int ktool_i2c_slave(int,uint16_t,bool);
extern int ktool_i2c_smbus(int,uint8_t,uint8_t,uint32_t,union i2c_smbus_data*);
extern int ktool_i2c_confirm(bool,const char*);
extern void ktool_i2c_failure(const char*);

static void usage(void){
	puts("Usage: i2cdetect [-y] [-a] [-q|-r] I2CBUS [FIRST LAST]\n"
	     "       i2cdetect -F I2CBUS\n"
	     "       i2cdetect -l\n\n"
	     "  -y, --yes             skip the confirmation prompt\n"
	     "  -a, --all             scan reserved addresses too\n"
	     "  -q, --quick           use SMBus quick write commands\n"
	     "  -r, --read            use SMBus receive byte commands\n"
	     "  -F, --functionality   show adapter functionality\n"
	     "  -l, --list            list I2C adapters\n"
	     "  -h, --help            display this help\n"
	     "  -V, --version         display version information");
}

static const struct option long_options[]={
	{"yes",no_argument,NULL,'y'},
	{"all",no_argument,NULL,'a'},
	{"quick",no_argument,NULL,'q'},
	{"read",no_argument,NULL,'r'},
	{"functionality",no_argument,NULL,'F'},
	{"list",no_argument,NULL,'l'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static int list_buses(void){
	char bus[16];
	for(unsigned i=0;i<256;i++){
		snprintf(bus,sizeof(bus),"%u",i);
		int fd=ktool_i2c_open(bus);
		if(fd<0)continue;
		close(fd);
		printf("i2c-%u\tunknown\tKernel I2C adapter\tN/A\n",i);
	}
	return 0;
}

static void show_function(const char*name,unsigned long funcs,unsigned long bit){
	printf("%-32s %s\n",name,(funcs&bit)==bit?"yes":"no");
}

static int show_functions(const char*bus){
	unsigned long funcs=0;
	int fd=ktool_i2c_open(bus);
	if(fd<0||ioctl(fd,I2C_FUNCS,&funcs)<0){
		ktool_i2c_failure("cannot query adapter");if(fd>=0)close(fd);return 1;
	}
	printf("Functionalities implemented by /dev/i2c-%s:\n",bus);
	show_function("I2C",funcs,I2C_FUNC_I2C);
	show_function("SMBus Quick Command",funcs,I2C_FUNC_SMBUS_QUICK);
	show_function("SMBus Send Byte",funcs,I2C_FUNC_SMBUS_WRITE_BYTE);
	show_function("SMBus Receive Byte",funcs,I2C_FUNC_SMBUS_READ_BYTE);
	show_function("SMBus Write Byte",funcs,I2C_FUNC_SMBUS_WRITE_BYTE_DATA);
	show_function("SMBus Read Byte",funcs,I2C_FUNC_SMBUS_READ_BYTE_DATA);
	show_function("SMBus Write Word",funcs,I2C_FUNC_SMBUS_WRITE_WORD_DATA);
	show_function("SMBus Read Word",funcs,I2C_FUNC_SMBUS_READ_WORD_DATA);
	show_function("SMBus Process Call",funcs,I2C_FUNC_SMBUS_PROC_CALL);
	show_function("SMBus Block Write",funcs,I2C_FUNC_SMBUS_WRITE_BLOCK_DATA);
	show_function("SMBus Block Read",funcs,I2C_FUNC_SMBUS_READ_BLOCK_DATA);
	show_function("I2C Block Write",funcs,I2C_FUNC_SMBUS_WRITE_I2C_BLOCK);
	show_function("I2C Block Read",funcs,I2C_FUNC_SMBUS_READ_I2C_BLOCK);
	show_function("Packet Error Checking",funcs,I2C_FUNC_SMBUS_PEC);
	close(fd);return 0;
}

int i2cdetect_main(int argc,char**argv){
	bool yes=false,all=false,quick=false,receive=false,functions=false,list=false;
	uint32_t first,last;
	int option,fd;
	optind=0;
	while((option=getopt_long(argc,argv,"yaqrFlhV",long_options,NULL))>=0)switch(option){
		case 'y':yes=true;break;
		case 'a':all=true;break;
		case 'q':quick=true;break;
		case 'r':receive=true;break;
		case 'F':functions=true;break;
		case 'l':list=true;break;
		case 'h':usage();return 0;
		case 'V':puts("i2cdetect (ktools) 1.0");return 0;
		default:usage();return 1;
	}
	if(list)return optind==argc?list_buses():(usage(),1);
	if(functions)return argc-optind==1?show_functions(argv[optind]):(usage(),1);
	if(quick&&receive){ktool_error("-q and -r are mutually exclusive");return 1;}
	if(argc-optind!=1&&argc-optind!=3){usage();return 1;}
	first=all?0:0x08,last=all?0x7f:0x77;
	if(argc-optind==3&&(!ktool_i2c_parse(argv[optind+1],0x7f,&first)||
	   !ktool_i2c_parse(argv[optind+2],0x7f,&last)||first>last||
	   (!all&&(first<0x08||last>0x77)))){
		ktool_error("invalid scan range");return 1;
	}
	if(ktool_i2c_confirm(yes,"Continue with scan")<0)return 1;
	if((fd=ktool_i2c_open(argv[optind]))<0){ktool_i2c_failure("cannot open bus");return 1;}
	puts("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f");
	for(unsigned row=0;row<8;row++){
		printf("%02x: ",row<<4);
		for(unsigned col=0;col<16;col++){
			unsigned address=(row<<4)|col;
			union i2c_smbus_data data={0};
			int r;
			if(address<first||address>last){printf("   ");continue;}
			if(ktool_i2c_slave(fd,(uint16_t)address,false)<0){
				printf(errno==EBUSY?"UU ":"-- ");continue;
			}
			bool use_read=receive||(!quick&&((address>=0x30&&address<=0x37)||
				(address>=0x50&&address<=0x5f)));
			r=ktool_i2c_smbus(fd,use_read?I2C_SMBUS_READ:I2C_SMBUS_WRITE,
				0,use_read?I2C_SMBUS_BYTE:I2C_SMBUS_QUICK,
				use_read?&data:NULL);
			printf(r<0?"-- ":"%02x ",address);
		}
		putchar('\n');
	}
	close(fd);return 0;
}
