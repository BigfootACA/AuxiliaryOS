/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "fs.h"
#include "lock-quota.h"
#include <kernel/fs/record-lock.h>
#include <kernel/fs/inode.h>
#include <kernel/task/fd.h>
#include <kernel/task/task.h>
#include <kernel/task/restart.h>
#include <kernel/task/wait-event.h>

typedef struct record_entry {
	filesystem *filesystem;
	uint64_t ino;
	void *owner;
	int64_t start, end;
	uint32_t quota_uid;
	uint64_t pid_namespaces[PID_NS_MAX];
	uint32_t pid_numbers[PID_NS_MAX];
	int type;
	bool ofd;
	struct record_entry *next;
} record_entry;

typedef struct record_waiter {
	void *owner;
	file *file;
	record_request request;
	struct record_waiter *next;
} record_waiter;

static spinlock record_guard = spinlock_initiator;
static wait_queue record_wait = wait_queue_initiator("record-lock");
static record_entry *records;
static record_waiter *waiters;
static uint64_t record_generation;

static int (*record_hook(file *fo))(file *, void *, struct fd_snapshot *, record_request *,
				    unsigned int)
{
	if (fo->ops && fo->ops->record_lock)
		return fo->ops->record_lock;
	if (fo->fs && fo->fs->drv)
		return fo->fs->drv->fs_record_lock;
	return NULL;
}

static bool same_owner(record_entry *entry, void *owner, bool ofd)
{
	return entry->owner == owner && entry->ofd == ofd;
}

static bool same_inode(record_entry *entry, file *fo)
{
	return entry->filesystem == fo->fs && entry->ino == file_inode_number(fo);
}

static record_entry *find_conflict(file *fo, void *owner, record_request *request)
{
	record_entry *best = NULL;
	for (record_entry *entry = records; entry; entry = entry->next) {
		if (!same_inode(entry, fo) ||
		    (request->type == RECORD_UNLOCK ? !same_owner(entry, owner, request->ofd)
						    : same_owner(entry, owner, request->ofd)) ||
		    entry->end < request->start || entry->start > request->end ||
		    (entry->type == RECORD_READ && request->type == RECORD_READ))
			continue;
		if (!best || entry->start < best->start)
			best = entry;
	}
	return best;
}

static void changed(void)
{
	__atomic_add_fetch(&record_generation, 1, __ATOMIC_RELEASE);
}

static bool deadlocked(void *owner, void *blocker)
{
	for (unsigned depth = 0; depth < 64; depth++) {
		if (blocker == owner)
			return true;
		record_waiter *waiter;
		for (waiter = waiters; waiter; waiter = waiter->next)
			if (waiter->owner == blocker)
				break;
		if (!waiter)
			return false;
		record_entry *conflict =
		    find_conflict(waiter->file, waiter->owner, &waiter->request);
		if (!conflict || conflict->ofd)
			return false;
		blocker = conflict->owner;
	}
	return false;
}

static void free_records(record_entry *entries)
{
	while (entries) {
		record_entry *next = entries->next;
		file_lock_quota_release(entries->quota_uid);
		free(entries);
		entries = next;
	}
}

static void drop_record(record_entry **cursor, record_entry **discarded)
{
	record_entry *entry = *cursor;
	*cursor = entry->next;
	entry->next = *discarded;
	*discarded = entry;
}

static bool adjacent(record_entry *entry, int64_t start, int64_t end)
{
	return entry->start <= end + (end < INT64_MAX) &&
	       start <= entry->end + (entry->end < INT64_MAX);
}

static unsigned range_needed(file *fo, void *owner, record_request *request,
			     int64_t *range_start, int64_t *range_end)
{
	int64_t start = request->start, end = request->end;
	bool expanded;
	if (request->type != RECORD_UNLOCK) {
		do {
			expanded = false;
			for (record_entry *entry = records; entry; entry = entry->next) {
				if (!same_inode(entry, fo) ||
				    !same_owner(entry, owner, request->ofd) ||
				    entry->type != request->type || !adjacent(entry, start, end))
					continue;
				if (entry->start < start)
					start = entry->start, expanded = true;
				if (entry->end > end)
					end = entry->end, expanded = true;
			}
		} while (expanded);
	}
	unsigned needed = request->type != RECORD_UNLOCK, reusable = 0;
	for (record_entry *entry = records; entry; entry = entry->next) {
		if (!same_inode(entry, fo) || !same_owner(entry, owner, request->ofd) ||
		    entry->end < start || entry->start > end)
			continue;
		if (entry->start < start && entry->end > end)
			needed++;
		else if (entry->start >= start && entry->end <= end)
			reusable++;
	}
	*range_start = start;
	*range_end = end;
	return needed > reusable ? needed - reusable : 0;
}

