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

static void usage(void){
	puts("Usage: i2cdump [-f] [-y] [-r first-last] [-a] I2CBUS ADDRESS "
	     "[MODE [BANK [BANKREG]]]\n"
	     "  -f, --force          force access to a busy device\n"
	     "  -y, --yes            skip the confirmation prompt\n"
	     "  -r, --range RANGE    limit registers to FIRST-LAST\n"
	     "  -a, --all            allow reserved addresses\n"
	     "  -h, --help           display this help\n"
	     "  -V, --version        display version information\n"
	     "MODE is b, w, W, i, or c; append p for SMBus PEC where supported.");
}

static const struct option long_options[]={
	{"force",no_argument,NULL,'f'},
	{"yes",no_argument,NULL,'y'},
	{"range",required_argument,NULL,'r'},
	{"all",no_argument,NULL,'a'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static bool range_arg(const char*text,uint32_t*first,uint32_t*last){
	char copy[32],*dash;
	if(strlen(text)>=sizeof(copy))return false;
	strlcpy(copy,text,sizeof(copy));
	if(!(dash=strchr(copy,'-')))return false;
	*dash++=0;
	return ktool_i2c_parse(copy,0xff,first)&&
		ktool_i2c_parse(dash,0xff,last)&&*first<=*last;
}

int i2cdump_main(int argc,char**argv){
	uint16_t values[256]={0};bool valid[256]={0};
	bool force=false,yes=false,all=false,pec=false;
	uint32_t first=0,last=0xff,bank=0,bankreg=0x4e;
	uint16_t address;const char*mode="b";char type;
	int option,fd=-1,result=1;
	optind=0;
	while((option=getopt_long(argc,argv,"fyr:ahV",long_options,NULL))>=0)switch(option){
		case 'f':force=true;break;
		case 'y':yes=true;break;
		case 'a':all=true;break;
		case 'r':
			if(!range_arg(optarg,&first,&last)){
				ktool_error("invalid register range '%s'",optarg);return 1;
			}
			break;
		case 'h':usage();return 0;
		case 'V':puts("i2cdump (ktools) 1.0");return 0;
		default:usage();return 1;
	}
	if(argc-optind<2||argc-optind>5||!ktool_i2c_address(argv[optind+1],all,&address)){
		usage();return 1;
	}
	if(argc-optind>=3)mode=argv[optind+2];
	type=mode[0];
	if(mode[1]){if(mode[1]!='p'||mode[2]){ktool_error("invalid mode");return 1;}pec=true;}
	if(!strchr("bwWic",type)||(pec&&(type=='i'||type=='W'))){
		ktool_error("invalid mode '%s'",mode);return 1;
	}
	if(argc-optind>=4&&!ktool_i2c_parse(argv[optind+3],7,&bank)){
		ktool_error("invalid bank");return 1;
	}
	if(argc-optind>=5&&!ktool_i2c_parse(argv[optind+4],0xff,&bankreg)){
		ktool_error("invalid bank register");return 1;
	}
	if(type=='W'&&((first&1)||!(last&1))){
		ktool_error("word-even mode requires an even first and odd last");return 1;
	}
	if(ktool_i2c_confirm(yes,"Continue with dump")<0)return 1;
	if((fd=ktool_i2c_open(argv[optind]))<0||ktool_i2c_slave(fd,address,force)<0||
	   (pec&&ktool_i2c_pec(fd,true)<0))goto fail;
	if(argc-optind>=4){union i2c_smbus_data d={.byte=(uint8_t)bank};
		if(ktool_i2c_smbus(fd,I2C_SMBUS_WRITE,(uint8_t)bankreg,
		   I2C_SMBUS_BYTE_DATA,&d)<0)goto fail;}
	if(type=='c'){
		if(ktool_i2c_smbus(fd,I2C_SMBUS_WRITE,(uint8_t)first,
		   I2C_SMBUS_BYTE,NULL)<0)goto fail;
		for(uint32_t i=first;i<=last;i++){union i2c_smbus_data d={0};
			if(ktool_i2c_smbus(fd,I2C_SMBUS_READ,0,I2C_SMBUS_BYTE,&d)==0)
				values[i]=d.byte,valid[i]=true;}
	}else if(type=='i')for(uint32_t i=first;i<=last;){
		union i2c_smbus_data d={0};uint32_t n=MIN(32,last-i+1);d.block[0]=(uint8_t)n;
		if(ktool_i2c_smbus(fd,I2C_SMBUS_READ,(uint8_t)i,
		   I2C_SMBUS_I2C_BLOCK_DATA,&d)==0)
			for(uint32_t j=0;j<n;j++)values[i+j]=d.block[j+1],valid[i+j]=true;
		i+=n;
	}else for(uint32_t i=first;i<=last;i+=(type=='W'?2:1)){
		union i2c_smbus_data d={0};uint32_t size=type=='b'?I2C_SMBUS_BYTE_DATA:I2C_SMBUS_WORD_DATA;
		if(ktool_i2c_smbus(fd,I2C_SMBUS_READ,(uint8_t)i,size,&d)==0){
			values[i]=type=='b'?d.byte:d.word,valid[i]=true;
			if(type=='W'&&i+1<=last)values[i+1]=d.word>>8,valid[i+1]=true;
		}
	}
	if(type=='w'){
		puts("     0,8  1,9  2,a  3,b  4,c  5,d  6,e  7,f");
		for(uint32_t row=first&~7U;row<=last;row+=8){
			printf("%02x: ",row);
			for(uint32_t j=0;j<8;j++){
				uint32_t i=row+j;
				if(i<first||i>last)printf("     ");
				else if(!valid[i])printf("XXXX ");
				else printf("%04x ",values[i]);
			}
			putchar('\n');
			if(row>=0xf8)break;
		}
		result=0;
		goto out;
	}
	puts("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f");
	for(uint32_t row=first&~15U;row<=last;row+=16){
		printf("%02x: ",row);
		for(uint32_t j=0;j<16;j++){uint32_t i=row+j;
			if(i<first||i>last)printf("   ");
			else if(!valid[i])printf("XX ");else printf("%02x ",values[i]&0xff);}
		printf("   ");
		for(uint32_t j=0;j<16&&row+j<=last;j++){uint32_t i=row+j;
			putchar(i<first?' ':valid[i]&&isprint(values[i]&0xff)?(char)values[i]:'.');}
		putchar('\n');if(row>=0xf0)break;
	}
	result=0;goto out;
	fail:ktool_i2c_failure("I2C dump failed");
	out:if(fd>=0)close(fd);return result;
}
