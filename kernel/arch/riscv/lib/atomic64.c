// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/irq.h>

#if defined(__riscv_xlen) && __riscv_xlen == 32
/*
 * RV32 has no 64-bit atomic instructions. Serialise the emulated operations
 * with a 32-bit lock and mask interrupts on the local CPU.
 */
static uint32_t atomic64_lock;

static uintn_t atomic64_enter(void)
{
	uintn_t flags = irq_save();

	while (__atomic_exchange_n(&atomic64_lock, 1U, __ATOMIC_ACQUIRE))
		;
	return flags;
}

static void atomic64_leave(uintn_t flags)
{
	__atomic_store_n(&atomic64_lock, 0U, __ATOMIC_RELEASE);
	irq_restore(flags);
}

static uint64_t atomic64_read(const volatile void *mem)
{
	const volatile uint32_t *words = mem;

	return words[0] | (uint64_t)words[1] << 32;
}

static void atomic64_write(volatile void *mem, uint64_t value)
{
	volatile uint32_t *words = mem;

	words[0] = value;
	words[1] = value >> 32;
}

uint64_t __atomic_load_8(const volatile void *mem, int model)
{
	uint64_t value;
	uintn_t flags;

	(void)model;
	flags = atomic64_enter();
	value = atomic64_read(mem);
	atomic64_leave(flags);
	return value;
}

void __atomic_store_8(volatile void *mem, uint64_t value, int model)
{
	uintn_t flags;

	(void)model;
	flags = atomic64_enter();
	atomic64_write(mem, value);
	atomic64_leave(flags);
}

uint64_t __atomic_exchange_8(volatile void *mem, uint64_t value, int model)
{
	uint64_t old;
	uintn_t flags;

	(void)model;
	flags = atomic64_enter();
	old = atomic64_read(mem);
	atomic64_write(mem, value);
	atomic64_leave(flags);
	return old;
}

bool __atomic_compare_exchange_8(volatile void *mem, void *expected,
				 uint64_t desired, bool weak, int success,
				 int failure)
{
	uint64_t old;
	uintn_t flags;

	(void)weak, (void)success, (void)failure;
	flags = atomic64_enter();
	old = atomic64_read(mem);
	if (old == *(uint64_t *)expected) {
		atomic64_write(mem, desired);
		atomic64_leave(flags);
		return true;
	}
	*(uint64_t *)expected = old;
	atomic64_leave(flags);
	return false;
}

#define atomic64_fetch_op(_name, _op)					\
	uint64_t __atomic_fetch_##_name##_8(volatile void *mem,		\
					    uint64_t value, int model)	\
	{								\
		uint64_t old;						\
		uintn_t flags;						\
									\
		(void)model;						\
		flags = atomic64_enter();				\
		old = atomic64_read(mem);				\
		atomic64_write(mem, old _op value);			\
		atomic64_leave(flags);					\
		return old;						\
	}

atomic64_fetch_op(add, +)
atomic64_fetch_op(sub, -)
atomic64_fetch_op(and, &)
atomic64_fetch_op(or, |)
atomic64_fetch_op(xor, ^)
#endif
