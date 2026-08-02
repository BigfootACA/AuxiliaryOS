/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"

#define GPIO_BIAS_FLAGS (GPIO_V2_LINE_FLAG_BIAS_PULL_UP|\
	GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|GPIO_V2_LINE_FLAG_BIAS_DISABLED)
#define GPIO_DRIVE_FLAGS (GPIO_V2_LINE_FLAG_OPEN_DRAIN|\
	GPIO_V2_LINE_FLAG_OPEN_SOURCE)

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
	     "  -c, --chip CHIP       restrict scope to a chip\n"
	     "  -a, --as-is           leave line direction unchanged\n"
	     "  -l, --active-low      treat lines as active low\n"
	     "  -b, --bias BIAS       pull-up, pull-down or disabled\n"
	     "  -C, --consumer NAME   set consumer name\n"
	     "  -p, --hold-period P   wait before reading\n"
	     "      --numeric         print 0 or 1 values");
}

int gpioget_main(int argc,char**argv){
	const char*chip=NULL,*consumer="gpioget";
	bool as_is=false,by_name=false,strict=false,numeric=false,unquoted=false;
	uint64_t flags=0,hold=0;
	uint32_t offsets[GPIO_V2_LINES_MAX];
	char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	struct gpio_v2_line_values values;
	int at=1,chipfd=-1,request=-1;
	unsigned i,count;
	while(at<argc&&argv[at][0]=='-'){
		const char*o=argv[at++];
		if(!strcmp(o,"-h")||!strcmp(o,"--help")){get_usage();return 0;}
		if(!strcmp(o,"-v")||!strcmp(o,"--version")){puts("gpioget (ktools) 1.0");return 0;}
		if(!strcmp(o,"-a")||!strcmp(o,"--as-is")){as_is=true;continue;}
		if(!strcmp(o,"-l")||!strcmp(o,"--active-low")){flags|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;continue;}
		if(!strcmp(o,"--by-name")){by_name=true;continue;}
		if(!strcmp(o,"-s")||!strcmp(o,"--strict")){strict=true;continue;}
		if(!strcmp(o,"--numeric")){numeric=true;continue;}
		if(!strcmp(o,"--unquoted")){unquoted=true;continue;}
		if(!strcmp(o,"-c")||!strcmp(o,"--chip")){
			if(at>=argc){get_usage();return 1;}chip=argv[at++];continue;
		}
		if(!strcmp(o,"-C")||!strcmp(o,"--consumer")){
			if(at>=argc){get_usage();return 1;}consumer=argv[at++];continue;
		}
		if(!strcmp(o,"-b")||!strcmp(o,"--bias")){
			if(at>=argc||!gpio_bias_flag(argv[at++],&flags)){get_usage();return 1;}continue;
		}
		if(!strcmp(o,"-p")||!strcmp(o,"--hold-period")){
			if(at>=argc||!ktool_gpio_period(argv[at++],&hold)){get_usage();return 1;}continue;
		}
		get_usage();return 1;
	}
	count=(unsigned)(argc-at);
	if(!count||count>GPIO_V2_LINES_MAX){get_usage();return 1;}
	if(ktool_gpio_collect(&argv[at],count,chip,by_name,strict,offsets,display,&chipfd)<0){
		ktool_perror("line lookup");return 1;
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
	     "  -c, --chip CHIP       restrict scope to a chip\n"
	     "  -l, --active-low      treat lines as active low\n"
	     "  -b, --bias BIAS       configure line bias\n"
	     "  -d, --drive DRIVE     push-pull, open-drain or open-source\n"
	     "  -p, --hold-period P   hold then exit\n"
	     "  -t, --toggle P,...    toggle after each period\n"
	     "  -z, --daemonize       detach after requesting lines");
}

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
	bool by_name=false,strict=false,daemonize=false,banner=false;
	uint64_t flags=GPIO_V2_LINE_FLAG_OUTPUT,hold=0,values=0,periods[32];
	uint32_t offsets[GPIO_V2_LINES_MAX];
	static char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	static char parsed[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	char*names[GPIO_V2_LINES_MAX];
	struct gpio_v2_line_values update;
	int at=1,chipfd=-1,request=-1;
	unsigned i,count,nperiods=0,p;
	while(at<argc&&argv[at][0]=='-'){
		const char*o=argv[at++];
		if(!strcmp(o,"-h")||!strcmp(o,"--help")){set_usage();return 0;}
		if(!strcmp(o,"-v")||!strcmp(o,"--version")){puts("gpioset (ktools) 1.0");return 0;}
		if(!strcmp(o,"-l")||!strcmp(o,"--active-low")){flags|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;continue;}
		if(!strcmp(o,"--by-name")){by_name=true;continue;}
		if(!strcmp(o,"-s")||!strcmp(o,"--strict")){strict=true;continue;}
		if(!strcmp(o,"-z")||!strcmp(o,"--daemonize")){daemonize=true;continue;}
		if(!strcmp(o,"--banner")){banner=true;continue;}
		if(!strcmp(o,"--unquoted"))continue;
		if(!strcmp(o,"-c")||!strcmp(o,"--chip")){if(at>=argc)return 1;chip=argv[at++];continue;}
		if(!strcmp(o,"-C")||!strcmp(o,"--consumer")){if(at>=argc)return 1;consumer=argv[at++];continue;}
		if(!strcmp(o,"-b")||!strcmp(o,"--bias")){
			if(at>=argc||!gpio_bias_flag(argv[at++],&flags))return 1;
			continue;
		}
		if(!strcmp(o,"-d")||!strcmp(o,"--drive")){
			if(at>=argc||!gpio_drive_flag(argv[at++],&flags))return 1;
			continue;
		}
		if(!strcmp(o,"-p")||!strcmp(o,"--hold-period")){
			if(at>=argc||!ktool_gpio_period(argv[at++],&hold))return 1;
			continue;
		}
		if(!strcmp(o,"-t")||!strcmp(o,"--toggle")){if(at>=argc)return 1;toggle=argv[at++];continue;}
		set_usage();return 1;
	}
	count=(unsigned)(argc-at);
	if(!count||count>GPIO_V2_LINES_MAX){set_usage();return 1;}
	for(i=0;i<count;i++){
		char*equals=strchr(argv[at+i],'=');bool value;
		if(!equals||(size_t)(equals-argv[at+i])>=sizeof(parsed[i])||
		   !ktool_gpio_value(equals+1,&value)){ktool_error("invalid line assignment");return 1;}
		memcpy(parsed[i],argv[at+i],(size_t)(equals-argv[at+i]));
		parsed[i][equals-argv[at+i]]=0,names[i]=parsed[i];
		if(value)values|=1ULL<<i;
	}
	if(toggle&&parse_periods(toggle,periods,&nperiods)<0){ktool_perror("toggle");return 1;}
	if(ktool_gpio_collect(names,count,chip,by_name,strict,offsets,display,&chipfd)<0){
		ktool_perror("line lookup");return 1;
	}
	if(ktool_gpio_request(chipfd,offsets,count,flags,values,consumer,&request)<0){
		ktool_perror("line request");close(chipfd);return 1;
	}
	if(banner)printf("GPIO lines requested by %s\n",consumer);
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
