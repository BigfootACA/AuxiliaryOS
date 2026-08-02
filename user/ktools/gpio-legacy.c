/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"

extern int gpiomon_main(int,char**);
extern int gpionotify_main(int,char**);

enum gpio_legacy_option{
	GPIO_LEGACY_HELP=0x100,
};

static const struct option hammer_options[]={
	{"help",no_argument,NULL,GPIO_LEGACY_HELP},
	{"count",required_argument,NULL,'c'},
	{"chip",required_argument,NULL,'n'},
	{"offset",required_argument,NULL,'o'},
	{NULL,0,NULL,0},
};

static const struct option event_options[]={
	{"help",no_argument,NULL,GPIO_LEGACY_HELP},
	{"debounce-period",required_argument,NULL,'b'},
	{"count",required_argument,NULL,'c'},
	{"open-drain",no_argument,NULL,'d'},
	{"falling-edge",no_argument,NULL,'f'},
	{"chip",required_argument,NULL,'n'},
	{"offset",required_argument,NULL,'o'},
	{"rising-edge",no_argument,NULL,'r'},
	{"open-source",no_argument,NULL,'s'},
	{"hardware-timestamp",no_argument,NULL,'t'},
	{"wall-clock",no_argument,NULL,'w'},
	{NULL,0,NULL,0},
};

static const struct option watch_options[]={
	{"help",no_argument,NULL,GPIO_LEGACY_HELP},
	{NULL,0,NULL,0},
};

static void hammer_usage(void){
	puts("Usage: gpio-hammer [options]...\n"
	     "Hammer GPIO lines, 0->1->0->1...\n"
	     "  -n, --chip <name>    GPIO chip to use (required)\n"
	     "  -o, --offset <n>     line offset; may be repeated\n"
	     "  -c, --count <n>      loops; omitted means infinite\n"
	     "  -?, --help           display this help\n"
	     "\nExample:\n"
	     "gpio-hammer -n gpiochip0 -o 4");
}

int gpio_hammer_main(int argc,char**argv){
	const char*chip=NULL;
	char*lines[GPIO_V2_LINES_MAX];
	uint32_t offsets[GPIO_V2_LINES_MAX];
	char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	struct gpio_v2_line_values values;
	uint64_t loops=0,done=0,bits=0;
	int option,chipfd=-1,request=-1;
	unsigned count=0,i;
	optind=0,optopt=0;
	while((option=getopt_long(argc,argv,"?c:n:o:",hammer_options,NULL))>=0)
		switch(option){
			case GPIO_LEGACY_HELP:hammer_usage();return 0;
			case '?':
				if(!optopt){hammer_usage();return 0;}
				hammer_usage();return 1;
			case 'c':
				if(!ktool_parse_u64(optarg,&loops,10)){hammer_usage();return 1;}
				break;
			case 'n':chip=optarg;break;
			case 'o':
				if(count>=GPIO_V2_LINES_MAX){hammer_usage();return 1;}
				lines[count++]=optarg;break;
			default:hammer_usage();return 1;
		}
	if(optind!=argc){hammer_usage();return 1;}
	if(!chip||!count){hammer_usage();return 1;}
	if(ktool_gpio_collect(lines,count,chip,false,false,offsets,display,&chipfd)<0){
		ktool_perror("line lookup");return 1;
	}
	if(ktool_gpio_request(chipfd,offsets,count,GPIO_V2_LINE_FLAG_OUTPUT,
	   0,"gpio-hammer",&request)<0){
		ktool_perror("line request");close(chipfd);return 1;
	}
	values.mask=count==64?UINT64_MAX:(1ULL<<count)-1;
	while(!loops||done<loops){
		bits^=values.mask,values.bits=bits;
		if(ioctl(request,GPIO_V2_LINE_SET_VALUES_IOCTL,&values)<0){
			ktool_perror("set lines");close(request),close(chipfd);return 1;
		}
		printf("[%llu]",(unsigned long long)done);
		for(i=0;i<count;i++)printf(" %s: %u",display[i],!!(bits&(1ULL<<i)));
		putchar('\n'),done++,usleep(1000);
	}
	close(request),close(chipfd);return 0;
}

