/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"toolbox.h"
#include<ctype.h>
#include<cJSON.h>

typedef struct rule {
	struct rule*next;
	char text[];
} rule;

static const char*field(cJSON*object,const char*name)
{
	cJSON*item=cJSON_GetObjectItemCaseSensitive(object,name);
	return cJSON_IsString(item)?item->valuestring:NULL;
}

static bool identifier(const char*text,size_t length)
{
	if(!length||!(isalpha((unsigned char)*text)||*text=='_'))return false;
	for(size_t i=1;i<length;i++)
		if(!(isalnum((unsigned char)text[i])||text[i]=='_'))return false;
	return true;
}

static bool context_type(const char*context,char*type,size_t size)
{
	if(!context)return false;
	const char*start=strchr(context,':');
	if(start)start=strchr(start+1,':');
	if(!start)return false;
	start++;
	const char*end=strchr(start,':');
	if(!end||end==start||(size_t)(end-start)>=size||!identifier(start,end-start))return false;
	memcpy(type,start,end-start);type[end-start]=0;
	return true;
}

static int print_allow(cJSON *object, rule **seen, size_t *skipped)
{
	const char*type=field(object,"type"),*klass=field(object,"tclass"),*perms=field(object,"perms");
	char source[128],target[128],normalized[256],line[640];
	if (!type || strcmp(type, "AVC_DENIED"))
		return 0;
	if (!context_type(field(object, "scontext"), source, sizeof(source)) ||
		!context_type(field(object, "tcontext"), target, sizeof(target))) {
		(*skipped)++;
		return 0;
	}
	if (!klass || !identifier(klass, strlen(klass)) || !perms)
		return 0;
	size_t used=0;
	while(*perms){
		while(isspace((unsigned char)*perms))perms++;
		if(!*perms)break;
		const char*start=perms;
		while(*perms&&!isspace((unsigned char)*perms))perms++;
		size_t length=perms-start;
		if(!identifier(start,length)||used+length+2>sizeof(normalized))return 0;
		if(used)normalized[used++]=' ';
		memcpy(normalized+used,start,length);used+=length;
	}
	if(!used)return 0;
	normalized[used]=0;
	if(snprintf(line,sizeof(line),"allow %s %s:%s { %s };",source,target,klass,normalized)>=(int)sizeof(line))return 0;
	for(rule*entry=*seen;entry;entry=entry->next)if(!strcmp(entry->text,line))return 0;
	rule*entry=malloc(sizeof(*entry)+strlen(line)+1);
	if(!entry)return -1;
	strcpy(entry->text,line);entry->next=*seen;*seen=entry;
	return puts(line)<0?-1:0;
}

int secaudit_main(int argc,char**argv)
{
	const char*path="/data/log/security/events.jsonl",*type=NULL;
	bool allow=false;
	for(int i=1;i<argc;i++){
		if((!strcmp(argv[i],"-f")||!strcmp(argv[i],"--file"))&&i+1<argc)path=argv[++i];
		else if(!strcmp(argv[i],"--type")&&i+1<argc)type=argv[++i];
		else if(!strcmp(argv[i],"--allow"))allow=true;
		else if(!strcmp(argv[i],"--help")){puts("usage: secaudit [-f FILE] [--type TYPE] [--allow]");return 0;}
		else{error_msg("usage: secaudit [-f FILE] [--type TYPE] [--allow]");return 2;}
	}
	FILE*file=fopen(path,"r");
	if(!file){perror_msg(path);return 1;}
	char *line = NULL;
	size_t capacity = 0, skipped = 0;
	int result = 0;
	rule *seen = NULL;
	while(getline(&line,&capacity,file)>=0){
		cJSON*object=cJSON_Parse(line);
		const char*current=object?field(object,"type"):NULL;
		if((!type||(current&&!strcmp(type,current)))&&
			(allow ? (object && print_allow(object, &seen, &skipped) < 0) : fputs(line, stdout) == EOF))
			result = 1;
		cJSON_Delete(object);
		if(result)break;
	}
	if (skipped)
		fprintf(stderr, "secaudit: skipped %zu AVC records with unknown or invalid contexts\n", skipped);
	while(seen){rule*next=seen->next;free(seen);seen=next;}
	free(line);fclose(file);return result;
}
