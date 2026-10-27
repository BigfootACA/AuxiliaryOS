/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<asm.h>
#include<kernel/core/asm.h>

.section .text,"ax",@progbits
.balign 16

/* x0=first aligned line, x1=exclusive end, x2=line size. Keep every CIVAC
 * and the complete system barrier; no per-line calls or shared state. */
DECL_ASM_FUNC(arm64_cache_wb_inv_range)
.global arm64_cache_wb_inv_range_start,arm64_cache_wb_inv_range_end
arm64_cache_wb_inv_range_start:
	and x5, x3, #1
	cmp x0, x1
	b.hs .Lcache_range_complete
	lsl x3, x2, #3
.Lcache_range_group:
	sub x4, x1, x0
	cmp x4, x3
	b.lo .Lcache_range_tail
	dc civac, x0
	add x0, x0, x2
	dc civac, x0
	add x0, x0, x2
	dc civac, x0
	add x0, x0, x2
	dc civac, x0
	add x0, x0, x2
	dc civac, x0
	add x0, x0, x2
	dc civac, x0
	add x0, x0, x2
	dc civac, x0
	add x0, x0, x2
	dc civac, x0
	add x0, x0, x2
	cmp x0, x1
	b.lo .Lcache_range_group
	b .Lcache_range_complete
.Lcache_range_tail:
	dc civac, x0
	sub x4, x1, x0
	cmp x4, x2
	b.ls .Lcache_range_complete
	add x0, x0, x2
	b .Lcache_range_tail
.Lcache_range_complete:
	cbz x5, .Lcache_range_return
	dsb sy
.Lcache_range_return:
	ret
arm64_cache_wb_inv_range_end:
END_ASM_FUNC(arm64_cache_wb_inv_range)

.section .note.GNU-stack,"",@progbits
