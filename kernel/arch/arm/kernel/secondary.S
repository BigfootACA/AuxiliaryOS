/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM32 secondary CPU holding entry
 *
 */

#include<kernel/core/asm.h>

.section .text,"ax"

/* SMP setup is not available yet. Never let an accidentally started CPU run. */
DECL_ASM_FUNC(secondary_cpu_entry)
	cpsid aif
1:	wfi
	b 1b
END_ASM_FUNC(secondary_cpu_entry)
