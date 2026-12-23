/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"log-viewer-private.h"
#include<errno.h>
#include<getopt.h>
#include<stdlib.h>

static int log_viewer_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

int log_viewer_parse_options(
	int argc,char**argv,unsigned*output,bool*once,const char**path
){
	enum{LOG_VIEWER_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,LOG_VIEWER_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	getopt_reset();
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(log_viewer_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,output)<0)return -1;
		break;
	case LOG_VIEWER_OPT_ONCE:*once=true;break;
	case 'h':return 1;
	default:return -1;
	}
	if(argc-optind>1)return -1;
	*path=optind<argc?argv[optind]:NULL;
	return 0;
}
