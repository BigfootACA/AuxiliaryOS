/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpio-private.h"

/* newc, the format Linux uses for its initramfs. */
static const cpio_variant newc={
	.name="newc",
	.magic="070701",
	.format=&cpio_ascii_format,
};

REGISTER_CPIO_VARIANT(newc);
