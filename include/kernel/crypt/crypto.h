/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CRYPTO_H
#define _KERNEL_CRYPTO_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct crypto_request crypto_request;
typedef struct crypto_provider crypto_provider;
typedef struct crypto_provider_ops crypto_provider_ops;

#define CRYPTO_AES_BLOCK_SIZE 16U
#define CRYPTO_DES_BLOCK_SIZE 8U
#define CRYPTO_MD5_DIGEST_SIZE 16U
#define CRYPTO_SHA1_DIGEST_SIZE 20U
#define CRYPTO_SHA224_DIGEST_SIZE 28U
#define CRYPTO_SHA256_DIGEST_SIZE 32U
#define CRYPTO_SHA384_DIGEST_SIZE 48U
#define CRYPTO_SHA512_DIGEST_SIZE 64U
#define CRYPTO_HASH_BLOCK_SIZE 64U
#define CRYPTO_HASH_BLOCK_SIZE_128 128U

typedef enum crypto_algorithm{
	CRYPTO_ALGORITHM_INVALID,
	CRYPTO_ALGORITHM_AES_ECB,
	CRYPTO_ALGORITHM_AES_CBC,
	CRYPTO_ALGORITHM_AES_CTR,
	CRYPTO_ALGORITHM_AES_XTS,
	CRYPTO_ALGORITHM_DES_ECB,
	CRYPTO_ALGORITHM_DES_CBC,
	CRYPTO_ALGORITHM_3DES_ECB,
	CRYPTO_ALGORITHM_3DES_CBC,
	CRYPTO_ALGORITHM_SHA1,
	CRYPTO_ALGORITHM_SHA256,
	CRYPTO_ALGORITHM_HMAC_SHA1,
	CRYPTO_ALGORITHM_HMAC_SHA256,
	CRYPTO_ALGORITHM_HMAC_SHA384,
	CRYPTO_ALGORITHM_HMAC_SHA512,
	CRYPTO_ALGORITHM_AUTHENC_SHA1_DES_CBC,
	CRYPTO_ALGORITHM_AUTHENC_SHA1_3DES_CBC,
	CRYPTO_ALGORITHM_AUTHENC_SHA256_DES_CBC,
	CRYPTO_ALGORITHM_AUTHENC_SHA256_3DES_CBC,
	CRYPTO_ALGORITHM_AUTHENC_SHA256_AES_CBC,
	CRYPTO_ALGORITHM_AES_CCM,
	CRYPTO_ALGORITHM_AES_CCM_RFC4309,
	CRYPTO_ALGORITHM_AES_GCM,
	CRYPTO_ALGORITHM_AES_CMAC,
	CRYPTO_ALGORITHM_AES_KW,
	CRYPTO_ALGORITHM_MD5,
	CRYPTO_ALGORITHM_SHA224,
	CRYPTO_ALGORITHM_SHA384,
	CRYPTO_ALGORITHM_SHA512,
	CRYPTO_ALGORITHM_MAX,
}crypto_algorithm;

struct crypto_request{
	crypto_algorithm algorithm;
	bool encrypt;
	const uint8_t*key;
	size_t key_length;
	const uint8_t*auth_key;
	size_t auth_key_length;
	uint8_t*iv;
	size_t iv_length;
	/* AES-XTS iv is a little-endian data-unit number; each request is one
	 * data unit, starts its tweak from that DUN, and rejects CTS lengths. */
	const void*src;
	void*dst;
	size_t length;
	const void*associated_data;
	size_t associated_data_length;
	uint8_t*tag;
	size_t tag_length;
	size_t output_length;
	uint8_t*digest;
	size_t digest_length;
};

struct crypto_provider_ops{
	bool(*supports)(crypto_provider*provider,crypto_algorithm algorithm);
	/* Optional request-level filter for key sizes and hardware limits. */
	bool(*accepts)(crypto_provider*provider,const crypto_request*request);
	int(*submit)(crypto_provider*provider,crypto_request*request);
};

struct crypto_provider{
	const char*name;
	device*dev;
	const crypto_provider_ops*ops;
	unsigned priority;
	void*private;
	mutex request_lock;
	unsigned users;
	bool registered;
	bool removing;
	crypto_provider*next;
};

extern const char*crypto_algorithm_name(crypto_algorithm algorithm);
extern int crypto_request_validate(const crypto_request*request);
extern void crypto_software_aes_xts_cache_flush(void);
extern int crypto_provider_register(crypto_provider*provider);
/* EBUSY is retryable after requests selected before removal have drained. */
extern int crypto_provider_unregister(crypto_provider*provider);
extern int crypto_submit(crypto_request*request);
/* An unnamed submit retries ENOTSUP providers; each provider gets a copy. */
extern int crypto_submit_provider(const char*name,crypto_request*request);
extern unsigned crypto_provider_names(char(*names)[64],unsigned capacity);
extern void crypto_memzero(void*data,size_t len);
extern bool crypto_memneq(const void*left,const void*right,size_t len);

#endif
