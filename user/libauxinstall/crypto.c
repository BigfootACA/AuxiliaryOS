// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <auxinstall/crypto-params.h>
#include <monocypher-ed25519.h>
#include <string.h>

void aux_install_wipe(void *data, size_t size)
{
	crypto_wipe(data, size);
}

int aux_install_derive_key(uint8_t key[AUX_INSTALL_KEY_SIZE], enum aux_install_key_purpose purpose,
	const uint8_t release_key[AUX_INSTALL_KEY_SIZE], const uint8_t install_id[AUX_INSTALL_UUID_SIZE],
	const void *serial, size_t serial_size)
{
	const char *label;
	crypto_sha512_hmac_ctx hmac;
	uint8_t prk[64], block[64], length[2], counter = 1;

	if (!key || !release_key || !install_id || !serial || !serial_size)
		return AUX_INSTALL_E_ARGUMENT;
	if (serial_size > UINT16_MAX)
		return AUX_INSTALL_E_LIMIT;
	if (!aux_utf8(serial, serial_size))
		return AUX_INSTALL_E_FORMAT;
	if (purpose == AUX_INSTALL_KEY_STAGE2)
		label = AUX_INSTALL_STAGE2_INFO;
	else if (purpose == AUX_INSTALL_KEY_CEK_WRAP)
		label = AUX_INSTALL_CEK_INFO;
	else
		return AUX_INSTALL_E_ARGUMENT;
	aux_store_be(length, sizeof(length), serial_size);
	crypto_sha512_hmac(prk, install_id, AUX_INSTALL_UUID_SIZE, release_key, AUX_INSTALL_KEY_SIZE);
	crypto_sha512_hmac_init(&hmac, prk, sizeof(prk));
	crypto_sha512_hmac_update(&hmac, (const uint8_t *)label, strlen(label));
	crypto_sha512_hmac_update(&hmac, length, sizeof(length));
	crypto_sha512_hmac_update(&hmac, serial, serial_size);
	crypto_sha512_hmac_update(&hmac, &counter, 1);
	crypto_sha512_hmac_final(&hmac, block);
	memcpy(key, block, AUX_INSTALL_KEY_SIZE);
	crypto_wipe(prk, sizeof(prk));
	crypto_wipe(block, sizeof(block));
	crypto_wipe(&hmac, sizeof(hmac));
	return AUX_INSTALL_OK;
}

static int open_aead(uint8_t *plain, size_t size, const uint8_t *key, const uint8_t *nonce,
	const uint8_t *ad, size_t ad_size, const uint8_t *cipher)
{
	crypto_aead_ctx ctx;
	uint8_t spare;
	int result;

	crypto_aead_init_ietf(&ctx, key, nonce);
	result = crypto_aead_read(&ctx, plain ? plain : &spare, cipher + size, ad, ad_size,
				  cipher, size);
	crypto_wipe(&ctx, sizeof(ctx));
	return result ? AUX_INSTALL_E_AUTH : AUX_INSTALL_OK;
}

int aux_install_cek_open(uint8_t cek[AUX_INSTALL_KEY_SIZE], const uint8_t key[AUX_INSTALL_KEY_SIZE],
	const uint8_t install_id[AUX_INSTALL_UUID_SIZE], const uint8_t artifact_id[AUX_INSTALL_UUID_SIZE],
	const uint8_t wrapped[AUX_INSTALL_WRAPPED_CEK_SIZE])
{
	uint8_t ad[sizeof(AUX_INSTALL_CEK_AD) - 1 + 2 * AUX_INSTALL_UUID_SIZE] = AUX_INSTALL_CEK_AD;

	if (!cek || !key || !install_id || !artifact_id || !wrapped)
		return AUX_INSTALL_E_ARGUMENT;
	memcpy(ad + sizeof(AUX_INSTALL_CEK_AD) - 1, install_id, AUX_INSTALL_UUID_SIZE);
	memcpy(ad + sizeof(ad) - AUX_INSTALL_UUID_SIZE, artifact_id, AUX_INSTALL_UUID_SIZE);
	return open_aead(cek, AUX_INSTALL_KEY_SIZE, key, wrapped, ad, sizeof(ad),
			 wrapped + AUX_INSTALL_NONCE_SIZE);
}

