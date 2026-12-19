/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<conf.h>
#include<ctype.h>
#include<errno.h>
#include<limits.h> /* SIZE_MAX */
#include<stdlib.h>
#include<string.h>

bootmenu_entry*bootmenu_list_add(bootmenu_list*list){
	bootmenu_entry*entry;
	if(!list){errno=EINVAL;return NULL;}
	if(list->count>=BOOTMENU_ENTRY_MAX){errno=E2BIG;return NULL;}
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

int bootmenu_list_set_policy(bootmenu_list*list,const bootmenu_view_policy*policy){
	const char*values[3];
	if(!list||!policy){errno=EINVAL;return -1;}
	values[0]=policy->order?:"",values[1]=policy->hidden?:"";
	values[2]=policy->next_id?:"";
	if(strlen(values[0])>=sizeof(list->order)||
	   strlen(values[1])>=sizeof(list->hidden)||
	   strlen(values[2])>=sizeof(list->next_id)){errno=E2BIG;return -1;}
	strlcpy(list->order,values[0],sizeof(list->order));
	strlcpy(list->hidden,values[1],sizeof(list->hidden));
	strlcpy(list->next_id,values[2],sizeof(list->next_id));
	return 0;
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

static bool bootmenu_policy_has(const char*ids,const char*id){
	size_t length;
	while(ids&&*ids){
		while(*ids==',')ids++;
		length=strcspn(ids,",");
		if(length==strlen(id)&&!memcmp(ids,id,length))return true;
		ids+=length;
	}
	return false;
}

void bootmenu_view_policy_merge(bootmenu_view_policy*target,const bootmenu_view_policy*source,
	const bootmenu_view_policy*defaults){
	if(!target)return;
	if(!target->order){
		if(source&&source->order)target->order=source->order;
		else if(defaults&&defaults->order)target->order=defaults->order;
	}
	if(!target->hidden){
		if(source&&source->hidden)target->hidden=source->hidden;
		else if(defaults&&defaults->hidden)target->hidden=defaults->hidden;
	}
	if(!target->next_cli){
		if(source&&source->next_id)target->next_id=source->next_id;
		else if(defaults&&defaults->next_id&&!target->next_id)
			target->next_id=defaults->next_id;
	}
	if(target->next_id&&!target->next_once)target->next_once=true;
}

int bootmenu_policy_read_conf(int bus,char*order,size_t order_size,
	char*hidden,size_t hidden_size,char*next_id,size_t next_id_size){
	ipcbus_value*value=NULL;
	ipcbus_value*item;
	const char*text;
	if(!order||!hidden||!next_id||bus<0){errno=EINVAL;return -1;}
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,"/boot/menu",&value)<0){
		order[0]=hidden[0]=next_id[0]=0;
		return errno==ENOENT?0:-1;
	}
	item=ipcbus_value_get(value,"order");
	text=item?ipcbus_value_as_string(item,NULL):NULL;
	if(text&&strlen(text)>=order_size){ipcbus_value_free(value);order[0]=hidden[0]=next_id[0]=0;errno=E2BIG;return -1;}
	strlcpy(order,text?:"",order_size);
	item=ipcbus_value_get(value,"hidden");
	text=item?ipcbus_value_as_string(item,NULL):NULL;
	if(text&&strlen(text)>=hidden_size){ipcbus_value_free(value);order[0]=hidden[0]=next_id[0]=0;errno=E2BIG;return -1;}
	strlcpy(hidden,text?:"",hidden_size);
	item=ipcbus_value_get(value,"next_id");
	text=item?ipcbus_value_as_string(item,NULL):NULL;
	if(text&&strlen(text)>=next_id_size){ipcbus_value_free(value);order[0]=hidden[0]=next_id[0]=0;errno=E2BIG;return -1;}
	strlcpy(next_id,text?:"",next_id_size);
	ipcbus_value_free(value);
	return 1;
}

