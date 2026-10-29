/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<asm.h>
#include<errno.h>
#include<kernel/core/asm.h>
#include<hyp.h>

.section .hyp.text,"ax",@progbits

DECL_ASM_FUNC(hyp_proc_call_vcpu_run_vhe)
	mrs x1, hcr_el2
	tbz x1, #34, .Lvhe_run_unsupported
	tbnz x1, #27, .Lvhe_run_unsupported
	b hyp_vcpu_run_common
.Lvhe_run_unsupported:
	mov x1, #ENOTSUP
	str x1, [x0, #HYP_CONTEXT_X(0)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_proc_call_vcpu_run_vhe)
