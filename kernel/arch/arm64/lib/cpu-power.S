/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/asm.h>
#include<cpu-power.h>
#include<cache-ops.h>

.section .text,"ax",@progbits
.balign 16
DECL_ASM_FUNC(arm64_cpu_power_off)
	stp x19, x20, [sp, #-16]!
	mov w19, w0
	mov w20, w1
	msr daifset, #15
	msr cntv_ctl_el0, xzr
	msr cntp_ctl_el0, xzr
	arm64_stop_data_cache
	mov w0, w20
	mov x1, #ARM64_CPU_OFF_POWER_STATE
	mov x2, xzr
	mov x3, xzr
	cmp w19, #ARM64_CPU_OFF_HVC
	b.eq .Lcpu_off_hvc
	smc #0
	b .Lcpu_off_returned
.Lcpu_off_hvc:
	hvc #0
.Lcpu_off_returned:
	ldp x19, x20, [sp], #16
	ret
END_ASM_FUNC(arm64_cpu_power_off)
