/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"

static void detect_usage(void){
	puts("Usage: gpiodetect [OPTIONS] [chip]...\n"
	     "List GPIO chips, their labels and line counts.\n"
	     "  -h, --help     display this help\n"
	     "  -v, --version  display version");
}

static int detect_one(const char*name){
	struct gpiochip_info info;
	int fd=ktool_gpio_open_chip(name);
	if(fd<0)return -1;
	if(ktool_gpio_chip_info(fd,&info)<0){close(fd);return -1;}
	printf("%s [%s] (%u lines)\n",info.name,info.label,info.lines);
	close(fd);return 0;
}

int gpiodetect_main(int argc,char**argv){
	int at=1,failed=0;
	unsigned i;
	while(at<argc&&argv[at][0]=='-'){
		if(!strcmp(argv[at],"-h")||!strcmp(argv[at],"--help")){
			detect_usage();return 0;
		}
		if(!strcmp(argv[at],"-v")||!strcmp(argv[at],"--version")){
			puts("gpiodetect (ktools) 1.0");return 0;
		}
		detect_usage();return 1;
	}
	if(at<argc){
		for(;at<argc;at++)if(detect_one(argv[at])<0){
			ktool_perror(argv[at]);failed=1;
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
	     "  -c, --chip CHIP  restrict scope to a chip\n"
	     "  -s, --strict     require unique line names\n"
	     "      --by-name    always treat lines as names\n"
	     "      --unquoted   omit name quotes\n"
	     "  -h, --help       display this help");
}

int gpioinfo_main(int argc,char**argv){
	const char*chip=NULL;
	bool strict=false,by_name=false,unquoted=false;
	int at=1,failed=0;
	unsigned i;
	while(at<argc&&argv[at][0]=='-'){
		const char*o=argv[at++];
		if(!strcmp(o,"-h")||!strcmp(o,"--help")){info_usage();return 0;}
		if(!strcmp(o,"-v")||!strcmp(o,"--version")){puts("gpioinfo (ktools) 1.0");return 0;}
		if(!strcmp(o,"-s")||!strcmp(o,"--strict")){strict=true;continue;}
		if(!strcmp(o,"--by-name")){by_name=true;continue;}
		if(!strcmp(o,"--unquoted")){unquoted=true;continue;}
		if(!strcmp(o,"-c")||!strcmp(o,"--chip")){
			if(at>=argc){info_usage();return 1;}chip=argv[at++];continue;
		}
		info_usage();return 1;
	}
	if(at==argc){
		if(chip){if(print_chip(chip,unquoted)<0){ktool_perror(chip);return 1;}return 0;}
		for(i=0;i<256;i++){
			char id[16];snprintf(id,sizeof(id),"%u",i);print_chip(id,unquoted);
		}
		return 0;
	}
	for(;at<argc;at++){
		ktool_gpio_line line;
		if(ktool_gpio_resolve(chip,argv[at],by_name,strict,&line)<0){
			ktool_perror(argv[at]);failed=1;continue;
		}
		printf("%s ",line.chip.name);print_line(&line.info,unquoted);
		close(line.fd);
	}
	return failed;
}

static void lsgpio_usage(void){
	puts("Usage: lsgpio [-n CHIP]\nList GPIO chips, lines and states");
}

int lsgpio_main(int argc,char**argv){
	if(argc==1){
		char*args[]={"gpioinfo",NULL};
		return gpioinfo_main(1,args);
	}
	if(argc==3&&!strcmp(argv[1],"-n")){
		char*args[]={"gpioinfo","-c",argv[2],NULL};
		return gpioinfo_main(3,args);
	}
	if(argc==2&&(!strcmp(argv[1],"-?")||!strcmp(argv[1],"--help"))){
		lsgpio_usage();return 0;
	}
	lsgpio_usage();return 1;
}
