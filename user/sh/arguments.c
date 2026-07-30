/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* argv construction and assignment handling. */
#include"sh.h"

static bool has_quote(const char*word){
	for(;*word;word++)if(*word=='\''||*word=='"'||*word=='\\')return true;
	return false;
}

static int add_arg(char***argv,size_t*argc,size_t*capacity,char*value){
	char**items=sh_grow_array(*argv,capacity,*argc+2,sizeof(*items));
	if(!items)return -1;
	*argv=items;
	items[(*argc)++]=value;
	items[*argc]=NULL;
	return 0;
}

static int add_positional(char***argv,size_t*argc,size_t*capacity){
	int i;
	for(i=0;i<sh_argc;i++)if(add_arg(
		argv,argc,capacity,strdup(sh_argv[i])
	)<0)return -1;
	return 0;
}

static int split_fields(
	char***argv,size_t*argc,size_t*capacity,char*expanded
){
	char*field;
	char*cursor=expanded;
	while((field=strsep(&cursor," \t\n")))if(*field)
		if(add_arg(argv,argc,capacity,strdup(field))<0)return -1;
	return 0;
}

char**sh_expand_argv(node*command,size_t*argc,size_t*assignments){
	char**argv=NULL;
	size_t i,capacity=0;
	*argc=0;
	*assignments=0;
	for(i=0;i<command->word_count;i++){
		char*raw=command->words[i];
		char*equals=strchr(raw,'=');
		char*expanded;
		if(i==*assignments&&equals&&sh_name_ok(raw,(size_t)(equals-raw)))
			(*assignments)++;
		if(i>=*assignments&&(
			!strcmp(raw,"$@")||!strcmp(raw,"\"$@\"")
		)){
			if(add_positional(&argv,argc,&capacity)<0)goto fail;
			continue;
		}
		expanded=sh_expand_word(raw);
		if(!has_quote(raw)&&i>=*assignments){
			if(split_fields(&argv,argc,&capacity,expanded)<0){
				free(expanded);
				goto fail;
			}
			free(expanded);
		}else if(add_arg(&argv,argc,&capacity,expanded)<0)goto fail;
	}
	if(!argv)argv=zalloc(sizeof(*argv));
	return argv;
	fail:
	sh_free_argv(argv);
	return NULL;
}

void sh_apply_assignments(char**argv,size_t count,bool exported){
	size_t i;
	for(i=0;i<count;i++){
		char*equals=strchr(argv[i],'=');
		if(!equals)continue;
		*equals=0;
		sh_set_var(argv[i],equals+1,exported);
		*equals='=';
	}
}
