/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.arch armv9-a+sve2
.section .text,"ax"

/*
 * void color_sve2_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                          uint32_t map_word, uint32_t set_alpha,
 *                          uint32_t dst_alpha, uint32_t alpha_val)
 * Uses SVE2 TBX to fuse channel permutation + constant alpha insertion, and
 * 2x-unrolled predicated streaming for plain channel swaps.
 */
DECL_ASM_FUNC(color_sve2_32_to_32)
	ptrue p2.b
	cntb x9
	index z16.b, #0, #1
	and z16.b, z16.b, #0xfc
	dup z17.s, w3
	add z16.b, z16.b, z17.b
	lsl x7, x2, #2
	mov x8, #0
	cbnz w4, .Lsve2_32_alpha

	lsl x10, x9, #1
.Lsve2_32_loop2:
	add x11, x8, x10
	cmp x11, x7
	b.hi .Lsve2_32_tail
	ld1b {z0.b}, p2/z, [x1, x8]
	add x12, x8, x9
	ld1b {z1.b}, p2/z, [x1, x12]
	tbl z0.b, {z0.b}, z16.b
	tbl z1.b, {z1.b}, z16.b
	st1b {z0.b}, p2, [x0, x8]
	st1b {z1.b}, p2, [x0, x12]
	mov x8, x11
	b .Lsve2_32_loop2

.Lsve2_32_tail:
	whilelo p0.b, x8, x7
	b.none .Lsve2_32_done
	ld1b {z0.b}, p0/z, [x1, x8]
	tbl z0.b, {z0.b}, z16.b
	st1b {z0.b}, p0, [x0, x8]
	incb x8
	cmp x8, x7
	b.lo .Lsve2_32_tail
	ret

.Lsve2_32_alpha:
	index z19.b, #0, #1
	and z19.b, z19.b, #3
	dup z20.b, w5
	cmpeq p1.b, p2/z, z19.b, z20.b
	dup z18.b, w6
	cmp x9, #256
	b.hs .Lsve2_32_asel
	/* Set alpha lane lookup indices to 0xff (out of range) so SVE2 TBX keeps z18. */
	mov w11, #0xff
	dup z21.b, w11
	sel z16.b, p1, z21.b, z16.b

.Lsve2_32_tbx:
	whilelo p0.b, x8, x7
	b.none .Lsve2_32_done
	ld1b {z0.b}, p0/z, [x1, x8]
	mov z1.d, z18.d
	tbx z1.b, z0.b, z16.b
	st1b {z1.b}, p0, [x0, x8]
	incb x8
	cmp x8, x7
	b.lo .Lsve2_32_tbx
	ret

.Lsve2_32_asel:
	whilelo p0.b, x8, x7
	b.none .Lsve2_32_done
	ld1b {z0.b}, p0/z, [x1, x8]
	tbl z0.b, {z0.b}, z16.b
	sel z0.b, p1, z18.b, z0.b
	st1b {z0.b}, p0, [x0, x8]
	incb x8
	cmp x8, x7
	b.lo .Lsve2_32_asel

.Lsve2_32_done:
	ret
END_ASM_FUNC(color_sve2_32_to_32)

/*
 * void color_sve2_565_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                           uint32_t code, uint8_t alpha)
 * Processes a full VL pixels per iteration via LD2H + SVE2 SHRNB/SHRNT + ST4B.
 */
DECL_ASM_FUNC(color_sve2_565_to_32)
	ptrue p2.h
	ptrue p3.b
	cntb x9
	cnth x11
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

