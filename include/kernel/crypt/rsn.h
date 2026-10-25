/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CRYPT_RSN_H
#define _KERNEL_CRYPT_RSN_H
#include<kernel/crypt/hash.h>

extern int crypto_rsn_kdf(crypto_algorithm alg,const void*key,size_t key_len,
	const char*label,const void*context,size_t context_len,void*out,size_t length);
extern int crypto_hkdf_expand(crypto_algorithm alg,const void*key,size_t key_len,
	const void*info,size_t info_len,void*out,size_t length);
extern bool crypto_equal(const void*a,const void*b,size_t length);
#endif
