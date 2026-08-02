/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

static const toolbox_help*find_help(const char*name){
	const toolbox_help*const groups[]={
		toolbox_help_a,toolbox_help_b,toolbox_help_c,
	};
	for(size_t group=0;group<ARRAY_SIZE(groups);group++)
		for(const toolbox_help*help=groups[group];help->name;help++)
			if(!strcmp(name,help->name))return help;
	return NULL;
}

int toolbox_print_help(const char*name){
	const toolbox_help*help=find_help(name);
	if(!help)return -1;
	printf("Usage: %s%s%s\n\n%s\n\nOptions:\n",
		help->name,*help->usage?" ":"",help->usage,help->summary);
	if(help->options)put(help->options);
	puts("      --help                 display this help and exit");
	if(help->notes)printf("\n%s\n",help->notes);
	return 0;
}
