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
#include<kernel/task/sync.h>

struct sysfs_attribute_entry{
	sysfs_attribute attribute;
	const sysfs_attribute*owner;
	struct sysfs_attribute_entry*next;
	size_t pins;
	size_t active;
	completion idle;
	bool retired;
	bool reclaiming;
};

static spinlock attributes_lock=spinlock_initiator;
static sysfs_attribute_entry*attributes;
static mutex publish_test_lock=mutex_initiator("sysfs-publish-hook");
static mutex unregister_test_lock=mutex_initiator("sysfs-unregister-hook");
static mutex hold_test_lock=mutex_initiator("sysfs-hold-hook");
static bool publish_test_active,unregister_test_active,hold_test_active;
static sysfs_attribute_publish_test_hook publish_test_hook;
static void*publish_test_context;
static sysfs_attribute_unregister_test_hook unregister_test_hook;
static void*unregister_test_context;
static sysfs_attribute_hold_test_hook hold_test_hook;
static void*hold_test_context;

void sysfs_attribute_set_publish_test_hook(sysfs_attribute_publish_test_hook hook,void*context){
	mutex_lock_uninterruptible(&publish_test_lock);
	publish_test_hook=hook;
	publish_test_context=context;
	__atomic_store_n(&publish_test_active,hook!=NULL,__ATOMIC_RELEASE);
	mutex_unlock(&publish_test_lock);
}

void sysfs_attribute_set_unregister_test_hook(sysfs_attribute_unregister_test_hook hook,void*context){
	mutex_lock_uninterruptible(&unregister_test_lock);
	unregister_test_hook=hook;
	unregister_test_context=context;
	__atomic_store_n(&unregister_test_active,hook!=NULL,__ATOMIC_RELEASE);
	mutex_unlock(&unregister_test_lock);
}

void sysfs_attribute_set_hold_test_hook(sysfs_attribute_hold_test_hook hook,void*context){
	mutex_lock_uninterruptible(&hold_test_lock);
	hold_test_hook=hook;
	hold_test_context=context;
	__atomic_store_n(&hold_test_active,hook!=NULL,__ATOMIC_RELEASE);
	mutex_unlock(&hold_test_lock);
}

static void sysfs_publish_test_call(const char*path){
	if(!__atomic_load_n(&publish_test_active,__ATOMIC_ACQUIRE))return;
	mutex_lock_uninterruptible(&publish_test_lock);
	if(publish_test_hook)publish_test_hook(path,publish_test_context);
	mutex_unlock(&publish_test_lock);
}

static void sysfs_unregister_test_call(const char*path){
	if(!__atomic_load_n(&unregister_test_active,__ATOMIC_ACQUIRE))return;
	mutex_lock_uninterruptible(&unregister_test_lock);
	if(unregister_test_hook)unregister_test_hook(path,unregister_test_context);
	mutex_unlock(&unregister_test_lock);
}

static void sysfs_hold_test_call(void){
	if(!__atomic_load_n(&hold_test_active,__ATOMIC_ACQUIRE))return;
	mutex_lock_uninterruptible(&hold_test_lock);
	if(hold_test_hook)hold_test_hook(hold_test_context);
	mutex_unlock(&hold_test_lock);
}

static int sysfs_parse_number(
	const void*buffer,size_t size,uint64_t limit,bool signed_number,
	uint64_t*value,bool*negative
){
	const uint8_t*text=buffer;
	bool sign=false;
	uint64_t parsed=0;
	if(!buffer||!size||!value||!negative)return EINVAL;
	if(text[size-1]=='\n')size--;
	if(!size)return EINVAL;
	if(signed_number&&text[0]=='-'){
		sign=true;
		text++,size--;
		if(!size)return EINVAL;
	}
	for(size_t i=0;i<size;i++){
		uint64_t digit;
		if(text[i]<'0'||text[i]>'9')return EINVAL;
		digit=text[i]-'0';
		if(parsed>(limit-digit)/10)return EOVERFLOW;
		parsed=parsed*10+digit;
	}
	*value=parsed,*negative=sign;
	return 0;
}

int sysfs_parse_u64(const void*buffer,size_t size,uint64_t*value){
	bool negative;
	return sysfs_parse_number(buffer,size,UINT64_MAX,false,value,&negative);
}

