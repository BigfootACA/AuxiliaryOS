/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
.section .setup.data,"aw",@progbits
DECL_ASM_VAR64(fdt_phy_address,0)
DECL_ASM_VAR64(fdt_virt_address,0)
DECL_ASM_VAR64(image_phy_start,0)
DECL_ASM_VAR64(image_virt_start,0)
DECL_ASM_VAR64(boot_status,0)

.section .setup.code,"ax",@progbits
/* Relocate pointer data in the physical image to the base in RDI. */
.Lrelocate:
	leaq x86_efi_head(%rip),%r8
	movabsq $VIRT_KERNEL_START,%r9
	leaq reladyn_start(%rip),%r10
	leaq reladyn_end(%rip),%r11
1:
	cmpq %r11,%r10
	jae 3f
	cmpl $8,8(%r10)
	jne 4f
	movq (%r10),%rax
	subq %r9,%rax
	addq %r8,%rax
	movq 16(%r10),%rdx
	subq %r9,%rdx
	addq %rdi,%rdx
	movq %rdx,(%rax)
	addq $24,%r10
	jmp 1b
3:
	ret
4:
	cli
	hlt
	jmp 4b

DECL_ASM_FUNC(efi_post_entry)
	cld
	pushq %rdi
	pushq %rsi
	pushq %rbx
	pushq %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	subq $168,%rsp
	movaps %xmm6,0(%rsp)
	movaps %xmm7,16(%rsp)
	movaps %xmm8,32(%rsp)
	movaps %xmm9,48(%rsp)
	movaps %xmm10,64(%rsp)
	movaps %xmm11,80(%rsp)
	movaps %xmm12,96(%rsp)
	movaps %xmm13,112(%rsp)
	movaps %xmm14,128(%rsp)
	movaps %xmm15,144(%rsp)
	movq %rcx,%r14
	movq %rdx,%r15
	leaq bss_start(%rip),%rdi
	leaq bss_end(%rip),%rcx
	subq %rdi,%rcx
	xorl %eax,%eax
	rep stosb
	leaq x86_efi_head(%rip),%rdi
	movq %rdi,image_phy_start(%rip)
	movq %rdi,image_virt_start(%rip)
	call .Lrelocate
	movq %r14,%rdi
	movq %r15,%rsi
	call efi_main
	movaps 0(%rsp),%xmm6
	movaps 16(%rsp),%xmm7
	movaps 32(%rsp),%xmm8
	movaps 48(%rsp),%xmm9
	movaps 64(%rsp),%xmm10
	movaps 80(%rsp),%xmm11
	movaps 96(%rsp),%xmm12
	movaps 112(%rsp),%xmm13
	movaps 128(%rsp),%xmm14
	movaps 144(%rsp),%xmm15
	addq $168,%rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	popq %rbx
	popq %rsi
	popq %rdi
	ret
END_ASM_FUNC(efi_post_entry)

DECL_ASM_FUNC(efi_jump_kernel)
	cli
	leaq setupstack_end(%rip),%rsp
	xorq %rbp,%rbp
	call x86_mmu_bootstrap
	movq %rax,%r12
	movabsq $VIRT_KERNEL_START,%rdi
	call .Lrelocate
	movq %r12,%cr3
	movabsq $.Lvirtual,%rax
	jmp *%rax
.Lvirtual:
	leaq setupstack_end(%rip),%rsp
	xorq %rbp,%rbp
	movabsq $VIRT_KERNEL_START,%rax
	movq %rax,image_virt_start(%rip)
	call x86_cpu_bootstrap
	call kernel_main
1:
	cli
	hlt
	jmp 1b
END_ASM_FUNC(efi_jump_kernel)
.section .note.GNU-stack,"",@progbits
