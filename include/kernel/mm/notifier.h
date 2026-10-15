/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_NOTIFIER_H
#define KERNEL_MM_NOTIFIER_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>

struct mm_struct;
typedef struct mm_notifier mm_notifier;

typedef enum mm_invalidation_event{
	MM_INVALIDATE_UNMAP,
	MM_INVALIDATE_PROTECT,
	MM_INVALIDATE_COW,
	MM_INVALIDATE_CLONE,
	MM_INVALIDATE_MOVE,
	MM_INVALIDATE_RECLAIM,
	MM_INVALIDATE_MIGRATE,
	MM_INVALIDATE_FILE,
	MM_INVALIDATE_RELEASE,
	MM_INVALIDATE_POPULATE,
}mm_invalidation_event;

typedef struct mm_invalidation{
	struct mm_struct*mm;
	uintn_t start;
	uintn_t end;
	mm_invalidation_event event;
	uint64_t sequence;
	bool active;
}mm_invalidation;

/* Both callbacks run with mm->lock held: no sleeping, allocation, source-MM
 * recursion or unregister. start revokes secondary translations before the
 * caller changes PTEs. end prevents reinstall throughout the whole interval.
 * A failed start must balance its own partial work; earlier successful starts
 * receive end even when the operation aborts. RELEASE cannot abort teardown. */
typedef struct mm_notifier_ops{
	int(*start)(mm_notifier*subscription,const mm_invalidation*range);
	void(*end)(mm_notifier*subscription,const mm_invalidation*range);
}mm_notifier_ops;

struct mm_notifier{
	struct mm_struct*mm;
	mm_notifier*next;
	const mm_notifier_ops*ops;
	void*private;
	uintn_t start;
	uintn_t end;
	uint64_t active_sequence;
};

/* Subscription storage is caller-owned and initially zeroed; the owner
 * serializes register/unregister on that storage. The subscription
 * retains the mm object, not its mappings. Unregister waits for callbacks and
 * must run without mm->lock before subscription storage is destroyed. */
extern int mm_notifier_register(struct mm_struct*mm,mm_notifier*subscription);
extern void mm_notifier_unregister(mm_notifier*subscription);

#endif
