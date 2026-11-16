/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "rng-private.h"
#include <kernel/crypt/crypto.h>
#include <kernel/core/spinlock.h>
#include <platform.h>
#if defined(HAVE_cpu_context_aarch64)
#include <asm/hwcap.h>

static spinlock rndr_lock = spinlock_initiator;

bool efi_rng_rndr_available(void)
{
	return (arm_hwcap2() & HWCAP2_RNG) != 0;
}

int efi_rng_rndr_read(void *buffer, size_t length)
{
	uint8_t *output = buffer;

	for (size_t offset = 0; offset < length;) {
		uint64_t value = 0;
		unsigned int valid = 0;
		size_t count;

		for (unsigned int attempt = 0; attempt < 16 && !valid; attempt++) {
			uintn_t flags = spinlock_lock_irqsave(&rndr_lock);

			if (efi_rng_rndr_available())
				__asm__ volatile("mrs %0, S3_3_C2_C4_0\n\tcset %w1, ne"
					: "=r"(value), "=r"(valid) : : "cc");
			spinlock_unlock_irqrestore(&rndr_lock, flags);
		}
		if (!valid) {
			crypto_memzero(&value, sizeof(value));
			return EAGAIN;
		}
		count = MIN(length - offset, sizeof(value));
		memcpy(output + offset, &value, count);
		crypto_memzero(&value, sizeof(value));
		offset += count;
	}
	return 0;
}
#else
bool efi_rng_rndr_available(void)
{
	return false;
}

int efi_rng_rndr_read(void *buffer, size_t length)
{
	(void)buffer;
	(void)length;
	return ENOTSUP;
}
#endif
