/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Physical ranges that hardware keeps using after a machine handoff. */

#include<errno.h>
#include<kernel/core/kexec.h>
#include<kernel/core/spinlock.h>

#define KEXEC_RESERVED_LIMIT 32U

static spinlock reserved_lock = spinlock_initiator;
static struct {
	uint64_t base;
	uint64_t size;
} reserved[KEXEC_RESERVED_LIMIT];
static size_t reserved_count;
static uint64_t reserved_generation;

int kexec_reserve_physical(uint64_t base, uint64_t size)
{
	int error = 0;
	uintn_t flags;

	if (!size || base > UINT64_MAX - size)
		return EINVAL;
	flags = spinlock_lock_irqsave(&reserved_lock);
	for (size_t i = 0; i < reserved_count; i++)
		if (reserved[i].base == base && reserved[i].size == size)
			goto out;
	if (reserved_count == KEXEC_RESERVED_LIMIT) {
		error = ENOSPC;
		goto out;
	}
	reserved[reserved_count].base = base;
	reserved[reserved_count].size = size;
	reserved_count++;
	reserved_generation++;
out:
	spinlock_unlock_irqrestore(&reserved_lock, flags);
	return error;
}

uint64_t kexec_reserved_generation(void)
{
	return __atomic_load_n(&reserved_generation, __ATOMIC_ACQUIRE);
}

bool kexec_physical_reserved(uint64_t address)
{
	bool found = false;
	uintn_t flags = spinlock_lock_irqsave(&reserved_lock);

	for (size_t i = 0; i < reserved_count && !found; i++)
		found = address >= reserved[i].base && address - reserved[i].base < reserved[i].size;
	spinlock_unlock_irqrestore(&reserved_lock, flags);
	return found;
}
