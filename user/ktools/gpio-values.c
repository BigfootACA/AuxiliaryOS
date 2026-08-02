/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"

#define GPIO_BIAS_FLAGS (GPIO_V2_LINE_FLAG_BIAS_PULL_UP|\
	GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|GPIO_V2_LINE_FLAG_BIAS_DISABLED)
#define GPIO_DRIVE_FLAGS (GPIO_V2_LINE_FLAG_OPEN_DRAIN|\
	GPIO_V2_LINE_FLAG_OPEN_SOURCE)

enum gpio_value_option{
	GPIO_VALUE_BY_NAME=0x100,
	GPIO_VALUE_NUMERIC,
	GPIO_VALUE_UNQUOTED,
	GPIO_VALUE_BANNER,
};

static bool gpio_offsets_unique(const uint32_t*offsets,unsigned count){
	unsigned i,j;
	for(i=0;i<count;i++)for(j=0;j<i;j++)if(offsets[i]==offsets[j])return false;
	return true;
}

static void gpio_sleep(uint64_t usec){
	while(usec){
		unsigned part=usec>UINT_MAX?UINT_MAX:(unsigned)usec;
		if(usleep(part)<0&&errno!=EINTR)return;
		usec-=part;
	}
}

static bool gpio_bias_flag(const char*name,uint64_t*flags){
	uint64_t bias;
	if(!strcmp(name,"pull-up"))bias=GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
	else if(!strcmp(name,"pull-down"))bias=GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
	else if(!strcmp(name,"disabled"))bias=GPIO_V2_LINE_FLAG_BIAS_DISABLED;
	else return false;
	*flags=(*flags&~GPIO_BIAS_FLAGS)|bias;
	return true;
}

static void get_usage(void){
	puts("Usage: gpioget [OPTIONS] <line>...\n"
	     "\nRead values of GPIO lines.\n"
	     "\nOptions:\n"
	     "  -a, --as-is           leave line direction unchanged\n"
	     "  -b, --bias BIAS       pull-up, pull-down or disabled\n"
	     "      --by-name         always treat lines as names\n"
	     "  -c, --chip CHIP       restrict scope to a chip\n"
	     "  -C, --consumer NAME   set consumer name\n"
	     "  -h, --help            display this help and exit\n"
	     "  -l, --active-low      treat lines as active low\n"
	     "  -p, --hold-period P   wait before reading\n"
	     "      --numeric         print 0 or 1 values\n"
	     "  -s, --strict          require unique line names\n"
	     "      --unquoted        do not quote line names\n"
	     "  -v, --version         output version information and exit");
}

static const struct option get_options[]={
	{"as-is",no_argument,NULL,'a'},
	{"bias",required_argument,NULL,'b'},
	{"by-name",no_argument,NULL,GPIO_VALUE_BY_NAME},
	{"chip",required_argument,NULL,'c'},
	{"consumer",required_argument,NULL,'C'},
	{"help",no_argument,NULL,'h'},
	{"active-low",no_argument,NULL,'l'},
	{"hold-period",required_argument,NULL,'p'},
	{"numeric",no_argument,NULL,GPIO_VALUE_NUMERIC},
	{"strict",no_argument,NULL,'s'},
	{"unquoted",no_argument,NULL,GPIO_VALUE_UNQUOTED},
	{"version",no_argument,NULL,'v'},
	{NULL,0,NULL,0},
};

