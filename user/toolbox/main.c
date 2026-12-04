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
	{"base32",base32_main},
	{"base64",base64_main},
	{"basename",basename_main},
	{"bits",bits_main},
	{"bugreport",bugreport_main},
	{"cal",cal_main},
	{"cat",cat_main},
	{"chgrp",chgrp_main},
	{"chmod",chmod_main},
	{"chown",chown_main},
	{"cksum",cksum_main},
	{"clear",clear_main},
	{"colrm",colrm_main},
	{"column",column_main},
	{"cmp",cmp_main},
	{"comm",comm_main},
	{"cp",cp_main},
	{"crc32",crc32_main},
	{"cut",cut_main},
	{"date",date_main},
	{"df",df_main},
	{"dd",dd_main},
	{"dir",dir_main},
	{"dirname",dirname_main},
	{"dmesg",dmesg_main},
	{"dropbox",dropbox_main},
	{"du",du_main},
	{"echo",echo_main},
	{"env",env_main},
	{"expand",expand_main},
	{"false",false_main},
	{"factor",factor_main},
	{"fio",fio_main},
	{"fold",fold_main},
	{"free",free_main},
	{"getfacl",getfacl_main},
	{"getopt",getopt_main},
	{"getty",getty_main},
	{"grep",grep_main},
	{"groups",groups_main},
	{"halt",power_main},
	{"head",head_main},
	{"hostid",hostid_main},
	{"hostname",hostname_main},
	{"hwclock",hwclock_main},
	{"id",id_main},
	{"join",join_main},
	{"kill",kill_main},
	{"killall",killall_main},
	{"ln",ln_main},
	{"login",login_main},
	{"logname",logname_main},
	{"logger",logger_main},
	{"less",less_main},
	{"look",look_main},
	{"ls",ls_main},
	{"lscpu",lscpu_main},
	{"mcookie",mcookie_main},
	{"mkdir",mkdir_main},
	{"mktemp",mktemp_main},
	{"mknod",mknod_main},
	{"more",more_main},
	{"mount",mount_main},
	{"mountpoint",mountpoint_main},
	{"mv",mv_main},
	{"namei",namei_main},
	{"nl",nl_main},
	{"nohup",nohup_main},
	{"nologin",nologin_main},
	{"nproc",nproc_main},
	{"paste",paste_main},
	{"pathchk",pathchk_main},
	{"pgrep",pgrep_main},
	{"pidof",pidof_main},
	{"pkill",pkill_main},
	{"poweroff",power_main},
	{"printf",printf_main},
	{"printenv",printenv_main},
	{"prtstat",prtstat_main},
	{"ps",ps_main},
	{"pstree",pstree_main},
	{"pwd",pwd_main},
	{"readlink",readlink_main},
	{"realpath",realpath_main},
	{"reboot",power_main},
	{"rename",rename_main},
	{"rev",rev_main},
	{"rm",rm_main},
	{"rmdir",rmdir_main},
	{"seq",seq_main},
	{"secaudit",secaudit_main},
	{"setfacl",setfacl_main},
	{"setsid",setsid_main},
	{"sh",sh_main},
	{"shutdown",shutdown_main},
	{"sleep",sleep_main},
	{"sort",sort_main},
	{"split",split_main},
	{"stat",stat_main},
	{"strings",strings_main},
	{"sum",sum_main},
	{"sync",sync_main},
	{"tac",tac_main},
	{"tail",tail_main},
	{"tee",tee_main},
	{"test",test_main},
	{"[",test_main},
	{"touch",touch_main},
	{"tr",tr_main},
	{"truncate",truncate_main},
	{"tsort",tsort_main},
	{"timeout",timeout_main},
	{"true",true_main},
	{"tty",tty_main},
	{"umount",umount_main},
	{"uname",uname_main},
	{"unexpand",unexpand_main},
	{"uniq",uniq_main},
	{"unlink",unlink_main},
	{"uptime",uptime_main},
	{"usleep",usleep_main},
	{"uuidgen",uuidgen_main},
	{"uuidparse",uuidparse_main},
	{"vdir",vdir_main},
	{"waitpid",waitpid_main},
	{"wc",wc_main},
	{"whereis",whereis_main},
	{"which",which_main},
	{"whoami",whoami_main},
	{"yes",yes_main},
};

static int list_applets(void){
	size_t i;
	for(i=0;i<ARRAY_SIZE(applets);i++){
		const char*separator=i+1==ARRAY_SIZE(applets)?"\n":" ";
		if(full_write(1,applets[i].name,strlen(applets[i].name))<0||
		   full_write(1,separator,1)<0)return -1;
	}
	return 0;
}

static const applet*find_applet(const char*name){
	for(size_t i=0;i<ARRAY_SIZE(applets);i++)
		if(!strcmp(name,applets[i].name))return &applets[i];
	return NULL;
}

static int usage(void){
	static const char text[]=
		"Usage: toolbox APPLET [ARGUMENT...]\n"
		"       toolbox --help [APPLET]\n"
		"       toolbox --list\n\n"
		"Available applets:\n";
	if(full_write(1,text,sizeof(text)-1)<0)return -1;
	return list_applets();
}

