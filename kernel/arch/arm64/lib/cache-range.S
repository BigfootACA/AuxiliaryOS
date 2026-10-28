/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<asm.h>
#include<kernel/core/asm.h>

.section .text,"ax",@progbits
.balign 16

/* x0=first aligned line, x1=exclusive end, x2=line size, x3=complete. */
.macro cache_range name,operation
DECL_ASM_FUNC(\name)
.global \name\()_start,\name\()_end
\name\()_start:
	and x5, x3, #1
	cmp x0, x1
	b.hs .Lcache_range_complete\@
	lsl x3, x2, #3
.Lcache_range_group\@:
	sub x4, x1, x0
	cmp x4, x3
	b.lo .Lcache_range_tail\@
	dc \operation, x0
	add x0, x0, x2
	dc \operation, x0
	add x0, x0, x2
	dc \operation, x0
	add x0, x0, x2
	dc \operation, x0
	add x0, x0, x2
	dc \operation, x0
	add x0, x0, x2
	dc \operation, x0
	add x0, x0, x2
	dc \operation, x0
	add x0, x0, x2
	dc \operation, x0
	add x0, x0, x2
	cmp x0, x1
	b.lo .Lcache_range_group\@
	b .Lcache_range_complete\@
.Lcache_range_tail\@:
	dc \operation, x0
	sub x4, x1, x0
	cmp x4, x2
	b.ls .Lcache_range_complete\@
	add x0, x0, x2
	b .Lcache_range_tail\@
.Lcache_range_complete\@:
	cbz x5, .Lcache_range_return\@
	dsb sy
.Lcache_range_return\@:
	ret
\name\()_end:
END_ASM_FUNC(\name)
.endm

cache_range arm64_cache_wb_inv_range,civac
cache_range arm64_cache_wb_range,cvac
cache_range arm64_cache_inv_range,ivac

.section .note.GNU-stack,"",@progbits
