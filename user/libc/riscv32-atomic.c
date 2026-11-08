// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stddef.h>
#include <stdint.h>

/*
 * The toolchain has no RISCV32 compiler-rt builtins. Emulate the 64-bit
 * atomics the user land needs with a 32-bit spinlock.
 */

static uint32_t atomic_lock_word;

static void atomic_lock(void)
{
	while (__atomic_exchange_n(&atomic_lock_word, 1U, __ATOMIC_ACQUIRE))
		;
}

static void atomic_unlock(void)
{
	__atomic_store_n(&atomic_lock_word, 0U, __ATOMIC_RELEASE);
}

void riscv32_atomic_load(size_t, const volatile void *, void *, int)
	__asm__("__atomic_load");

void riscv32_atomic_load(size_t size, const volatile void *mem, void *value,
			 int model)
{
	(void)model;
	atomic_lock();
	__builtin_memcpy(value, (const void *)mem, size);
	atomic_unlock();
}

void riscv32_atomic_store(size_t, volatile void *, void *, int)
	__asm__("__atomic_store");

void riscv32_atomic_store(size_t size, volatile void *mem, void *value,
			  int model)
{
	(void)model;
	atomic_lock();
	__builtin_memcpy((void *)mem, value, size);
	atomic_unlock();
}

uint64_t __atomic_load_8(const volatile void *mem, int model)
{
	uint64_t value;

	(void)model;
	atomic_lock();
	__builtin_memcpy(&value, (const void *)mem, sizeof(value));
	atomic_unlock();
	return value;
}

void __atomic_store_8(volatile void *mem, uint64_t value, int model)
{
	(void)model;
	atomic_lock();
	__builtin_memcpy((void *)mem, &value, sizeof(value));
	atomic_unlock();
}

uint64_t __atomic_fetch_add_8(volatile void *mem, uint64_t value, int model)
{
	uint64_t old, new_value;

	(void)model;
	atomic_lock();
	__builtin_memcpy(&old, (const void *)mem, sizeof(old));
	new_value = old + value;
	__builtin_memcpy((void *)mem, &new_value, sizeof(new_value));
	atomic_unlock();
	return old;
}
