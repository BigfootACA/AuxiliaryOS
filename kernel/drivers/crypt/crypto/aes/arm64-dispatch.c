/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/simd.h>
#include<kernel/core/initdata.h>
#include<arch/arm64/platform.h>
#include<asm/hwcap.h>

extern int crypto_arm64_aes_submit(crypto_request*r);
extern int crypto_software_aes_submit(crypto_request*r);

static int ce_submit(crypto_provider*p,crypto_request*r){
	uint64_t caps=HWCAP_AES|HWCAP_ASIMD;
	(void)p;
	if(r->algorithm==CRYPTO_ALGORITHM_AES_GCM)caps|=HWCAP_PMULL;
	/* Bound the non-preemptible section; large requests use the scalar path. */
	if(r->length>16384||r->associated_data_length>16384||!crypto_simd_begin(caps))
		return crypto_software_aes_submit(r);
	int ret=crypto_arm64_aes_submit(r);
	crypto_simd_end();
	return ret;
}

static bool ce_supports(crypto_provider*p,crypto_algorithm algorithm){
	(void)p;
	if((arm_hwcap()&(HWCAP_AES|HWCAP_ASIMD))!=(HWCAP_AES|HWCAP_ASIMD))return false;
	if(algorithm==CRYPTO_ALGORITHM_AES_GCM)return (arm_hwcap()&HWCAP_PMULL)!=0;
	return algorithm==CRYPTO_ALGORITHM_AES_ECB||algorithm==CRYPTO_ALGORITHM_AES_CBC||
		algorithm==CRYPTO_ALGORITHM_AES_CTR||algorithm==CRYPTO_ALGORITHM_AES_XTS||
		algorithm==CRYPTO_ALGORITHM_AES_CMAC;
}

static const crypto_provider_ops ce_ops={.supports=ce_supports,.submit=ce_submit};
static crypto_provider ce_provider={.name="arm64-aes-ce",.ops=&ce_ops,.priority=50};

static void ce_init(void){
	if((arm_hwcap()&(HWCAP_AES|HWCAP_ASIMD))==(HWCAP_AES|HWCAP_ASIMD))
		(void)crypto_provider_register(&ce_provider);
}
KERNEL_CONSTRUCTOR(ce_init);
