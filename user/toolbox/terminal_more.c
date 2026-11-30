/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

int tty_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"quiet",no_argument,NULL,'s'},
		{"silent",no_argument,NULL,'s'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	static const char*const candidates[]={"/dev/tty","/dev/console"};
	bool silent=false;
	struct stat input,candidate;
	char path[32];
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"hsV",long_options,NULL))!=-1)switch(option){
		case 'h':return toolbox_print_help("tty")<0?1:0;
		case 'V':return toolbox_print_version("tty")<0?1:0;
		case 's':silent=true;break;default:return 2;
	}
	if(optind<argc){error_msg("unexpected argument '%s'",argv[optind]);return 2;}
	if(!isatty(STDIN_FILENO)||fstat(STDIN_FILENO,&input)<0){if(!silent)puts("not a tty");return 1;}
	for(unsigned i=0;i<ARRAY_SIZE(candidates);i++)if(stat(candidates[i],&candidate)==0&&
	   S_ISCHR(candidate.st_mode)&&candidate.st_rdev==input.st_rdev){
		if(!silent&&puts(candidates[i])<0)return 2;
		return 0;
	}
	for (unsigned int i = 0; i < 256; i++) {
		snprintf(path, sizeof(path), "/dev/pts/%u", i);
		if (stat(path, &candidate) == 0 && S_ISCHR(candidate.st_mode) &&
		    candidate.st_rdev == input.st_rdev) {
			if (!silent && puts(path) < 0)
				return 2;
			return 0;
		}
	}
	if(!silent)puts("not a tty");
	return 1;
}
