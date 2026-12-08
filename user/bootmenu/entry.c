/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<ctype.h>
#include<errno.h>
#include<limits.h> /* SIZE_MAX */
#include<stdlib.h>
#include<string.h>

bootmenu_entry*bootmenu_list_add(bootmenu_list*list){
	bootmenu_entry*entry;
	if(!list){errno=EINVAL;return NULL;}
	if(list->count==list->capacity){
		size_t capacity=list->capacity?list->capacity*2U:8U;
		bootmenu_entry*next;
		if(capacity>SIZE_MAX/sizeof(*next)){errno=ENOMEM;return NULL;}
		if(!(next=realloc(list->entries,capacity*sizeof(*next))))return NULL;
		list->entries=next,list->capacity=capacity;
	}
	entry=&list->entries[list->count++];
	memset(entry,0,sizeof(*entry));
	return entry;
}

void bootmenu_list_clear(bootmenu_list*list){
	if(!list)return;
	free(list->entries);
	memset(list,0,sizeof(*list));
}

const char*bootmenu_resolve_default(
	const bootmenu_list*list,const char*requested,bool settled
){
	if(requested&&requested[0]&&!strcmp(requested,BOOTMENU_ID_AUXILIARYOS))
		return requested;
	if(list&&requested&&requested[0])
		for(size_t index=0;index<list->count;index++)
			if(!strcmp(list->entries[index].id,requested))return requested;
	if(!settled)return NULL;
	return BOOTMENU_ID_AUXILIARYOS;
}

int bootmenu_entry_add_argument(bootmenu_entry*entry,const char*argument){
	size_t length;
	if(!entry||!argument){errno=EINVAL;return -1;}
	length=strlen(argument)+1U;
	if(length>sizeof(entry->arguments)-entry->arguments_size){errno=E2BIG;return -1;}
	memcpy(entry->arguments+entry->arguments_size,argument,length);
	entry->arguments_size+=length;
	return 0;
}

/*
 * EFI execution quotes a word holding a space when it builds LoadOptions, so a
 * command line goes in word by word to reach the image as it was written.
 */
int bootmenu_entry_add_words(bootmenu_entry*entry,const char*words){
	char word[1024];
	size_t length;
	if(!entry||!words){errno=EINVAL;return -1;}
	for(;;){
		while(*words&&isspace((unsigned char)*words))words++;
		if(!*words)return 0;
		for(length=0;words[length]&&!isspace((unsigned char)words[length]);length++);
		if(length>=sizeof(word)){errno=E2BIG;return -1;}
		memcpy(word,words,length);
		word[length]=0;
		if(bootmenu_entry_add_argument(entry,word)<0)return -1;
		words+=length;
	}
}

static int bootmenu_compare_flag(bool first,bool second){
	return (first>second)-(first<second);
}

static bool bootmenu_version_char(char value){
	return isalnum((unsigned char)value)||value=='~'||value=='-'||value=='^'||value=='.';
}

/*
 * The UAPI version format comparison: ~ sorts before the end of a string,
 * which sorts before - ^ . and those before letters, then digits; a run of
 * digits compares by value, a run of letters alphabetically.
 */
int bootmenu_version_compare(const char*first,const char*second){
	static const char separators[]="-^.";
	if(!first)first="";
	if(!second)second="";
	for(;;){
		const char*first_end,*second_end;
		int r;
		while(*first&&!bootmenu_version_char(*first))first++;
		while(*second&&!bootmenu_version_char(*second))second++;
		if(*first=='~'||*second=='~'){
			if((r=bootmenu_compare_flag(*first!='~',*second!='~')))return r;
			first++,second++;
			continue;
		}
		if(!*first||!*second)return bootmenu_compare_flag(*first!=0,*second!=0);
		for(const char*separator=separators;*separator;separator++){
			if(*first!=*separator&&*second!=*separator)continue;
			if((r=bootmenu_compare_flag(*first!=*separator,*second!=*separator)))return r;
			first++,second++;
			goto next;
		}
		if(isdigit((unsigned char)*first)||isdigit((unsigned char)*second)){
			for(first_end=first;isdigit((unsigned char)*first_end);first_end++);
			for(second_end=second;isdigit((unsigned char)*second_end);second_end++);
			if((r=bootmenu_compare_flag(first!=first_end,second!=second_end)))return r;
			while(*first=='0')first++;
			while(*second=='0')second++;
			if(first_end-first!=second_end-second)return first_end-first<second_end-second?-1:1;
			if((r=strncmp(first,second,(size_t)(first_end-first))))return r<0?-1:1;
		}else{
			size_t first_length,second_length;
			for(first_end=first;isalpha((unsigned char)*first_end);first_end++);
			for(second_end=second;isalpha((unsigned char)*second_end);second_end++);
			first_length=(size_t)(first_end-first),second_length=(size_t)(second_end-second);
			if((r=strncmp(first,second,first_length<second_length?first_length:second_length)))
				return r<0?-1:1;
			if(first_length!=second_length)return first_length<second_length?-1:1;
		}
		first=first_end,second=second_end;
		next:;
	}
}

/* systemd-boot's order: failed boot-counted entries last, sort-key first, newest first. */
static int bootmenu_bls_compare(const void*first_entry,const void*second_entry){
	const bootmenu_entry*first=first_entry,*second=second_entry;
	int r;
	if((r=bootmenu_compare_flag(first->bad,second->bad)))return r;
	if((r=bootmenu_compare_flag(!first->sort_key[0],!second->sort_key[0])))return r;
	if(first->sort_key[0]){
		if((r=strcmp(first->sort_key,second->sort_key)))return r;
		if((r=strcmp(first->machine_id,second->machine_id)))return r;
		if((r=bootmenu_version_compare(first->version,second->version)))return -r;
	}
	return -bootmenu_version_compare(first->id,second->id);
}

void bootmenu_sort_bls(bootmenu_entry*entries,size_t count){
	if(entries&&count>1U)qsort(entries,count,sizeof(*entries),bootmenu_bls_compare);
}

/* Drops a "+LEFT[-DONE]" boot counter; an entry with no tries left is bad. */
void bootmenu_strip_boot_counter(char*name,bool*bad){
	char*plus,*at;
	if(bad)*bad=false;
	if(!name||!(plus=strrchr(name,'+'))||!isdigit((unsigned char)plus[1]))return;
	for(at=plus+1;isdigit((unsigned char)*at);at++);
	if(*at=='-'){
		if(!isdigit((unsigned char)at[1]))return;
		for(at++;isdigit((unsigned char)*at);at++);
	}
	if(*at)return;
	if(bad)*bad=strtoul(plus+1,NULL,10)==0;
	*plus=0;
}
