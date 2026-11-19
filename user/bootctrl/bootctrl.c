/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<ctype.h>
#include<errno.h>
#include<string.h>
#include"bootctrl.h"

const char*bootctrl_slot_suffix(unsigned slot){
	static const char*suffixes[]={"_a","_b"};
	return slot<BOOTCTRL_SLOT_COUNT?suffixes[slot]:NULL;
}

size_t bootctrl_slot_count(void){
	return BOOTCTRL_SLOT_COUNT;
}

int bootctrl_get_current_slot(const char*cmdline){
	static const char suffix_key[]="androidboot.slot_suffix=";
	static const char value_key[]="androidboot.slot=";
	int slot=-1;
	if(!cmdline)return -EINVAL;
	for(const char*p=cmdline;*p;){
		while(isspace((unsigned char)*p))p++;
		const char*end=p;
		while(*end&&!isspace((unsigned char)*end))end++;
		size_t length=(size_t)(end-p),key=0;
		if(length>=sizeof(suffix_key)-1&&!memcmp(p,suffix_key,sizeof(suffix_key)-1))
			key=sizeof(suffix_key)-1;
		else if(length>=sizeof(value_key)-1&&!memcmp(p,value_key,sizeof(value_key)-1))
			key=sizeof(value_key)-1;
		if(key){
			const char*value=p+key;
			int letter=length-key==2&&value[0]=='_'?value[1]:
				length-key==1?value[0]:0;
			if(letter!='a'&&letter!='b')return -EINVAL;
			if(slot>=0&&slot!=letter-'a')return -EINVAL;
			slot=letter-'a';
		}
		p=end;
	}
	return slot<0?-ENOENT:slot;
}

int bootctrl_get_slot_info(const gpt_entry*entry,unsigned slot,bootctrl_slot_info*info){
	uint64_t attributes;
	if(!entry||!info||slot>=BOOTCTRL_SLOT_COUNT||
		strcmp(entry->name,slot?"boot_b":"boot_a"))return -ENOENT;
	attributes=entry->attributes;
	*info=(bootctrl_slot_info){
		.slot=slot,.present=true,.active=!!(attributes&BOOTCTRL_SLOT_ACTIVE),
		.successful=!!(attributes&BOOTCTRL_SLOT_SUCCESSFUL),
		.unbootable=!!(attributes&BOOTCTRL_SLOT_UNBOOTABLE),
		.priority=(unsigned)((attributes&BOOTCTRL_SLOT_PRIORITY)>>48),
		.retry=(unsigned)((attributes&BOOTCTRL_SLOT_RETRY)>>51),.attributes=attributes,
	};
	return 0;
}
