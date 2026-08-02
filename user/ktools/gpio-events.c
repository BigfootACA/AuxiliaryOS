/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"
#include<time.h>

enum gpio_event_option{
	GPIO_EVENT_BANNER=0x100,
	GPIO_EVENT_BY_NAME,
	GPIO_EVENT_IDLE_TIMEOUT,
	GPIO_EVENT_LOCALTIME,
	GPIO_EVENT_UNQUOTED,
	GPIO_EVENT_UTC,
	GPIO_EVENT_OPEN_DRAIN,
	GPIO_EVENT_OPEN_SOURCE,
};

static bool event_offsets_unique(const uint32_t*offsets,unsigned count){
	unsigned i,j;
	for(i=0;i<count;i++)for(j=0;j<i;j++)if(offsets[i]==offsets[j])return false;
	return true;
}

static bool event_bias(const char*name,uint64_t*flags){
	uint64_t bias;
	if(!strcmp(name,"pull-up"))bias=GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
	else if(!strcmp(name,"pull-down"))bias=GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
	else if(!strcmp(name,"disabled"))bias=GPIO_V2_LINE_FLAG_BIAS_DISABLED;
	else return false;
	*flags&=~(GPIO_V2_LINE_FLAG_BIAS_PULL_UP|GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|
		GPIO_V2_LINE_FLAG_BIAS_DISABLED);
	*flags|=bias;
	return true;
}

static void event_banner(const char*verb,char display[][GPIO_MAX_NAME_SIZE],
	unsigned count,bool unquoted){
	unsigned i;
	printf("%s GPIO line%s ",verb,count==1?"":"s");
	for(i=0;i<count;i++)printf(unquoted?"%s%s":"\"%s\"%s",display[i],
		i+1==count?"":" ");
	puts("...");
}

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
	     "\nWait for events on GPIO lines and print them to standard output.\n"
	     "\nOptions:\n"
	     "      --banner            display a banner on successful startup\n"
	     "  -b, --bias BIAS         pull-up, pull-down or disabled\n"
	     "      --by-name           always treat lines as names\n"
	     "  -c, --chip CHIP        restrict scope to a chip\n"
	     "  -C, --consumer NAME    set consumer name\n"
	     "  -e, --edges EDGE       rising, falling or both\n"
	     "  -E, --event-clock CLK  monotonic, realtime or hte\n"
	     "  -F, --format FORMAT    configure event output\n"
	     "  -h, --help             display this help and exit\n"
	     "      --idle-timeout P   exit after an idle period\n"
	     "  -l, --active-low       treat lines as active low\n"
	     "      --localtime        format timestamps as local time\n"
	     "  -n, --num-events N     exit after N events\n"
	     "  -p, --debounce-period P configure debounce\n"
	     "  -I, --initial-state    print initial values\n"
	     "  -N, --numeric          display line values as 0 or 1\n"
	     "  -q, --quiet            suppress event output\n"
	     "  -s, --strict           require unique line names\n"
	     "      --unquoted         do not quote names\n"
	     "      --utc              format timestamps as UTC\n"
	     "  -v, --version          output version information and exit");
}

