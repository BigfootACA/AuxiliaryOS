/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.arch armv8.2-a+sve
.section .text,"ax"

/*
 * void color_sve_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                         uint32_t map_word, uint32_t set_alpha,
 *                         uint32_t dst_alpha, uint32_t alpha_val)
 */
DECL_ASM_FUNC(color_sve_32_to_32)
	ptrue p2.b
	index z16.b, #0, #1
	and z16.b, z16.b, #0xfc
	dup z17.s, w3
	add z16.b, z16.b, z17.b
	lsl x7, x2, #2
	mov x8, #0
	cbnz w4, .Lsve32_alpha

.Lsve32_loop:
	whilelo p0.b, x8, x7
	b.none .Lsve32_done
	ld1b {z0.b}, p0/z, [x1, x8]
	tbl z0.b, {z0.b}, z16.b
	st1b {z0.b}, p0, [x0, x8]
	incb x8
	cmp x8, x7
	b.lo .Lsve32_loop
	ret

.Lsve32_alpha:
	index z19.b, #0, #1
	and z19.b, z19.b, #3
	dup z20.b, w5
	cmpeq p1.b, p2/z, z19.b, z20.b
	dup z18.b, w6

.Lsve32_aloop:
	whilelo p0.b, x8, x7
	b.none .Lsve32_done
	ld1b {z0.b}, p0/z, [x1, x8]
	tbl z0.b, {z0.b}, z16.b
	sel z0.b, p1, z18.b, z0.b
	st1b {z0.b}, p0, [x0, x8]
	incb x8
	cmp x8, x7
	b.lo .Lsve32_aloop

.Lsve32_done:
	ret
END_ASM_FUNC(color_sve_32_to_32)

/*
 * void color_sve_24_swap(uint8_t *dst, const uint8_t *src, size_t pixels)
 */
DECL_ASM_FUNC(color_sve_24_swap)
	cntb x9
	add x10, x9, x9, lsl #1
	mov x8, #0
.Lsve24s_loop:
	whilelo p0.b, x8, x2
	b.none .Lsve24s_done
	ld3b {z0.b, z1.b, z2.b}, p0/z, [x1]
	mov z3.d, z0.d
	mov z0.d, z2.d
	mov z2.d, z3.d
	st3b {z0.b, z1.b, z2.b}, p0, [x0]
	add x1, x1, x10
	add x0, x0, x10
	incb x8
	cmp x8, x2
	b.lo .Lsve24s_loop
.Lsve24s_done:
	ret
END_ASM_FUNC(color_sve_24_swap)

/*
 * void color_sve_24_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                         uint32_t code, uint8_t alpha)
 */
DECL_ASM_FUNC(color_sve_24_to_32)
	cntb x9
	add x10, x9, x9, lsl #1
	lsl x11, x9, #2
	dup z19.b, w4
	mov x8, #0
	cmp w3, #1
	b.eq .Lsve24to32_c1
	cmp w3, #2
	b.eq .Lsve24to32_c2
	cmp w3, #3
	b.eq .Lsve24to32_c3

.Lsve24to32_c0:
	whilelo p0.b, x8, x2
	b.none .Lsve24to32_done
	ld3b {z0.b, z1.b, z2.b}, p0/z, [x1]
	mov z4.d, z19.d
	mov z5.d, z0.d
	mov z6.d, z1.d
	mov z7.d, z2.d
	st4b {z4.b, z5.b, z6.b, z7.b}, p0, [x0]
	add x1, x1, x10
	add x0, x0, x11
	incb x8
	cmp x8, x2
	b.lo .Lsve24to32_c0
	ret

.Lsve24to32_c1:
	whilelo p0.b, x8, x2
	b.none .Lsve24to32_done
	ld3b {z0.b, z1.b, z2.b}, p0/z, [x1]
	mov z4.d, z19.d
	mov z5.d, z2.d
	mov z6.d, z1.d
	mov z7.d, z0.d
	st4b {z4.b, z5.b, z6.b, z7.b}, p0, [x0]
	add x1, x1, x10
	add x0, x0, x11
	incb x8
	cmp x8, x2
	b.lo .Lsve24to32_c1
	ret

.Lsve24to32_c2:
	whilelo p0.b, x8, x2
	b.none .Lsve24to32_done
	ld3b {z0.b, z1.b, z2.b}, p0/z, [x1]
	mov z3.d, z19.d
	st4b {z0.b, z1.b, z2.b, z3.b}, p0, [x0]
	add x1, x1, x10
	add x0, x0, x11
	incb x8
	cmp x8, x2
	b.lo .Lsve24to32_c2
	ret

