/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 secondary CPU entry point and initialize
 *
 */

#include<defines.h>
#include<asm.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<kernel/soc/cpu.h>
#include<secondary.h>

DECL_ASM_FUNC(secondary_setup_stack)
	ldr x1, [x0, #SECONDARY_STACK_PHYS]
	mov sp, x1
	msr sp_el0, x1
	ret
END_ASM_FUNC(secondary_setup_stack)

DECL_ASM_FUNC(secondary_cpu_entry)
	mrs x0, mpidr_el1
	/* Reset cache/MMU state before consulting shared startup memory. */
	mov x19, x0
	bl setup_secondary_cpu
.Lsecondary_wait_for_target:
	adrp x0, arm64_secondary_boot
	add x0, x0, #:lo12:arm64_secondary_boot
	ldr x1, [x0, #SECONDARY_CPU_ID]
	ldr x2, =0xff00ffffff
	and x1, x1, x2
	and x2, x19, x2
	cmp x1, x2
	b.eq .Lsecondary_cpu_found_phys
	wfe
	b .Lsecondary_wait_for_target
.Lsecondary_cpu_found_phys:
	dmb sy
	mov x19, x0
	bl secondary_setup_stack
	bl arm_el3_to_el2
	ldr x0, [x19, #SECONDARY_CPU_INDEX]
	bl hyp_init
	mov x0, x19
	bl secondary_setup_mmu
	bl install_vectors
	mrs x0, mpidr_el1
	adrp x1, cpus_virt_map
	add x1, x1, #:lo12:cpus_virt_map
	bl cpu_get_by_id
	cbnz x0, .Lsecondary_cpu_found_virt
	b cpu_freeze
.Lsecondary_cpu_found_virt:
	bl arm_elx_to_el1
	bl arm64_register_policy
	bl secondary_main
	b cpu_freeze
END_ASM_FUNC(secondary_cpu_entry)

DECL_ASM_FUNC(cpu_get_by_id_nostack)
	ldr x7, =0xff00ffffff
	and x0, x0, x7
	mov x2, #0
	mov x3, #0
	cbz x1, .Lend

.Lloop:
	cmp x2, #PAGE_SIZE
	bge .Lend
	add x5, x1, x2
	ldr x4, [x5]
	add x2, x2, #8
	cbz x4, .Lloop
	ldr x6, [x4, #CPU_OFF_CPU_ID]
	and x6, x6, x7
	cmp x6, x0
	bne .Lloop
	mov x3, x4

.Lend:
	mov x0, x3
	ret
END_ASM_FUNC(cpu_get_by_id_nostack)

DECL_ASM_FUNC(cpu_get_by_id)
	push8(x2,x3,x4,x5,x6,x7,x29,x30)
	bl cpu_get_by_id_nostack
	pop8(x2,x3,x4,x5,x6,x7,x29,x30)
	ret
END_ASM_FUNC(cpu_get_by_id)