static const struct option mon_options[]={
	{"banner",no_argument,NULL,GPIO_EVENT_BANNER},
	{"bias",required_argument,NULL,'b'},
	{"by-name",no_argument,NULL,GPIO_EVENT_BY_NAME},
	{"chip",required_argument,NULL,'c'},
	{"consumer",required_argument,NULL,'C'},
	{"edges",required_argument,NULL,'e'},
	{"event-clock",required_argument,NULL,'E'},
	{"format",required_argument,NULL,'F'},
	{"help",no_argument,NULL,'h'},
	{"idle-timeout",required_argument,NULL,GPIO_EVENT_IDLE_TIMEOUT},
	{"active-low",no_argument,NULL,'l'},
	{"localtime",no_argument,NULL,GPIO_EVENT_LOCALTIME},
	{"num-events",required_argument,NULL,'n'},
	{"debounce-period",required_argument,NULL,'p'},
	{"quiet",no_argument,NULL,'q'},
	{"initial-state",no_argument,NULL,'I'},
	{"numeric",no_argument,NULL,'N'},
	{"strict",no_argument,NULL,'s'},
	{"unquoted",no_argument,NULL,GPIO_EVENT_UNQUOTED},
	{"utc",no_argument,NULL,GPIO_EVENT_UTC},
	{"version",no_argument,NULL,'v'},
	{"open-drain",no_argument,NULL,GPIO_EVENT_OPEN_DRAIN},
	{"open-source",no_argument,NULL,GPIO_EVENT_OPEN_SOURCE},
	{NULL,0,NULL,0},
};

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
	int option,chipfd=-1;
	unsigned i,count;
	optind=0;
	while((option=getopt_long(argc,argv,"b:c:C:e:E:F:hIlNn:p:qsv",mon_options,NULL))>=0)
		switch(option){
			case GPIO_EVENT_BANNER:banner=true;break;
			case GPIO_EVENT_BY_NAME:by_name=true;break;
			case GPIO_EVENT_IDLE_TIMEOUT:
				if(!ktool_gpio_period(optarg,&idle)){mon_usage();return 1;}break;
			case GPIO_EVENT_LOCALTIME:
				time_format=KTOOL_GPIO_TIME_LOCAL,time_explicit=true;break;
			case GPIO_EVENT_UNQUOTED:unquoted=true;break;
			case GPIO_EVENT_UTC:
				time_format=KTOOL_GPIO_TIME_UTC,time_explicit=true;break;
			case GPIO_EVENT_OPEN_DRAIN:
				flags=(flags&~GPIO_V2_LINE_FLAG_OPEN_SOURCE)|GPIO_V2_LINE_FLAG_OPEN_DRAIN;
				break;
			case GPIO_EVENT_OPEN_SOURCE:
				flags=(flags&~GPIO_V2_LINE_FLAG_OPEN_DRAIN)|GPIO_V2_LINE_FLAG_OPEN_SOURCE;
				break;
			case 'b':if(!event_bias(optarg,&flags)){mon_usage();return 1;}break;
			case 'c':chip=optarg;break;
			case 'C':consumer=optarg;break;
			case 'e':edge=optarg;break;
			case 'E':
				flags&=~(GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME|
					GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE);
				if(!strcmp(optarg,"realtime"))flags|=GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME;
				else if(!strcmp(optarg,"hte"))flags|=GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE;
				else if(strcmp(optarg,"monotonic")){mon_usage();return 1;}
				if(!time_explicit)time_format=!strcmp(optarg,"realtime")?
					KTOOL_GPIO_TIME_UTC:KTOOL_GPIO_TIME_SECONDS;
				break;
			case 'F':format=optarg;break;
			case 'h':mon_usage();return 0;
			case 'I':initial=true;break;
			case 'l':flags|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;break;
			case 'N':numeric=true;break;
			case 'n':if(parse_count(optarg,&limit)<0){mon_usage();return 1;}break;
			case 'p':if(!ktool_gpio_period(optarg,&debounce)||debounce>UINT32_MAX){
				mon_usage();return 1;}break;
			case 'q':quiet=true;break;
			case 's':strict=true;break;
			case 'v':puts("gpiomon (ktools) 1.0");return 0;
			default:mon_usage();return 1;
		}
	if(!strcmp(edge,"rising"))flags|=GPIO_V2_LINE_FLAG_EDGE_RISING;
	else if(!strcmp(edge,"falling"))flags|=GPIO_V2_LINE_FLAG_EDGE_FALLING;
	else if(!strcmp(edge,"both"))flags|=GPIO_V2_LINE_FLAG_EDGE_RISING|GPIO_V2_LINE_FLAG_EDGE_FALLING;
	else return 1;
	count=(unsigned)(argc-optind);
	if(!count||count>GPIO_V2_LINES_MAX)return 1;
	if(ktool_gpio_collect(&argv[optind],count,chip,by_name,strict,offsets,display,&chipfd)<0){
		ktool_perror("line lookup");return 1;
	}
	if(!event_offsets_unique(offsets,count)){
		ktool_error("the same GPIO line was specified more than once");
		close(chipfd);return 1;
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
	if(banner&&!quiet)event_banner("Monitoring",display,count,unquoted);
	if(initial&&!quiet){values=(struct gpio_v2_line_values){
		.mask=count==64?UINT64_MAX:(1ULL<<count)-1};
		if(ioctl(request.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,&values)==0)
			for(i=0;i<count;i++){
				bool active=!!(values.bits&(1ULL<<i));
				if(numeric)printf("%u%s",active?1:0,i+1==count?"\n":" ");
				else printf(unquoted?"%s=%s\n":"\"%s\"=%s\n",display[i],
					active?"active":"inactive");
			}}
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
	     "\nWait for changes to information on GPIO lines.\n"
	     "\nOptions:\n"
	     "      --banner          display a banner on successful startup\n"
	     "      --by-name         always treat lines as names\n"
	     "  -c, --chip CHIP       restrict scope to a chip\n"
	     "  -e, --event EVENT     requested, released or reconfigured\n"
	     "  -F, --format FORMAT   configure notification output\n"
	     "  -h, --help            display this help and exit\n"
	     "      --idle-timeout P  exit after an idle period\n"
	     "      --localtime       format timestamps as local time\n"
	     "  -n, --num-events N    exit after N events\n"
	     "  -q, --quiet           suppress output\n"
	     "  -s, --strict          require unique line names\n"
	     "      --unquoted        do not quote names\n"
	     "      --utc             format timestamps as UTC\n"
	     "  -v, --version         output version information and exit");
}

