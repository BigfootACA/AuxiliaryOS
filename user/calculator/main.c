/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static calculator_app calculator_main_app;
static volatile int calculator_stopping;

static void calculator_signal(int signal_number){
	(void)signal_number;
	calculator_stopping=1;
}

static void calculator_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Open a graphical calculator.\n\n"
		"  -d, --display=INDEX  use /dev/windowINDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int calculator_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int calculator_parse_options(
	int argc,char**argv,calculator_config*config,bool*once
){
	enum{CALCULATOR_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,CALCULATOR_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(calculator_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&config->output)<0)return -1;
		break;
	case CALCULATOR_OPT_ONCE:*once=true;break;
	case 'h':calculator_usage(argv[0]);return 1;
	default:return -1;
	}
	return optind==argc?0:-1;
}

int main(int argc,char**argv){
	calculator_config config={0};
	bool once=false;
	int parsed,result=1,saved=0;
	parsed=calculator_parse_options(argc,argv,&config,&once);
	if(parsed>0)return 0;
	if(parsed<0){calculator_usage(argv[0]);return 2;}
	if(signal(SIGINT,calculator_signal)==SIG_ERR||signal(SIGTERM,calculator_signal)==SIG_ERR){
		fprintf(stderr,"calculator: signal: %s\n",strerror(errno));
		return 1;
	}
	if(calculator_app_init(&calculator_main_app,&config)<0||
		calculator_app_open(&calculator_main_app)<0){
		fprintf(stderr,"calculator: %s\n",strerror(errno));
		return 1;
	}
	if(once)result=0;
	else while(calculator_main_app.running){
		if(calculator_stopping){calculator_main_app.running=false;break;}
		parsed=calculator_app_step(&calculator_main_app,-1);
		if(parsed<0){saved=errno;break;}
		if(!parsed)break;
	}
	if(!once&&!saved)result=0;
	if(calculator_app_destroy(&calculator_main_app)<0&&!saved)saved=errno,result=1;
	if(saved)fprintf(stderr,"calculator: %s\n",strerror(saved));
	return result;
}
