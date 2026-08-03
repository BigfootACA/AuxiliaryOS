/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"block-common.h"

typedef struct lsscsi_options{
	unsigned size,blocks;
	bool brief,device,kname,list,long_output,pdt;
}lsscsi_options;

static void usage(void){
	puts("Usage: lsscsi [options]\n\n"
	     "List SCSI disk block devices found in /dev.\n\n"
	     "  -b, --brief       show the address and device name only\n"
	     "  -d, --device      append the device major and minor numbers\n"
	     "  -k, --kname       show kernel names instead of device-node paths\n"
	     "  -L, --list        print attributes one per line\n"
	     "  -l, --long        print size, logical-block-size and read-only state\n"
	     "  -D, --pdt         show the SCSI peripheral device type in hex\n"
	     "  -s, --size        show decimal size; twice for binary size;\n"
	     "                    three times for the logical block count\n"
	     "  -S, --sz-lbs      show logical block count; twice also shows block size\n"
	     "  -h, --help        display this help\n"
	     "  -V, --version     display version information");
}

static const struct option long_options[]={
	{"brief",no_argument,NULL,'b'},
	{"device",no_argument,NULL,'d'},
	{"kname",no_argument,NULL,'k'},
	{"list",no_argument,NULL,'L'},
	{"long",no_argument,NULL,'l'},
	{"pdt",no_argument,NULL,'D'},
	{"size",no_argument,NULL,'s'},
	{"sz-lbs",no_argument,NULL,'S'},
	{"sz_lbs",no_argument,NULL,'S'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static char*format_size(char*buffer,size_t size,uint64_t value,bool binary){
	static const char*decimal[]={"bytes","kB","MB","GB","TB","PB","EB"};
	static const char*iec[]={"bytes","KiB","MiB","GiB","TiB","PiB","EiB"};
	const char**units=binary?iec:decimal;
	uint64_t scale=binary?1024:1000,unit=1,whole,rem,hundredths;
	unsigned index=0;
	while(index+1<ARRAY_SIZE(decimal)&&value/unit>=scale)unit*=scale,index++;
	whole=value/unit,rem=value%unit;
	if(!index)snprintf(buffer,size,"%llu %s",(unsigned long long)whole,units[index]);
	else{
		hundredths=ktool_block_rounded_fraction(rem,unit,100);
		if(hundredths>=100)whole++,hundredths=0;
		snprintf(buffer,size,"%llu.%02llu%s",(unsigned long long)whole,
			(unsigned long long)hundredths,units[index]);
	}
	return buffer;
}

static const char*logical_blocks(const ktool_block_device*device,
	char*buffer,size_t size,bool with_size){
	if(!device->have_size||!device->have_logical_sector||
	   !device->logical_sector)return "-";
	if(with_size)snprintf(buffer,size,"%llu,%u",
		(unsigned long long)(device->size/device->logical_sector),
		device->logical_sector);
	else snprintf(buffer,size,"%llu",
		(unsigned long long)(device->size/device->logical_sector));
	return buffer;
}

static void append_requested(const ktool_block_device*device,
	const lsscsi_options*options){
	char value[64];
	if(options->device)printf(" [%u:%u]",major(device->stat.st_rdev),
		minor(device->stat.st_rdev));
	if(options->size){
		const char*text;
		if(options->size>=3)text=logical_blocks(device,value,sizeof(value),false);
		else if(!device->have_size)text="-";
		else text=format_size(value,sizeof(value),device->size,options->size>1);
		printf(" %s",text);
	}
	if(options->blocks)
		printf(" %s",logical_blocks(device,value,sizeof(value),options->blocks>1));
}

static void print_attributes(const ktool_block_device*device){
	printf("  device_node=%s\n",device->path);
	printf("  kernel_name=%s\n",device->name);
	printf("  major_minor=%u:%u\n",major(device->stat.st_rdev),
		minor(device->stat.st_rdev));
	if(device->have_size)printf("  size_bytes=%llu\n",
		(unsigned long long)device->size);
	if(device->have_logical_sector)printf("  logical_block_size=%u\n",
		device->logical_sector);
	if(device->have_read_only)printf("  read_only=%u\n",device->read_only?1:0);
}

static void print_device(const ktool_block_device*device,
	const lsscsi_options*options){
	const char*node=options->kname?device->name:device->path;
	if(options->brief)printf("[?:?:?:?]    %s",node);
	else printf("[?:?:?:?]    %-7s %-8s %-16s %-4s %s",
		options->pdt?"0x0":"disk","-","-","-",node);
	append_requested(device,options);
	putchar('\n');
	if(options->list)print_attributes(device);
	else if(options->long_output){
		char size[64];
		printf("  size=%s logical_block_size=",device->have_size?
			ktool_block_format_size(size,sizeof(size),device->size,false,false):"-");
		if(device->have_logical_sector)printf("%u",device->logical_sector);
		else putchar('-');
		put(" read_only=");
		if(device->have_read_only)printf("%u\n",device->read_only?1:0);
		else puts("-");
	}
}

int lsscsi_main(int argc,char**argv){
	lsscsi_options options={0};
	ktool_block_device*devices=NULL;
	size_t count=0;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"bdkLlDsShV",long_options,NULL))>=0)
		switch(option){
			case 'b':options.brief=true;break;
			case 'd':options.device=true;break;
			case 'k':options.kname=true;break;
			case 'L':options.list=true;break;
			case 'l':options.long_output=true;break;
			case 'D':options.pdt=true;break;
			case 's':options.size++;break;
			case 'S':options.blocks++;break;
			case 'h':usage();return 0;
			case 'V':puts("lsscsi (ktools) 1.0");return 0;
			default:usage();return 1;
		}
	if(optind!=argc){ktool_error("unexpected operand '%s'",argv[optind]);return 1;}
	if(options.list&&options.long_output){
		ktool_error("--list and --long are mutually exclusive");return 1;
	}
	if(ktool_block_scan("/",&devices,&count)<0){ktool_perror("/dev");return 1;}
	for(size_t i=0;i<count;i++)
		if(devices[i].scsi&&!devices[i].partition&&
		   !(minor(devices[i].stat.st_rdev)%16))print_device(&devices[i],&options);
	ktool_block_free(devices);
	return 0;
}
