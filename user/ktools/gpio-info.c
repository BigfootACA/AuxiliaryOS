/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"

enum gpio_info_option{
	GPIO_INFO_BY_NAME=0x100,
	GPIO_INFO_UNQUOTED,
	GPIO_INFO_HELP,
};

static void detect_usage(void){
	puts("Usage: gpiodetect [OPTIONS] [chip]...\n"
	     "\nList GPIO chips, print their labels and number of GPIO lines.\n"
	     "\nOptions:\n"
	     "  -h, --help     display this help and exit\n"
	     "  -v, --version  output version information and exit");
}

static const struct option detect_options[]={
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'v'},
	{NULL,0,NULL,0},
};

static int detect_one(const char*name){
	struct gpiochip_info info;
	int fd=ktool_gpio_open_chip(name);
	if(fd<0)return -1;
	if(ktool_gpio_chip_info(fd,&info)<0){close(fd);return -1;}
	printf("%s [%s] (%u lines)\n",info.name,info.label,info.lines);
	close(fd);return 0;
}

int gpiodetect_main(int argc,char**argv){
	int option,failed=0;
	unsigned i;
	optind=0;
	while((option=getopt_long(argc,argv,"hv",detect_options,NULL))>=0)switch(option){
		case 'h':detect_usage();return 0;
		case 'v':puts("gpiodetect (ktools) 1.0");return 0;
		default:detect_usage();return 1;
	}
	if(optind<argc){
		for(;optind<argc;optind++)if(detect_one(argv[optind])<0){
			ktool_perror(argv[optind]);failed=1;
		}
	}else for(i=0;i<256;i++){
		char chip[16];
		snprintf(chip,sizeof(chip),"%u",i);
		detect_one(chip);
	}
	return failed;
}

static const char*line_direction(uint64_t flags){
	if(flags&GPIO_V2_LINE_FLAG_OUTPUT)return "output";
	if(flags&GPIO_V2_LINE_FLAG_INPUT)return "input";
	return "unknown";
}

static void print_line(const struct gpio_v2_line_info*line,bool unquoted){
	const char*name=line->name[0]?line->name:"unnamed";
	const char*consumer=line->consumer[0]?line->consumer:"unused";
	if(unquoted)printf("\tline %u:\t%s\t%s\t%s\t%s",
		line->offset,name,consumer,line_direction(line->flags),
		line->flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW?"active-low":"active-high");
	else printf("\tline %u:\t\"%s\"\t\"%s\"\t%s\t%s",
		line->offset,name,consumer,line_direction(line->flags),
		line->flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW?"active-low":"active-high");
	if(line->flags&(GPIO_V2_LINE_FLAG_OPEN_DRAIN|GPIO_V2_LINE_FLAG_OPEN_SOURCE))
		printf("\t%s",ktool_gpio_drive(line->flags));
	if(line->flags&(GPIO_V2_LINE_FLAG_BIAS_PULL_UP|GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|
	   GPIO_V2_LINE_FLAG_BIAS_DISABLED))printf("\t%s",ktool_gpio_bias(line->flags));
	putchar('\n');
}

static int print_chip(const char*name,bool unquoted){
	struct gpiochip_info chip;
	struct gpio_v2_line_info line;
	unsigned i;
	int fd=ktool_gpio_open_chip(name);
	if(fd<0)return -1;
	if(ktool_gpio_chip_info(fd,&chip)<0){close(fd);return -1;}
	printf("%s - %u lines:\n",chip.name,chip.lines);
	for(i=0;i<chip.lines;i++){
		if(ktool_gpio_line_info(fd,i,&line)<0){close(fd);return -1;}
		print_line(&line,unquoted);
	}
	close(fd);return 0;
}

static void info_usage(void){
	puts("Usage: gpioinfo [OPTIONS] [line]...\n"
	     "\nPrint information about GPIO lines.\n"
	     "\nOptions:\n"
	     "      --by-name     treat lines as names even if they parse as offsets\n"
	     "  -c, --chip CHIP   restrict scope to a particular chip\n"
	     "  -h, --help        display this help and exit\n"
	     "  -s, --strict      check all lines; require unique line names\n"
	     "      --unquoted    do not quote line or consumer names\n"
	     "  -v, --version     output version information and exit");
}

static const struct option info_options[]={
	{"by-name",no_argument,NULL,GPIO_INFO_BY_NAME},
	{"chip",required_argument,NULL,'c'},
	{"help",no_argument,NULL,'h'},
	{"strict",no_argument,NULL,'s'},
	{"unquoted",no_argument,NULL,GPIO_INFO_UNQUOTED},
	{"version",no_argument,NULL,'v'},
	{NULL,0,NULL,0},
};

int gpioinfo_main(int argc,char**argv){
	const char*chip=NULL;
	bool strict=false,by_name=false,unquoted=false;
	int option,failed=0;
	unsigned i;
	optind=0;
	while((option=getopt_long(argc,argv,"c:hsv",info_options,NULL))>=0)switch(option){
		case GPIO_INFO_BY_NAME:by_name=true;break;
		case GPIO_INFO_UNQUOTED:unquoted=true;break;
		case 'c':chip=optarg;break;
		case 'h':info_usage();return 0;
		case 's':strict=true;break;
		case 'v':puts("gpioinfo (ktools) 1.0");return 0;
		default:info_usage();return 1;
	}
	if(optind==argc){
		if(chip){if(print_chip(chip,unquoted)<0){ktool_perror(chip);return 1;}return 0;}
		for(i=0;i<256;i++){
			char id[16];snprintf(id,sizeof(id),"%u",i);print_chip(id,unquoted);
		}
		return 0;
	}
	for(;optind<argc;optind++){
		ktool_gpio_line line;
		if(ktool_gpio_resolve(chip,argv[optind],by_name,strict,&line)<0){
			ktool_perror(argv[optind]);failed=1;continue;
		}
		printf("%s ",line.chip.name);print_line(&line.info,unquoted);
		close(line.fd);
	}
	return failed;
}

static void lsgpio_usage(void){
	puts("Usage: lsgpio [OPTIONS]\n"
	     "List GPIO chips, lines and states\n"
	     "  -n, --chip CHIP  list GPIOs on a named device\n"
	     "  -?, --help       display this help");
}

static const struct option lsgpio_options[]={
	{"help",no_argument,NULL,GPIO_INFO_HELP},
	{"chip",required_argument,NULL,'n'},
	{NULL,0,NULL,0},
};

int lsgpio_main(int argc,char**argv){
	const char*chip=NULL;
	int option;
	optind=0,optopt=0;
	while((option=getopt_long(argc,argv,"?n:",lsgpio_options,NULL))>=0)switch(option){
		case GPIO_INFO_HELP:lsgpio_usage();return 0;
		case 'n':chip=optarg;break;
		case '?':
			if(!optopt){lsgpio_usage();return 0;}
			/* fall through */
		default:lsgpio_usage();return 1;
	}
	if(optind!=argc){lsgpio_usage();return 1;}
	if(chip){
		char*args[]={"gpioinfo","-c",(char*)chip,NULL};
		return gpioinfo_main(3,args);
	}else{
		char*args[]={"gpioinfo",NULL};
		return gpioinfo_main(1,args);
	}
}
