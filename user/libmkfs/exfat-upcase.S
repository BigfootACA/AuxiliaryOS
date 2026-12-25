/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The exFAT up-case table, little endian, from exfat-upcase.txt. */

	.section .rodata.exfat_upcase,"a",%progbits

	.balign 2
	.global exfat_upcase
	.hidden exfat_upcase
	.type exfat_upcase, %object
exfat_upcase:
	.incbin "user/libmkfs/exfat-upcase.bin"
	.global exfat_upcase_end
	.hidden exfat_upcase_end
exfat_upcase_end:
	.size exfat_upcase, exfat_upcase_end-exfat_upcase

	.section .note.GNU-stack,"",%progbits
