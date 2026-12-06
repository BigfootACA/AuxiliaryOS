/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_CRYPTO_PARAMS_H
#define AUXINSTALL_CRYPTO_PARAMS_H

#include <auxinstall/manifest.h>

#define AUX_INSTALL_KEY_SIZE 32U
#define AUX_INSTALL_NONCE_SIZE 12U
#define AUX_INSTALL_TAG_SIZE 16U
#define AUX_INSTALL_SEAL_OVERHEAD (AUX_INSTALL_NONCE_SIZE + AUX_INSTALL_TAG_SIZE)
#define AUX_INSTALL_CHUNK_SIZE (1024U * 1024U)
#define AUX_INSTALL_IETF_MAX_PLAIN (UINT64_C(0xffffffff) * 64U)
#define AUX_INSTALL_CHUNK_AD "AUXCHK1"
#define AUX_INSTALL_CEK_AD "AUXCEK1"
#define AUX_INSTALL_SEAL_AD "AUXSEAL1"
#define AUX_INSTALL_STAGE2_INFO "AUXOS-STAGE2-v1"
#define AUX_INSTALL_CEK_INFO "AUXOS-CEK-WRAP-v1"

enum aux_install_key_purpose {
	AUX_INSTALL_KEY_STAGE2 = 1,
	AUX_INSTALL_KEY_CEK_WRAP,
};

enum aux_install_seal_kind {
	AUX_INSTALL_SEAL_STAGE2 = 1,
	AUX_INSTALL_SEAL_MODULE,
};

struct aux_install_sha256 {
	uint32_t state[8];
	uint64_t size;
	uint8_t block[64];
};

void aux_install_sha256_init(struct aux_install_sha256 *ctx);
int aux_install_sha256_update(struct aux_install_sha256 *ctx, const void *data, size_t size);
void aux_install_sha256_final(struct aux_install_sha256 *ctx, uint8_t hash[AUX_INSTALL_SHA256_SIZE]);
void aux_install_wipe(void *data, size_t size);

int aux_install_derive_key(uint8_t key[AUX_INSTALL_KEY_SIZE], enum aux_install_key_purpose purpose,
	const uint8_t release_key[AUX_INSTALL_KEY_SIZE], const uint8_t install_id[AUX_INSTALL_UUID_SIZE],
	const void *serial, size_t serial_size);

int aux_install_cek_open(uint8_t cek[AUX_INSTALL_KEY_SIZE], const uint8_t key[AUX_INSTALL_KEY_SIZE],
	const uint8_t install_id[AUX_INSTALL_UUID_SIZE], const uint8_t artifact_id[AUX_INSTALL_UUID_SIZE],
	const uint8_t wrapped[AUX_INSTALL_WRAPPED_CEK_SIZE]);

/* Output is unchanged on failure. Output may be disjoint or exactly in place. */
int aux_install_seal_open(void *plain, size_t plain_size, const uint8_t key[AUX_INSTALL_KEY_SIZE],
	enum aux_install_seal_kind kind, const uint8_t artifact_id[AUX_INSTALL_UUID_SIZE],
	const void *sealed, size_t sealed_size);

int aux_install_chunk_layout(uint64_t plain_size, uint64_t *chunk_count, uint64_t *cipher_size);
int aux_install_chunk_open(void *plain, size_t plain_size, const uint8_t cek[AUX_INSTALL_KEY_SIZE],
	const uint8_t artifact_id[AUX_INSTALL_UUID_SIZE], uint64_t total_plain_size, uint64_t index,
	const void *cipher, size_t cipher_size);

#endif
