/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usb-common.h"
#include<getopt.h>

typedef enum usbreset_selector{
	USBRESET_ID,
	USBRESET_SERIAL,
	USBRESET_PRODUCT,
}usbreset_selector;

typedef struct usbreset_options{
	const char*value;
	unsigned vendor;
	unsigned product;
	usbreset_selector selector;
	unsigned matches;
	unsigned failures;
}usbreset_options;

static void usbreset_usage(void){
	puts("Usage:\n"
	     "  usbreset VVVV:PPPP - reset by vendor and product id\n"
	     "  usbreset BBB/DDD   - reset by bus and device number\n"
	     "  usbreset SN:SERIAL - reset by serial number\n"
	     "  usbreset \"Product\" - reset by product name\n"
	     "  -h, --help     display this help\n"
	     "  -V, --version  display version information");
}

static const struct option usbreset_long_options[]={
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static bool parse_id(const char*text,unsigned*vendor,unsigned*product){
	char left[5],right[5];
	const char*colon;
	size_t left_length,right_length;
	uint64_t value;
	if(!text||!(colon=strchr(text,':'))||strchr(colon+1,':'))return false;
	left_length=(size_t)(colon-text),right_length=strlen(colon+1);
	if(!left_length||left_length>4||!right_length||right_length>4)return false;
	memzero(left,sizeof(left)),memzero(right,sizeof(right));
	memcpy(left,text,left_length),memcpy(right,colon+1,right_length);
	if(!ktool_parse_u64(left,&value,16)||value>0xffff)return false;
	*vendor=(unsigned)value;
	if(!ktool_parse_u64(right,&value,16)||value>0xffff)return false;
	*product=(unsigned)value;
	return true;
}

static bool parse_bus_path(const char*text,char*path,size_t len){
	char copy[32],*slash;
	uint64_t bus,device;
	int used;
	if(!text||strlen(text)>=sizeof(copy))return false;
	strlcpy(copy,text,sizeof(copy));
	if(!(slash=strchr(copy,'/'))||strchr(slash+1,'/'))return false;
	*slash++=0;
	if(!ktool_parse_u64(copy,&bus,10)||!bus||bus>63||
	   !ktool_parse_u64(slash,&device,10)||!device||device>127)return false;
	used=snprintf(path,len,"/dev/bus/usb/%03llu/%03llu",
		(unsigned long long)bus,(unsigned long long)device);
	return used>=0&&(size_t)used<len;
}

static bool selector_matches(ktool_usb_device*device,
	const usbreset_options*options){
	char text[128]={0};
	if(options->selector==USBRESET_ID)
		return ktool_usb_u16(&device->device->idVendor)==options->vendor&&
			ktool_usb_u16(&device->device->idProduct)==options->product;
	if(options->selector==USBRESET_SERIAL)
		ktool_usb_string(device,device->device->iSerialNumber,text,sizeof(text));
	else ktool_usb_string(device,device->device->iProduct,text,sizeof(text));
	return !strcmp(text,options->value);
}

static int reset_one(ktool_usb_device*device,usbreset_options*options){
	if(ioctl(device->fd,USBDEVFS_RESET,0)<0){
		printf("Resetting %s ... failed: %s\n",device->path,strerror(errno));
		options->failures++;
	}else printf("Resetting %s ... ok\n",device->path);
	options->matches++;
	return 0;
}

static int usbreset_visit(ktool_usb_device*device,void*data){
	usbreset_options*options=data;
	if(!selector_matches(device,options))return 0;
	return reset_one(device,options);
}

int usbreset_main(int argc,char**argv){
	usbreset_options options={0};
	ktool_usb_device device;
	const char*selector;
	char path[64];
	int option,r;
	opterr=0,optind=0;
	while((option=getopt_long(argc,argv,"hV",usbreset_long_options,NULL))>=0)
		switch(option){
			case 'h':usbreset_usage();return 0;
			case 'V':puts("usbreset (ktools) 1.0");return 0;
			default:
				if(optopt)ktool_error("invalid option '-%c'",optopt);
				else ktool_error("invalid option");
				return 1;
	}
	if(argc-optind!=1){usbreset_usage();return 1;}
	selector=argv[optind];
	if(selector[0]=='/'||strchr(selector,'/')){
		const char*target=selector;
		if(selector[0]!='/'&&!parse_bus_path(selector,path,sizeof(path))){
			ktool_error("invalid bus/device '%s'",selector);return 1;
		}
		if(selector[0]!='/')target=path;
		if(ktool_usb_open(target,&device)<0){ktool_perror(target);return 1;}
		reset_one(&device,&options);
		ktool_usb_close(&device);
		return options.failures?1:0;
	}
	if(!strncmp(selector,"SN:",3)){
		if(!selector[3]){ktool_error("empty serial number");return 1;}
		options.selector=USBRESET_SERIAL,options.value=selector+3;
	}else if(parse_id(selector,&options.vendor,&options.product))
		options.selector=USBRESET_ID;
	else if(strchr(selector,':')){
		ktool_error("invalid USB selector '%s'",selector);return 1;
	}else if(selector[0])
		options.selector=USBRESET_PRODUCT,options.value=selector;
	else{usbreset_usage();return 1;}
	r=ktool_usb_scan(usbreset_visit,&options);
	if(r<0){ktool_perror("/dev/bus/usb");return 1;}
	if(!options.matches){ktool_error("no matching USB device found");return 1;}
	return options.failures?1:0;
}
