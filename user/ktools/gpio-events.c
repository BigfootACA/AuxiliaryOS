/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"
#include<time.h>

static uint64_t now_usec(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000ULL+(uint64_t)ts.tv_nsec/1000;
}

static int nonblock_if_needed(int fd,uint64_t idle){
	int flags;
	if(!idle)return 0;
	if((flags=fcntl(fd,F_GETFL))<0)return -1;
	return fcntl(fd,F_SETFL,flags|O_NONBLOCK);
}

static int wait_event(int fd,void*event,size_t size,uint64_t idle,uint64_t*last){
	for(;;){
		ssize_t got=read(fd,event,size);
		if(got==(ssize_t)size){*last=now_usec();return 1;}
		if(got>=0){errno=EIO;return -1;}
		if(errno==EINTR)continue;
		if(errno!=EAGAIN)return -1;
		if(idle&&now_usec()-*last>=idle)return 0;
		usleep(1000);
	}
}

static void mon_usage(void){
	puts("Usage: gpiomon [OPTIONS] <line>...\n"
	     "  -c, --chip CHIP        restrict scope to a chip\n"
	     "  -e, --edges EDGE       rising, falling or both\n"
	     "  -n, --num-events N     exit after N events\n"
	     "  -p, --debounce-period P configure debounce\n"
	     "      --idle-timeout P   exit after an idle period\n"
	     "  -I, --initial-state    print initial values\n"
	     "  -q, --quiet            suppress event output");
}

static int parse_count(const char*text,uint64_t*out){
	return ktool_parse_u64(text,out,10)&&*out>0?0:-1;
}

