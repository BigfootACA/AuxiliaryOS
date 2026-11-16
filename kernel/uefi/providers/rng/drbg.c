/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "rng-private.h"
#include <kernel/crypt/crypto.h>
#include <kernel/crypt/hwrng.h>
#include <mbedtls/ctr_drbg.h>

static int entropy(void *context, unsigned char *buffer, size_t length)
{
	uint8_t bytes[64];
	int result;

	(void)context;
	if (length > sizeof(bytes))
		return -1;
	result = hwrng_read_raw_quality(bytes, length, false, HWRNG_QUALITY_FULL);
	if (!result)
		memcpy(buffer, bytes, length);
	crypto_memzero(bytes, sizeof(bytes));
	return result ? -1 : 0;
}

void efi_rng_drbg_free(void *state)
{
	if (!state)
		return;
	mbedtls_ctr_drbg_free(state);
	free(state);
}

int efi_rng_drbg_generate(void **state, void *buffer, size_t length)
{
	mbedtls_ctr_drbg_context *generator = *state;

	if (!generator) {
		generator = zalloc(sizeof(*generator));
		if (!generator)
			return ENOMEM;
		mbedtls_ctr_drbg_init(generator);
		mbedtls_ctr_drbg_set_entropy_len(generator, 48);
		mbedtls_ctr_drbg_set_nonce_len(generator, 0);
		if (mbedtls_ctr_drbg_seed(generator, entropy, NULL, NULL, 0)) {
			efi_rng_drbg_free(generator);
			return EIO;
		}
		*state = generator;
	}
	return mbedtls_ctr_drbg_random(generator, buffer, length) ? EIO : 0;
}

#ifdef CONFIG_FULL_SELFTEST
static int known_entropy(void *context, unsigned char *buffer, size_t length)
{
	unsigned int *offset = context;

	if (*offset > 48 || length > 48 - *offset)
		return -1;
	for (size_t index = 0; index < length; index++)
		buffer[index] = (uint8_t)(*offset + index);
	*offset += length;
	return 0;
}

bool efi_rng_drbg_known_answer(void)
{
	static const uint8_t expected[] = {
		0x8d, 0xa6, 0xcc, 0x59, 0xe7, 0x03, 0xce, 0xd0,
		0x7d, 0x58, 0xd9, 0x6e, 0x5b, 0x6d, 0x78, 0x36,
		0xc3, 0x25, 0x99, 0x73, 0x5b, 0x73, 0x4f, 0x88,
		0xc1, 0xa7, 0x3b, 0x53, 0xc7, 0xa6, 0xd8, 0x2e,
	};
	uint8_t nonce[16], output[sizeof(expected)];
	unsigned int offset = 0;
	mbedtls_ctr_drbg_context generator;
	bool success;

	for (size_t index = 0; index < sizeof(nonce); index++)
		nonce[index] = (uint8_t)(0x20 + index);
	mbedtls_ctr_drbg_init(&generator);
	mbedtls_ctr_drbg_set_entropy_len(&generator, 48);
	mbedtls_ctr_drbg_set_nonce_len(&generator, 0);
	success = !mbedtls_ctr_drbg_seed(&generator, known_entropy, &offset,
					 nonce, sizeof(nonce)) &&
		!mbedtls_ctr_drbg_random(&generator, output, sizeof(output)) &&
		!mbedtls_ctr_drbg_random(&generator, output, sizeof(output)) &&
		!memcmp(output, expected, sizeof(output));
	mbedtls_ctr_drbg_free(&generator);
	crypto_memzero(output, sizeof(output));
	return success;
}
#endif
