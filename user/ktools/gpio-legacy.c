/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-common.h"

extern int gpiomon_main(int,char**);
extern int gpionotify_main(int,char**);

static void hammer_usage(void){
	puts("Usage: gpio-hammer -n CHIP -o OFFSET [-o OFFSET]... [-c LOOPS]\n"
	     "Hammer GPIO lines, 0->1->0->1...");
}

int gpio_hammer_main(int argc,char**argv){
	const char*chip=NULL;
	char*lines[GPIO_V2_LINES_MAX];
	uint32_t offsets[GPIO_V2_LINES_MAX];
	char display[GPIO_V2_LINES_MAX][GPIO_MAX_NAME_SIZE];
	struct gpio_v2_line_values values;
	uint64_t loops=0,done=0,bits=0;
	int at=1,chipfd=-1,request=-1;
	unsigned count=0,i;
	while(at<argc){
		if(!strcmp(argv[at],"-?")||!strcmp(argv[at],"--help")){
			hammer_usage();return 0;
		}
		if(!strcmp(argv[at],"-n")&&at+1<argc){chip=argv[at+1];at+=2;continue;}
		if(!strcmp(argv[at],"-o")&&at+1<argc&&count<GPIO_V2_LINES_MAX){
			lines[count++]=argv[at+1];at+=2;continue;
		}
		if(!strcmp(argv[at],"-c")&&at+1<argc&&
		   ktool_parse_u64(argv[at+1],&loops,10)){at+=2;continue;}
		hammer_usage();return 1;
	}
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
	puts("Usage: gpio-event-mon -n CHIP -o OFFSET [-o OFFSET]... [OPTIONS]\n"
	     "  -r rising edges  -f falling edges  -b USEC debounce  -c COUNT\n"
	     "  -w wall clock    -t hardware timestamp");
}

int gpio_event_mon_main(int argc,char**argv){
	char*args[2*GPIO_V2_LINES_MAX+20],countbuf[32],debounce[32];
	char*lines[GPIO_V2_LINES_MAX];
	const char*chip=NULL;
	uint64_t count=0,debounce_us=0;
	bool rising=false,falling=false,wall=false,hte=false;
	unsigned nlines=0,n=1,i;
	int at=1;
	args[0]="gpiomon";
	while(at<argc){
		if(!strcmp(argv[at],"-?")||!strcmp(argv[at],"--help")){event_usage();return 0;}
		if(!strcmp(argv[at],"-n")&&at+1<argc){chip=argv[at+1];at+=2;continue;}
		if(!strcmp(argv[at],"-o")&&at+1<argc&&nlines<GPIO_V2_LINES_MAX){
			lines[nlines++]=argv[at+1];at+=2;continue;
		}
		if(!strcmp(argv[at],"-r")){rising=true;at++;continue;}
		if(!strcmp(argv[at],"-f")){falling=true;at++;continue;}
		if(!strcmp(argv[at],"-w")){wall=true;at++;continue;}
		if(!strcmp(argv[at],"-t")){hte=true;at++;continue;}
		if(!strcmp(argv[at],"-d")||!strcmp(argv[at],"-s")){
			ktool_error("%s is invalid for GPIO event input lines",argv[at]);return 1;
		}
		if(!strcmp(argv[at],"-b")&&at+1<argc&&
		   ktool_parse_u64(argv[at+1],&debounce_us,10)){at+=2;continue;}
		if(!strcmp(argv[at],"-c")&&at+1<argc&&
		   ktool_parse_u64(argv[at+1],&count,10)){at+=2;continue;}
		event_usage();return 1;
	}
	if(!chip||!nlines){event_usage();return 1;}
	args[n++]="-c",args[n++]=(char*)chip;
	args[n++]="-e",args[n++]=rising&&!falling?"rising":falling&&!rising?"falling":"both";
	if(count){snprintf(countbuf,sizeof(countbuf),"%llu",(unsigned long long)count);
		args[n++]="-n",args[n++]=countbuf;}
	if(debounce_us){snprintf(debounce,sizeof(debounce),"%lluus",
		(unsigned long long)debounce_us);args[n++]="-p",args[n++]=debounce;}
	if(wall)args[n++]="-E",args[n++]="realtime";
	if(hte)args[n++]="-E",args[n++]="hte";
	for(i=0;i<nlines;i++)args[n++]=lines[i];
	args[n]=NULL;
	return gpiomon_main((int)n,args);
}

static void watch_usage(void){puts("Usage: gpio-watch <gpiochip> <line0> <line1> ...");}

int gpio_watch_main(int argc,char**argv){
	char*args[GPIO_V2_LINES_MAX+4];
	int i;
	if(argc<3){watch_usage();return argc==2&&!strcmp(argv[1],"--help")?0:1;}
	if(argc-2>GPIO_V2_LINES_MAX)return 1;
	args[0]="gpionotify",args[1]="-c",args[2]=argv[1];
	for(i=2;i<argc;i++)args[i+1]=argv[i];
	args[argc+1]=NULL;
	return gpionotify_main(argc+1,args);
}
