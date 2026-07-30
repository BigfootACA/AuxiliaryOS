/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * toolbox: POSIX-oriented command applets in one static executable.
 */

#include"toolbox.h"

const char*applet_name="toolbox";

static const applet applets[]={
	{"basename",basename_main},
	{"cat",cat_main},
	{"clear",clear_main},
	{"cp",cp_main},
	{"dirname",dirname_main},
	{"echo",echo_main},
	{"env",env_main},
	{"false",false_main},
	{"getty",getty_main},
	{"grep",grep_main},
	{"head",head_main},
	{"kill",kill_main},
	{"ln",ln_main},
	{"login",login_main},
	{"ls",ls_main},
	{"mkdir",mkdir_main},
	{"mv",mv_main},
	{"printf",printf_main},
	{"ps",ps_main},
	{"pwd",pwd_main},
	{"readlink",readlink_main},
	{"rm",rm_main},
	{"rmdir",rmdir_main},
	{"seq",seq_main},
	{"sleep",sleep_main},
	{"stat",stat_main},
	{"tail",tail_main},
	{"test",test_main},
	{"[",test_main},
	{"touch",touch_main},
	{"true",true_main},
	{"uname",uname_main},
	{"wc",wc_main},
};

static void list_applets(void){
	size_t i;
	for(i=0;i<ARRAY_SIZE(applets);i++){
		put(applets[i].name);
		put(i+1==ARRAY_SIZE(applets)?"\n":" ");
	}
}

int main(int argc,char**argv){
	const char*name=base_name(argv[0]);
	size_t i;
	if(!strcmp(name,"toolbox")){
		if(argc==2&&!strcmp(argv[1],"--list")){
			list_applets();
			return 0;
		}
		if(argc<2){
			error_msg("missing applet");
			return 1;
		}
		name=argv[1];
		argv++;
		argc--;
	}
	applet_name=name;
	for(i=0;i<ARRAY_SIZE(applets);i++)
		if(!strcmp(name,applets[i].name))return applets[i].fn(argc,argv);
	error_msg("unknown applet '%s'",name);
	return 127;
}