/* Keeps policy out of the scanner: callers supply an order and hidden-id list. */
void bootmenu_view_apply(bootmenu_list*list,const bootmenu_view_policy*policy){
	if(!list||!policy)return;
	for(size_t at=0;at<list->count;at++){
		if(policy->hidden&&bootmenu_policy_has(policy->hidden,list->entries[at].id)){
			memmove(list->entries+at,list->entries+at+1,(list->count-at-1U)*sizeof(*list->entries));
			list->count--,at--;
		}
	}
	if(!policy->order||!policy->order[0])return;
	if(list->count>1U){
		bootmenu_entry*sorted=calloc(list->count,sizeof(*sorted));
		size_t used=0;
		if(!sorted)return;
		for(const char*cursor=policy->order;*cursor;){
			size_t length=strcspn(cursor,",");
			bool present=false;
			for(size_t at=0;at<list->count;at++){
				if(length==strlen(list->entries[at].id)&&
				   !memcmp(cursor,list->entries[at].id,length)){
					for(size_t done=0;done<used;done++)
						if(!strcmp(sorted[done].id,list->entries[at].id)){present=true;break;}
					if(!present&&used<list->count)sorted[used++]=list->entries[at];
					break;
				}
			}
			cursor+=length;
			if(*cursor)cursor++;
		}
		for(size_t at=0;at<list->count;at++){
			bool present=false;
			for(size_t done=0;done<used;done++)
				if(!strcmp(sorted[done].id,list->entries[at].id)){present=true;break;}
			if(!present)sorted[used++]=list->entries[at];
		}
		memcpy(list->entries,sorted,list->count*sizeof(*list->entries));
		free(sorted);
	}
}

size_t bootmenu_view_default_index(const bootmenu_list*list,const char*default_id,const bootmenu_view_policy*policy){
	if(!list||!list->count)return 0;
	if(policy&&policy->next_id)
		for(size_t at=0;at<list->count;at++)
			if(!list->entries[at].bad&&!strcmp(list->entries[at].id,policy->next_id))return at;
	if(default_id)
		for(size_t at=0;at<list->count;at++)
			if(!list->entries[at].bad&&!strcmp(list->entries[at].id,default_id))return at;
	for(size_t at=0;at<list->count;at++)if(!list->entries[at].bad)return at;
	return 0;
}

bool bootmenu_view_select(bool interactive,const char*selected_id,size_t selected_index,
	const char*default_id,const bootmenu_view_policy*policy,const bootmenu_list*list,
	size_t*index){
	if(!list||!index||!list->count)return false;
	if(interactive&&selected_id){
		for(size_t at=0;at<list->count;at++)
			if(!strcmp(list->entries[at].id,selected_id)){*index=at;return true;}
	}
	if(interactive&&selected_index<list->count){*index=selected_index;return true;}
	*index=bootmenu_view_default_index(list,default_id,policy);
	return true;
}

bool bootmenu_view_fallback(const bootmenu_list*list,size_t selected,size_t*next){
	const char*parent;
	if(!list||!next||!list->count||selected>=list->count)return false;
	parent=list->entries[selected].parent;
	for(size_t at=selected+1U;at<list->count;at++)
		if(!list->entries[at].bad&&!strcmp(list->entries[at].parent,parent)){
			*next=at;return true;
		}
	for(size_t at=0;at<selected;at++)
		if(!list->entries[at].bad&&!strcmp(list->entries[at].parent,parent)){
			*next=at;return true;
		}
	return false;
}

bool bootmenu_view_start_timeout(bool entries_loaded,bool chosen,int timeout){
	(void)entries_loaded;
	return !chosen&&timeout>=0;
}


/*
 * BootNext is two little-endian bytes. Keeping the encoding beside the policy
 * lets every write pass through bootmgrd's checked EFI method.
 */
int bootmenu_view_one_shot_payload(const bootmenu_entry*entry,void*data,size_t*length){
	uint16_t number;
	if(!entry||!data||!length||*length<2U||!entry->boot_number_valid||entry->boot_number>UINT16_MAX)return -1;
	number=entry->boot_number;
	((uint8_t*)data)[0]=(uint8_t)number;
	((uint8_t*)data)[1]=(uint8_t)(number>>8);
	*length=2U;
	return 0;
}

int bootmenu_view_one_shot_number(const void*data,size_t length,uint16_t*number){
	const uint8_t*bytes=data;
	if(!bytes||length!=2U||!number)return -1;
	*number=(uint16_t)bytes[0]|(uint16_t)bytes[1]<<8;
	return 0;
}

/* A failed firmware request keeps the one-shot choice pending for retry. */
void bootmenu_view_finish_one_shot(bootmenu_view_policy*policy,int status){
	if(policy&&policy->next_once&&!status){
		policy->next_once=false;
		policy->next_id=NULL;
	}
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
