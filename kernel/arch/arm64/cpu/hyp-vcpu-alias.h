/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARM64_HYP_VCPU_ALIAS_H
#define ARM64_HYP_VCPU_ALIAS_H

.macro guest_mrs dst, reg, alias, vhe=-1
	.if \vhe>=0
	.if \vhe
	mrs \dst, \alias
	.else
	mrs \dst, \reg
	.endif
	.else
	mrs \dst, hcr_el2
	tbz \dst, #34, .Lguest_read_nvhe_\@
	mrs \dst, \alias
	b .Lguest_read_done_\@
.Lguest_read_nvhe_\@:
	mrs \dst, \reg
.Lguest_read_done_\@:
	.endif
.endm

.macro guest_msr reg, alias, src, vhe=-1
	.if \vhe>=0
	.if \vhe
	msr \alias, \src
	.else
	msr \reg, \src
	.endif
	.else
	mrs x16, hcr_el2
	tbz x16, #34, .Lguest_write_nvhe_\@
	msr \alias, \src
	b .Lguest_write_done_\@
.Lguest_write_nvhe_\@:
	msr \reg, \src
.Lguest_write_done_\@:
	.endif
.endm

.macro hyp_vector_access value, features
	mrs x16, hcr_el2
	tbz x16, #34, .Lvector_nvhe_\@
	orr \value, \value, #(3<<20)
	tst \features, #NFEAT_SVE
	b.eq .Lvector_vhe_no_sve_\@
	orr \value, \value, #(3<<16)
.Lvector_vhe_no_sve_\@:
	tst \features, #NFEAT_SME
	b.eq .Lvector_access_done_\@
	orr \value, \value, #(3<<24)
	b .Lvector_access_done_\@
.Lvector_nvhe_\@:
	bic \value, \value, #(1<<10)
	tst \features, #NFEAT_SVE
	b.eq .Lvector_nvhe_no_sve_\@
	bic \value, \value, #(1<<8)
.Lvector_nvhe_no_sve_\@:
	tst \features, #NFEAT_SME
	b.eq .Lvector_access_done_\@
	bic \value, \value, #(1<<12)
.Lvector_access_done_\@:
.endm

#endif
