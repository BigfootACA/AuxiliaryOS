/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"search-query.h"
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#define DESKTOP_SHELL_SEARCH_QUERY_INITIAL_CAPACITY 32U

/* Printable ASCII, or a byte of a UTF-8 sequence: a translated name is searched in its own script. */
static bool desktop_shell_search_query_character(char value){
	unsigned char character=(unsigned char)value;
	return (character>=0x20&&character<=0x7e)||character>=0x80;
}

static void desktop_shell_search_query_capacity(size_t current,size_t required,size_t*result){
	size_t capacity=current?:DESKTOP_SHELL_SEARCH_QUERY_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	*result=capacity;
}

const char*desktop_shell_search_query_text(const char*storage){
	return storage?:"";
}

int desktop_shell_search_query_set(
	char**storage,size_t*length,size_t*capacity,const char*text
){
	char*copy;
	size_t text_length,required,next_capacity;
	if(!storage||!length||!capacity||!text){errno=EINVAL;return -1;}
	text_length=strlen(text);
	for(size_t index=0;index<text_length;index++)if(!desktop_shell_search_query_character(text[index])){
		errno=EILSEQ;
		return -1;
	}
	if(!text_length){
		desktop_shell_search_query_clear(*storage,length);
		return 0;
	}
	if(text_length==SIZE_MAX){errno=EOVERFLOW;return -1;}
	required=text_length+1U;
	if(*storage&&required<=*capacity){
		memmove(*storage,text,required);
		*length=text_length;
		return 0;
	}
	desktop_shell_search_query_capacity(*capacity,required,&next_capacity);
	if(!(copy=malloc(next_capacity))){errno=ENOMEM;return -1;}
	memcpy(copy,text,required);
	free(*storage);
	*storage=copy,*length=text_length,*capacity=next_capacity;
	return 0;
}

int desktop_shell_search_query_append(
	char**storage,size_t*length,size_t*capacity,char value
){
	char*copy;
	size_t required,next_capacity;
	if(!storage||!length||!capacity||(!*storage&&*length)){
		errno=EINVAL;
		return -1;
	}
	if(!desktop_shell_search_query_character(value)){errno=EILSEQ;return -1;}
	if(*length>SIZE_MAX-2U){errno=EOVERFLOW;return -1;}
	required=*length+2U;
	if(*storage&&required<=*capacity){
		(*storage)[*length]=value;
		(*storage)[++*length]=0;
		return 0;
	}
	desktop_shell_search_query_capacity(*capacity,required,&next_capacity);
	if(!(copy=malloc(next_capacity))){errno=ENOMEM;return -1;}
	if(*length)memcpy(copy,*storage,*length);
	copy[*length]=value,copy[*length+1U]=0;
	free(*storage);
	*storage=copy,*capacity=next_capacity;
	(*length)++;
	return 0;
}

bool desktop_shell_search_query_truncate(char*storage,size_t*length){
	if(!length||!*length)return false;
	if(!storage){errno=EINVAL;return false;}
	/* A whole character goes: its continuation bytes, then the byte that starts it. */
	while(*length>1&&((unsigned char)storage[*length-1]&0xc0)==0x80)(*length)--;
	storage[--*length]=0;
	return true;
}

void desktop_shell_search_query_clear(char*storage,size_t*length){
	if(storage)storage[0]=0;
	if(length)*length=0;
}

void desktop_shell_search_query_destroy(
	char**storage,size_t*length,size_t*capacity
){
	if(storage){
		free(*storage);
		*storage=NULL;
	}
	if(length)*length=0;
	if(capacity)*capacity=0;
}
