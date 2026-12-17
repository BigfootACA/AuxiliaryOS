/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.section .text,"ax"

/*
 * void color_neon_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                          const uint8_t tbl16[16], uint32_t alpha_mask,
 *                          uint32_t alpha_val)
 */
DECL_ASM_FUNC(color_neon_32_to_32)
	ld1 {v16.16b}, [x3]
	cbnz w4, .Lneon32_alpha

.Lneon32_loop16:
	cmp x2, #16
	b.lo .Lneon32_loop4
	ld1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	tbl v0.16b, {v0.16b}, v16.16b
	tbl v1.16b, {v1.16b}, v16.16b
	tbl v2.16b, {v2.16b}, v16.16b
	tbl v3.16b, {v3.16b}, v16.16b
	st1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x0], #64
	sub x2, x2, #16
	b .Lneon32_loop16

.Lneon32_loop4:
	cmp x2, #4
	b.lo .Lneon32_done
	ld1 {v0.16b}, [x1], #16
	tbl v0.16b, {v0.16b}, v16.16b
	st1 {v0.16b}, [x0], #16
	sub x2, x2, #4
	b .Lneon32_loop4

.Lneon32_alpha:
	dup v17.4s, w4
	dup v18.4s, w5

.Lneon32_aloop16:
	cmp x2, #16
	b.lo .Lneon32_aloop4
	ld1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	tbl v0.16b, {v0.16b}, v16.16b
	tbl v1.16b, {v1.16b}, v16.16b
	tbl v2.16b, {v2.16b}, v16.16b
	tbl v3.16b, {v3.16b}, v16.16b
	and v0.16b, v0.16b, v17.16b
	and v1.16b, v1.16b, v17.16b
	and v2.16b, v2.16b, v17.16b
	and v3.16b, v3.16b, v17.16b
	orr v0.16b, v0.16b, v18.16b
	orr v1.16b, v1.16b, v18.16b
	orr v2.16b, v2.16b, v18.16b
	orr v3.16b, v3.16b, v18.16b
	st1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x0], #64
	sub x2, x2, #16
	b .Lneon32_aloop16

.Lneon32_aloop4:
	cmp x2, #4
	b.lo .Lneon32_done
	ld1 {v0.16b}, [x1], #16
	tbl v0.16b, {v0.16b}, v16.16b
	and v0.16b, v0.16b, v17.16b
	orr v0.16b, v0.16b, v18.16b
	st1 {v0.16b}, [x0], #16
	sub x2, x2, #4
	b .Lneon32_aloop4

.Lneon32_done:
	ret
END_ASM_FUNC(color_neon_32_to_32)

/*
 * void color_neon_24_swap(uint8_t *dst, const uint8_t *src, size_t pixels)
 */
DECL_ASM_FUNC(color_neon_24_swap)
.Lneon24s_loop16:
	cmp x2, #16
	b.lo .Lneon24s_done
	ld3 {v0.16b, v1.16b, v2.16b}, [x1], #48
	mov v3.16b, v0.16b
	mov v0.16b, v2.16b
	mov v2.16b, v3.16b
	st3 {v0.16b, v1.16b, v2.16b}, [x0], #48
	sub x2, x2, #16
	b .Lneon24s_loop16
.Lneon24s_done:
	ret
END_ASM_FUNC(color_neon_24_swap)

/*
 * void color_neon_24_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                          uint32_t code, uint8_t alpha)
 * code: 0={a,c0,c1,c2}, 1={a,c2,c1,c0}, 2={c0,c1,c2,a}, 3={c2,c1,c0,a}
 */
DECL_ASM_FUNC(color_neon_24_to_32)
	dup v19.16b, w4
	cmp w3, #1
	b.eq .Lneon24to32_c1
	cmp w3, #2
	b.eq .Lneon24to32_c2
	cmp w3, #3
	b.eq .Lneon24to32_c3

.Lneon24to32_c0:
	cmp x2, #16
	b.lo .Lneon24to32_done
	ld3 {v0.16b, v1.16b, v2.16b}, [x1], #48
	mov v4.16b, v19.16b
	mov v5.16b, v0.16b
	mov v6.16b, v1.16b
	mov v7.16b, v2.16b
	st4 {v4.16b, v5.16b, v6.16b, v7.16b}, [x0], #64
	sub x2, x2, #16
	b .Lneon24to32_c0

