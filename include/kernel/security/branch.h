/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_BRANCH_H
#define _KERNEL_SECURITY_BRANCH_H

#include <kernel/core/initdata.h>

/* Boot-only jump labels: patch before secondary CPUs or policy users exist. */
#if WORD_SIZE == 8
#define SECURITY_ASM_PTR ".quad "
#else
#define SECURITY_ASM_PTR ".long "
#endif

#if defined(__x86_64__)
#define SECURITY_ASM_NOP ".byte 0x0f,0x1f,0x44,0x00,0x00\n"
#elif defined(__aarch64__) || defined(__arm__)
#define SECURITY_ASM_NOP "nop\n"
#elif defined(__riscv)
#define SECURITY_ASM_NOP ".option push\n.option norvc\nnop\n.option pop\n"
#endif

#ifdef __riscv
#define SECURITY_ASM_ALIGN ".balign 4\n"
#else
#define SECURITY_ASM_ALIGN ""
#endif

#if defined(__arm__)
#define security_hook_active(name) ({ \
	__label__ active, done; \
	bool result = false; \
	__asm__ goto( \
		SECURITY_ASM_ALIGN "1: " SECURITY_ASM_NOP \
		".pushsection .data.security_branch,\"aw\"\n.balign 8\n" \
		"2: " SECURITY_ASM_PTR "1b, %l[active], security_hook_table + %c[off]\n.popsection\n" \
		".pushsection .init.data,\"aw\"\n.balign 8\n" \
			SECURITY_ASM_PTR "%c[type], 2b\n.popsection\n" \
			: : [off] "i" (__builtin_offsetof(__typeof__(security_hook_table), name.count)), \
			  [type] "i" (INITDATA_SECURITY_BRANCH) : : active); \
	goto done; \
active: result = true; \
done: result; \
})
#else
#define security_hook_active(name) ({ \
	__label__ active, done; \
	bool result = false; \
	__asm__ goto( \
		SECURITY_ASM_ALIGN "1: " SECURITY_ASM_NOP \
		".pushsection .data.security_branch,\"aw\"\n.balign 8\n" \
		"2: " SECURITY_ASM_PTR "1b, %l[active], %c[count]\n.popsection\n" \
		".pushsection .init.data,\"aw\"\n.balign 8\n" \
			SECURITY_ASM_PTR "%c[type], 2b\n.popsection\n" \
			: : [count] "i" (&security_hook_table.name.count), \
			  [type] "i" (INITDATA_SECURITY_BRANCH) : : active); \
	goto done; \
active: result = true; \
done: result; \
})
#endif

#endif