static record_entry *take_record(record_entry **discarded, record_entry **first,
				 record_entry **second)
{
	record_entry *entry;
	if (*discarded) {
		entry = *discarded;
		*discarded = entry->next;
	} else if (*first) {
		entry = *first;
		*first = NULL;
	} else {
		entry = *second;
		*second = NULL;
	}
	return entry;
}

static bool replace_range(file *fo, void *owner, record_request *request, int64_t start,
			  int64_t end, record_entry **first, record_entry **second,
			  record_entry **discarded)
{
	bool modified = false;
	for (record_entry **cursor = &records; *cursor;) {
		record_entry *entry = *cursor;
		if (same_inode(entry, fo) && same_owner(entry, owner, request->ofd) &&
		    entry->start >= start && entry->end <= end) {
			drop_record(cursor, discarded);
			modified = true;
		} else
			cursor = &entry->next;
	}
	for (record_entry **cursor = &records; *cursor;) {
		record_entry *entry = *cursor;
		if (!same_inode(entry, fo) || !same_owner(entry, owner, request->ofd) ||
		    entry->end < start || entry->start > end) {
			cursor = &entry->next;
			continue;
		}
		modified = true;
		if (entry->start < start && entry->end > end) {
			record_entry *right = take_record(discarded, first, second);
			uint32_t uid = right->quota_uid;
			*right = *entry;
			right->quota_uid = uid;
			right->start = end + 1;
			right->next = entry->next;
			entry->next = right;
			entry->end = start - 1;
			cursor = &right->next;
		} else if (entry->start < start) {
			entry->end = start - 1;
			cursor = &entry->next;
		} else if (entry->end > end) {
			entry->start = end + 1;
			cursor = &entry->next;
		}
	}
	if (request->type != RECORD_UNLOCK) {
		record_entry *entry = take_record(discarded, first, second);
		uint32_t uid = entry->quota_uid;
		*entry = (record_entry){
		    .filesystem = fo->fs,
		    .ino = file_inode_number(fo),
		    .owner = owner,
		    .start = start,
		    .end = end,
		    .quota_uid = uid,
		    .type = request->type,
		    .ofd = request->ofd,
		    .next = records,
		};
		for (unsigned index = 0; index < PID_NS_MAX; index++) {
			entry->pid_namespaces[index] = request->pid_numbers[index].instance;
			entry->pid_numbers[index] = request->pid_numbers[index].pid;
		}
		records = entry;
		modified = true;
	}
	return modified;
}

int file_record_test(file *fo, void *process, record_request *request)
{
	int (*hook)(file *, void *, struct fd_snapshot *, record_request *, unsigned int) =
	    record_hook(fo);
	if (hook)
		return hook(fo, process, NULL, request, RECORD_TEST);
	void *owner = request->ofd ? (void *)fo : process;
	uintn_t flags = spinlock_lock_irqsave(&record_guard);
	record_entry *entry = find_conflict(fo, owner, request);
	if (entry) {
		request->type = entry->type;
		request->start = entry->start;
		request->end = entry->end;
		request->pid = entry->ofd ? -1 : 0;
		if (!entry->ofd)
			for (unsigned index = 0; index < PID_NS_MAX; index++) {
				if (entry->pid_namespaces[index] == request->query_namespace &&
				    request->query_namespace) {
					request->pid = entry->pid_numbers[index];
					break;
				}
			}
	} else
		request->type = RECORD_UNLOCK;
	spinlock_unlock_irqrestore(&record_guard, flags);
	return 0;
}

