/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "policy-private.h"
#ifdef MAC_POLICY_HOST
#include <mbedtls/sha256.h>
#else
#include <kernel/crypt/hash.h>
#endif

int mac_digest(const void *data,size_t size,unsigned char digest[32])
{
	const unsigned char zero[32]={0};
	const unsigned char *bytes=data;
	if(size<80)return EINVAL;
#ifdef MAC_POLICY_HOST
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	int error=mbedtls_sha256_starts(&hash,0);
	if(!error)error=mbedtls_sha256_update(&hash,bytes,32);
	if(!error)error=mbedtls_sha256_update(&hash,zero,32);
	if(!error)error=mbedtls_sha256_update(&hash,bytes+64,size-64);
	if(!error)error=mbedtls_sha256_finish(&hash,digest);
	mbedtls_sha256_free(&hash);
	return error?EIO:0;
#else
	crypto_hash *hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(!hash)return ENOMEM;
	int error=crypto_hash_update(hash,bytes,32);
	if(!error)error=crypto_hash_update(hash,zero,32);
	if(!error)error=crypto_hash_update(hash,bytes+64,size-64);
	if(!error)error=crypto_hash_final(hash,digest,32);
	crypto_hash_free(hash);
	return error;
#endif
}
