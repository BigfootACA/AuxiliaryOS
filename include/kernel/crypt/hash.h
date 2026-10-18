/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CRYPT_HASH_H
#define KERNEL_CRYPT_HASH_H

#include<kernel/crypt/crypto.h>

typedef struct crypto_hash crypto_hash;

/* MD5 and SHA1 remain available for compatibility, not signature policy.
 * Operations serialize per context; callers own context lifetime and must
 * exclude concurrent destruction. Finalization consumes an active context. */
extern size_t crypto_hash_size(crypto_algorithm algorithm);
extern crypto_hash*crypto_hash_create(crypto_algorithm algorithm);
extern crypto_hash*crypto_hash_clone(crypto_hash*source);
extern int crypto_hash_update(crypto_hash*hash,const void*data,size_t length);
extern int crypto_hash_final(crypto_hash*hash,void*output,size_t capacity);
extern void crypto_hash_free(crypto_hash*hash);

#endif
