/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<kernel/core/asm.h>

.section .rodata.efi_retained,"a",@progbits
.balign 16
DECL_ASM_VAR(efi_retained_blob_start)
.incbin "kernel/uefi/retained/image.bin"
END_ASM_VAR(efi_retained_blob_start)
DECL_ASM_VAR(efi_retained_blob_end)
END_ASM_VAR(efi_retained_blob_end)
.section .note.GNU-stack,"",@progbits
