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

/* True when @path names a directory that contains @child somewhere below it. */
static bool sysfs_path_below(const char *path, const char *child)
{
	size_t length = strlen(path);

	if (length == 1 && path[0] == '/')
		return child[0] == '/' && child[1];
	return !strncmp(child, path, length) && child[length] == '/' && child[length + 1];
}

int sysfs_attribute_publish(const sysfs_attribute*attribute){
	sysfs_attribute_entry*entry=zalloc(sizeof(*entry));
	if(!entry)return ENOMEM;
	entry->attribute=attribute;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=0;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		const char *path = at->attribute->path;

		if (at->attribute == attribute || !strcmp(path, attribute->path)) {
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
		found = sysfs_path_below(path, at->attribute->path);
	spinlock_unlock_irqrestore(&attributes_lock, flags);
	return found;
}

int sysfs_attribute_child(const char*parent,size_t index,char*name,size_t size){
	if(!parent||!name||!size)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&attributes_lock);
	int error=ENOENT;
	for(sysfs_attribute_entry*at=attributes;at;at=at->next){
		size_t length, other_length;
		const char *child = sysfs_child_name(parent, at->attribute->path, &length);
		bool duplicate = false;

		if (!child)
			continue;
		/* Several files may share one implicit subdirectory; list it once. */
		for (sysfs_attribute_entry *before = attributes; before != at && !duplicate;
		     before = before->next) {
			const char *other = sysfs_child_name(parent, before->attribute->path,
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
