/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/asm.h>

.section .symbols,"a"
DECL_ASM_VAR(symbols)
	.incbin KSMTAB
END_ASM_VAR(symbols)
