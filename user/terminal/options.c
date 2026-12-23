/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<getopt.h>
#include<stdlib.h>

static int terminal_parse_unsigned(
	const char*text,unsigned long maximum,unsigned long*value
){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||*end||parsed>maximum){errno=ERANGE;return -1;}
	*value=parsed;
	return 0;
}

static int terminal_parse_geometry(
	const char*text,size_t*columns,size_t*rows
){
	char*end;
	unsigned long width,height;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	width=strtoul(text,&end,10);
	if(errno||end==text||(*end!='x'&&*end!='X')||!end[1]){errno=EINVAL;return -1;}
	text=end+1;
	errno=0;
	height=strtoul(text,&end,10);
	if(errno||*end||!width||!height||width>TERMINAL_MAX_COLUMNS||height>TERMINAL_MAX_ROWS){
		errno=ERANGE;
		return -1;
	}
	*columns=(size_t)width,*rows=(size_t)height;
	return 0;
}

int terminal_parse_options(
	int argc,char**argv,terminal_config*config
){
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"geometry",required_argument,NULL,'g'},
		{"scrollback",required_argument,NULL,'s'},
		{"serial",required_argument,NULL,1000},
		{"baud",required_argument,NULL,1001},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	getopt_reset();
	while((option=getopt_long(argc,argv,"d:g:s:h",options,NULL))!=-1){
		unsigned long value;
		switch(option){
		case 'd':
			if(terminal_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&value)<0)return -1;
			config->output=(unsigned)value;
			break;
		case 'g':
			if(terminal_parse_geometry(optarg,&config->columns,&config->rows)<0)return -1;
			break;
		case 's':
			if(terminal_parse_unsigned(optarg,TERMINAL_MAX_SCROLLBACK,&value)<0)return -1;
			config->scrollback_rows=(size_t)value;
			break;
		case 1000:config->serial_port=optarg;break;
		case 1001:
			if(terminal_parse_unsigned(optarg,UINT32_MAX,&value)<0||
			   !terminal_serial_baud_valid((unsigned)value))return -1;
			config->serial_speed=(unsigned)value;
			break;
		case 'h':return 1;
		default:return -1;
		}
	}
	if(optind<argc)config->command=argv[optind],config->arguments=argv+optind;
	if(config->serial_port&&(!terminal_serial_port_valid(config->serial_port)||
	   !terminal_serial_baud_valid(config->serial_speed))){
		errno=EINVAL;
		return -2;
	}
	return 0;
}
