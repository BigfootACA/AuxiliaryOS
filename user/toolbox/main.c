/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * toolbox: POSIX-oriented command applets in one static executable.
 */

#include"toolbox.h"

const char*applet_name="toolbox";

static const applet applets[]={
	{"arch",arch_main},
	{"base64",base64_main},
	{"basename",basename_main},
	{"cat",cat_main},
	{"clear",clear_main},
	{"cmp",cmp_main},
	{"comm",comm_main},
	{"cp",cp_main},
	{"crc32",crc32_main},
	{"cut",cut_main},
	{"date",date_main},
	{"dirname",dirname_main},
	{"echo",echo_main},
	{"env",env_main},
	{"false",false_main},
	{"fold",fold_main},
	{"getty",getty_main},
	{"grep",grep_main},
	{"head",head_main},
	{"kill",kill_main},
	{"killall",killall_main},
	{"ln",ln_main},
	{"login",login_main},
	{"ls",ls_main},
	{"mkdir",mkdir_main},
	{"mktemp",mktemp_main},
	{"mknod",mknod_main},
	{"mv",mv_main},
	{"nl",nl_main},
	{"nohup",nohup_main},
	{"paste",paste_main},
	{"pidof",pidof_main},
	{"printf",printf_main},
	{"printenv",printenv_main},
	{"ps",ps_main},
	{"pstree",pstree_main},
	{"pwd",pwd_main},
	{"readlink",readlink_main},
	{"rev",rev_main},
	{"rm",rm_main},
	{"rmdir",rmdir_main},
	{"seq",seq_main},
	{"setsid",setsid_main},
	{"sleep",sleep_main},
	{"sort",sort_main},
	{"stat",stat_main},
	{"strings",strings_main},
	{"tac",tac_main},
	{"tail",tail_main},
	{"tee",tee_main},
	{"test",test_main},
	{"[",test_main},
	{"touch",touch_main},
	{"tr",tr_main},
	{"truncate",truncate_main},
	{"timeout",timeout_main},
	{"true",true_main},
	{"uname",uname_main},
	{"uniq",uniq_main},
	{"unlink",unlink_main},
	{"uptime",uptime_main},
	{"usleep",usleep_main},
	{"wc",wc_main},
	{"which",which_main},
	{"yes",yes_main},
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
	for(i=0;i<ARRAY_SIZE(applets);i++)if(!strcmp(name,applets[i].name)){
		char**expanded=NULL;
		int expanded_argc,status;
		if(expand_long_options(
			name,argc,argv,&expanded_argc,&expanded
		)<0){perror_msg(NULL);return 1;}
		status=applets[i].fn(expanded_argc,expanded?:argv);
		free(expanded);
		return status;
	}
	error_msg("unknown applet '%s'",name);
	return 127;
}