.Lsve24to32_c3:
	whilelo p0.b, x8, x2
	b.none .Lsve24to32_done
	ld3b {z0.b, z1.b, z2.b}, p0/z, [x1]
	mov z4.d, z2.d
	mov z5.d, z1.d
	mov z6.d, z0.d
	mov z7.d, z19.d
	st4b {z4.b, z5.b, z6.b, z7.b}, p0, [x0]
	add x1, x1, x10
	add x0, x0, x11
	incb x8
	cmp x8, x2
	b.lo .Lsve24to32_c3

.Lsve24to32_done:
	ret
END_ASM_FUNC(color_sve_24_to_32)

/*
 * void color_sve_32_to_24(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                         uint32_t code)
 */
DECL_ASM_FUNC(color_sve_32_to_24)
	cntb x9
	add x10, x9, x9, lsl #1
	lsl x11, x9, #2
	mov x8, #0
	cmp w3, #1
	b.eq .Lsve32to24_c1
	cmp w3, #2
	b.eq .Lsve32to24_c2
	cmp w3, #3
	b.eq .Lsve32to24_c3

.Lsve32to24_c0:
	whilelo p0.b, x8, x2
	b.none .Lsve32to24_done
	ld4b {z0.b, z1.b, z2.b, z3.b}, p0/z, [x1]
	st3b {z1.b, z2.b, z3.b}, p0, [x0]
	add x1, x1, x11
	add x0, x0, x10
	incb x8
	cmp x8, x2
	b.lo .Lsve32to24_c0
	ret

.Lsve32to24_c1:
	whilelo p0.b, x8, x2
	b.none .Lsve32to24_done
	ld4b {z0.b, z1.b, z2.b, z3.b}, p0/z, [x1]
	mov z4.d, z3.d
	mov z5.d, z2.d
	mov z6.d, z1.d
	st3b {z4.b, z5.b, z6.b}, p0, [x0]
	add x1, x1, x11
	add x0, x0, x10
	incb x8
	cmp x8, x2
	b.lo .Lsve32to24_c1
	ret

.Lsve32to24_c2:
	whilelo p0.b, x8, x2
	b.none .Lsve32to24_done
	ld4b {z0.b, z1.b, z2.b, z3.b}, p0/z, [x1]
	st3b {z0.b, z1.b, z2.b}, p0, [x0]
	add x1, x1, x11
	add x0, x0, x10
	incb x8
	cmp x8, x2
	b.lo .Lsve32to24_c2
	ret

.Lsve32to24_c3:
	whilelo p0.b, x8, x2
	b.none .Lsve32to24_done
	ld4b {z0.b, z1.b, z2.b, z3.b}, p0/z, [x1]
	mov z4.d, z2.d
	mov z5.d, z1.d
	mov z6.d, z0.d
	st3b {z4.b, z5.b, z6.b}, p0, [x0]
	add x1, x1, x11
	add x0, x0, x10
	incb x8
	cmp x8, x2
	b.lo .Lsve32to24_c3

.Lsve32to24_done:
	ret
END_ASM_FUNC(color_sve_32_to_24)

/*
 * void color_sve_565_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                          uint32_t code, uint8_t alpha)
 */
DECL_ASM_FUNC(color_sve_565_to_32)
	ptrue p2.h
	cnth x9
	mov w5, #0x1f
	dup z24.h, w5
	mov w5, #0x3f
	dup z25.h, w5
	mov w5, #527
	dup z26.h, w5
	mov w5, #23
	dup z27.h, w5
	mov w5, #259
	dup z28.h, w5
	mov w5, #33
	dup z29.h, w5
	dup z30.b, w4
	mov x8, #0

