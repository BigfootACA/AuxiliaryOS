/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<conf.h>
#include<ctype.h>
#include<errno.h>
#include<string.h>

static char*flat_trim(char*text){
	while(*text&&isspace((unsigned char)*text))text++;
	char*end=text+strlen(text);
	while(end>text&&isspace((unsigned char)end[-1]))end--;
	*end=0;
	return text;
}

static int flat_quoted(char*text,char*out,size_t size){
	char quote=*text++;
	size_t used=0;
	while(*text&&*text!=quote){
		char c=*text++;
		if(c=='\\'&&*text)c=*text++;
		if(used+1>=size){errno=EOVERFLOW;return -1;}
		out[used++]=c;
	}
	if(*text!=quote||text[1]){errno=EINVAL;return -1;}
	out[used]=0;
	return 0;
}

static int flat_field(conf_flat_field*field,char*line){
	char*equals=strchr(line,'=');
	if(!equals){errno=EINVAL;return -1;}
	*equals++=0;
	char*key=flat_trim(line),*value=flat_trim(equals);
	size_t length=strlen(key);
	if(!length||length>=sizeof(field->key)){errno=length?ENAMETOOLONG:EINVAL;return -1;}
	for(size_t index=0;index<length;index++)
		if(!isalnum((unsigned char)key[index])&&key[index]!='_'&&key[index]!='.'&&key[index]!='-'){
			errno=EINVAL;
			return -1;
		}
	memcpy(field->key,key,length+1);
	if(value[0]=='\''||value[0]=='"')return flat_quoted(value,field->value,sizeof(field->value));
	if(strlen(value)>=sizeof(field->value)){errno=EOVERFLOW;return -1;}
	memcpy(field->value,value,strlen(value)+1);
	return 0;
}

int conf_parse_flat(
	const char*text,size_t length,conf_flat_field*fields,size_t capacity,
	size_t*count
){
	size_t used=0,position=0;
	char line[CONF_FLAT_VALUE_MAX+CONF_FLAT_KEY_MAX+4U];
	if(!text||!fields||!count){errno=EINVAL;return -1;}
	if(length>CONF_FLAT_TEXT_MAX){errno=E2BIG;return -1;}
	while(position<length){
		size_t start=position,end=position;
		while(end<length&&text[end]!='\n')end++;
		position=end<length?end+1:end;
		if(end>start&&text[end-1]=='\r')end--;
		if(end-start>=sizeof(line)){errno=EOVERFLOW;return -1;}
		memcpy(line,text+start,end-start);line[end-start]=0;
		char*clean=flat_trim(line);
		if(!*clean||*clean=='#'||*clean==';')continue;
		if(used>=capacity){errno=E2BIG;return -1;}
		if(flat_field(&fields[used],clean)<0)return -1;
		for(size_t index=0;index<used;index++)
			if(!strcmp(fields[index].key,fields[used].key)){errno=EEXIST;return -1;}
		used++;
	}
	*count=used;
	return 0;
}
