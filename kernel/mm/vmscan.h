/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _MM_VMSCAN_H
#define _MM_VMSCAN_H
#include<stdint.h>

enum file_lru_stat{FILE_LRU_ACTIVE,FILE_LRU_INACTIVE,FILE_LRU_DIRECT,FILE_LRU_KSWAPD};

extern uint64_t mm_file_lru_stat(enum file_lru_stat stat);
#endif
