/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

#undef linux
#undef unix
.balign 16
DECL_ASM_VAR(initramfs_builtin_data)
incbin OUTDIR, /initramfs.cpio
END_ASM_VAR(initramfs_builtin_data)
.set initramfs_builtin_bytes,(. - initramfs_builtin_data)
.balign 8
DECL_ASM_VAR64(initramfs_builtin_size,initramfs_builtin_bytes)
