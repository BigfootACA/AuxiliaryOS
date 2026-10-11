/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_CACHE_OPS_H
#define ARCH_ARM64_CACHE_OPS_H

#ifdef _ASM_FILE
/* IRQs are masked and the caller owns all local cache state. Keeps x0 and
 * x18-x30 intact; disables allocation, then cleans/invalidate every data/
 * unified cache through LoC, including the FEAT_CCIDX geometry. No stack use. */
.macro arm64_stop_data_cache
	mrs x1, sctlr_el1
	bic x1, x1, #4
	dsb sy
	msr sctlr_el1, x1
	isb
	mrs x16, csselr_el1
	mrs x1, clidr_el1
	ubfx x15, x1, #24, #3
	mov x14, #0
	mrs x2, id_aa64mmfr2_el1
	ubfx x17, x2, #20, #4
.Lcache_level\@:
	cmp x14, x15
	b.hs .Lcache_done\@
	add x2, x14, x14, lsl #1
	lsr x2, x1, x2
	and x2, x2, #7
	cmp x2, #2
	b.lo .Lnext_cache\@
	lsl x2, x14, #1
	msr csselr_el1, x2
	isb
	mrs x2, ccsidr_el1
	and w5, w2, #7
	add w5, w5, #4
	cbnz x17, .Lcache_extended\@
	ubfx x3, x2, #3, #10
	ubfx x4, x2, #13, #15
	b .Lcache_geometry\@
.Lcache_extended\@:
	ubfx x3, x2, #3, #21
	ubfx x4, x2, #32, #24
.Lcache_geometry\@:
	clz w7, w3
.Lcache_way\@:
	mov x6, x4
.Lcache_set\@:
	lsl w8, w3, w7
	lsl x9, x6, x5
	orr x8, x8, x9
	orr x8, x8, x14, lsl #1
	dc cisw, x8
	subs x6, x6, #1
	b.ge .Lcache_set\@
	subs x3, x3, #1
	b.ge .Lcache_way\@
	dsb sy
.Lnext_cache\@:
	add x14, x14, #1
	b .Lcache_level\@
.Lcache_done\@:
	msr csselr_el1, x16
	dsb sy
.endm
#endif
#endif
