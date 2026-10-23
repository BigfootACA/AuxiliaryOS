/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm Inline Crypto Engine interface. */

#ifndef INCLUDE_KERNEL_SOC_QCOM_ICE_H
#define INCLUDE_KERNEL_SOC_QCOM_ICE_H

#include<stddef.h>
#include<stdint.h>

typedef struct device device;
typedef struct blk_crypto_key blk_crypto_key;
typedef struct qcom_ice qcom_ice;

#define QCOM_ICE_MAX_WRAPPED_KEY_SIZE 128U
#define QCOM_ICE_SW_SECRET_SIZE        32U

/* NULL with errno ENOENT when the consumer describes no ICE at all. */
extern qcom_ice*qcom_ice_get(device*consumer);
extern void qcom_ice_put(qcom_ice*ice);

extern int qcom_ice_enable(qcom_ice*ice);
extern int qcom_ice_resume(qcom_ice*ice);
extern int qcom_ice_suspend(qcom_ice*ice);
extern int qcom_ice_program_key(qcom_ice*ice,unsigned slot,const blk_crypto_key*key);
extern int qcom_ice_evict_key(qcom_ice*ice,unsigned slot);
extern unsigned qcom_ice_get_supported_key_type(qcom_ice*ice);
extern int qcom_ice_derive_sw_secret(
	qcom_ice*ice,const uint8_t*ephemeral_key,size_t ephemeral_key_size,uint8_t secret[QCOM_ICE_SW_SECRET_SIZE]
);
extern int qcom_ice_generate_key(qcom_ice*ice,uint8_t long_term_key[QCOM_ICE_MAX_WRAPPED_KEY_SIZE]);
extern int qcom_ice_prepare_key(
	qcom_ice*ice,const uint8_t*long_term_key,size_t long_term_key_size,uint8_t ephemeral_key[QCOM_ICE_MAX_WRAPPED_KEY_SIZE]
);
extern int qcom_ice_import_key(
	qcom_ice*ice,const uint8_t*raw_key,size_t raw_key_size,uint8_t long_term_key[QCOM_ICE_MAX_WRAPPED_KEY_SIZE]
);

#endif
