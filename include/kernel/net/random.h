/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_NET_RANDOM_H
#define _KERNEL_NET_RANDOM_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>

extern uint32_t net_random_u32(void);
extern uint64_t net_random_hash(const void *data, size_t length);
extern uint64_t net_random_hash_key(const uint64_t key[2], const void *data,
				    size_t length);
extern uint16_t net_random_range(uint16_t first, uint16_t last);

#endif