int sysfs_parse_i64(const void*buffer,size_t size,int64_t*value){
	uint64_t parsed,limit=INT64_MAX;
	bool negative;
	int r;
	if(!value||!buffer||!size)return EINVAL;
	if(size&&((const uint8_t*)buffer)[0]=='-')limit=1ULL<<63;
	if((r=sysfs_parse_number(buffer,size,limit,true,&parsed,&negative)))return r;
	if(!negative)*value=(int64_t)parsed;
	else if(parsed==1ULL<<63)*value=INT64_MIN;
	else *value=-(int64_t)parsed;
	return 0;
}

int sysfs_parse_i64_base(
	const void*buffer,size_t size,unsigned base,int64_t*value
){
	const uint8_t*text=buffer;
	uint64_t parsed=0,limit;
	bool negative=false;
	if(!buffer||!value||!size||(base&&base<2U)||(base>36U))return EINVAL;
	if(text[size-1]=='\n')size--;
	if(!size)return EINVAL;
	if(text[0]=='-'||text[0]=='+'){
		negative=text[0]=='-';
		text++,size--;
		if(!size)return EINVAL;
	}
	if(!base){
		if(size>=2U&&text[0]=='0'&&(text[1]=='x'||text[1]=='X')){
			base=16U,text+=2U,size-=2U;
			if(!size)return EINVAL;
		}else base=size>1U&&text[0]=='0'?8U:10U;
	}
	limit=negative?1ULL<<63:INT64_MAX;
	for(size_t index=0;index<size;index++){
		unsigned digit;
		uint8_t c=text[index];
		if(c>='0'&&c<='9')digit=c-'0';
		else if(c>='a'&&c<='z')digit=c-'a'+10U;
		else if(c>='A'&&c<='Z')digit=c-'A'+10U;
		else return EINVAL;
		if(digit>=base||parsed>(limit-digit)/base)return EOVERFLOW;
		parsed=parsed*base+digit;
	}
	if(!negative)*value=(int64_t)parsed;
	else if(parsed==1ULL<<63)*value=INT64_MIN;
	else *value=-(int64_t)parsed;
	return 0;
}

/* True when @path names a directory that contains @child somewhere below it. */
static bool sysfs_path_below(const char *path, const char *child)
{
	size_t length = strlen(path);

	if (length == 1 && path[0] == '/')
		return child[0] == '/' && child[1];
	return !strncmp(child, path, length) && child[length] == '/' && child[length + 1];
}

