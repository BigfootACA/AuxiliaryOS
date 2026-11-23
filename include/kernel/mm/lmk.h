/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_MM_LMK_H
#define KERNEL_MM_LMK_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct mm_lmk_status{
	bool low;
	uint64_t episode;
	uint64_t claimed;
	uint64_t released;
	uint64_t timed_out;
	uint64_t sequence;
}mm_lmk_status;

typedef void(*mm_lmk_state_notify_fn)(const mm_lmk_status*status);
typedef void(*mm_lmk_event_notify_fn)(const mm_lmk_status*status,const char*kind);

/* Called after an ordinary order-0 direct-reclaim attempt. */
extern void mm_lmk_post_reclaim(unsigned order,uint32_t alloc_flags,bool unrestricted);
extern void mm_lmk_status_get(mm_lmk_status*status);
extern void mm_lmk_bind_publishers(
	mm_lmk_state_notify_fn state_notify,mm_lmk_event_notify_fn event_notify
);

#ifdef CONFIG_MM_SELFTEST
extern void mm_lmk_test_begin(void);
extern void mm_lmk_test_finish(void);
extern void mm_lmk_test_post_reclaim(
	unsigned order,uint32_t alloc_flags,bool unrestricted,
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
);
extern void mm_lmk_test_run(
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
);
#endif

#endif