int gpiomon_main(int argc,char**argv){
	const char*chip=NULL,*consumer="gpiomon",*format=NULL,*edge="both";
	bool by_name=false,strict=false,quiet=false,initial=false,numeric=false,banner=false;
	bool unquoted=false,time_explicit=false;
	ktool_gpio_time_format time_format=KTOOL_GPIO_TIME_SECONDS;
	uint64_t flags=GPIO_V2_LINE_FLAG_INPUT,limit=0,idle=0,debounce=0,last;
	uint32_t offsets[GPIO_V2_LINES_MAX];
	char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	struct gpiochip_info chipinfo;
	struct gpio_v2_line_request request;
	struct gpio_v2_line_event event;
	struct gpio_v2_line_values values;
	int at=1,chipfd=-1;
	unsigned i,count;
	while(at<argc&&argv[at][0]=='-'){
		const char*o=argv[at++];
		if(!strcmp(o,"-h")||!strcmp(o,"--help")){mon_usage();return 0;}
		if(!strcmp(o,"-v")||!strcmp(o,"--version")){puts("gpiomon (ktools) 1.0");return 0;}
		if(!strcmp(o,"-l")||!strcmp(o,"--active-low")){flags|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;continue;}
		if(!strcmp(o,"--by-name")){by_name=true;continue;}
		if(!strcmp(o,"-s")||!strcmp(o,"--strict")){strict=true;continue;}
		if(!strcmp(o,"-q")||!strcmp(o,"--quiet")){quiet=true;continue;}
		if(!strcmp(o,"-I")||!strcmp(o,"--initial-state")){initial=true;continue;}
		if(!strcmp(o,"-N")||!strcmp(o,"--numeric")){numeric=true;continue;}
		if(!strcmp(o,"--banner")){banner=true;continue;}
		if(!strcmp(o,"--unquoted")){unquoted=true;continue;}
		if(!strcmp(o,"--utc")){time_format=KTOOL_GPIO_TIME_UTC,time_explicit=true;continue;}
		if(!strcmp(o,"--localtime")){time_format=KTOOL_GPIO_TIME_LOCAL,time_explicit=true;continue;}
		if(!strcmp(o,"-c")||!strcmp(o,"--chip")){if(at>=argc)return 1;chip=argv[at++];continue;}
		if(!strcmp(o,"-C")||!strcmp(o,"--consumer")){if(at>=argc)return 1;consumer=argv[at++];continue;}
		if(!strcmp(o,"-e")||!strcmp(o,"--edges")){if(at>=argc)return 1;edge=argv[at++];continue;}
		if(!strcmp(o,"-F")||!strcmp(o,"--format")){if(at>=argc)return 1;format=argv[at++];continue;}
		if(!strcmp(o,"-n")||!strcmp(o,"--num-events")){
			if(at>=argc||parse_count(argv[at++],&limit)<0)return 1;
			continue;
		}
		if(!strcmp(o,"-p")||!strcmp(o,"--debounce-period")){
			if(at>=argc||!ktool_gpio_period(argv[at++],&debounce)||debounce>UINT32_MAX)return 1;
			continue;
		}
		if(!strcmp(o,"--idle-timeout")){
			if(at>=argc||!ktool_gpio_period(argv[at++],&idle))return 1;
			continue;
		}
		if(!strcmp(o,"-b")||!strcmp(o,"--bias")){if(at>=argc)return 1;
			const char*b=argv[at++];
			flags&=~(GPIO_V2_LINE_FLAG_BIAS_PULL_UP|GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|
				GPIO_V2_LINE_FLAG_BIAS_DISABLED);
			if(!strcmp(b,"pull-up"))flags|=GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
			else if(!strcmp(b,"pull-down"))flags|=GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
			else if(!strcmp(b,"disabled"))flags|=GPIO_V2_LINE_FLAG_BIAS_DISABLED;
			else return 1;
			continue;
		}
		if(!strcmp(o,"-E")||!strcmp(o,"--event-clock")){if(at>=argc)return 1;
			const char*c=argv[at++];
			flags&=~(GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME|GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE);
			if(!strcmp(c,"realtime"))flags|=GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME;
			else if(!strcmp(c,"hte"))flags|=GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE;
			else if(strcmp(c,"monotonic"))return 1;
			if(!time_explicit)time_format=!strcmp(c,"realtime")?
				KTOOL_GPIO_TIME_UTC:KTOOL_GPIO_TIME_SECONDS;
			continue;
		}
		mon_usage();return 1;
	}
	if(!strcmp(edge,"rising"))flags|=GPIO_V2_LINE_FLAG_EDGE_RISING;
	else if(!strcmp(edge,"falling"))flags|=GPIO_V2_LINE_FLAG_EDGE_FALLING;
	else if(!strcmp(edge,"both"))flags|=GPIO_V2_LINE_FLAG_EDGE_RISING|GPIO_V2_LINE_FLAG_EDGE_FALLING;
	else return 1;
	count=(unsigned)(argc-at);
	if(!count||count>GPIO_V2_LINES_MAX)return 1;
	if(ktool_gpio_collect(&argv[at],count,chip,by_name,strict,offsets,display,&chipfd)<0){
		ktool_perror("line lookup");return 1;
	}
	if(ktool_gpio_chip_info(chipfd,&chipinfo)<0){ktool_perror("chip info");close(chipfd);return 1;}
	memzero(&request,sizeof(request));
	for(i=0;i<count;i++)request.offsets[i]=offsets[i];
	request.num_lines=count,request.config.flags=flags;
	strlcpy(request.consumer,consumer,sizeof(request.consumer));
	if(debounce){request.config.num_attrs=1;
		request.config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
		request.config.attrs[0].attr.debounce_period_us=(uint32_t)debounce;
		request.config.attrs[0].mask=count==64?UINT64_MAX:(1ULL<<count)-1;}
	if(ioctl(chipfd,GPIO_V2_GET_LINE_IOCTL,&request)<0){ktool_perror("line request");close(chipfd);return 1;}
	if(nonblock_if_needed(request.fd,idle)<0){
		ktool_perror("nonblocking mode");close(request.fd),close(chipfd);return 1;
	}
	if(banner)printf("Monitoring %u GPIO line%s\n",count,count==1?"":"s");
	if(initial){values=(struct gpio_v2_line_values){.mask=count==64?UINT64_MAX:(1ULL<<count)-1};
		if(ioctl(request.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,&values)==0)
			for(i=0;i<count;i++)printf(unquoted?"%s=%u\n":"\"%s\"=%u\n",
				display[i],!!(values.bits&(1ULL<<i)));}
	last=now_usec();
	for(i=0;!limit||i<limit;){
		int r=wait_event(request.fd,&event,sizeof(event),idle,&last);
		if(!r)break;
		if(r<0){ktool_perror("event read");close(request.fd),close(chipfd);return 1;}
		i++;if(!quiet)ktool_gpio_print_edge(&event,display,offsets,count,chipinfo.name,
			format,numeric,unquoted,time_format,
			!!(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME));
	}
	close(request.fd),close(chipfd);return 0;
}

