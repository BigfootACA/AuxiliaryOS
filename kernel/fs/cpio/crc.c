/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpio-private.h"

/*
 * The crc variant shares the newc layout and adds a checksum, which this
 * kernel treats as advisory: the entry data is what it always was.
 */
static const cpio_variant crc={
	.name="newc-crc",
	.magic="070702",
	.format=&cpio_ascii_format,
};

REGISTER_CPIO_VARIANT(crc);