int gpioget_main(int argc,char**argv){
	const char*chip=NULL,*consumer="gpioget";
	bool as_is=false,by_name=false,strict=false,numeric=false,unquoted=false;
	uint64_t flags=0,hold=0;
	uint32_t offsets[GPIO_V2_LINES_MAX];
	char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	struct gpio_v2_line_values values;
	int option,chipfd=-1,request=-1;
	unsigned i,count;
	optind=0;
	while((option=getopt_long(argc,argv,"ab:c:C:hlp:sv",get_options,NULL))>=0)
		switch(option){
			case GPIO_VALUE_BY_NAME:by_name=true;break;
			case GPIO_VALUE_NUMERIC:numeric=true;break;
			case GPIO_VALUE_UNQUOTED:unquoted=true;break;
			case 'a':as_is=true;break;
			case 'b':if(!gpio_bias_flag(optarg,&flags)){get_usage();return 1;}break;
			case 'c':chip=optarg;break;
			case 'C':consumer=optarg;break;
			case 'h':get_usage();return 0;
			case 'l':flags|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;break;
			case 'p':if(!ktool_gpio_period(optarg,&hold)){get_usage();return 1;}break;
			case 's':strict=true;break;
			case 'v':puts("gpioget (ktools) 1.0");return 0;
			default:get_usage();return 1;
		}
	count=(unsigned)(argc-optind);
	if(!count||count>GPIO_V2_LINES_MAX){get_usage();return 1;}
	if(ktool_gpio_collect(&argv[optind],count,chip,by_name,strict,offsets,display,&chipfd)<0){
		ktool_perror("line lookup");return 1;
	}
	if(!gpio_offsets_unique(offsets,count)){
		ktool_error("the same GPIO line was specified more than once");
		close(chipfd);return 1;
	}
	if(!as_is)flags|=GPIO_V2_LINE_FLAG_INPUT;
	if(ktool_gpio_request(chipfd,offsets,count,flags,0,consumer,&request)<0){
		ktool_perror("line request");close(chipfd);return 1;
	}
	if(hold)gpio_sleep(hold);
	values=(struct gpio_v2_line_values){.mask=count==64?UINT64_MAX:(1ULL<<count)-1};
	if(ioctl(request,GPIO_V2_LINE_GET_VALUES_IOCTL,&values)<0){
		ktool_perror("read lines");close(request),close(chipfd);return 1;
	}
	for(i=0;i<count;i++){
		bool active=values.bits&(1ULL<<i);
		if(numeric)printf("%u%s",active?1:0,i+1<count?" ":"\n");
		else if(unquoted)printf("%s=%s\n",display[i],active?"active":"inactive");
		else printf("\"%s\"=%s\n",display[i],active?"active":"inactive");
	}
	close(request),close(chipfd);return 0;
}

static void set_usage(void){
	puts("Usage: gpioset [OPTIONS] <line=value>...\n"
	     "\nSet values of GPIO lines.\n"
	     "\nOptions:\n"
	     "      --banner          display a banner on successful startup\n"
	     "  -b, --bias BIAS       configure line bias\n"
	     "      --by-name         always treat lines as names\n"
	     "  -c, --chip CHIP       restrict scope to a chip\n"
	     "  -C, --consumer NAME   set consumer name\n"
	     "  -d, --drive DRIVE     push-pull, open-drain or open-source\n"
	     "  -h, --help            display this help and exit\n"
	     "  -l, --active-low      treat lines as active low\n"
	     "  -p, --hold-period P   hold then exit\n"
	     "  -s, --strict          require unique line names\n"
	     "  -t, --toggle P,...    toggle after each period\n"
	     "      --unquoted        do not quote line names\n"
	     "  -v, --version         output version information and exit\n"
	     "  -z, --daemonize       detach after requesting lines");
}

static const struct option set_options[]={
	{"banner",no_argument,NULL,GPIO_VALUE_BANNER},
	{"bias",required_argument,NULL,'b'},
	{"by-name",no_argument,NULL,GPIO_VALUE_BY_NAME},
	{"chip",required_argument,NULL,'c'},
	{"consumer",required_argument,NULL,'C'},
	{"drive",required_argument,NULL,'d'},
	{"help",no_argument,NULL,'h'},
	{"active-low",no_argument,NULL,'l'},
	{"hold-period",required_argument,NULL,'p'},
	{"strict",no_argument,NULL,'s'},
	{"toggle",required_argument,NULL,'t'},
	{"unquoted",no_argument,NULL,GPIO_VALUE_UNQUOTED},
	{"version",no_argument,NULL,'v'},
	{"daemonize",no_argument,NULL,'z'},
	{NULL,0,NULL,0},
};

static bool gpio_drive_flag(const char*name,uint64_t*flags){
	uint64_t drive;
	if(!strcmp(name,"push-pull"))drive=0;
	else if(!strcmp(name,"open-drain"))drive=GPIO_V2_LINE_FLAG_OPEN_DRAIN;
	else if(!strcmp(name,"open-source"))drive=GPIO_V2_LINE_FLAG_OPEN_SOURCE;
	else return false;
	*flags=(*flags&~GPIO_DRIVE_FLAGS)|drive;
	return true;
}

static int parse_periods(const char*text,uint64_t*periods,unsigned*count){
	char copy[256],*save=NULL,*part;
	size_t length;
	if(!text||!(length=strlen(text))){errno=EINVAL;return -1;}
	if(length>=sizeof(copy)){errno=E2BIG;return -1;}
	if(text[0]==','||text[length-1]==','||strstr(text,",,")){
		errno=EINVAL;return -1;
	}
	strlcpy(copy,text,sizeof(copy)),*count=0;
	for(part=strtok_r(copy,",",&save);part;part=strtok_r(NULL,",",&save)){
		if(*count>=32||!ktool_gpio_period(part,&periods[*count])){errno=EINVAL;return -1;}
		(*count)++;
	}
	return *count?0:-1;
}

