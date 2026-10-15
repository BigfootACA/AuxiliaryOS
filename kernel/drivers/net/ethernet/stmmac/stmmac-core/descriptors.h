/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef STMMAC_DESCRIPTORS_H
#define STMMAC_DESCRIPTORS_H

#include "../stmmac.h"
#include <string.h>
#include <platform.h>

static inline void stmmac_desc_publish(uint32_t *word, uint32_t value)
{
	__atomic_thread_fence(__ATOMIC_RELEASE);
	mem_barrier();
	__atomic_store_n(word, htole32(value), __ATOMIC_RELAXED);
}

static inline uint32_t stmmac_desc_word(const uint32_t *word)
{
	return le32toh(__atomic_load_n(word, __ATOMIC_RELAXED));
}

static inline bool stmmac_desc_owned(const uint32_t *word)
{
	bool owned = !!(stmmac_desc_word(word) & BIT(31));

	if (!owned) {
		mem_barrier();
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
	}
	return owned;
}

#endif