int file_record_set(struct fd_snapshot *snapshot, record_request *request, bool wait)
{
	file *fo = snapshot->file;
	fd_table *table = snapshot->table;
	int (*hook)(file *, void *, struct fd_snapshot *, record_request *, unsigned int) =
	    record_hook(fo);
	if (hook)
		return hook(fo, table, snapshot, request, wait ? RECORD_WAIT : RECORD_SET);
	void *owner = request->ofd ? (void *)fo : (void *)table;
	task *current = task_current();
	uint32_t uid = current ? current->euid : 0;
	uint64_t limit = current ? current->rlimits[TASK_RLIMIT_LOCKS].cur : UINT64_MAX;
	record_entry *first = NULL, *second = NULL;
	int error = 0;
	for (;;) {
		record_waiter waiter = {.owner = owner, .file = fo, .request = *request};
		record_entry *discarded = NULL, *conflict;
		uint64_t generation;
		bool modified = false;
		if (!request->ofd) {
			spinlock_lock(&table->lock);
			fd_entry *slot = &table->fds[snapshot->fd];
			if (slot->f != fo || slot->generation != snapshot->generation) {
				spinlock_unlock(&table->lock);
				error = EBADF;
				break;
			}
		}
		uintn_t flags = spinlock_lock_irqsave(&record_guard);
		conflict =
		    request->type == RECORD_UNLOCK ? NULL : find_conflict(fo, owner, request);
		if (!conflict) {
			int64_t start, end;
			unsigned needed = range_needed(fo, owner, request, &start, &end);
			if (needed > (unsigned)(!!first + !!second)) {
				spinlock_unlock_irqrestore(&record_guard, flags);
				if (!request->ofd)
					spinlock_unlock(&table->lock);
				if (!file_lock_quota_acquire(uid, limit)) {
					error = ENOLCK;
					break;
				}
				record_entry *spare = calloc(1, sizeof(*spare));
				if (!spare) {
					file_lock_quota_release(uid);
					error = ENOLCK;
					break;
				}
				spare->quota_uid = uid;
				if (!first)
					first = spare;
				else
					second = spare;
				continue;
			}
			modified = replace_range(fo, owner, request, start, end, &first, &second,
						 &discarded);
			if (modified)
				changed();
		} else if (!wait)
			error = EAGAIN;
		else if (!request->ofd && !conflict->ofd && deadlocked(owner, conflict->owner))
			error = EDEADLK;
		else if (!request->ofd) {
			waiter.next = waiters;
			waiters = &waiter;
		}
		generation = __atomic_load_n(&record_generation, __ATOMIC_ACQUIRE);
		spinlock_unlock_irqrestore(&record_guard, flags);
		if (!request->ofd)
			spinlock_unlock(&table->lock);
		free_records(discarded);
		if (modified)
			wait_queue_wake_all(&record_wait);
		if (!conflict || error)
			break;
		error = wait_event(&record_wait, __atomic_load_n(&record_generation,
								 __ATOMIC_ACQUIRE) != generation);
		if (!request->ofd) {
			flags = spinlock_lock_irqsave(&record_guard);
			record_waiter **cursor = &waiters;
			while (*cursor && *cursor != &waiter)
				cursor = &(*cursor)->next;
			if (*cursor)
				*cursor = waiter.next;
			spinlock_unlock_irqrestore(&record_guard, flags);
		}
		if (error == EINTR)
			syscall_restart_mark(SYSCALL_RESTART_SYS);
		if (error)
			break;
	}
	if (first)
		free_records(first);
	if (second)
		free_records(second);
	return error;
}

static void release_records(file *fo, void *owner, bool ofd)
{
	record_entry *discarded = NULL;
	uintn_t flags = spinlock_lock_irqsave(&record_guard);
	for (record_entry **cursor = &records; *cursor;) {
		if (same_inode(*cursor, fo) && same_owner(*cursor, owner, ofd))
			drop_record(cursor, &discarded);
		else
			cursor = &(*cursor)->next;
	}
	if (discarded)
		changed();
	spinlock_unlock_irqrestore(&record_guard, flags);
	if (discarded) {
		free_records(discarded);
		wait_queue_wake_all(&record_wait);
	}
}

void file_record_close(file *fo, void *process)
{
	int (*hook)(file *, void *, struct fd_snapshot *, record_request *, unsigned int) =
	    record_hook(fo);
	if (hook)
		(void)hook(fo, process, NULL, NULL, RECORD_CLOSE);
	else
		release_records(fo, process, false);
}

void file_record_release(file *fo)
{
	int (*hook)(file *, void *, struct fd_snapshot *, record_request *, unsigned int) =
	    record_hook(fo);
	if (hook)
		(void)hook(fo, NULL, NULL, NULL, RECORD_RELEASE);
	else
		release_records(fo, fo, true);
}
