/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fs.h"
#include<kernel/fs/perm.h>

struct file_perm_change{
	file_perm_change*next;
	filesystem*fs;
	uint64_t ino;
	unsigned refs;
	mutex lock;
	mutex*shared;
};
static spinlock perm_lock=spinlock_initiator;
static file_perm_change*perm_changes;

file_perm_change*file_perm_change_begin(file*fo){
	file_perm_change*spare=zalloc(sizeof(*spare)),*entry;
	fs_driver*drv=file_driver(fo);
	if(!spare)return NULL;
	if(drv&&drv->fs_perm_mutex){
		spare->shared=drv->fs_perm_mutex(fo);
		(void)mutex_lock_uninterruptible(spare->shared);
		return spare;
	}
	mutex_init(&spare->lock,"file-perm");
	uint64_t ino=file_inode_number(fo);
	uintn_t flags=spinlock_lock_irqsave(&perm_lock);
	for(entry=perm_changes;entry;entry=entry->next)
		if(entry->fs==fo->fs&&entry->ino==ino)break;
	if(!entry){
		entry=spare;spare=NULL;
		entry->fs=fo->fs;entry->ino=ino;
		entry->next=perm_changes;perm_changes=entry;
	}
	entry->refs++;
	spinlock_unlock_irqrestore(&perm_lock,flags);
	free(spare);
	(void)mutex_lock_uninterruptible(&entry->lock);
	return entry;
}

void file_perm_change_end(file_perm_change*entry){
	if(entry->shared){mutex_unlock(entry->shared);free(entry);return;}
	mutex_unlock(&entry->lock);
	uintn_t flags=spinlock_lock_irqsave(&perm_lock);
	bool idle=!--entry->refs;
	if(idle){
		file_perm_change**at=&perm_changes;
		while(*at!=entry)at=&(*at)->next;
		*at=entry->next;
	}
	spinlock_unlock_irqrestore(&perm_lock,flags);
	if(idle)free(entry);
}