.Lsve565to32_loop:
	whilelo p0.h, x8, x2
	b.none .Lsve565to32_done
	ld1h {z0.h}, p0/z, [x1, x8, lsl #1]

	and z1.d, z0.d, z24.d
	mul z1.h, p2/m, z1.h, z26.h
	add z1.h, z1.h, z27.h
	lsr z1.h, z1.h, #6
	uzp1 z16.b, z1.b, z1.b

	lsr z2.h, z0.h, #5
	and z2.d, z2.d, z25.d
	mul z2.h, p2/m, z2.h, z28.h
	add z2.h, z2.h, z29.h
	lsr z2.h, z2.h, #6
	uzp1 z17.b, z2.b, z2.b

	lsr z3.h, z0.h, #11
	mul z3.h, p2/m, z3.h, z26.h
	add z3.h, z3.h, z27.h
	lsr z3.h, z3.h, #6
	uzp1 z18.b, z3.b, z3.b

	sub x10, x2, x8
	cmp x10, x9
	csel x10, x10, x9, lo
	whilelo p1.b, xzr, x10

	cmp w3, #1
	b.eq .Lsve565to32_s1
	cmp w3, #2
	b.eq .Lsve565to32_s2
	cmp w3, #3
	b.eq .Lsve565to32_s3

	mov z4.d, z30.d
	mov z5.d, z16.d
	mov z6.d, z17.d
	mov z7.d, z18.d
	b .Lsve565to32_st

.Lsve565to32_s1:
	mov z4.d, z30.d
	mov z5.d, z18.d
	mov z6.d, z17.d
	mov z7.d, z16.d
	b .Lsve565to32_st

.Lsve565to32_s2:
	mov z4.d, z16.d
	mov z5.d, z17.d
	mov z6.d, z18.d
	mov z7.d, z30.d
	b .Lsve565to32_st

.Lsve565to32_s3:
	mov z4.d, z18.d
	mov z5.d, z17.d
	mov z6.d, z16.d
	mov z7.d, z30.d

.Lsve565to32_st:
	st4b {z4.b, z5.b, z6.b, z7.b}, p1, [x0]
	add x0, x0, x10, lsl #2
	inch x8
	cmp x8, x2
	b.lo .Lsve565to32_loop

.Lsve565to32_done:
	ret
END_ASM_FUNC(color_sve_565_to_32)

/*
 * void color_sve_32_to_565(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                          uint32_t code)
 */
DECL_ASM_FUNC(color_sve_32_to_565)
	ptrue p2.h
	cnth x9
	mov w5, #31
	dup z24.h, w5
	mov w5, #63
	dup z25.h, w5
	mov w5, #127
	dup z26.h, w5
	mov w5, #1
	dup z27.h, w5
	mov x8, #0

.Lsve32to565_loop:
	whilelo p0.h, x8, x2
	b.none .Lsve32to565_done
	sub x10, x2, x8
	cmp x10, x9
	csel x10, x10, x9, lo
	whilelo p1.b, xzr, x10
	ld4b {z0.b, z1.b, z2.b, z3.b}, p1/z, [x1]
	add x1, x1, x10, lsl #2

	cmp w3, #1
	b.eq .Lsve32to565_c1
	cmp w3, #2
	b.eq .Lsve32to565_c2
	cmp w3, #3
	b.eq .Lsve32to565_c3

	uunpklo z4.h, z1.b
	uunpklo z5.h, z2.b
	uunpklo z6.h, z3.b
	b .Lsve32to565_pack

.Lsve32to565_c1:
	uunpklo z4.h, z3.b
	uunpklo z5.h, z2.b
	uunpklo z6.h, z1.b
	b .Lsve32to565_pack

.Lsve32to565_c2:
	uunpklo z4.h, z0.b
	uunpklo z5.h, z1.b
	uunpklo z6.h, z2.b
	b .Lsve32to565_pack

.Lsve32to565_c3:
	uunpklo z4.h, z2.b
	uunpklo z5.h, z1.b
	uunpklo z6.h, z0.b

.Lsve32to565_pack:
	mul z4.h, p2/m, z4.h, z24.h
	add z4.h, z4.h, z26.h
	lsr z7.h, z4.h, #8
	add z4.h, z4.h, z7.h
	add z4.h, z4.h, z27.h
	lsr z4.h, z4.h, #8

	mul z5.h, p2/m, z5.h, z25.h
	add z5.h, z5.h, z26.h
	lsr z7.h, z5.h, #8
	add z5.h, z5.h, z7.h
	add z5.h, z5.h, z27.h
	lsr z5.h, z5.h, #8

	mul z6.h, p2/m, z6.h, z24.h
	add z6.h, z6.h, z26.h
	lsr z7.h, z6.h, #8
	add z6.h, z6.h, z7.h
	add z6.h, z6.h, z27.h
	lsr z6.h, z6.h, #8

	lsl z5.h, z5.h, #5
	lsl z6.h, z6.h, #11
	orr z4.d, z4.d, z5.d
	orr z4.d, z4.d, z6.d
	st1h {z4.h}, p0, [x0, x8, lsl #1]
	inch x8
	cmp x8, x2
	b.lo .Lsve32to565_loop

.Lsve32to565_done:
	ret
END_ASM_FUNC(color_sve_32_to_565)
