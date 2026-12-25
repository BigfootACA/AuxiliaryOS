/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The command line of a delegated component. The manager picks the program
 * and the display; desktop-session, which is less trusted, adds only the
 * options its role lists, each value checked before anything is forked.
 */

#include"delegated-args.h"
#include<errno.h>
#include<gui/wm-protocol.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

/* Longest value that a component parses for itself. */
#define DELEGATED_WORD_MAX 64U

enum delegated_value{
	DELEGATED_NONE,
	DELEGATED_WORD,
	DELEGATED_PATH,
	DELEGATED_INPUT,
	DELEGATED_INPUT_DISPLAY,
	DELEGATED_SESSION_PID,
	DELEGATED_OWN_WM,
	DELEGATED_ANY_WM,
};

typedef struct delegated_option{
	const char*name;
	enum delegated_value value;
}delegated_option;

static const delegated_option wm_options[]={
	{"--path",DELEGATED_OWN_WM},
	{"--session-pid",DELEGATED_SESSION_PID},
	{"--mode",DELEGATED_WORD},
	{"--watch-shape",DELEGATED_WORD},
	{"--watch-input",DELEGATED_WORD},
	{"--nav",DELEGATED_WORD},
	{"--dpi",DELEGATED_WORD},
	{"--cutout",DELEGATED_WORD},
	{"--hinge",DELEGATED_WORD},
	{"--hinge-gap",DELEGATED_WORD},
	{"--kiosk-armed",DELEGATED_NONE},
	{0}
};

static const delegated_option shell_options[]={
	{"--wm",DELEGATED_OWN_WM},
	{"--kiosk",DELEGATED_PATH},
	{"--session-pid",DELEGATED_SESSION_PID},
	{"--input",DELEGATED_INPUT},
	{"--input-display",DELEGATED_INPUT_DISPLAY},
	{"--touchpad-wm",DELEGATED_ANY_WM},
	{"--mode",DELEGATED_WORD},
	{"--watch-shape",DELEGATED_WORD},
	{"--watch-input",DELEGATED_WORD},
	{"--theme",DELEGATED_WORD},
	{"--nav",DELEGATED_WORD},
	{"--dpi",DELEGATED_WORD},
	{"--cutout",DELEGATED_WORD},
	{"--once",DELEGATED_NONE},
#ifdef CONFIG_SELFTEST
	{"--exercise-handheld",DELEGATED_NONE},
	{"--exercise-launcher",DELEGATED_NONE},
#endif
	{0}
};

static const delegated_option bootmenu_options[]={
	{"--default",DELEGATED_WORD},
	{"--timeout",DELEGATED_WORD},
	{0}
};

static const delegated_option assistive_options[]={
	{"--print",DELEGATED_NONE},
	{0}
};

static const struct{
	const char*role;
	const delegated_option*options;
}delegated_tables[]={
	{"wm",wm_options},
	{"shell",shell_options},
	{"bootmenu",bootmenu_options},
	{"assistive",assistive_options},
};

static const delegated_option*delegated_option_find(const char*role,const char*name){
	for(size_t i=0;i<sizeof(delegated_tables)/sizeof(*delegated_tables);i++){
		if(strcmp(delegated_tables[i].role,role))continue;
		for(const delegated_option*option=delegated_tables[i].options;option->name;option++)
			if(!strcmp(option->name,name))return option;
	}
	return NULL;
}

static bool delegated_number(const char*text){
	size_t length=strlen(text);
	return length&&length<=10U&&strspn(text,"0123456789")==length;
}

static bool delegated_word(const char*text){
	size_t length=strlen(text);
	if(!length||length>=DELEGATED_WORD_MAX||!strncmp(text,"--",2))return false;
	for(size_t i=0;i<length;i++)if(text[i]<=' '||text[i]>'~')return false;
	return true;
}

/* Absolute, and never climbing back up. */
static bool delegated_path(const char*text){
	if(text[0]!='/')return false;
	for(const char*part=text;part;part=strchr(part+1,'/'))
		if(!strncmp(part,"/..",3)&&(!part[3]||part[3]=='/'))return false;
	return true;
}

static bool delegated_value_valid(
	enum delegated_value kind,const char*text,const char*display,pid_t session_pid
){
	const char*colon,*index;
	char number[24];
	switch(kind){
		case DELEGATED_WORD:return delegated_word(text);
		case DELEGATED_PATH:
		case DELEGATED_INPUT:return delegated_path(text);
		case DELEGATED_INPUT_DISPLAY:
			colon=strchr(text,':');
			if(!colon||colon==text||strspn(text,"0123456789")!=(size_t)(colon-text))return false;
			return delegated_path(colon+1);
		case DELEGATED_SESSION_PID:
			snprintf(number,sizeof(number),"%d",(int)session_pid);
			return session_pid>0&&!strcmp(text,number);
		case DELEGATED_OWN_WM:
		case DELEGATED_ANY_WM:
			if(strncmp(text,WM_BUS_PREFIX,strlen(WM_BUS_PREFIX)))return false;
			index=text+strlen(WM_BUS_PREFIX);
			return delegated_number(index)&&(kind==DELEGATED_ANY_WM||!strcmp(index,display));
		default:return false;
	}
}

void delegated_argv_free(char**argv){
	for(size_t i=0;argv&&argv[i];i++)free(argv[i]);
	free(argv);
}

int delegated_argv_build(
	const char*role,const char*path,const char*display,ipcbus_view args,pid_t session_pid,char***out
){
	const delegated_option*pending=NULL;
	size_t count=0,n=0,length;
	char**argv;
	int error=ENOMEM;
	*out=NULL;
	if(args.at){
		if(ipcbus_view_type(args)!=IPCBUS_TYPE_ARRAY)return EINVAL;
		count=ipcbus_view_count(args);
		if(count>DELEGATED_ARGS_MAX)return E2BIG;
	}
	/* The program, --startup, --display and its value, and the end. */
	if(!(argv=calloc(count+5U,sizeof(*argv))))return ENOMEM;
	#define ADD_ARG(value) do{ \
		if(!(argv[n]=strdup(value)))goto fail; \
		n++; \
	}while(0)
	ADD_ARG(path);
	if(!strcmp(role,"bootmenu"))ADD_ARG("--startup");
	if(strcmp(role,"imaged")){
		ADD_ARG("--display");
		ADD_ARG(display);
	}
	for(size_t i=0;i<count;i++){
		const char*text=ipcbus_view_string(ipcbus_view_at(args,i),&length);
		error=EINVAL;
		if(!text||memchr(text,0,length))goto fail;
		if(length>=DELEGATED_ARG_MAX){error=E2BIG;goto fail;}
		if(pending){
			if(!delegated_value_valid(pending->value,text,display,session_pid))goto fail;
			pending=NULL;
		}else{
			const delegated_option*option=delegated_option_find(role,text);
			if(!option)goto fail;
			if(option->value!=DELEGATED_NONE)pending=option;
		}
		error=ENOMEM;
		ADD_ARG(text);
	}
	#undef ADD_ARG
	error=EINVAL;
	if(pending)goto fail;
	*out=argv;
	return 0;
fail:
	delegated_argv_free(argv);
	return error;
}