.Lsve2_565_full:
	sub x10, x2, x8
	cmp x10, x9
	b.lo .Lsve2_565_tail
	/* z0.h = even pixels, z1.h = odd pixels; SHRNB+SHRNT restores sequential order. */
	ld2h {z0.h, z1.h}, p2/z, [x1]
	add x1, x1, x9, lsl #1

	and z2.d, z0.d, z24.d
	mul z2.h, p2/m, z2.h, z26.h
	add z2.h, z2.h, z27.h
	and z3.d, z1.d, z24.d
	mul z3.h, p2/m, z3.h, z26.h
	add z3.h, z3.h, z27.h
	shrnb z16.b, z2.h, #6
	shrnt z16.b, z3.h, #6

	lsr z2.h, z0.h, #5
	and z2.d, z2.d, z25.d
	mul z2.h, p2/m, z2.h, z28.h
	add z2.h, z2.h, z29.h
	lsr z3.h, z1.h, #5
	and z3.d, z3.d, z25.d
	mul z3.h, p2/m, z3.h, z28.h
	add z3.h, z3.h, z29.h
	shrnb z17.b, z2.h, #6
	shrnt z17.b, z3.h, #6

	lsr z2.h, z0.h, #11
	mul z2.h, p2/m, z2.h, z26.h
	add z2.h, z2.h, z27.h
	lsr z3.h, z1.h, #11
	mul z3.h, p2/m, z3.h, z26.h
	add z3.h, z3.h, z27.h
	shrnb z18.b, z2.h, #6
	shrnt z18.b, z3.h, #6

	cmp w3, #1
	b.eq .Lsve2_565_f1
	cmp w3, #2
	b.eq .Lsve2_565_f2
	cmp w3, #3
	b.eq .Lsve2_565_f3
	mov z4.d, z30.d
	mov z5.d, z16.d
	mov z6.d, z17.d
	mov z7.d, z18.d
	b .Lsve2_565_fst
.Lsve2_565_f1:
	mov z4.d, z30.d
	mov z5.d, z18.d
	mov z6.d, z17.d
	mov z7.d, z16.d
	b .Lsve2_565_fst
.Lsve2_565_f2:
	mov z4.d, z16.d
	mov z5.d, z17.d
	mov z6.d, z18.d
	mov z7.d, z30.d
	b .Lsve2_565_fst
.Lsve2_565_f3:
	mov z4.d, z18.d
	mov z5.d, z17.d
	mov z6.d, z16.d
	mov z7.d, z30.d
.Lsve2_565_fst:
	st4b {z4.b, z5.b, z6.b, z7.b}, p3, [x0]
	add x0, x0, x9, lsl #2
	add x8, x8, x9
	b .Lsve2_565_full

.Lsve2_565_tail:
	sub x10, x2, x8
	cbz x10, .Lsve2_565_done
	cmp x10, x11
	csel x10, x10, x11, lo
	whilelo p0.h, xzr, x10
	whilelo p1.b, xzr, x10
	ld1h {z0.h}, p0/z, [x1]
	add x1, x1, x10, lsl #1

	and z1.d, z0.d, z24.d
	mul z1.h, p2/m, z1.h, z26.h
	add z1.h, z1.h, z27.h
	shrnb z16.b, z1.h, #6
	uzp1 z16.b, z16.b, z16.b

	lsr z2.h, z0.h, #5
	and z2.d, z2.d, z25.d
	mul z2.h, p2/m, z2.h, z28.h
	add z2.h, z2.h, z29.h
	shrnb z17.b, z2.h, #6
	uzp1 z17.b, z17.b, z17.b

	lsr z3.h, z0.h, #11
	mul z3.h, p2/m, z3.h, z26.h
	add z3.h, z3.h, z27.h
	shrnb z18.b, z3.h, #6
	uzp1 z18.b, z18.b, z18.b

	cmp w3, #1
	b.eq .Lsve2_565_t1
	cmp w3, #2
	b.eq .Lsve2_565_t2
	cmp w3, #3
	b.eq .Lsve2_565_t3
	mov z4.d, z30.d
	mov z5.d, z16.d
	mov z6.d, z17.d
	mov z7.d, z18.d
	b .Lsve2_565_tst
.Lsve2_565_t1:
	mov z4.d, z30.d
	mov z5.d, z18.d
	mov z6.d, z17.d
	mov z7.d, z16.d
	b .Lsve2_565_tst
.Lsve2_565_t2:
	mov z4.d, z16.d
	mov z5.d, z17.d
	mov z6.d, z18.d
	mov z7.d, z30.d
	b .Lsve2_565_tst
.Lsve2_565_t3:
	mov z4.d, z18.d
	mov z5.d, z17.d
	mov z6.d, z16.d
	mov z7.d, z30.d
.Lsve2_565_tst:
	st4b {z4.b, z5.b, z6.b, z7.b}, p1, [x0]
	add x0, x0, x10, lsl #2
	add x8, x8, x10
	b .Lsve2_565_tail

.Lsve2_565_done:
	ret
END_ASM_FUNC(color_sve2_565_to_32)

