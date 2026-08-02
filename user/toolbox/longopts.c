/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct long_option{
	const char*applet;
	const char*name;
	const char*short_name;
	bool argument;
}long_option;

#define FLAG(app,name,short_name) {app,name,short_name,false}
#define VALUE(app,name,short_name) {app,name,short_name,true}

static const long_option options[]={
	VALUE("base64","wrap","-w"),
	FLAG("base64","decode","-d"),
	FLAG("base64","ignore-garbage","-i"),
	FLAG("basename","multiple","-a"),
	VALUE("basename","suffix","-s"),
	FLAG("basename","zero","-z"),
	FLAG("cat","number-nonblank","-b"),
	FLAG("cat","number","-n"),
	FLAG("cat","show-all","-A"),
	FLAG("cat","show-ends","-E"),
	FLAG("cat","show-nonprinting","-v"),
	FLAG("cat","show-tabs","-T"),
	FLAG("cat","squeeze-blank","-s"),
	FLAG("cmp","quiet","-s"),
	FLAG("cmp","silent","-s"),
	FLAG("cmp","verbose","-l"),
	FLAG("cmp","print-bytes","-b"),
	VALUE("cmp","bytes","-n"),
	VALUE("cmp","ignore-initial","-i"),
	FLAG("comm","suppress-column-1","-1"),
	FLAG("comm","suppress-column-2","-2"),
	FLAG("comm","suppress-column-3","-3"),
	FLAG("comm","check-order","-O"),
	FLAG("comm","nocheck-order","-N"),
	VALUE("comm","output-delimiter","-D"),
	FLAG("comm","total","-T"),
	FLAG("comm","zero-terminated","-z"),
	FLAG("cp","archive","-a"),
	FLAG("cp","force","-f"),
	FLAG("cp","recursive","-R"),
	VALUE("cut","bytes","-b"),
	VALUE("cut","characters","-c"),
	VALUE("cut","delimiter","-d"),
	VALUE("cut","fields","-f"),
	FLAG("cut","only-delimited","-s"),
	FLAG("cut","complement","-C"),
	VALUE("cut","output-delimiter","-O"),
	FLAG("cut","zero-terminated","-z"),
	FLAG("dirname","zero","-z"),
	FLAG("env","ignore-environment","-i"),
	FLAG("env","null","-0"),
	VALUE("env","argv0","-a"),
	VALUE("env","chdir","-C"),
	VALUE("env","unset","-u"),
	FLAG("fold","bytes","-b"),
	FLAG("fold","characters","-c"),
	FLAG("fold","spaces","-s"),
	VALUE("fold","width","-w"),
	VALUE("getty","issue-file","-f"),
	VALUE("getty","login-program","-l"),
	FLAG("getty","local-line","-L"),
	FLAG("getty","flow-control","-h"),
	FLAG("getty","no-prompt","-n"),
	FLAG("getty","noissue","-i"),
	FLAG("getty","wait-cr","-w"),
	FLAG("grep","basic-regexp","-G"),
	FLAG("grep","count","-c"),
	FLAG("grep","extended-regexp","-E"),
	VALUE("grep","regexp","-e"),
	FLAG("grep","fixed-strings","-F"),
	FLAG("grep","ignore-case","-i"),
	FLAG("grep","invert-match","-v"),
	FLAG("grep","line-number","-n"),
	FLAG("grep","no-filename","-h"),
	FLAG("grep","no-messages","-s"),
	FLAG("grep","quiet","-q"),
	FLAG("grep","silent","-q"),
	FLAG("grep","with-filename","-H"),
	VALUE("head","bytes","-c"),
	VALUE("head","lines","-n"),
	FLAG("head","quiet","-q"),
	FLAG("head","silent","-q"),
	FLAG("head","verbose","-v"),
	FLAG("head","zero-terminated","-z"),
	VALUE("kill","list","-l"),
	VALUE("kill","signal","-s"),
	FLAG("killall","list","-l"),
	FLAG("killall","ignore-case","-I"),
	FLAG("killall","interactive","-i"),
	FLAG("killall","process-group","-g"),
	FLAG("killall","quiet","-q"),
	VALUE("killall","signal","-s"),
	FLAG("killall","verbose","-v"),
	FLAG("ln","force","-f"),
	FLAG("ln","no-dereference","-n"),
	FLAG("ln","symbolic","-s"),
	FLAG("login","preserve-environment","-p"),
	FLAG("mkdir","parents","-p"),
	VALUE("mkdir","mode","-m"),
	FLAG("mkdir","verbose","-v"),
	FLAG("mktemp","directory","-d"),
	FLAG("mktemp","dry-run","-u"),
	FLAG("mktemp","quiet","-q"),
	VALUE("mktemp","suffix","-S"),
	VALUE("mknod","mode","-m"),
	FLAG("mv","force","-f"),
	VALUE("nl","body-numbering","-b"),
	VALUE("nl","line-increment","-i"),
	VALUE("nl","number-separator","-s"),
	VALUE("nl","number-width","-w"),
	VALUE("nl","starting-line-number","-v"),
	VALUE("paste","delimiters","-d"),
	FLAG("paste","serial","-s"),
	FLAG("paste","zero-terminated","-z"),
	FLAG("pidof","single-shot","-s"),
	FLAG("pidof","quiet","-q"),
	VALUE("pidof","omit-pid","-o"),
	VALUE("pidof","separator","-S"),
	FLAG("printenv","null","-0"),
	FLAG("ps","full","-f"),
	FLAG("ps","wide","-w"),
	FLAG("pstree","show-pids","-p"),
	FLAG("pstree","show-pgids","-g"),
	FLAG("pstree","show-parents","-s"),
	FLAG("pwd","logical","-L"),
	FLAG("pwd","physical","-P"),
	FLAG("readlink","no-newline","-n"),
	FLAG("readlink","canonicalize","-f"),
	FLAG("readlink","canonicalize-existing","-e"),
	FLAG("readlink","canonicalize-missing","-m"),
	FLAG("readlink","quiet","-q"),
	FLAG("readlink","silent","-s"),
	FLAG("readlink","verbose","-v"),
	FLAG("readlink","zero","-z"),
	FLAG("rev","zero","-0"),
	FLAG("rm","force","-f"),
	FLAG("rm","recursive","-r"),
	FLAG("rmdir","parents","-p"),
	FLAG("rmdir","ignore-fail-on-non-empty","-I"),
	FLAG("rmdir","verbose","-v"),
	VALUE("seq","format","-f"),
	VALUE("seq","separator","-s"),
	FLAG("seq","equal-width","-w"),
	FLAG("setsid","ctty","-c"),
	FLAG("setsid","fork","-f"),
	FLAG("setsid","wait","-w"),
	FLAG("sort","check","-c"),
	FLAG("sort","dictionary-order","-d"),
	FLAG("sort","general-numeric-sort","-g"),
	FLAG("sort","human-numeric-sort","-h"),
	FLAG("sort","ignore-case","-f"),
	FLAG("sort","ignore-leading-blanks","-b"),
	FLAG("sort","ignore-nonprinting","-i"),
	VALUE("sort","key","-k"),
	FLAG("sort","month-sort","-M"),
	FLAG("sort","numeric-sort","-n"),
	VALUE("sort","output","-o"),
	FLAG("sort","reverse","-r"),
	FLAG("sort","stable","-s"),
	VALUE("sort","field-separator","-t"),
	FLAG("sort","unique","-u"),
	FLAG("sort","version-sort","-V"),
	FLAG("sort","zero-terminated","-z"),
	VALUE("stat","format","-c"),
	FLAG("stat","dereference","-L"),
	FLAG("strings","all","-a"),
	VALUE("strings","bytes","-n"),
	FLAG("strings","include-all-whitespace","-w"),
	VALUE("strings","output-separator","-s"),
	VALUE("strings","radix","-t"),
	FLAG("strings","print-file-name","-f"),
	FLAG("tac","before","-b"),
	VALUE("tac","separator","-s"),
	VALUE("tail","bytes","-c"),
	VALUE("tail","lines","-n"),
	FLAG("tail","quiet","-q"),
	FLAG("tail","silent","-q"),
	FLAG("tail","verbose","-v"),
	FLAG("tail","zero-terminated","-z"),
	FLAG("tee","append","-a"),
	FLAG("tee","ignore-interrupts","-i"),
	FLAG("touch","no-create","-c"),
	VALUE("timeout","kill-after","-k"),
	FLAG("timeout","foreground","-f"),
	FLAG("timeout","preserve-status","-p"),
	VALUE("timeout","signal","-s"),
	FLAG("timeout","verbose","-v"),
	FLAG("tr","complement","-c"),
	FLAG("tr","delete","-d"),
	FLAG("tr","squeeze-repeats","-s"),
	FLAG("tr","truncate-set1","-t"),
	FLAG("truncate","no-create","-c"),
	FLAG("truncate","io-blocks","-o"),
	VALUE("truncate","reference","-r"),
	VALUE("truncate","size","-s"),
	FLAG("uname","all","-a"),
	FLAG("uname","kernel-name","-s"),
	FLAG("uname","kernel-release","-r"),
	FLAG("uname","kernel-version","-v"),
	FLAG("uname","machine","-m"),
	FLAG("uname","nodename","-n"),
	FLAG("uname","processor","-p"),
	FLAG("uname","hardware-platform","-i"),
	FLAG("uname","operating-system","-o"),
	VALUE("uniq","check-chars","-w"),
	FLAG("uniq","count","-c"),
	FLAG("uniq","ignore-case","-i"),
	FLAG("uniq","repeated","-d"),
	VALUE("uniq","skip-chars","-s"),
	VALUE("uniq","skip-fields","-f"),
	FLAG("uniq","unique","-u"),
	FLAG("uniq","zero-terminated","-z"),
	FLAG("wc","bytes","-c"),
	FLAG("wc","chars","-m"),
	FLAG("wc","lines","-l"),
	FLAG("wc","max-line-length","-L"),
	FLAG("wc","words","-w"),
	FLAG("which","all","-a"),
};