int sysfs_attribute_publish(const sysfs_attribute*attribute){
	if(!attribute||!attribute->path)return EINVAL;
	sysfs_attribute_entry*entry=zalloc(sizeof(*entry));
	if(!entry)return ENOMEM;
	entry->attribute=*attribute;
	entry->owner=attribute;
	completion_init(&entry->idle,"sysfs-attribute");
	sysfs_publish_test_call(attribute->path);
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=0;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		const char *path = at->attribute.path;

		if (!strcmp(path, attribute->path)) {
			error=EEXIST;
			break;
		}
		/* A file cannot also be an implicit directory. */
		if (sysfs_path_below(path, attribute->path) ||
		    sysfs_path_below(attribute->path, path)) {
			error = ENOTDIR;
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
	sysfs_attribute_entry*removed=NULL;
	bool free_now=false,wait=false;
	if(!attribute||!attribute->path)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	sysfs_attribute_entry**at=&attributes;
	while(*at&&(*at)->owner!=attribute)
		at=&(*at)->next;
	int error=0;
	if(!*at)error=ENOENT;
	else{
		removed=*at;
		*at=removed->next;
		removed->retired=true;
		if(removed->active){
			removed->reclaiming=true;
			wait=true;
		}else if(!removed->pins)free_now=true;
	}
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	if(removed)sysfs_unregister_test_call(removed->attribute.path);
	if(wait){
		(void)wait_for_completion_uninterruptible(&removed->idle);
		flags=spinlock_lock_irqsave(&attributes_lock);
		removed->reclaiming=false;
		free_now=!removed->active&&!removed->pins;
		spinlock_unlock_irqrestore(&attributes_lock,flags);
	}
	if(free_now)free(removed);
	return error;
}

int sysfs_attribute_hold(sysfs_attribute_entry*entry,const sysfs_attribute**attribute){
	int error;
	if(!entry||!attribute)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	if(entry->retired)error=ENODEV;
	else if(entry->active==SIZE_MAX)error=EOVERFLOW;
	else{
		entry->active++;
		*attribute=&entry->attribute;
		error=0;
	}
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	if(!error)sysfs_hold_test_call();
	return error;
}

void sysfs_attribute_drop(sysfs_attribute_entry*entry){
	bool complete_idle=false,free_now=false;
	if(!entry)return;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	PANIC_IF(!entry->active,"unbalanced sysfs attribute operation");
	entry->active--;
	complete_idle=entry->retired&&!entry->active;
	free_now=complete_idle&&!entry->pins&&!entry->reclaiming;
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	if(complete_idle)complete(&entry->idle);
	if(free_now)free(entry);
}

int sysfs_register_attributes(
	const sysfs_attribute*const*attributes,size_t count
){
	int error;
	size_t index;
	if(count&&!attributes)return EINVAL;
	for(index=0;index<count;index++){
		if(!attributes[index])error=EINVAL;
		else error=sysfs_register_attribute(attributes[index]);
		if(!error)continue;
		while(index)(void)sysfs_unregister_attribute(attributes[--index]);
		return error;
	}
	return 0;
}

int sysfs_unregister_attributes(
	const sysfs_attribute*const*attributes,size_t count
){
	size_t index, restore;
	int error;
	if(count&&!attributes)return EINVAL;
	for(index=0;index<count;index++){
		if(!attributes[index])error=EINVAL;
		else error=sysfs_unregister_attribute(attributes[index]);
		if(!error)continue;
		for(restore=0;restore<index;restore++)
			(void)sysfs_register_attribute(attributes[restore]);
		return error;
	}
	return 0;
}

int sysfs_attribute_acquire(const char*path,sysfs_attribute_entry**out){
	if(!path||!out)return EINVAL;
	*out=NULL;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=ENOENT;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		if(strcmp(at->attribute.path,path))continue;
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
	bool free_now=false;
	if(!entry)return;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	PANIC_IF(!entry->pins,"unbalanced sysfs attribute reference");
	entry->pins--;
	free_now=entry->retired&&!entry->reclaiming&&!entry->active&&!entry->pins;
	spinlock_unlock_irqrestore(&attributes_lock,flags);
	if(free_now)free(entry);
}

/* First path component of @path below @parent, or NULL when not below it. */
static const char *sysfs_child_name(const char *parent, const char *path, size_t *length)
{
	size_t prefix = strlen(parent);
	bool root = prefix == 1 && parent[0] == '/';
	const char *child, *end;

	if (!sysfs_path_below(parent, path))
		return NULL;
	child = path + prefix + (root ? 0 : 1);
	end = strchr(child, '/');
	*length = end ? (size_t)(end - child) : strlen(child);
	return child;
}

bool sysfs_attribute_directory(const char *path)
{
	bool found = false;
	uintn_t flags;

	if (!path)
		return false;
	flags = spinlock_lock_irqsave(&attributes_lock);
	for (sysfs_attribute_entry *at = attributes; at && !found; at = at->next)
		found = sysfs_path_below(path, at->attribute.path);
	spinlock_unlock_irqrestore(&attributes_lock, flags);
	return found;
}

int sysfs_attribute_child(const char*parent,size_t index,char*name,size_t size,file_dirent_info*info){
	if(!parent||!name||!size)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=ENOENT;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		size_t length, other_length;
		const char *child = sysfs_child_name(parent, at->attribute.path, &length);
		bool duplicate = false;

		if (!child)
			continue;
		/* Several files may share one implicit subdirectory; list it once. */
		for (sysfs_attribute_entry *before = attributes; before != at && !duplicate;
		     before = before->next) {
			const char *other = sysfs_child_name(parent, before->attribute.path,
							     &other_length);

			duplicate = other && other_length == length &&
				    !strncmp(other, child, length);
		}
		if (duplicate || index--)
			continue;
		if (length >= size) {
			error = ENAMETOOLONG;
			break;
		}
		memcpy(name, child, length);
		name[length] = 0;
		if(child[length]=='/')info->type=FILE_DT_DIR;
		else{
			info->type=at->attribute.symlink_target?FILE_DT_LNK:FILE_DT_REG;
			info->ino=(uint64_t)(uintptr_t)&at->attribute;
		}
		error = 0;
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
