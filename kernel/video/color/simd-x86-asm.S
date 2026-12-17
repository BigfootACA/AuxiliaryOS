/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.section .text,"ax"

/*
 * void color_ssse3_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                           const uint8_t tbl16[16], uint32_t alpha_mask,
 *                           uint32_t alpha_val)
 */
DECL_ASM_FUNC(color_ssse3_32_to_32)
	movdqu (%rcx), %xmm5
	test %r8d, %r8d
	jnz .Lssse3_32_alpha

.Lssse3_32_loop4:
	cmp $4, %rdx
	jb .Lssse3_32_done
	movdqu (%rsi), %xmm0
	pshufb %xmm5, %xmm0
	movdqu %xmm0, (%rdi)
	add $16, %rsi
	add $16, %rdi
	sub $4, %rdx
	jmp .Lssse3_32_loop4

.Lssse3_32_alpha:
	movd %r8d, %xmm6
	pshufd $0, %xmm6, %xmm6
	movd %r9d, %xmm7
	pshufd $0, %xmm7, %xmm7

.Lssse3_32_aloop4:
	cmp $4, %rdx
	jb .Lssse3_32_done
	movdqu (%rsi), %xmm0
	pshufb %xmm5, %xmm0
	pand %xmm6, %xmm0
	por %xmm7, %xmm0
	movdqu %xmm0, (%rdi)
	add $16, %rsi
	add $16, %rdi
	sub $4, %rdx
	jmp .Lssse3_32_aloop4

.Lssse3_32_done:
	ret
END_ASM_FUNC(color_ssse3_32_to_32)

/*
 * void color_avx2_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                          const uint8_t tbl16[16], uint32_t alpha_mask,
 *                          uint32_t alpha_val)
 */
DECL_ASM_FUNC(color_avx2_32_to_32)
	vbroadcasti128 (%rcx), %ymm5
	test %r8d, %r8d
	jnz .Lavx2_32_alpha

.Lavx2_32_loop8:
	cmp $8, %rdx
	jb .Lavx2_32_done
	vmovdqu (%rsi), %ymm0
	vpshufb %ymm5, %ymm0, %ymm0
	vmovdqu %ymm0, (%rdi)
	add $32, %rsi
	add $32, %rdi
	sub $8, %rdx
	jmp .Lavx2_32_loop8

.Lavx2_32_alpha:
	vmovd %r8d, %xmm6
	vpbroadcastd %xmm6, %ymm6
	vmovd %r9d, %xmm7
	vpbroadcastd %xmm7, %ymm7

.Lavx2_32_aloop8:
	cmp $8, %rdx
	jb .Lavx2_32_done
	vmovdqu (%rsi), %ymm0
	vpshufb %ymm5, %ymm0, %ymm0
	vpand %ymm6, %ymm0, %ymm0
	vpor %ymm7, %ymm0, %ymm0
	vmovdqu %ymm0, (%rdi)
	add $32, %rsi
	add $32, %rdi
	sub $8, %rdx
	jmp .Lavx2_32_aloop8

.Lavx2_32_done:
	vzeroupper
	ret
END_ASM_FUNC(color_avx2_32_to_32)
