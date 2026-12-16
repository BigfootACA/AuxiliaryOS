/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fs.h"
#include<kernel/core/kernel.h>

typedef struct file_access_entry{
	filesystem*fs;
	uint64_t ino;
	file*owner;
	size_t writers;
	size_t readers;
	size_t pins;
	struct file_access_entry*next;
}file_access_entry;

struct file_read_guard{
	file*fo;
	file_access_entry*entry;
	unsigned refs;
	bool pinned;
};

static spinlock access_lock=spinlock_initiator;
static size_t pinned_files;	/* every write asks: without a pin it takes no lock */
static file_access_entry*entries;

static file_access_entry*find(file*fo,file_access_entry*spare){
	uint64_t ino=file_inode_number(fo);
	for(file_access_entry*entry=entries;entry;entry=entry->next)
		if(entry->owner==fo||(entry->fs==fo->fs&&entry->ino==ino))return entry;
	spare->fs=fo->fs;
	spare->ino=ino;
	spare->owner=fo;
	spare->next=entries;
	entries=spare;
	return spare;
}

static file_access_entry*remove_idle(file_access_entry*entry){
	if(entry->writers||entry->readers||entry->pins)return NULL;
	file_access_entry**at=&entries;
	while(*at&&*at!=entry)at=&(*at)->next;
	PANIC_IF(!*at,"lost file access record");
	*at=entry->next;
	return entry;
}

int file_write_access_track(file*fo){
	if(!fo)return EINVAL;
	if(fo->type!=FILE_NORMAL||!(fo->flags&FILE_WRITE)||fo->write_access)return 0;
	file_access_entry*spare=zalloc(sizeof(*spare));
	if(!spare)return ENOMEM;
	int error=file_mount_writer_get(fo);
	if(error){free(spare);return error;}
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	file_access_entry*entry=find(fo,spare),*idle=NULL;
	if(entry->readers)error=ETXTBSY;
	else if(entry->writers==SIZE_MAX)error=EOVERFLOW;
	else{
		entry->writers++;
		fo->write_access=entry;
	}
	if(error)idle=remove_idle(entry);
	spinlock_unlock_irqrestore(&access_lock,flags);
	if(error)file_mount_writer_put(fo);
	if(entry!=spare)free(spare);
	free(idle);
	return error;
}

void file_write_access_drop(file*fo){
	file_access_entry*entry=fo?fo->write_access:NULL;
	if(!entry)return;
	fo->write_access=NULL;
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	if(entry->owner==fo)entry->owner=NULL;
	PANIC_IF(!entry->writers,"unbalanced file write access");
	entry->writers--;
	file_access_entry*idle=remove_idle(entry);
	spinlock_unlock_irqrestore(&access_lock,flags);
	file_mount_writer_put(fo);
	free(idle);
}

int file_read_guard_acquire(file*fo,file_read_guard**out){
	if(!fo||!out)return EINVAL;
	*out=NULL;
	if(!(fo->flags&(FILE_READ|FILE_PATH)))return EBADF;
	if(fo->type!=FILE_NORMAL)return EINVAL;
	if(fo->flags&FILE_WRITE)return ETXTBSY;
	file_read_guard*guard=zalloc(sizeof(*guard));
	file_access_entry*spare=zalloc(sizeof(*spare));
	if(!guard||!spare){
		free(guard);
		free(spare);
		return ENOMEM;
	}
	guard->fo=file_ref(fo);
	guard->refs=1;
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	file_access_entry*entry=find(fo,spare),*idle=NULL;
	int error=0;
	if(entry->writers)error=ETXTBSY;
	else if(entry->readers==SIZE_MAX)error=EOVERFLOW;
	else{
		entry->readers++;
		guard->entry=entry;
	}
	if(error)idle=remove_idle(entry);
	spinlock_unlock_irqrestore(&access_lock,flags);
	if(entry!=spare)free(spare);
	free(idle);
	if(error){
		file_unref(guard->fo);
		free(guard);
	}else *out=guard;
	return error;
}