.Lneon24to32_c1:
	cmp x2, #16
	b.lo .Lneon24to32_done
	ld3 {v0.16b, v1.16b, v2.16b}, [x1], #48
	mov v4.16b, v19.16b
	mov v5.16b, v2.16b
	mov v6.16b, v1.16b
	mov v7.16b, v0.16b
	st4 {v4.16b, v5.16b, v6.16b, v7.16b}, [x0], #64
	sub x2, x2, #16
	b .Lneon24to32_c1

.Lneon24to32_c2:
	cmp x2, #16
	b.lo .Lneon24to32_done
	ld3 {v0.16b, v1.16b, v2.16b}, [x1], #48
	mov v3.16b, v19.16b
	st4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x0], #64
	sub x2, x2, #16
	b .Lneon24to32_c2

.Lneon24to32_c3:
	cmp x2, #16
	b.lo .Lneon24to32_done
	ld3 {v0.16b, v1.16b, v2.16b}, [x1], #48
	mov v4.16b, v2.16b
	mov v5.16b, v1.16b
	mov v6.16b, v0.16b
	mov v7.16b, v19.16b
	st4 {v4.16b, v5.16b, v6.16b, v7.16b}, [x0], #64
	sub x2, x2, #16
	b .Lneon24to32_c3

.Lneon24to32_done:
	ret
END_ASM_FUNC(color_neon_24_to_32)

/*
 * void color_neon_32_to_24(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                          uint32_t code)
 * code: 0={1,2,3}, 1={3,2,1}, 2={0,1,2}, 3={2,1,0}
 */
DECL_ASM_FUNC(color_neon_32_to_24)
	cmp w3, #1
	b.eq .Lneon32to24_c1
	cmp w3, #2
	b.eq .Lneon32to24_c2
	cmp w3, #3
	b.eq .Lneon32to24_c3

.Lneon32to24_c0:
	cmp x2, #16
	b.lo .Lneon32to24_done
	ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	st3 {v1.16b, v2.16b, v3.16b}, [x0], #48
	sub x2, x2, #16
	b .Lneon32to24_c0

.Lneon32to24_c1:
	cmp x2, #16
	b.lo .Lneon32to24_done
	ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	mov v4.16b, v3.16b
	mov v5.16b, v2.16b
	mov v6.16b, v1.16b
	st3 {v4.16b, v5.16b, v6.16b}, [x0], #48
	sub x2, x2, #16
	b .Lneon32to24_c1

.Lneon32to24_c2:
	cmp x2, #16
	b.lo .Lneon32to24_done
	ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	st3 {v0.16b, v1.16b, v2.16b}, [x0], #48
	sub x2, x2, #16
	b .Lneon32to24_c2

.Lneon32to24_c3:
	cmp x2, #16
	b.lo .Lneon32to24_done
	ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	mov v4.16b, v2.16b
	mov v5.16b, v1.16b
	mov v6.16b, v0.16b
	st3 {v4.16b, v5.16b, v6.16b}, [x0], #48
	sub x2, x2, #16
	b .Lneon32to24_c3

.Lneon32to24_done:
	ret
END_ASM_FUNC(color_neon_32_to_24)

/*
 * void color_neon_565_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                           uint32_t code, uint8_t alpha)
 * code: 0={a,lo,mid,hi}, 1={a,hi,mid,lo}, 2={lo,mid,hi,a}, 3={hi,mid,lo,a}
 */
DECL_ASM_FUNC(color_neon_565_to_32)
	mov w5, #0x1f
	dup v24.8h, w5
	mov w5, #0x3f
	dup v25.8h, w5
	mov w5, #527
	dup v26.8h, w5
	mov w5, #23
	dup v27.8h, w5
	mov w5, #259
	dup v28.8h, w5
	mov w5, #33
	dup v29.8h, w5
	dup v30.8b, w4

