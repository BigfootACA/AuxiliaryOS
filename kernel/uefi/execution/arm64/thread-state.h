/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_ARM64_THREAD_STATE_H
#define KERNEL_UEFI_ARM64_THREAD_STATE_H

#include<arch/arm64/emulated-cpu.h>
struct efi_execution;

#if defined(HAVE_cpu_context_aarch64)
extern bool efi_arm64_thread_write(
	struct efi_execution*image,cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t value
);
extern bool efi_arm64_thread_write_level(
	struct efi_execution*image,cpu_context_aarch64*frame,arm64_emulated_level level,
	arm64_emulated_register reg,uint64_t value
);
extern bool efi_arm64_thread_stack_write(struct efi_execution*image,cpu_context_aarch64*frame,arm64_emulated_level level,uint64_t value);
extern bool efi_arm64_hypercall(struct efi_execution*image,cpu_context_aarch64*frame,uint16_t immediate);
extern bool efi_arm64_exception_route(struct efi_execution*image,cpu_context_aarch64*frame);
/* Record a hardware same-level NV exception after vector execution has
 * begun. Preserve the live handler frame and stack banks. */
extern bool efi_arm64_exception_adopt(
	struct efi_execution*image,const cpu_context_aarch64*frame,
	uint64_t pc,uint64_t saved,uint64_t syndrome,uint64_t address
);
extern bool efi_arm64_exception_return(struct efi_execution*image,cpu_context_aarch64*frame);
extern bool efi_arm64_pstate_instruction(struct efi_execution*image,cpu_context_aarch64*frame,uint32_t instruction);
#endif

#endif
