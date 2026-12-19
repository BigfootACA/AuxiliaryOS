/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.section .rodata,"a"
.macro payload dir
	.incbin "\dir/kernel/fs/kifs/payload.zst"
.endm
DECL_ASM_VAR(kifs_zstd_data)
payload OUTDIR
END_ASM_VAR(kifs_zstd_data)
.set packed_bytes,(. - kifs_zstd_data)
.balign 8
DECL_ASM_VAR64(kifs_zstd_size,packed_bytes)
