/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* x0=model, x1=dist, x2=CPU/redistributor, x4=result MMIO, x6=timer kind. */
.section .rodata,"a",@progbits
.balign 2048
.global vgic_guest_start,vgic_guest_end,vgic_guest_wait,vgic_guest_sgi,vgic_guest_timer
vgic_guest_start:
	mov x19, x0
	mov x20, x4
	mov x21, x2
	mov x22, x6
	adr x8, .Lvgic_vectors
	msr vbar_el1, x8
	isb
	cmp x19, #3
	b.eq .Lconfigure_v3
	mov w8, #1
	str w8, [x1]
	mov w8, #-1
	str w8, [x1, #0x100]
	str w8, [x1, #0x104]
	mov w8, #0x80808080
	str w8, [x1, #0x428]
	mov w8, #1
	strb w8, [x1, #0x828]
	mov w8, #255
	str w8, [x21, #4]
	mov w8, #1
	str w8, [x21]
	b .Lconfigured
.Lconfigure_v3:
	mov w8, #0x52
	str w8, [x1]
	mov w8, #-1
	str w8, [x1, #0x84]
	str w8, [x1, #0x104]
	mov w8, #0x80808080
	str w8, [x1, #0x428]
	str xzr, [x1, #0x6140]
	str wzr, [x21, #0x14]
	add x8, x21, #0x10, lsl #12
	mov w9, #-1
	str w9, [x8, #0x80]
	str w9, [x8, #0x100]
	mov x8, #7
	msr ICC_SRE_EL1, x8
	mov x8, #255
	msr ICC_PMR_EL1, x8
	mov x8, #1
	msr ICC_IGRPEN1_EL1, x8
.Lconfigured:
	isb
	mov x8, #0xfeed
	str x8, [x20]
	mrs x8, mpidr_el1
	str x8, [x20, #0x18]
vgic_guest_wait:
	msr daifclr, #3
	wfi
	mov x8, #0xcafe
	str x8, [x20, #0x10]
	b .Lvgic_spin
vgic_guest_sgi:
	cmp x19, #3
	b.ne .Lsgi_v2
	msr ICC_SGI1R_EL1, x7
	b .Lsgi_sent
.Lsgi_v2:
	str w7, [x1, #0xf00]
.Lsgi_sent:
	mov x8, #0xbabe
	str x8, [x20, #0x20]
	b .Lvgic_spin
vgic_guest_timer:
	msr daifclr, #3
	mrs x8, cntfrq_el0
	mov x9, #20
	udiv x8, x8, x9
	cmp x22, #1
	b.ne .Lphysical_timer
	mrs x9, cntvct_el0
	add x8, x8, x9
	msr cntv_cval_el0, x8
	mov x8, #1
	msr cntv_ctl_el0, x8
	b .Ltimer_armed
.Lphysical_timer:
	mrs x9, cntpct_el0
	add x8, x8, x9
	msr cntp_cval_el0, x8
	mov x8, #1
	msr cntp_ctl_el0, x8
.Ltimer_armed:
	isb
	b vgic_guest_wait
.Lvgic_irq:
	cmp x19, #3
	b.ne .Lack_v2
	mrs x9, ICC_IAR1_EL1
	b .Lack_done
.Lack_v2:
	ldr w9, [x21, #12]
.Lack_done:
	str x9, [x20, #8]
	msr cntv_ctl_el0, xzr
	msr cntp_ctl_el0, xzr
	isb
	cmp x19, #3
	b.ne .Leoi_v2
	msr ICC_EOIR1_EL1, x9
	msr ICC_DIR_EL1, x9
	b .Leoi_done
.Leoi_v2:
	str w9, [x21, #16]
	str w9, [x21, #0x1000]
.Leoi_done:
	eret
.Lvgic_exception:
	mrs x8, esr_el1
	str x8, [x20, #0x88]
.Lvgic_spin:
	msr daifset, #15
	b .
.balign 2048
.Lvgic_vectors:
.macro vgic_vector target
	b \target
	.balign 128
.endm
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_irq
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_irq
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_irq
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_irq
	vgic_vector .Lvgic_exception
	vgic_vector .Lvgic_exception
vgic_guest_end:
