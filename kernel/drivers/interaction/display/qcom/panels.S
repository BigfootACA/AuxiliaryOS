/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The descriptions panels.c lists. Host tools assemble this too: no kernel headers. */

	.section .rodata.acpi_panels,"a",%progbits

	.global acpi_panel_xiaomi_p81_boe
	.type acpi_panel_xiaomi_p81_boe,%object
acpi_panel_xiaomi_p81_boe:
	.incbin "kernel/drivers/interaction/display/qcom/panels/xiaomi-p81-boe.xml"
	.if . - acpi_panel_xiaomi_p81_boe - 6933
	.error "xiaomi-p81-boe.xml: size differs from panels.c"
	.endif
	.size acpi_panel_xiaomi_p81_boe,. - acpi_panel_xiaomi_p81_boe

	.section .note.GNU-stack,"",%progbits