int gpioset_main(int argc,char**argv){
	const char*chip=NULL,*consumer="gpioset",*toggle=NULL;
	bool by_name=false,strict=false,daemonize=false,banner=false,unquoted=false;
	uint64_t flags=GPIO_V2_LINE_FLAG_OUTPUT,hold=0,values=0,periods[32];
	uint32_t offsets[GPIO_V2_LINES_MAX];
	static char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	static char parsed[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	char*names[GPIO_V2_LINES_MAX];
	struct gpio_v2_line_values update;
	int option,chipfd=-1,request=-1;
	unsigned i,count,nperiods=0,p;
	optind=0;
	while((option=getopt_long(argc,argv,"b:c:C:d:hlp:st:vz",set_options,NULL))>=0)
		switch(option){
			case GPIO_VALUE_BANNER:banner=true;break;
			case GPIO_VALUE_BY_NAME:by_name=true;break;
			case GPIO_VALUE_UNQUOTED:unquoted=true;break;
			case 'b':if(!gpio_bias_flag(optarg,&flags)){set_usage();return 1;}break;
			case 'c':chip=optarg;break;
			case 'C':consumer=optarg;break;
			case 'd':if(!gpio_drive_flag(optarg,&flags)){set_usage();return 1;}break;
			case 'h':set_usage();return 0;
			case 'l':flags|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;break;
			case 'p':if(!ktool_gpio_period(optarg,&hold)){set_usage();return 1;}break;
			case 's':strict=true;break;
			case 't':toggle=optarg;break;
			case 'v':puts("gpioset (ktools) 1.0");return 0;
			case 'z':daemonize=true;break;
			default:set_usage();return 1;
		}
	count=(unsigned)(argc-optind);
	if(!count||count>GPIO_V2_LINES_MAX){set_usage();return 1;}
	for(i=0;i<count;i++){
		char*equals=strchr(argv[optind+i],'=');bool value;
		if(!equals||equals==argv[optind+i]||
		   (size_t)(equals-argv[optind+i])>=sizeof(parsed[i])||
		   !ktool_gpio_value(equals+1,&value)){ktool_error("invalid line assignment");return 1;}
		memcpy(parsed[i],argv[optind+i],(size_t)(equals-argv[optind+i]));
		parsed[i][equals-argv[optind+i]]=0,names[i]=parsed[i];
		if(value)values|=1ULL<<i;
	}
	if(toggle&&parse_periods(toggle,periods,&nperiods)<0){ktool_perror("toggle");return 1;}
	if(ktool_gpio_collect(names,count,chip,by_name,strict,offsets,display,&chipfd)<0){
		ktool_perror("line lookup");return 1;
	}
	if(!gpio_offsets_unique(offsets,count)){
		ktool_error("the same GPIO line was specified more than once");
		close(chipfd);return 1;
	}
	if(ktool_gpio_request(chipfd,offsets,count,flags,values,consumer,&request)<0){
		ktool_perror("line request");close(chipfd);return 1;
	}
	if(banner){
		printf("Setting GPIO line%s ",count==1?"":"s");
		for(i=0;i<count;i++)printf(unquoted?"%s%s":"\"%s\"%s",display[i],
			i+1==count?"":" ");
		puts("...");
	}
	if(daemonize){
		pid_t child=fork();
		if(child<0){
			ktool_perror("daemonize");close(request),close(chipfd);return 1;
		}
		if(child>0){close(request),close(chipfd);return 0;}
		if(setsid()<0){
			ktool_perror("daemonize");close(request),close(chipfd);return 1;
		}
	}
	if(nperiods)for(;;)for(p=0;p<nperiods;p++){
		if(!periods[p])goto done;
		gpio_sleep(periods[p]),values^=count==64?UINT64_MAX:(1ULL<<count)-1;
		update=(struct gpio_v2_line_values){.bits=values,
			.mask=count==64?UINT64_MAX:(1ULL<<count)-1};
		if(ioctl(request,GPIO_V2_LINE_SET_VALUES_IOCTL,&update)<0)goto fail;
	}
	else if(hold)gpio_sleep(hold);
	else while(pause()<0&&errno==EINTR);
	done:close(request),close(chipfd);return 0;
	fail:ktool_perror("set lines");close(request),close(chipfd);return 1;
}
