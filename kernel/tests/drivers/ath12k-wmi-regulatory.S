/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* A captured regulatory channel list event in the byte order of the firmware, little endian. */

	.section .rodata.ath12k_wmi_regulatory,"a",%progbits

	.balign 4
	.global ath12k_wmi_regulatory
	.type ath12k_wmi_regulatory,%object
ath12k_wmi_regulatory:
	.incbin "kernel/tests/drivers/ath12k-wmi-regulatory.bin"
	.if . - ath12k_wmi_regulatory - 600
	.error "ath12k-wmi-regulatory.bin: size differs from ath12k-wmi-selftest.c"
	.endif
	.size ath12k_wmi_regulatory,. - ath12k_wmi_regulatory

	.section .note.GNU-stack,"",%progbits
