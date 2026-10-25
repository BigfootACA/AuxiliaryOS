/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CRYPTO_ECDH_H
#define _KERNEL_CRYPTO_ECDH_H
#include<kernel/crypt/crypto.h>

typedef enum crypto_ecdh_curve{
	CRYPTO_ECDH_P256,
	CRYPTO_ECDH_P384,
}crypto_ecdh_curve;

/* Sleepable calls. Scalars, coordinates and shared X are fixed-width big
 * endian (32 bytes for P-256, 48 for P-384); points are 0x04 || X || Y.
 * SMP: generate a scalar in [1,n-1], call public(), exchange the point,
 * then compute() for DHKey. Reverse each SMP wire coordinate separately.
 * Use crypto_submit(AES_CMAC) for f4/f5/f6/g2 and AES_ECB for legacy e().
 * Erase the private scalar and DHKey with crypto_memzero() after use. */
extern int crypto_ecdh_public(crypto_ecdh_curve curve,const uint8_t*private_key,
	size_t private_length,uint8_t*public_key,size_t public_capacity,size_t*public_length);
extern int crypto_ecdh_compute(crypto_ecdh_curve curve,const uint8_t*private_key,
	size_t private_length,const uint8_t*peer_public,size_t peer_length,
	uint8_t*secret,size_t secret_capacity,size_t*secret_length);

#endif