int aux_install_seal_open(void *plain, size_t plain_size, const uint8_t key[AUX_INSTALL_KEY_SIZE],
	enum aux_install_seal_kind kind, const uint8_t artifact_id[AUX_INSTALL_UUID_SIZE],
	const void *sealed, size_t sealed_size)
{
	uint8_t ad[sizeof(AUX_INSTALL_SEAL_AD) + AUX_INSTALL_UUID_SIZE] = AUX_INSTALL_SEAL_AD;
	const uint8_t *bytes = sealed;

	if ((!plain && plain_size) || !key || !artifact_id || !sealed ||
	    (kind != AUX_INSTALL_SEAL_STAGE2 && kind != AUX_INSTALL_SEAL_MODULE))
		return AUX_INSTALL_E_ARGUMENT;
#if SIZE_MAX > AUX_INSTALL_IETF_MAX_PLAIN
	if (plain_size > AUX_INSTALL_IETF_MAX_PLAIN)
		return AUX_INSTALL_E_LIMIT;
#endif
	if (sealed_size < AUX_INSTALL_SEAL_OVERHEAD ||
	    sealed_size - AUX_INSTALL_SEAL_OVERHEAD != plain_size)
		return AUX_INSTALL_E_FORMAT;
	ad[sizeof(AUX_INSTALL_SEAL_AD) - 1] = (uint8_t)kind;
	memcpy(ad + sizeof(AUX_INSTALL_SEAL_AD), artifact_id, AUX_INSTALL_UUID_SIZE);
	return open_aead(plain, plain_size, key, bytes, ad, sizeof(ad),
			 bytes + AUX_INSTALL_NONCE_SIZE);
}

int aux_install_chunk_layout(uint64_t plain_size, uint64_t *chunk_count, uint64_t *cipher_size)
{
	uint64_t chunks = plain_size / AUX_INSTALL_CHUNK_SIZE;

	if (!plain_size || plain_size % AUX_INSTALL_CHUNK_SIZE)
		chunks++;
	if (chunks > (UINT64_MAX - plain_size) / AUX_INSTALL_TAG_SIZE)
		return AUX_INSTALL_E_LIMIT;
	if (chunk_count)
		*chunk_count = chunks;
	if (cipher_size)
		*cipher_size = plain_size + chunks * AUX_INSTALL_TAG_SIZE;
	return AUX_INSTALL_OK;
}

int aux_install_chunk_open(void *plain, size_t plain_size, const uint8_t cek[AUX_INSTALL_KEY_SIZE],
	const uint8_t artifact_id[AUX_INSTALL_UUID_SIZE], uint64_t total_plain_size, uint64_t index,
	const void *cipher, size_t cipher_size)
{
	uint8_t nonce[AUX_INSTALL_NONCE_SIZE] = {0};
	uint8_t ad[sizeof(AUX_INSTALL_CHUNK_AD) - 1 + AUX_INSTALL_UUID_SIZE + 17] = AUX_INSTALL_CHUNK_AD;
	uint64_t chunks, remaining;
	int error;
	bool last;

	if ((!plain && plain_size) || !cek || !artifact_id || !cipher)
		return AUX_INSTALL_E_ARGUMENT;
	error = aux_install_chunk_layout(total_plain_size, &chunks, NULL);
	if (error)
		return error;
	if (index >= chunks)
		return AUX_INSTALL_E_FORMAT;
	last = index == chunks - 1;
	remaining = total_plain_size - index * AUX_INSTALL_CHUNK_SIZE;
	if (plain_size != (last ? remaining : AUX_INSTALL_CHUNK_SIZE) ||
	    cipher_size != plain_size + AUX_INSTALL_TAG_SIZE)
		return AUX_INSTALL_E_FORMAT;
	aux_store_be(nonce + 4, 8, index);
	memcpy(ad + sizeof(AUX_INSTALL_CHUNK_AD) - 1, artifact_id, AUX_INSTALL_UUID_SIZE);
	aux_store_be(ad + sizeof(ad) - 17, 8, total_plain_size);
	aux_store_be(ad + sizeof(ad) - 9, 8, index);
	ad[sizeof(ad) - 1] = last;
	return open_aead(plain, plain_size, cek, nonce, ad, sizeof(ad), cipher);
}
