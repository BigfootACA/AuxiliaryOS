/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<asm.h>
#include<errno.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-fixup.h"
#include"hyp-scope.h"

#define FIXUP_EC_DATA_ABORT_CURRENT 0x25

.section .hyp.text,"ax",@progbits

/* x0=current exception frame. The complete interrupted integer bank is
 * already saved. No scope state, guest pointer or writable global is read. */
DECL_ASM_FUNC(hyp_exception_fixup)
	ldr x1, [x0, #HYP_CONTEXT_TYPE]
	mov x2, #AARCH64_EXC_SYNC_SPX
	cmp x1, x2
	b.ne .Lfixup_missing
	ldr x1, [x0, #HYP_CONTEXT_ESR]
	ubfx x1, x1, #26, #6
	cmp x1, #FIXUP_EC_DATA_ABORT_CURRENT
	b.ne .Lfixup_missing
	ldr x1, [x0, #HYP_CONTEXT_ELR]
	/* A damaged table must not recursively fault its own lookup forever. */
	adr x2, hyp_exception_fixup
	adr x3, .Lfixup_code_end
	cmp x1, x2
	b.lo .Lfixup_search
	cmp x1, x3
	b.lo .Lfixup_missing
.Lfixup_search:
	adr x2, __hyp_ex_table_start
	adr x3, __hyp_ex_table_end
.Lfixup_next:
	cmp x2, x3
	b.hs .Lfixup_missing
	ldpsw x4, x5, [x2]
	add x4, x2, x4
	cmp x4, x1
	b.eq .Lfixup_found
	add x2, x2, #HYP_FIXUP_ENTRY_SIZE
	b .Lfixup_next
.Lfixup_found:
	add x5, x2, x5
	add x5, x5, #4
	str x5, [x0, #HYP_CONTEXT_ELR]
	mov w0, #1
	ret
.Lfixup_missing:
	mov w0, wzr
	ret
.Lfixup_code_end:
END_ASM_FUNC(hyp_exception_fixup)

/* A bounded read under an already validated private scope. An absent
 * address takes a real EL2 Data Abort, recovered by the shared table. */
DECL_ASM_FUNC(hyp_proc_call_guarded_read)
	ldr x1, [x0, #HYP_CONTEXT_RESERVED]
	tbz x1, #0, .Lread_unscoped
	ldr x1, [x0, #HYP_CONTEXT_X(1)]
	tst x1, #7
	b.ne .Lread_unaligned
	mov x9, x0
.Lread_word:
	ldr x2, [x1]
	str xzr, [x9, #HYP_CONTEXT_X(0)]
	str x2, [x9, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x9, #HYP_CONTEXT_X(2)]
	str xzr, [x9, #HYP_CONTEXT_X(4)]
	b hyp_vector_exit
.Lread_fault:
	mov x1, #EFAULT
	str x1, [x9, #HYP_CONTEXT_X(0)]
	str xzr, [x9, #HYP_CONTEXT_X(1)]
	mrs x1, esr_el2
	mrs x2, far_el2
	stp x1, x2, [x9, #HYP_CONTEXT_X(2)]
	str xzr, [x9, #HYP_CONTEXT_X(4)]
	b hyp_vector_exit
.Lread_unscoped:
	mov x1, #EPERM
	b .Lread_error
.Lread_unaligned:
	mov x1, #EINVAL
.Lread_error:
	str x1, [x0, #HYP_CONTEXT_X(0)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit
HYP_EXCEPTION_FIXUP(.Lread_word,.Lread_fault)
END_ASM_FUNC(hyp_proc_call_guarded_read)

.section .note.GNU-stack,"",@progbits
