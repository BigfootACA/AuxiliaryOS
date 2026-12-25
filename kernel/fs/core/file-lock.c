/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "fs.h"
#include "lock-quota.h"
#include <kernel/fs/file-lock.h>
#include <kernel/fs/inode.h>
#include <kernel/task/task.h>
#include <kernel/task/restart.h>
#include <kernel/task/wait-event.h>

typedef struct flock_entry {
	filesystem *filesystem;
	uint64_t ino;
	file *owner;
	unsigned int type;
	uint32_t quota_uid;
	struct flock_entry *next;
} flock_entry;

static spinlock flock_guard = spinlock_initiator;
static wait_queue flock_wait = wait_queue_initiator("flock");
static flock_entry *flock_entries;
static uint64_t flock_generation;

static void flock_changed(void)
{
	__atomic_add_fetch(&flock_generation, 1, __ATOMIC_RELEASE);
}

void file_flock_release(file *owner)
{
	flock_entry **cursor, *removed = NULL;
	if (__atomic_exchange_n(&owner->flock_hook_used, false, __ATOMIC_ACQ_REL)) {
		if (owner->ops && owner->ops->flock)
			(void)owner->ops->flock(owner, FILE_LOCK_UN);
		else if (owner->fs && owner->fs->drv && owner->fs->drv->fs_flock)
			(void)owner->fs->drv->fs_flock(owner, FILE_LOCK_UN);
	}
	uintn_t flags = spinlock_lock_irqsave(&flock_guard);
	for (cursor = &flock_entries; *cursor; cursor = &(*cursor)->next) {
		if ((*cursor)->owner != owner)
			continue;
		removed = *cursor;
		*cursor = removed->next;
		flock_changed();
		break;
	}
	spinlock_unlock_irqrestore(&flock_guard, flags);
	if (removed) {
		file_lock_quota_release(removed->quota_uid);
		free(removed);
		wait_queue_wake_all(&flock_wait);
	}
}

int file_flock(file *owner, unsigned int operation)
{
	unsigned int type = operation & ~FILE_LOCK_NB;
	flock_entry *spare = NULL;
	task *current = task_current();
	uint32_t uid = current ? current->euid : 0;
	uint64_t limit = current ? current->rlimits[TASK_RLIMIT_LOCKS].cur : UINT64_MAX;
	if (type != FILE_LOCK_SH && type != FILE_LOCK_EX && type != FILE_LOCK_UN)
		return EINVAL;
	if (type != FILE_LOCK_UN && !(owner->flags & (FILE_READ | FILE_WRITE)))
		return EBADF;
	if ((owner->ops && owner->ops->flock) ||
	    (owner->fs && owner->fs->drv && owner->fs->drv->fs_flock)) {
		bool used = type == FILE_LOCK_UN &&
			    __atomic_exchange_n(&owner->flock_hook_used, false, __ATOMIC_ACQ_REL);
		int error = owner->ops && owner->ops->flock
				? owner->ops->flock(owner, operation)
				: owner->fs->drv->fs_flock(owner, operation);
		if (!error && type != FILE_LOCK_UN)
			__atomic_store_n(&owner->flock_hook_used, true, __ATOMIC_RELEASE);
		else if (error && used)
			__atomic_store_n(&owner->flock_hook_used, true, __ATOMIC_RELEASE);
		return error;
	}
	for (;;) {
		flock_entry **cursor, *removed = NULL;
		bool conflict = false, already = false, released = false, allocate = false;
		uint64_t generation;
		uintn_t flags = spinlock_lock_irqsave(&flock_guard);
		for (cursor = &flock_entries; *cursor; cursor = &(*cursor)->next) {
			if ((*cursor)->owner != owner)
				continue;
			if ((*cursor)->type == type)
				already = true;
			else {
				removed = *cursor;
				*cursor = removed->next;
				flock_changed();
				released = true;
				if (type != FILE_LOCK_UN && !spare) {
					spare = removed;
					removed = NULL;
				}
			}
			break;
		}
		if (!already && type != FILE_LOCK_UN) {
			for (flock_entry *entry = flock_entries; entry; entry = entry->next) {
				if (entry->filesystem != owner->fs ||
				    entry->ino != file_inode_number(owner))
					continue;
				if (type == FILE_LOCK_EX || entry->type == FILE_LOCK_EX) {
					conflict = true;
					break;
				}
			}
			if (!conflict) {
				if (!spare)
					allocate = true;
				else {
					spare->filesystem = owner->fs;
					spare->ino = file_inode_number(owner);
					spare->owner = owner;
					spare->type = type;
					spare->next = flock_entries;
					flock_entries = spare;
					spare = NULL;
				}
			}
		}
		generation = __atomic_load_n(&flock_generation, __ATOMIC_ACQUIRE);
		spinlock_unlock_irqrestore(&flock_guard, flags);
		if (removed) {
			file_lock_quota_release(removed->quota_uid);
			free(removed);
		}
		if (released)
			wait_queue_wake_all(&flock_wait);
		if (allocate) {
			if (!file_lock_quota_acquire(uid, limit))
				return ENOLCK;
			spare = calloc(1, sizeof(*spare));
			if (!spare) {
				file_lock_quota_release(uid);
				return ENOLCK;
			}
			spare->quota_uid = uid;
			continue;
		}
		if (!conflict) {
			if (spare) {
				file_lock_quota_release(spare->quota_uid);
				free(spare);
			}
			return 0;
		}
		if (operation & FILE_LOCK_NB) {
			if (spare) {
				file_lock_quota_release(spare->quota_uid);
				free(spare);
			}
			return EWOULDBLOCK;
		}
		int error =
		    wait_event(&flock_wait,
			       __atomic_load_n(&flock_generation, __ATOMIC_ACQUIRE) != generation);
		if (error) {
			if (spare) {
				file_lock_quota_release(spare->quota_uid);
				free(spare);
			}
			// one held before is gone, as in Linux, and to be asked for it again does no harm
			if (error == EINTR)
				syscall_restart_mark(SYSCALL_RESTART_SYS);
			return error;
		}
	}
}