file_read_guard*file_read_guard_ref(file_read_guard*guard){
	if(guard)__atomic_add_fetch(&guard->refs,1,__ATOMIC_RELAXED);
	return guard;
}

void file_read_guard_release(file_read_guard*guard){
	if(!guard)return;
	if(__atomic_sub_fetch(&guard->refs,1,__ATOMIC_ACQ_REL))return;
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	file_access_entry*entry=guard->entry;
	PANIC_IF(!entry->readers,"unbalanced file read guard");
	entry->readers--;
	if(guard->pinned){
		PANIC_IF(!entry->pins,"unbalanced file extent pin");
		entry->pins--;
		__atomic_sub_fetch(&pinned_files,1,__ATOMIC_RELEASE);
	}
	file_access_entry*idle=remove_idle(entry);
	spinlock_unlock_irqrestore(&access_lock,flags);
	free(idle);
	file_unref(guard->fo);
	free(guard);
}

int file_extent_pin_acquire(file*fo,file_read_guard**out){
	if(!fo||!out)return EINVAL;
	*out=NULL;
	if(!(fo->flags&(FILE_READ|FILE_PATH)))return EBADF;
	if(fo->type!=FILE_NORMAL)return EINVAL;
	if(fo->flags&FILE_WRITE)return ETXTBSY;
	file_read_guard*guard=zalloc(sizeof(*guard));
	file_access_entry*spare=zalloc(sizeof(*spare));
	if(!guard||!spare){
		free(guard);
		free(spare);
		return ENOMEM;
	}
	guard->fo=file_ref(fo);
	guard->refs=1;
	guard->pinned=true;
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	file_access_entry*entry=find(fo,spare),*idle=NULL;
	int error=0;
	if(entry->writers)error=ETXTBSY;
	else if(entry->readers==SIZE_MAX||entry->pins==SIZE_MAX)error=EOVERFLOW;
	else{
		entry->readers++;
		entry->pins++;
		__atomic_add_fetch(&pinned_files,1,__ATOMIC_RELEASE);
		guard->entry=entry;
	}
	if(error)idle=remove_idle(entry);
	spinlock_unlock_irqrestore(&access_lock,flags);
	if(entry!=spare)free(spare);
	free(idle);
	if(error){
		file_unref(guard->fo);
		free(guard);
	}else *out=guard;
	return error;
}

bool file_is_extent_pinned(file*fo){
	if(!fo||fo->type!=FILE_NORMAL||!__atomic_load_n(&pinned_files,__ATOMIC_ACQUIRE))return false;
	bool pinned=false;
	uint64_t ino=file_inode_number(fo);
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	for(file_access_entry*entry=entries;entry;entry=entry->next){
		if(entry->owner==fo||(entry->fs==fo->fs&&entry->ino==ino)){
			pinned=entry->pins>0;
			break;
		}
	}
	spinlock_unlock_irqrestore(&access_lock,flags);
	return pinned;
}

file*file_read_guard_file(file_read_guard*guard){
	return guard?guard->fo:NULL;
}

bool gendisk_has_extent_pin(const void*disk){
	if(!disk)return false;
	bool pinned=false;
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	for(file_access_entry*entry=entries;entry;entry=entry->next){
		if(entry->pins>0&&entry->fs&&entry->fs->source==disk){
			pinned=true;
			break;
		}
	}
	spinlock_unlock_irqrestore(&access_lock,flags);
	return pinned;
}

bool gendisk_ino_is_extent_pinned(const void*disk,ino_t ino){
	if(!disk||!__atomic_load_n(&pinned_files,__ATOMIC_ACQUIRE))return false;
	bool pinned=false;
	uintn_t flags=spinlock_lock_irqsave(&access_lock);
	for(file_access_entry*entry=entries;entry;entry=entry->next){
		if(entry->pins>0&&entry->ino==ino&&entry->fs&&entry->fs->source==disk){
			pinned=true;
			break;
		}
	}
	spinlock_unlock_irqrestore(&access_lock,flags);
	return pinned;
}