static void notify_usage(void){
	puts("Usage: gpionotify [OPTIONS] <line>...\n"
	     "  -c, --chip CHIP       restrict scope to a chip\n"
	     "  -e, --event EVENT     requested, released or reconfigured\n"
	     "  -n, --num-events N    exit after N events\n"
	     "      --idle-timeout P  exit after an idle period\n"
	     "  -q, --quiet           suppress output");
}

int gpionotify_main(int argc,char**argv){
	const char*chip=NULL,*filter=NULL,*format=NULL;
	bool by_name=false,strict=false,quiet=false,banner=false,unquoted=false;
	ktool_gpio_time_format time_format=KTOOL_GPIO_TIME_SECONDS;
	uint64_t limit=0,idle=0,last;
	uint32_t offsets[GPIO_V2_LINES_MAX];
	char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	struct gpiochip_info chipinfo;
	struct gpio_v2_line_info info;
	struct gpio_v2_line_info_changed event;
	int at=1,chipfd=-1;
	unsigned i,count,seen=0;
	while(at<argc&&argv[at][0]=='-'){
		const char*o=argv[at++];
		if(!strcmp(o,"-h")||!strcmp(o,"--help")){notify_usage();return 0;}
		if(!strcmp(o,"-v")||!strcmp(o,"--version")){puts("gpionotify (ktools) 1.0");return 0;}
		if(!strcmp(o,"--by-name")){by_name=true;continue;}
		if(!strcmp(o,"-s")||!strcmp(o,"--strict")){strict=true;continue;}
		if(!strcmp(o,"-q")||!strcmp(o,"--quiet")){quiet=true;continue;}
		if(!strcmp(o,"--banner")){banner=true;continue;}
		if(!strcmp(o,"--unquoted")){unquoted=true;continue;}
		if(!strcmp(o,"--utc")){time_format=KTOOL_GPIO_TIME_UTC;continue;}
		if(!strcmp(o,"--localtime")){time_format=KTOOL_GPIO_TIME_LOCAL;continue;}
		if(!strcmp(o,"-c")||!strcmp(o,"--chip")){if(at>=argc)return 1;chip=argv[at++];continue;}
		if(!strcmp(o,"-e")||!strcmp(o,"--event")){if(at>=argc)return 1;filter=argv[at++];continue;}
		if(!strcmp(o,"-F")||!strcmp(o,"--format")){if(at>=argc)return 1;format=argv[at++];continue;}
		if(!strcmp(o,"-n")||!strcmp(o,"--num-events")){if(at>=argc||parse_count(argv[at++],&limit)<0)return 1;continue;}
		if(!strcmp(o,"--idle-timeout")){if(at>=argc||!ktool_gpio_period(argv[at++],&idle))return 1;continue;}
		return 1;
	}
	if(filter&&strcmp(filter,"requested")&&strcmp(filter,"released")&&
	   strcmp(filter,"reconfigured"))return 1;
	count=(unsigned)(argc-at);if(!count||count>GPIO_V2_LINES_MAX)return 1;
	if(ktool_gpio_collect(&argv[at],count,chip,by_name,strict,offsets,display,&chipfd)<0){ktool_perror("line lookup");return 1;}
	if(ktool_gpio_chip_info(chipfd,&chipinfo)<0){ktool_perror("chip info");close(chipfd);return 1;}
	for(i=0;i<count;i++){memzero(&info,sizeof(info));info.offset=offsets[i];
		if(ioctl(chipfd,GPIO_V2_GET_LINEINFO_WATCH_IOCTL,&info)<0){
			ktool_perror("line watch");close(chipfd);return 1;
		}}
	if(nonblock_if_needed(chipfd,idle)<0){close(chipfd);return 1;}
	if(banner)printf("Watching %u GPIO line%s\n",count,count==1?"":"s");
	last=now_usec();
	while(!limit||seen<limit){
		const char*type,*fallback="unnamed";
		int r=wait_event(chipfd,&event,sizeof(event),idle,&last);
		if(!r)break;
		if(r<0){ktool_perror("notification read");close(chipfd);return 1;}
		type=event.event_type==GPIO_V2_LINE_CHANGED_REQUESTED?"requested":
			event.event_type==GPIO_V2_LINE_CHANGED_RELEASED?"released":"reconfigured";
		if(filter&&strcmp(filter,type))continue;
		seen++;if(quiet)continue;
		for(i=0;i<count;i++)if(offsets[i]==event.info.offset){fallback=display[i];break;}
		ktool_gpio_print_notify(&event,chipinfo.name,fallback,format,unquoted,time_format);
	}
	close(chipfd);return 0;
}