/*
 * void color_sve2_32_to_565(uint8_t *dst, const uint8_t *src, size_t pixels,
 *                           uint32_t code)
 * Processes a full VL pixels per LD4B using UUNPKLO/UUNPKHI + SVE2 SLI packing.
 */
DECL_ASM_FUNC(color_sve2_32_to_565)
	ptrue p2.h
	ptrue p3.b
	cntb x9
	cnth x11
	mov w5, #31
	dup z24.h, w5
	mov w5, #63
	dup z25.h, w5
	mov w5, #127
	dup z26.h, w5
	mov w5, #1
	dup z27.h, w5
	mov x8, #0

.Lsve2_32to565_full:
	sub x10, x2, x8
	cmp x10, x9
	b.lo .Lsve2_32to565_tail
	ld4b {z0.b, z1.b, z2.b, z3.b}, p3/z, [x1]
	add x1, x1, x9, lsl #2

	cmp w3, #1
	b.eq .Lsve2_32to565_fc1
	cmp w3, #2
	b.eq .Lsve2_32to565_fc2
	cmp w3, #3
	b.eq .Lsve2_32to565_fc3
	mov z16.d, z1.d
	mov z17.d, z2.d
	mov z18.d, z3.d
	b .Lsve2_32to565_fpack
.Lsve2_32to565_fc1:
	mov z16.d, z3.d
	mov z17.d, z2.d
	mov z18.d, z1.d
	b .Lsve2_32to565_fpack
.Lsve2_32to565_fc2:
	mov z16.d, z0.d
	mov z17.d, z1.d
	mov z18.d, z2.d
	b .Lsve2_32to565_fpack
.Lsve2_32to565_fc3:
	mov z16.d, z2.d
	mov z17.d, z1.d
	mov z18.d, z0.d

.Lsve2_32to565_fpack:
	/* Low half: pixels 0 .. VL/2-1 */
	uunpklo z4.h, z16.b
	uunpklo z5.h, z17.b
	uunpklo z6.h, z18.b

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

	sli z4.h, z5.h, #5
	sli z4.h, z6.h, #11
	st1h {z4.h}, p2, [x0]
	add x0, x0, x11, lsl #1

	/* High half: pixels VL/2 .. VL-1 */
	uunpkhi z4.h, z16.b
	uunpkhi z5.h, z17.b
	uunpkhi z6.h, z18.b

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

	sli z4.h, z5.h, #5
	sli z4.h, z6.h, #11
	st1h {z4.h}, p2, [x0]
	add x0, x0, x11, lsl #1

	add x8, x8, x9
	b .Lsve2_32to565_full

.Lsve2_32to565_tail:
	sub x10, x2, x8
	cbz x10, .Lsve2_32to565_done
	cmp x10, x11
	csel x10, x10, x11, lo
	whilelo p0.h, xzr, x10
	whilelo p1.b, xzr, x10
	ld4b {z0.b, z1.b, z2.b, z3.b}, p1/z, [x1]
	add x1, x1, x10, lsl #2

	cmp w3, #1
	b.eq .Lsve2_32to565_tc1
	cmp w3, #2
	b.eq .Lsve2_32to565_tc2
	cmp w3, #3
	b.eq .Lsve2_32to565_tc3
	uunpklo z4.h, z1.b
	uunpklo z5.h, z2.b
	uunpklo z6.h, z3.b
	b .Lsve2_32to565_tpack
.Lsve2_32to565_tc1:
	uunpklo z4.h, z3.b
	uunpklo z5.h, z2.b
	uunpklo z6.h, z1.b
	b .Lsve2_32to565_tpack
.Lsve2_32to565_tc2:
	uunpklo z4.h, z0.b
	uunpklo z5.h, z1.b
	uunpklo z6.h, z2.b
	b .Lsve2_32to565_tpack
.Lsve2_32to565_tc3:
	uunpklo z4.h, z2.b
	uunpklo z5.h, z1.b
	uunpklo z6.h, z0.b

.Lsve2_32to565_tpack:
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

	sli z4.h, z5.h, #5
	sli z4.h, z6.h, #11
	st1h {z4.h}, p0, [x0]
	add x0, x0, x10, lsl #1
	add x8, x8, x10
	b .Lsve2_32to565_tail

.Lsve2_32to565_done:
	ret
END_ASM_FUNC(color_sve2_32_to_565)
