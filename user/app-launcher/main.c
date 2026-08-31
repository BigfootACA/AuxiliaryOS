/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-launcher.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<sys/window.h>

static void open_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... FILE\n"
		"Open FILE with its associated application.\n\n"
		"Directories open in file-manager, executable files run directly, and\n"
		"supported text and image files open in their graphical applications.\n\n"
		"  -d, --display=INDEX  pass /dev/windowINDEX to graphical handlers\n"
		"  -h, --help           display this help and exit\n\n"
		"Options may appear before or after FILE. Use -- before a FILE beginning with -.\n",
		name
	);
}

static int open_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int open_parse_options(
	int argc,char**argv,gui_app_launcher_options*options,const char**path
){
	static const struct option long_options[]={
		{"display",required_argument,NULL,'d'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	*options=(gui_app_launcher_options){0};
	while((option=getopt_long(argc,argv,"d:h",long_options,NULL))!=-1)switch(option){
	case 'd':
		if(open_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&options->display)<0)return -1;
		options->pass_display=true;
		break;
	case 'h':open_usage(argv[0]);return 1;
	default:return -1;
	}
	if(argc-optind!=1)return -1;
	*path=argv[optind];
	return 0;
}

int main(int argc,char**argv){
	gui_app_launcher_options options;
	const char*path=NULL;
	int parsed=open_parse_options(argc,argv,&options,&path);
	if(parsed>0)return 0;
	if(parsed<0){open_usage(argv[0]);return 2;}
	if(gui_app_launcher_open(path,&options)<0){perror("open");return 1;}
	return 0;
}
