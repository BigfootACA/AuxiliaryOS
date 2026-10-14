/* SPDX-License-Identifier: GPL-2.0-only */

#include"sysfs-private.h"
#include<defines.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/kernel.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<limits.h>

struct sysfs_attribute_entry{
	const sysfs_attribute*attribute;
	struct sysfs_attribute_entry*next;
	size_t pins;
};

static spinlock attributes_lock=spinlock_initiator;
static sysfs_attribute_entry*attributes;

int sysfs_attribute_publish(const sysfs_attribute*attribute){
	sysfs_attribute_entry*entry=zalloc(sizeof(*entry));
	if(!entry)return ENOMEM;
	entry->attribute=attribute;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=0;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		if(at->attribute==attribute||!strcmp(at->attribute->path,attribute->path)){
			error=EEXIST;
			break;
		}
	}
	if(!error){
		entry->next=attributes;
		attributes=entry;
	}
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	if(error)free(entry);
	return error;
}

int sysfs_unregister_attribute(const sysfs_attribute*attribute){
	if(!attribute)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	sysfs_attribute_entry**at=&attributes,*removed=NULL;
	while(*at&&(*at)->attribute!=attribute)at=&(*at)->next;
	int error=0;
	if(!*at)error=ENOENT;
	else if((*at)->pins)error=EBUSY;
	else{
		removed=*at;
		*at=removed->next;
	}
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	free(removed);
	return error;
}

int sysfs_attribute_acquire(const char*path,sysfs_attribute_entry**out){
	if(!path||!out)return EINVAL;
	*out=NULL;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=ENOENT;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		if(strcmp(at->attribute->path,path))continue;
		if(at->pins==SIZE_MAX)error=EOVERFLOW;
		else{
			at->pins++;
			*out=at;
			error=0;
		}
		break;
	}
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	return error;
}

void sysfs_attribute_release(sysfs_attribute_entry*entry){
	if(!entry)return;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	PANIC_IF(!entry->pins,"unbalanced sysfs attribute reference");
	entry->pins--;
	spinlock_unlock_irqrestore(&attributes_lock,flags);
}

const sysfs_attribute*sysfs_attribute_value(const sysfs_attribute_entry*entry){
	return entry?entry->attribute:NULL;
}

int sysfs_attribute_child(const char*parent,size_t index,char*name,size_t size){
	if(!parent||!name||!size)return EINVAL;
	size_t length=strlen(parent);
	bool root=length==1&&parent[0]=='/';
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=ENOENT;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		const char*path=at->attribute->path;
		if(strncmp(path,parent,length)||(!root&&path[length]!='/'))continue;
		const char*child=path+length+(root?0:1);
		if(!*child||strchr(child,'/'))continue;
		if(index--)continue;
		error=strlcpy(name,child,size)>=size?ENAMETOOLONG:0;
		break;
	}
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	return error;
}

size_t sysfs_attribute_count(void){
	size_t count=0;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	for(sysfs_attribute_entry*at=attributes;at;at=at->next)count++;
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	return count;
}
