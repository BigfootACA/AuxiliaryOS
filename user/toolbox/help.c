/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

static const toolbox_help*find_help(const char*name){
	const toolbox_help*const groups[]={
		toolbox_help_a,toolbox_help_b,toolbox_help_c,toolbox_help_d,
		toolbox_help_e,toolbox_help_f,
		toolbox_help_g,
	};
	for(size_t group=0;group<ARRAY_SIZE(groups);group++)
		for(const toolbox_help*help=groups[group];help->name;help++)
			if(!strcmp(name,help->name))return help;
	return NULL;
}

int toolbox_print_help(const char*name){
	static const char help_option[]=
		"      --help                 display this help and exit\n";
	const toolbox_help*help=find_help(name);
	char*header;
	int length;
	if(!help){errno=ENOENT;return -1;}
	length=(int)asprintf(
		&header,"Usage: %s%s%s\n\n%s\n\nOptions:\n",
		help->name,*help->usage?" ":"",help->usage,help->summary
	);
	if(length<0)return -1;
	if(full_write(1,header,(size_t)length)<0){free(header);return -1;}
	free(header);
	if((help->options&&full_write(1,help->options,strlen(help->options))<0)||
	   full_write(1,help_option,sizeof(help_option)-1)<0)
		return -1;
	if(help->notes&&(full_write(1,"\n",1)<0||
	   full_write(1,help->notes,strlen(help->notes))<0||
	   full_write(1,"\n",1)<0))return -1;
	return 0;
}

int toolbox_print_version(const char*name){
	return printf("%s (AuxiliaryOS toolbox) 1.0\n",name)<0?-1:0;
}