static bool help_requested(int argc,char**argv){
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--"))break;
		if(!strcmp(argv[i],"--help"))return true;
	}
	return false;
}

static bool version_requested(int argc,char**argv){
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--"))break;
		if(!strcmp(argv[i],"--version"))return true;
	}
	return false;
}

static bool owns_argument_boundary(const char*name){
	return !strcmp(name,"[")||!strcmp(name,"base32")||!strcmp(name,"bits")||
		!strcmp(name,"bugreport")||
		!strcmp(name,"cal")||!strcmp(name,"cksum")||!strcmp(name,"colrm")||
		!strcmp(name,"column")||!strcmp(name,"cp")||!strcmp(name,"date")||
		!strcmp(name,"dmesg")||!strcmp(name,"dropbox")||!strcmp(name,"echo")||
		!strcmp(name,"false")||
		!strcmp(name,"dd")||!strcmp(name,"dir")||!strcmp(name,"du")||
		!strcmp(name,"expand")||!strcmp(name,"factor")||!strcmp(name,"fio")||
		!strcmp(name,"free")||!strcmp(name,"getopt")||!strcmp(name,"groups")||
		!strcmp(name,"halt")||!strcmp(name,"hostid")||!strcmp(name,"id")||!strcmp(name,"join")||
		!strcmp(name,"env")||!strcmp(name,"grep")||!strcmp(name,"kill")||
		!strcmp(name,"df")||!strcmp(name,"mount")||!strcmp(name,"mountpoint")||
		!strcmp(name,"logname")||!strcmp(name,"logger")||!strcmp(name,"look")||
		!strcmp(name,"lscpu")||!strcmp(name,"mcookie")||
		!strcmp(name,"namei")||!strcmp(name,"nohup")||!strcmp(name,"nologin")||
		!strcmp(name,"nproc")||!strcmp(name,"pathchk")||!strcmp(name,"pgrep")||
		!strcmp(name,"pkill")||!strcmp(name,"poweroff")||!strcmp(name,"prtstat")||
		!strcmp(name,"ln")||!strcmp(name,"mv")||!strcmp(name,"nl")||!strcmp(name,"printf")||
		!strcmp(name,"realpath")||!strcmp(name,"reboot")||!strcmp(name,"rename")||
		!strcmp(name,"sh")||!strcmp(name,"setsid")||!strcmp(name,"shutdown")||
		!strcmp(name,"pwd")||!strcmp(name,"ls")||!strcmp(name,"split")||
		!strcmp(name,"sort")||!strcmp(name,"stat")||!strcmp(name,"sum")||!strcmp(name,"tsort")||
		!strcmp(name,"sync")||!strcmp(name,"test")||
		!strcmp(name,"timeout")||!strcmp(name,"umount")||!strcmp(name,"wc")||
		!strcmp(name,"true")||!strcmp(name,"tty")||!strcmp(name,"unexpand")||!strcmp(name,"uuidgen")||
		!strcmp(name,"uuidparse")||!strcmp(name,"vdir")||!strcmp(name,"waitpid")||
		!strcmp(name,"whereis")||!strcmp(name,"whoami")||!strcmp(name,"yes");
}

static int dispatch(const char*name,int argc,char**argv){
	const applet*selected=find_applet(name);
	char**expanded=NULL;
	int expanded_argc,status;
	if(!selected){error_msg("unknown applet '%s'",name);return 127;}
	applet_name=selected->name;
	if(owns_argument_boundary(name))return selected->fn(argc,argv);
	if(version_requested(argc,argv)){
		if(toolbox_print_version(selected->name)==0)return 0;
		perror_msg("standard output");return 1;
	}
	if(help_requested(argc,argv)){
		if(toolbox_print_help(selected->name)==0)return 0;
		if(errno==ENOENT)error_msg("no help entry for '%s'",selected->name);
		else perror_msg("standard output");
		return 1;
	}
	if(expand_long_options(name,argc,argv,&expanded_argc,&expanded)<0){
		perror_msg(NULL);return 1;
	}
	status=selected->fn(expanded_argc,expanded?:argv);
	free(expanded);
	return status;
}

int main(int argc,char**argv){
	const char*name=base_name(argv[0]);
	/* login starts the shell as -sh; sh still wants that argv[0] */
	if(name[0]=='-'&&find_applet(name+1))name++;
	if(!strcmp(name,"toolbox")){
		if(argc==2&&!strcmp(argv[1],"--list")){
			if(list_applets()<0){perror_msg("standard output");return 1;}
			return 0;
		}
		if(argc==2&&(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h"))){
			if(usage()<0){perror_msg("standard output");return 1;}
			return 0;
		}
		if(argc==3&&!strcmp(argv[1],"--help")){
			char*help_argv[]={(char*)argv[2],(char*)"--help",NULL};
			return dispatch(argv[2],2,help_argv);
		}
		if(argc<2){
			(void)usage();
			return 1;
		}
		name=argv[1];
		argv++;
		argc--;
	}
	return dispatch(name,argc,argv);
}
