/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AARCH64_PAN_ASM_H
#define _AARCH64_PAN_ASM_H

.arch_extension pan

/* FEAT_PAN requires SPAN clear; without it SPAN is RES1. */
.macro arm64_sctlr_pan_policy reg,tmp,val
	mrs \tmp, id_aa64mmfr1_el1
	ubfx \tmp, \tmp, #20, #4
	mrs \val, \reg
	cbz \tmp, 1f
	bic \val, \val, #AARCH64_SCTLR_SPAN
	b 2f
1:	orr \val, \val, #AARCH64_SCTLR_SPAN
2:	msr \reg, \val
.endm

.macro arm64_enable_pan tmp
	mrs \tmp, id_aa64mmfr1_el1
	ubfx \tmp, \tmp, #20, #4
	cbz \tmp, 1f
	msr pan, #1
1:
.endm

#endif
