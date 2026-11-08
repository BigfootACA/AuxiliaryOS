// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/net/random.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/time/timer.h>
#include<string.h>

static spinlock net_random_lock = spinlock_initiator;
static uint64_t net_random_key[2];
static uint64_t net_random_counter;

static uint64_t net_random_rotate(uint64_t value, int bits)
{
	return (value << bits) | (value >> (64 - bits));
}

#define NET_RANDOM_ROUND do { \
	v0 += v1; v1 = net_random_rotate(v1, 13); v1 ^= v0; \
	v0 = net_random_rotate(v0, 32); \
	v2 += v3; v3 = net_random_rotate(v3, 16); v3 ^= v2; \
	v0 += v3; v3 = net_random_rotate(v3, 21); v3 ^= v0; \
	v2 += v1; v1 = net_random_rotate(v1, 17); v1 ^= v2; \
	v2 = net_random_rotate(v2, 32); \
} while (0)

static uint64_t net_random_siphash(const uint64_t key[2],
				   const void *data, size_t length)
{
	const uint8_t *input = data;
	uint64_t v0 = UINT64_C(0x736f6d6570736575) ^ key[0];
	uint64_t v1 = UINT64_C(0x646f72616e646f6d) ^ key[1];
	uint64_t v2 = UINT64_C(0x6c7967656e657261) ^ key[0];
	uint64_t v3 = UINT64_C(0x7465646279746573) ^ key[1];
	uint64_t block, tail = (uint64_t)length << 56;
	size_t offset = 0;

	for (; offset + sizeof(block) <= length; offset += sizeof(block)) {
		memcpy(&block, input + offset, sizeof(block));
		v3 ^= block;
		NET_RANDOM_ROUND;
		NET_RANDOM_ROUND;
		v0 ^= block;
	}
	for (size_t index = 0; offset + index < length; index++)
		tail |= (uint64_t)input[offset + index] << (8 * index);
	v3 ^= tail;
	NET_RANDOM_ROUND;
	NET_RANDOM_ROUND;
	v0 ^= tail;
	v2 ^= 0xff;
	NET_RANDOM_ROUND;
	NET_RANDOM_ROUND;
	NET_RANDOM_ROUND;
	NET_RANDOM_ROUND;
	return v0 ^ v1 ^ v2 ^ v3;
}

static void net_random_init(void)
{
	uint8_t seed[sizeof(net_random_key)];
	uint64_t fallback;

	if (hwrng_read_random(seed, sizeof(seed), false)) {
		fallback = timer_read_milliseconds();
		fallback ^= (uint64_t)(uintptr_t)&fallback;
		for (size_t index = 0; index < sizeof(seed); index++)
			seed[index] = (uint8_t)(fallback >> (8 * (index % 8)));
	}
	memcpy(net_random_key, seed, sizeof(net_random_key));
	net_random_counter = timer_read_milliseconds() ^
		(uint64_t)(uintptr_t)seed;
}
KERNEL_CONSTRUCTOR(net_random_init);

uint32_t net_random_u32(void)
{
	uintn_t flags;
	uint64_t counter;
	uint32_t value;

	flags = spinlock_lock_irqsave(&net_random_lock);
	counter = ++net_random_counter;
	value = (uint32_t)net_random_siphash(net_random_key, &counter,
					      sizeof(counter));
	spinlock_unlock_irqrestore(&net_random_lock, flags);
	return value;
}

uint64_t net_random_hash(const void *data, size_t length)
{
	uintn_t flags;
	uint64_t value;

	flags = spinlock_lock_irqsave(&net_random_lock);
	value = net_random_siphash(net_random_key, data, length);
	spinlock_unlock_irqrestore(&net_random_lock, flags);
	return value;
}

uint64_t net_random_hash_key(const uint64_t key[2], const void *data,
			     size_t length)
{
	if (!key)
		return 0;
	return net_random_siphash(key, data, length);
}

uint16_t net_random_range(uint16_t first, uint16_t last)
{
	uint32_t span;
	uint64_t scaled;

	if (last < first) {
		uint16_t swap = first;

		first = last;
		last = swap;
	}
	span = (uint32_t)last - first + 1U;
	scaled = (uint64_t)net_random_u32() * span;
	return first + (uint16_t)(scaled >> 32);
}
