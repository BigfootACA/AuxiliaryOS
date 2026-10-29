/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel bootstrap memory space
 *
 */

#include<defines.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

// kernel running stack
.section .setup.stack,"aw"
DECL_ASM_VAR(setup_stack)
	.org KERNEL_STACK_SIZE
END_ASM_VAR(setup_stack)

// kernel running heap (for malloc/free)
.section .setup.heap,"awx"
DECL_ASM_VAR(setup_heap)
	.org 0x200000 // 2MiB
END_ASM_VAR(setup_heap)

// symbols table placeholder
.section .symbols,"a"
DECL_ASM_VAR(symbols)
	.org 0x220000 // 2MiB + 128KiB
END_ASM_VAR(symbols)