static const long_option*find_option(
	const char*applet,const char*name,size_t length
){
	size_t i;
	for(i=0;i<ARRAY_SIZE(options);i++)
		if(!strcmp(options[i].applet,applet)&&
		   strlen(options[i].name)==length&&
		   !memcmp(options[i].name,name,length))return &options[i];
	return NULL;
}

static bool mktemp_tmpdir(
	const char*applet,const char*name,size_t length,const char*value,
	char**expanded,int*count
){
	if(strcmp(applet,"mktemp")||length!=6||memcmp(name,"tmpdir",6))return false;
	expanded[(*count)++]=(char*)(value?"-p":"-P");
	if(value)expanded[(*count)++]=(char*)value;
	return true;
}

int expand_long_options(
	const char*applet,int argc,char**argv,int*out_argc,char***out_argv
){
	char**expanded;
	int i,count=1;
	bool parsing=true,changed=false;
	if(!(expanded=calloc((size_t)argc*2+1,sizeof(*expanded))))return -1;
	expanded[0]=argv[0];
	for(i=1;i<argc;i++){
		const char*arg=argv[i],*name,*equal,*value=NULL;
		const long_option*option;
		size_t length;
		if(!parsing||arg[0]!='-'||!arg[1]){
			expanded[count++]=argv[i];
			continue;
		}
		if(option_end(arg)){
			parsing=false;
			expanded[count++]=argv[i];
			continue;
		}
		if(arg[1]!='-'){
			expanded[count++]=argv[i];
			continue;
		}
		name=arg+2;
		equal=strchr(name,'=');
		length=equal?(size_t)(equal-name):strlen(name);
		if(equal)value=equal+1;
		if(mktemp_tmpdir(applet,name,length,value,expanded,&count)){
			changed=true;
			continue;
		}
		option=find_option(applet,name,length);
		if(!option||(!option->argument&&equal)){
			expanded[count++]=argv[i];
			continue;
		}
		expanded[count++]=(char*)option->short_name;
		if(value)expanded[count++]=(char*)value;
		else if(option->argument&&i+1<argc)expanded[count++]=argv[++i];
		changed=true;
	}
	expanded[count]=NULL;
	if(!changed){free(expanded);expanded=NULL;count=argc;}
	*out_argc=count;
	*out_argv=expanded;
	return 0;
}
