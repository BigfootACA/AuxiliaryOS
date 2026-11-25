/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Physical ranges that hardware keeps using after a machine handoff. */

#include<errno.h>
#include<kernel/core/kexec.h>
#include<kernel/core/spinlock.h>

static spinlock reserved_lock = spinlock_initiator;
static struct {
	uint64_t base;
	uint64_t size;
} reserved[KEXEC_RESERVED_MAX];
static size_t reserved_count;
static uint64_t reserved_generation;
static struct {
	uint64_t base;
	uint64_t size;
} sealed[KEXEC_RESERVED_SEAL_MAX];
static size_t sealed_count;
static bool sealed_active;
static bool sealed_exclusive;

static bool ranges_overlap(uint64_t first, uint64_t first_size, uint64_t second, uint64_t second_size)
{
	return first < second + second_size && second < first + first_size;
}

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
	if (sealed_active) {
		if (sealed_exclusive) {
			error = EBUSY;
			goto out;
		}
		for (size_t i = 0; i < sealed_count; i++)
			if (ranges_overlap(base, size, sealed[i].base, sealed[i].size)) {
				error = EBUSY;
				goto out;
			}
	}
	if (reserved_count == KEXEC_RESERVED_MAX) {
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

int kexec_reserved_seal(const kexec_reserved_range*ranges,size_t count,const uint64_t*generation)
{
	int error = 0;
	uintn_t flags;

	if (count > KEXEC_RESERVED_SEAL_MAX)
		return E2BIG;
	if (count && !ranges)
		return EINVAL;
	for (size_t i = 0; i < count; i++)
		if (!ranges[i].size || ranges[i].base > UINT64_MAX - ranges[i].size)
			return EINVAL;
	flags = spinlock_lock_irqsave(&reserved_lock);
	if (sealed_active) {
		error = EBUSY;
		goto out;
	}
	if (generation && *generation != reserved_generation) {
		error = ESTALE;
		goto out;
	}
	for (size_t i = 0; i < count && !error; i++)
		for (size_t j = 0; j < reserved_count; j++)
			if (ranges_overlap(ranges[i].base, ranges[i].size, reserved[j].base, reserved[j].size)) {
				error = EADDRINUSE;
				break;
			}
	if (!error) {
		for (size_t i = 0; i < count; i++)
			sealed[i] = (typeof(sealed[0])){
				.base = ranges[i].base,
				.size = ranges[i].size,
			};
		sealed_count = count;
		sealed_active = true;
		sealed_exclusive = generation != NULL;
	}
out:
	spinlock_unlock_irqrestore(&reserved_lock, flags);
	return error;
}

void kexec_reserved_unseal(void)
{
	uintn_t flags = spinlock_lock_irqsave(&reserved_lock);

	sealed_active = false;
	sealed_exclusive = false;
	sealed_count = 0;
	spinlock_unlock_irqrestore(&reserved_lock, flags);
}

int kexec_reserved_snapshot(kexec_reserved_range*out,size_t capacity,size_t*count,uint64_t*generation)
{
	int error = 0;
	uintn_t flags;

	if (!count)
		return EINVAL;
	flags = spinlock_lock_irqsave(&reserved_lock);
	*count = reserved_count;
	if (generation)
		*generation = reserved_generation;
	if (reserved_count > capacity)
		error = ENOSPC;
	else if (!out && reserved_count)
		error = EINVAL;
	else
		for (size_t i = 0; i < reserved_count; i++)
			out[i] = (kexec_reserved_range){
				.base = reserved[i].base,
				.size = reserved[i].size,
			};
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

bool kexec_physical_reserved_range(uint64_t address, size_t size)
{
	uint64_t end;

	if (!size || address > UINT64_MAX - size)
		return true;
	end = address + size;
	for (uint64_t at = address; at < end;) {
		bool covered;
		uint64_t extent = kexec_physical_reserved_extent(at, end - at, &covered);

		if (covered)
			return true;
		if (!extent || extent > end - at)
			return true;
		at += extent;
	}
	return false;
}

uint64_t kexec_physical_reserved_extent(uint64_t address, uint64_t limit, bool *covered)
{
	bool found = false;
	uint64_t extent = limit;
	uintn_t flags = spinlock_lock_irqsave(&reserved_lock);

	/* Overlapping reservations only shorten the extent, never misreport it. */
	for (size_t i = 0; i < reserved_count; i++) {
		uint64_t offset = address - reserved[i].base;

		if (address >= reserved[i].base && offset < reserved[i].size) {
			found = true;
			extent = MIN(extent, reserved[i].size - offset);
		} else if (reserved[i].base > address) {
			extent = MIN(extent, reserved[i].base - address);
		}
	}
	spinlock_unlock_irqrestore(&reserved_lock, flags);
	*covered = found;
	return extent;
}
