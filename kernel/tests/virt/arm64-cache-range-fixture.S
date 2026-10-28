/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>
#include"arm64-cache-range-contract.h"

.section .rodata.cache_range_fixture,"a",@progbits
.balign 2048
.global cache_range_vectors_start,cache_range_vectors_end,cache_range_vectors_exit
cache_range_vectors_start:
.rept 8
	b .Lcache_range_bad
	.balign 128
.endr
	b .Lcache_range_sync
	.balign 128
.rept 7
	b .Lcache_range_bad
	.balign 128
.endr

/* EL0 UCI=0 traps the production cache instruction before its memory effects.
 * Preserve helper scratch registers x0..x4 and record its actual operand. */
.Lcache_range_sync:
	mrs x9, esr_el1
	ubfx x10, x9, #26, #6
	cmp x10, #CACHE_RANGE_EC_SVC64
	b.eq .Lcache_range_success
	cmp x10, #CACHE_RANGE_EC_SYS64
	b.eq .Lcache_range_operation
	/* IVAC is privileged and may report an undefined instruction at EL0. */
	cbnz x10, .Lcache_range_bad
.Lcache_range_operation:
	mrs x9, elr_el1
	cmp x9, x22
	b.lo .Lcache_range_bad
	cmp x9, x23
	b.hs .Lcache_range_bad
	ldr w10, [x9]
	mov w11, w24
	cmp w10, w11
	b.ne .Lcache_range_bad
	cmp x21, #CACHE_RANGE_TRACE_MAX
	b.hs .Lcache_range_bad
	str x0, [x20, x21, lsl #3]
	add x21, x21, #1
	add x9, x9, #4
	msr elr_el1, x9
	eret
.Lcache_range_success:
	hvc #HYP_HVC_IMM
	b .Lcache_range_success
.Lcache_range_bad:
	hvc #CACHE_RANGE_BAD_HVC
	b .Lcache_range_bad
cache_range_vectors_exit:
	svc #0
	b .
.ltorg
cache_range_vectors_end:

.section .note.GNU-stack,"",@progbits
