/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _MM_VMSCAN_H
#define _MM_VMSCAN_H
#include<stdint.h>

struct address_space;
enum file_lru_stat{FILE_LRU_ACTIVE,FILE_LRU_INACTIVE,FILE_LRU_DIRECT,FILE_LRU_KSWAPD};

extern uint64_t mm_file_lru_stat(enum file_lru_stat stat);
#ifdef CONFIG_MM_SELFTEST
/* Runs in a scan that has looked up the mapping of a folio and is about to use it. */
extern void vmscan_test_set_remove_hook(void(*hook)(struct address_space*m));
#endif
#endif