static const struct option notify_options[]={
	{"banner",no_argument,NULL,GPIO_EVENT_BANNER},
	{"by-name",no_argument,NULL,GPIO_EVENT_BY_NAME},
	{"chip",required_argument,NULL,'c'},
	{"event",required_argument,NULL,'e'},
	{"format",required_argument,NULL,'F'},
	{"help",no_argument,NULL,'h'},
	{"idle-timeout",required_argument,NULL,GPIO_EVENT_IDLE_TIMEOUT},
	{"localtime",no_argument,NULL,GPIO_EVENT_LOCALTIME},
	{"num-events",required_argument,NULL,'n'},
	{"quiet",no_argument,NULL,'q'},
	{"strict",no_argument,NULL,'s'},
	{"unquoted",no_argument,NULL,GPIO_EVENT_UNQUOTED},
	{"utc",no_argument,NULL,GPIO_EVENT_UTC},
	{"version",no_argument,NULL,'v'},
	{NULL,0,NULL,0},
};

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
	int option,chipfd=-1;
	unsigned i,count,seen=0;
	optind=0;
	while((option=getopt_long(argc,argv,"c:e:F:hn:qsv",notify_options,NULL))>=0)
		switch(option){
			case GPIO_EVENT_BANNER:banner=true;break;
			case GPIO_EVENT_BY_NAME:by_name=true;break;
			case GPIO_EVENT_IDLE_TIMEOUT:
				if(!ktool_gpio_period(optarg,&idle)){notify_usage();return 1;}break;
			case GPIO_EVENT_LOCALTIME:time_format=KTOOL_GPIO_TIME_LOCAL;break;
			case GPIO_EVENT_UNQUOTED:unquoted=true;break;
			case GPIO_EVENT_UTC:time_format=KTOOL_GPIO_TIME_UTC;break;
			case 'c':chip=optarg;break;
			case 'e':filter=optarg;break;
			case 'F':format=optarg;break;
			case 'h':notify_usage();return 0;
			case 'n':if(parse_count(optarg,&limit)<0){notify_usage();return 1;}break;
			case 'q':quiet=true;break;
			case 's':strict=true;break;
			case 'v':puts("gpionotify (ktools) 1.0");return 0;
			default:notify_usage();return 1;
		}
	if(filter&&strcmp(filter,"requested")&&strcmp(filter,"released")&&
	   strcmp(filter,"reconfigured"))return 1;
	count=(unsigned)(argc-optind);if(!count||count>GPIO_V2_LINES_MAX)return 1;
	if(ktool_gpio_collect(&argv[optind],count,chip,by_name,strict,offsets,display,&chipfd)<0){ktool_perror("line lookup");return 1;}
	if(!event_offsets_unique(offsets,count)){
		ktool_error("the same GPIO line was specified more than once");
		close(chipfd);return 1;
	}
	if(ktool_gpio_chip_info(chipfd,&chipinfo)<0){ktool_perror("chip info");close(chipfd);return 1;}
	for(i=0;i<count;i++){memzero(&info,sizeof(info));info.offset=offsets[i];
		if(ioctl(chipfd,GPIO_V2_GET_LINEINFO_WATCH_IOCTL,&info)<0){
			ktool_perror("line watch");close(chipfd);return 1;
		}}
	if(nonblock_if_needed(chipfd,idle)<0){close(chipfd);return 1;}
	if(banner&&!quiet)event_banner("Watching",display,count,unquoted);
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