.Lneon565to32_loop:
	cmp x2, #8
	b.lo .Lneon565to32_done
	ld1 {v0.8h}, [x1], #16

	and v1.16b, v0.16b, v24.16b
	mul v1.8h, v1.8h, v26.8h
	add v1.8h, v1.8h, v27.8h
	shrn v16.8b, v1.8h, #6

	ushr v2.8h, v0.8h, #5
	and v2.16b, v2.16b, v25.16b
	mul v2.8h, v2.8h, v28.8h
	add v2.8h, v2.8h, v29.8h
	shrn v17.8b, v2.8h, #6

	ushr v3.8h, v0.8h, #11
	mul v3.8h, v3.8h, v26.8h
	add v3.8h, v3.8h, v27.8h
	shrn v18.8b, v3.8h, #6

	cmp w3, #1
	b.eq .Lneon565to32_s1
	cmp w3, #2
	b.eq .Lneon565to32_s2
	cmp w3, #3
	b.eq .Lneon565to32_s3

	mov v4.8b, v30.8b
	mov v5.8b, v16.8b
	mov v6.8b, v17.8b
	mov v7.8b, v18.8b
	b .Lneon565to32_st

.Lneon565to32_s1:
	mov v4.8b, v30.8b
	mov v5.8b, v18.8b
	mov v6.8b, v17.8b
	mov v7.8b, v16.8b
	b .Lneon565to32_st

.Lneon565to32_s2:
	mov v4.8b, v16.8b
	mov v5.8b, v17.8b
	mov v6.8b, v18.8b
	mov v7.8b, v30.8b
	b .Lneon565to32_st

.Lneon565to32_s3:
	mov v4.8b, v18.8b
	mov v5.8b, v17.8b
	mov v6.8b, v16.8b
	mov v7.8b, v30.8b

.Lneon565to32_st:
	st4 {v4.8b, v5.8b, v6.8b, v7.8b}, [x0], #32
	sub x2, x2, #8
	b .Lneon565to32_loop

.Lneon565to32_done:
	ret
END_ASM_FUNC(color_neon_565_to_32)

/*
 * void color_neon_32_to_565(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                           uint32_t code)
 * code: 0={1,2,3}, 1={3,2,1}, 2={0,1,2}, 3={2,1,0}
 */
DECL_ASM_FUNC(color_neon_32_to_565)
	mov w5, #31
	dup v24.8h, w5
	mov w5, #63
	dup v25.8h, w5
	mov w5, #127
	dup v26.8h, w5
	mov w5, #1
	dup v27.8h, w5

.Lneon32to565_loop:
	cmp x2, #8
	b.lo .Lneon32to565_done
	ld4 {v0.8b, v1.8b, v2.8b, v3.8b}, [x1], #32

	cmp w3, #1
	b.eq .Lneon32to565_c1
	cmp w3, #2
	b.eq .Lneon32to565_c2
	cmp w3, #3
	b.eq .Lneon32to565_c3

	uxtl v4.8h, v1.8b
	uxtl v5.8h, v2.8b
	uxtl v6.8h, v3.8b
	b .Lneon32to565_pack

.Lneon32to565_c1:
	uxtl v4.8h, v3.8b
	uxtl v5.8h, v2.8b
	uxtl v6.8h, v1.8b
	b .Lneon32to565_pack

.Lneon32to565_c2:
	uxtl v4.8h, v0.8b
	uxtl v5.8h, v1.8b
	uxtl v6.8h, v2.8b
	b .Lneon32to565_pack

.Lneon32to565_c3:
	uxtl v4.8h, v2.8b
	uxtl v5.8h, v1.8b
	uxtl v6.8h, v0.8b

.Lneon32to565_pack:
	mul v4.8h, v4.8h, v24.8h
	add v4.8h, v4.8h, v26.8h
	ushr v7.8h, v4.8h, #8
	add v4.8h, v4.8h, v7.8h
	add v4.8h, v4.8h, v27.8h
	ushr v4.8h, v4.8h, #8

	mul v5.8h, v5.8h, v25.8h
	add v5.8h, v5.8h, v26.8h
	ushr v7.8h, v5.8h, #8
	add v5.8h, v5.8h, v7.8h
	add v5.8h, v5.8h, v27.8h
	ushr v5.8h, v5.8h, #8

	mul v6.8h, v6.8h, v24.8h
	add v6.8h, v6.8h, v26.8h
	ushr v7.8h, v6.8h, #8
	add v6.8h, v6.8h, v7.8h
	add v6.8h, v6.8h, v27.8h
	ushr v6.8h, v6.8h, #8

	sli v4.8h, v5.8h, #5
	sli v4.8h, v6.8h, #11
	st1 {v4.8h}, [x0], #16
	sub x2, x2, #8
	b .Lneon32to565_loop

.Lneon32to565_done:
	ret
END_ASM_FUNC(color_neon_32_to_565)
