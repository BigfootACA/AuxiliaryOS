/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CRYPT_SAE_H
#define _KERNEL_CRYPT_SAE_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct crypto_sae crypto_sae;
/* Sleepable group-19 SAE exchange. Buffers contain authentication payloads,
 * excluding the algorithm/transaction/status fields. Only a verified confirm
 * releases PMK. The caller owns and serializes the context and erases PMK. */
extern crypto_sae*crypto_sae_create(const uint8_t own[6],const uint8_t peer[6],const void*password,size_t length);
extern crypto_sae*crypto_sae_create_group(const uint8_t own[6],const uint8_t peer[6],
	const void*password,size_t length,unsigned group,bool h2e,const void*ssid,size_t ssid_len);
extern int crypto_sae_commit(crypto_sae*sae,uint8_t*out,size_t capacity,size_t*length);
extern int crypto_sae_process(crypto_sae*sae,const uint8_t*commit,size_t length,uint8_t*out,size_t capacity,size_t*out_len);
extern int crypto_sae_confirm(crypto_sae*sae,const uint8_t*confirm,size_t length,uint8_t pmk[32]);
extern int crypto_sae_pmkid(crypto_sae*sae,uint8_t pmkid[16]);
extern int crypto_sae_map(unsigned group,const uint8_t*field,size_t length,uint8_t*point);
extern int crypto_sae_known_answer(void);
extern void crypto_sae_free(crypto_sae*sae);
#endif
