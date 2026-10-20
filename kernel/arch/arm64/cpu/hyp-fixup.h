/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARM64_HYP_EXCEPTION_FIXUP_H
#define ARM64_HYP_EXCEPTION_FIXUP_H

#define HYP_FIXUP_ENTRY_SIZE 8

#ifdef _ASM_FILE
/* Each signed offset is relative to its own field, as in Linux extables.
 * Keep the table mapped in the monitor's immutable read-only region. */
#define HYP_EXCEPTION_FIXUP(_fault,_recovery) \
	.pushsection .hyp.ex_table,"a",@progbits; \
	.balign 4; \
	.long ((_fault)-.); \
	.long ((_recovery)-.); \
	.popsection
#endif

#endif
