/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MM_READAHEAD_H
#define _KERNEL_MM_READAHEAD_H
#include<defines.h>
#include<stdint.h>
#include<kernel/core/spinlock.h>

#define FILE_RA_MAX_PAGES (128U*1024U/PAGE_SIZE)
/* Per open file description. A zero page budget disables speculation. */
struct file_ra_state{
	spinlock lock;
	uint64_t start,previous;
	unsigned size,ra_pages;
};
#endif
