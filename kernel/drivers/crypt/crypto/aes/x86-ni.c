/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/crypt/crypto.h>
#include<errno.h>
#include<mbedtls/aes.h>

int crypto_x86_aes_submit(crypto_request*r){
	mbedtls_aes_xts_context xts;
	int ret;

	if((ret=crypto_request_validate(r))!=0)return ret;
	if(r->algorithm!=CRYPTO_ALGORITHM_AES_XTS)return ENOTSUP;
	mbedtls_aes_xts_init(&xts);
	ret=r->encrypt?mbedtls_aes_xts_setkey_enc(&xts,r->key,r->key_length*8):
		mbedtls_aes_xts_setkey_dec(&xts,r->key,r->key_length*8);
	if(!ret)ret=mbedtls_aes_crypt_xts(&xts,
		r->encrypt?MBEDTLS_AES_ENCRYPT:MBEDTLS_AES_DECRYPT,
		r->length,r->iv,r->src,r->dst);
	mbedtls_aes_xts_free(&xts);
	return ret?EIO:0;
}
