/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"clipboard-model.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static size_t clipboard_item_length(const char*text,size_t length){
	if(!text)return 0;
	return strnlen(text,length);
}

static char*clipboard_item_new(const char*text,size_t length){
	size_t size=clipboard_item_length(text,length);
	char*copy;
	if(!size||!(copy=malloc(size+1)))return NULL;
	memcpy(copy,text,size);
	copy[size]=0;
	return copy;
}

static void clipboard_item_free(char*text){
	free(text);
}

void clipboard_history_init(clipboard_history*history){
	if(history)memset(history,0,sizeof(*history));
}

void clipboard_history_destroy(clipboard_history*history){
	if(!history)return;
	for(size_t index=0;index<history->count;index++)
		clipboard_item_free(history->items[index]);
	memset(history,0,sizeof(*history));
}

int clipboard_history_clone(
	clipboard_history*destination,const clipboard_history*source
){
	clipboard_history copy;
	if(!destination||!source){errno=EINVAL;return -1;}
	clipboard_history_init(&copy);
	for(size_t index=source->count;index;index--){
		const char*text=source->items[index-1U];
		if(clipboard_history_push(&copy,text,strlen(text))<0){
			int saved=errno;
			clipboard_history_destroy(&copy);
			errno=saved;
			return -1;
		}
	}
	clipboard_history_destroy(destination);
	*destination=copy;
	return 0;
}

int clipboard_history_commit(
	clipboard_history*history,clipboard_history*staged,
	int(*save)(const clipboard_history*,void*),void*opaque
){
	if(!history||!staged||history==staged||!save){errno=EINVAL;return -1;}
	if(save(staged,opaque)<0)return -1;
	clipboard_history_destroy(history);
	*history=*staged;
	clipboard_history_init(staged);
	return 0;
}

int clipboard_history_push(
	clipboard_history*history,const char*text,size_t length
){
	char*entry;
	size_t size;
	if(!history||!text){
		errno=EINVAL;
		return -1;
	}
	size=clipboard_item_length(text,length);
	if(!size){
		errno=EINVAL;
		return -1;
	}
	if(size>CLIPBOARD_ITEM_MAX){errno=E2BIG;return -1;}
	for(size_t index=0;index<history->count;index++){
		const char*stored=history->items[index];
		if(strlen(stored)!=size||memcmp(stored,text,size))continue;
		entry=history->items[index];
		memmove(history->items+1,history->items,
			index*sizeof(*history->items));
		history->items[0]=entry;
		return 0;
	}
	if(!(entry=clipboard_item_new(text,length)))return -1;
	if(history->count==CLIPBOARD_HISTORY_MAX){
		clipboard_item_free(history->items[CLIPBOARD_HISTORY_MAX-1U]);
		history->count--;
	}
	memmove(history->items+1,history->items,
		history->count*sizeof(*history->items));
	history->items[0]=entry;
	history->count++;
	return 0;
}

int clipboard_history_remove(clipboard_history*history,size_t index){
	if(!history||index>=history->count){
		errno=EINVAL;
		return -1;
	}
	clipboard_item_free(history->items[index]);
	memmove(history->items+index,history->items+index+1U,
		(history->count-index-1U)*sizeof(*history->items));
	history->count--;
	history->items[history->count]=NULL;
	return 0;
}

int clipboard_history_set(
	clipboard_history*history,size_t index,const char*text,size_t length
){
	char*entry;
	size_t size;
	if(!history||index>=history->count||!text){
		errno=EINVAL;
		return -1;
	}
	size=clipboard_item_length(text,length);
	if(!size){
		errno=EINVAL;
		return -1;
	}
	if(size>CLIPBOARD_ITEM_MAX){errno=E2BIG;return -1;}
	for(size_t other=0;other<history->count;other++){
		if(other==index)continue;
		if(strlen(history->items[other])==size&&
		   !memcmp(history->items[other],text,size)){
			clipboard_item_free(history->items[index]);
			memmove(history->items+index,history->items+index+1U,
				(history->count-index-1U)*sizeof(*history->items));
			history->count--;
			history->items[history->count]=NULL;
			return clipboard_history_push(history,text,size);
		}
	}
	if(!(entry=clipboard_item_new(text,length)))return -1;
	clipboard_item_free(history->items[index]);
	history->items[index]=entry;
	return 0;
}

const char*clipboard_history_at(const clipboard_history*history,size_t index){
	if(!history||index>=history->count)return NULL;
	return history->items[index];
}

size_t clipboard_text_copy(
	char*destination,size_t capacity,const char*text,size_t length
){
	size_t stored;
	if(!destination||!capacity)return 0;
	if(!text)length=0;
	stored=length<capacity-1U?length:capacity-1U;
	if(stored)memcpy(destination,text,stored);
	destination[stored]=0;
	return stored;
}

ipcbus_value*clipboard_history_to_value(const clipboard_history*history){
	ipcbus_value*array;
	if(!history||!(array=ipcbus_value_array()))return NULL;
	for(size_t index=0;index<history->count;index++){
		ipcbus_value*item=ipcbus_value_string(history->items[index]);
		/* A bus string is UTF-8; other bytes are kept as they are. */
		if(!item)item=ipcbus_value_blob(history->items[index],strlen(history->items[index]));
		if(!item||ipcbus_value_append(array,item)<0){
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			return NULL;
		}
	}
	return array;
}

int clipboard_history_from_value(
	clipboard_history*history,const ipcbus_value*value
){
	clipboard_history loaded;
	/* Anything but a list is damage, not an empty history. */
	if(!history||!value||ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY){
		errno=EINVAL;
		return -1;
	}
	clipboard_history_init(&loaded);
	size_t index=ipcbus_value_count(value);
	if(index>CLIPBOARD_HISTORY_MAX)index=CLIPBOARD_HISTORY_MAX;
	for(;index;index--){
		const ipcbus_value*item=ipcbus_value_at(
			(ipcbus_value*)value,index-1U);
		size_t length;
		const char*text=ipcbus_value_as_string(item,&length);
		if(!text)text=ipcbus_value_as_blob(item,&length);
		if(!text||!length||memchr(text,0,length))continue;
		if(clipboard_history_push(&loaded,text,length)<0){
			int saved=errno;
			clipboard_history_destroy(&loaded);
			errno=saved;
			return -1;
		}
	}
	clipboard_history_destroy(history);
	*history=loaded;
	return 0;
}
