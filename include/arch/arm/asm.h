/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 registers bits and asm functions template
 *
 */

#ifndef _ARM_ASM_H
#define _ARM_ASM_H
#ifdef _ASM_FILE

#define UNREL_ADDR(_var,_out,_reg)\
	add _reg, pc, #8;\
	ldr _out, [_reg];\
	add _out, _out, _reg;\
	add pc, _reg, #4;\
	.long _var - .
#define OUT_SYSREG(name,reg,val)\
	DECL_ASM_FUNC(arm_##name)\
		msr reg, val; isb; ret;
#define RO_SYSREG(name,reg)\
	DECL_ASM_FUNC(arm_read_##name)\
		mrs r0, reg; isb; ret;
#define WO_SYSREG(name,reg) OUT_SYSREG(write_##name,reg,x0)
#define RW_SYSREG(name,reg)\
	RO_SYSREG(name,reg)\
	WO_SYSREG(name,reg)
#endif
#endif
