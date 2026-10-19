/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The page pair native EL1 firmware enters and leaves through. It is copied
 * into the Runtime's identity map: the first page holds the exception
 * vectors the firmware context starts with and the code that loads the
 * firmware state; the second page holds that state and the kernel's.
 */

#ifndef KERNEL_UEFI_ARM64_NATIVE_EL1_H
#define KERNEL_UEFI_ARM64_NATIVE_EL1_H

#define EFI_NATIVE_PAGES        2
#define EFI_NATIVE_VECTORS      0x0000
#define EFI_NATIVE_ENTRY        0x0800
#define EFI_NATIVE_DATA         0x1000

/* Firmware state, at the start of the data page. */
#define EFI_NATIVE_X            0x000
#define EFI_NATIVE_SP           0x0f8
#define EFI_NATIVE_SP_EL0       0x100
#define EFI_NATIVE_PC           0x108
#define EFI_NATIVE_PSTATE       0x110
#define EFI_NATIVE_ESR          0x118
#define EFI_NATIVE_FAR          0x120
#define EFI_NATIVE_TTBR0        0x128
#define EFI_NATIVE_TTBR1        0x130
#define EFI_NATIVE_TCR          0x138
#define EFI_NATIVE_MAIR         0x140
#define EFI_NATIVE_SCTLR        0x148
#define EFI_NATIVE_VBAR         0x150
#define EFI_NATIVE_TPIDR        0x158
#define EFI_NATIVE_CPACR        0x160
#define EFI_NATIVE_VECTOR       0x168
#define EFI_NATIVE_FPSR         0x170
#define EFI_NATIVE_FPCR         0x178
#define EFI_NATIVE_Q            0x180

/* Kernel state saved while the firmware runs. */
#define EFI_NATIVE_HOST_TTBR0   0x400
#define EFI_NATIVE_HOST_TTBR1   0x408
#define EFI_NATIVE_HOST_TCR     0x410
#define EFI_NATIVE_HOST_MAIR    0x418
#define EFI_NATIVE_HOST_SCTLR   0x420
#define EFI_NATIVE_HOST_VBAR    0x428
#define EFI_NATIVE_HOST_TPIDR   0x430
#define EFI_NATIVE_HOST_SP_EL0  0x438
#define EFI_NATIVE_HOST_CPACR   0x440
#define EFI_NATIVE_HOST_SP      0x448
#define EFI_NATIVE_HOST_RESUME  0x450
#define EFI_NATIVE_HOST_PAN     0x458
#define EFI_NATIVE_HOST_X19     0x460

/* Exception vector groups, in VBAR order. */
#define EFI_NATIVE_VECTOR_CURRENT_SP0 0
#define EFI_NATIVE_VECTOR_CURRENT_SPX 4
#define EFI_NATIVE_VECTOR_LOWER       8

#ifndef __ASSEMBLER__
#include<stdint.h>

typedef struct efi_native_frame{
	uint64_t x[31];
	uint64_t sp;
	uint64_t sp_el0;
	uint64_t pc;
	uint64_t pstate;
	uint64_t esr;
	uint64_t far;
	uint64_t ttbr0;
	uint64_t ttbr1;
	uint64_t tcr;
	uint64_t mair;
	uint64_t sctlr;
	uint64_t vbar;
	uint64_t tpidr;
	uint64_t cpacr;
	uint64_t vector;
	uint64_t fpsr;
	uint64_t fpcr;
	uint64_t q[32][2];
}efi_native_frame;

_Static_assert(__builtin_offsetof(efi_native_frame,sp)==EFI_NATIVE_SP,"native frame layout");
_Static_assert(__builtin_offsetof(efi_native_frame,ttbr0)==EFI_NATIVE_TTBR0,"native frame layout");
_Static_assert(__builtin_offsetof(efi_native_frame,vector)==EFI_NATIVE_VECTOR,"native frame layout");
_Static_assert(__builtin_offsetof(efi_native_frame,q)==EFI_NATIVE_Q,"native frame layout");
_Static_assert(sizeof(efi_native_frame)<=EFI_NATIVE_HOST_TTBR0,"native frame overlaps the kernel state");

/* The page pair to copy, and the kernel side of an entry. entry is the
 * identity address of the copy's entry code, data its kernel mapping of the
 * data page and ttbr0 the firmware context's translation root. */
extern const uint8_t efi_native_blob[],efi_native_blob_end[];
extern void efi_native_enter(uint64_t entry,void*data,uint64_t ttbr0);
#endif

#endif
