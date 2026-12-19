// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include "../../fs/kifs/kifs-source.h"

#ifdef CONFIG_KIFS_COMPRESS_ZSTD
static int check_frame(void)
{
	/* A checksummed zstd frame containing "hello, compress framework\n". */
	static const uint8_t frame[] = {
		0x28, 0xb5, 0x2f, 0xfd, 0x04, 0x00, 0xd1, 0x00, 0x00,
		'h', 'e', 'l', 'l', 'o', ',', ' ', 'c', 'o', 'm', 'p', 'r',
		'e', 's', 's', ' ', 'f', 'r', 'a', 'm', 'e', 'w', 'o', 'r',
		'k', '\n', 0xf9, 0x0b, 0x8c, 0xf0
	};
	uint8_t bad[sizeof(frame)], out[sizeof("hello, compress framework\n") - 1];

	if (kifs_unpack_zstd(frame, sizeof(frame), out, sizeof(out)) ||
	    memcmp(out, "hello, compress framework\n", sizeof(out)))
		return EIO;
	memcpy(bad, frame, sizeof(bad));
	bad[sizeof(bad) - 1] ^= 1;
	if (kifs_unpack_zstd(bad, sizeof(bad), out, sizeof(out)) != EBADMSG ||
	    !kifs_unpack_zstd(frame, sizeof(frame) - 1, out, sizeof(out)))
		return EIO;

	/* Change only a raw-block literal, leaving the original checksum. */
	memcpy(bad, frame, sizeof(bad));
	bad[9] = 'H';
	if (kifs_unpack_zstd(bad, sizeof(bad), out, sizeof(out)) != EBADMSG)
		return EIO;
	memcpy(bad + sizeof(bad) - 4, "\x22\xdc\x7e\x20", 4);
	if (kifs_unpack_zstd(bad, sizeof(bad), out, sizeof(out)) ||
	    memcmp(out, "Hello, compress framework\n", sizeof(out)))
		return EIO;
	log_info("KIFS rejected the changed literal and accepted its corrected checksum");

	bad[4] &= ~4U;
	if (kifs_unpack_zstd(bad, sizeof(bad) - 4, out, sizeof(out)) != EBADMSG) {
		log_error("KIFS accepted a frame without a content checksum");
		return EIO;
	}
	return 0;
}
#endif

static int kifs_builtin_selftest(void)
{
	const void *data;
	size_t size;

	if (kifs_image_file("/bin/esysmgr", &data, &size) || size < 4 ||
	    ((uintptr_t)data & (PAGE_SIZE - 1)) || memcmp(data, "\177ELF", 4))
		return EIO;
#ifdef CONFIG_KIFS_COMPRESS_ZSTD
	if (check_frame())
		return EIO;
#endif
	log_info("built-in KIFS selftest passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(kifs_builtin, "kifs-builtin", "built-in KIFS payload",
			 kifs_builtin_selftest, SELFTEST_DEFAULT);