static void event_usage(void){
	puts("Usage: gpio-event-mon [options]...\n"
	     "Listen to events on GPIO lines, 0->1 1->0\n"
	     "  -n, --chip <name>        GPIO chip to use (required)\n"
	     "  -o, --offset <n>         line offset; may be repeated\n"
	     "  -d, --open-drain         configure open-drain drive\n"
	     "  -s, --open-source        configure open-source drive\n"
	     "  -r, --rising-edge        listen for rising edges\n"
	     "  -f, --falling-edge       listen for falling edges\n"
	     "  -w, --wall-clock         report realtime timestamps\n"
	     "  -t, --hardware-timestamp report hardware timestamps\n"
	     "  -b, --debounce-period <n> debounce in microseconds\n"
	     "  -c, --count <n>          events; omitted means infinite\n"
	     "  -?, --help               display this help\n"
	     "\nExample:\n"
	     "gpio-event-mon -n gpiochip0 -o 4 -r -f -b 10000");
}

int gpio_event_mon_main(int argc,char**argv){
	char*args[2*GPIO_V2_LINES_MAX+20],countbuf[32],debounce[32];
	char*lines[GPIO_V2_LINES_MAX];
	const char*chip=NULL,*clock=NULL,*drive=NULL;
	uint64_t count=0,debounce_us=0;
	bool rising=false,falling=false;
	unsigned nlines=0,n=1,i;
	int option;
	args[0]="gpiomon";
	optind=0,optopt=0;
	while((option=getopt_long(argc,argv,"?b:c:dfn:o:rstw",event_options,NULL))>=0)
		switch(option){
			case GPIO_LEGACY_HELP:event_usage();return 0;
			case '?':
				if(!optopt){event_usage();return 0;}
				event_usage();return 1;
			case 'b':
				if(!ktool_parse_u64(optarg,&debounce_us,10)){event_usage();return 1;}
				break;
			case 'c':
				if(!ktool_parse_u64(optarg,&count,10)){event_usage();return 1;}
				break;
			case 'd':drive="--open-drain";break;
			case 'f':falling=true;break;
			case 'n':chip=optarg;break;
			case 'o':
				if(nlines>=GPIO_V2_LINES_MAX){event_usage();return 1;}
				lines[nlines++]=optarg;break;
			case 'r':rising=true;break;
			case 's':drive="--open-source";break;
			case 't':clock="hte";break;
			case 'w':clock="realtime";break;
			default:event_usage();return 1;
		}
	if(optind!=argc){event_usage();return 1;}
	if(!chip||!nlines){event_usage();return 1;}
	args[n++]="-c",args[n++]=(char*)chip;
	args[n++]="-e",args[n++]=rising&&!falling?"rising":falling&&!rising?"falling":"both";
	if(count){snprintf(countbuf,sizeof(countbuf),"%llu",(unsigned long long)count);
		args[n++]="-n",args[n++]=countbuf;}
	if(debounce_us){snprintf(debounce,sizeof(debounce),"%lluus",
		(unsigned long long)debounce_us);args[n++]="-p",args[n++]=debounce;}
	if(clock)args[n++]="-E",args[n++]=(char*)clock;
	if(drive)args[n++]=(char*)drive;
	for(i=0;i<nlines;i++)args[n++]=lines[i];
	args[n]=NULL;
	return gpiomon_main((int)n,args);
}

static void watch_usage(void){
	puts("Usage: gpio-watch <gpiochip> <line0> <line1> ...\n"
	     "       gpio-watch --help");
}

int gpio_watch_main(int argc,char**argv){
	char*args[GPIO_V2_LINES_MAX+4];
	unsigned count,n=3,i;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"",watch_options,NULL))>=0)switch(option){
		case GPIO_LEGACY_HELP:watch_usage();return 0;
		default:watch_usage();return 1;
	}
	count=(unsigned)(argc-optind);
	if(count<2||count-1>GPIO_V2_LINES_MAX){watch_usage();return 1;}
	args[0]="gpionotify",args[1]="-c",args[2]=argv[optind];
	for(i=1;i<count;i++)args[n++]=argv[optind+i];
	args[n]=NULL;
	return gpionotify_main((int)n,args);
}
