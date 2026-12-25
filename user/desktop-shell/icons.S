/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The pixels of icons.c, built from icons/*.png, see icons/README.md. */

	.section .rodata.shell_icons,"a",%progbits

	.macro icon name
	.balign 16
	.global shell_icon_\name\()_map
	.hidden shell_icon_\name\()_map
	.type shell_icon_\name\()_map, %object
shell_icon_\name\()_map:
	.incbin "user/desktop-shell/icons/\name\().bin"
	/* 24x24 ARGB8888, as icons.c describes it */
	.if (. - shell_icon_\name\()_map) != 2304
	.error "an icon is not 24x24 ARGB8888"
	.endif
	.size shell_icon_\name\()_map, .-shell_icon_\name\()_map
	.endm

	icon terminal
	icon files
	icon settings
	icon monitor
	icon editor
	icon calc
	icon image

	.section .note.GNU-stack,"",%progbits
