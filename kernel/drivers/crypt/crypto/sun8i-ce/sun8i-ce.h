/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_CRYPT_CRYPTO_SUN8I_CE_H_
#define _KERNEL_DRIVERS_CRYPT_CRYPTO_SUN8I_CE_H_

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/reset.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/sync.h>

#define CE_TDQ 0x00U
#define CE_CTR 0x04U
#define CE_ICR 0x08U
#define CE_ISR 0x0cU
#define CE_TLR 0x10U
#define CE_ESR 0x18U

#define CE_DECRYPTION BIT(8)
#define CE_COMM_INT BIT(31)
#define CE_AES_128BITS 0U
#define CE_AES_192BITS 1U
#define CE_AES_256BITS 2U
#define CE_OP_ECB 0U
#define CE_OP_CBC BIT(8)
#define CE_ALG_AES 0U
#define CE_ALG_DES 1U
#define CE_ALG_3DES 2U
#define CE_ALG_MD5 16U
#define CE_ALG_SHA1 17U
#define CE_ALG_SHA224 18U
#define CE_ALG_SHA256 19U
#define CE_ALG_SHA384 20U
#define CE_ALG_SHA512 21U
#define CE_ALG_TRNG 48U
#define CE_ALG_TRNG_V2 0x1cU
#define CE_ALG_NONE 0xffU
#define CE_MAX_FLOWS 4U
#define CE_TIMEOUT_MS 3000U
#define CE_MAX_TRNG_READ 256U

#define CE_HASH_MD5 BIT(0)
#define CE_HASH_SHA1 BIT(1)
#define CE_HASH_SHA224 BIT(2)
#define CE_HASH_SHA256 BIT(3)
#define CE_HASH_SHA384 BIT(4)
#define CE_HASH_SHA512 BIT(5)
#define CE_HASH_BASE (CE_HASH_MD5|CE_HASH_SHA1|CE_HASH_SHA224|CE_HASH_SHA256)
#define CE_HASH_ALL (CE_HASH_BASE|CE_HASH_SHA384|CE_HASH_SHA512)

typedef enum ce_esr_type{
	CE_ESR_H3,
	CE_ESR_NIBBLE,
	CE_ESR_H6,
}ce_esr_type;

typedef struct ce_variant{
	const char*name;
	const char*clock_names[4];
	uint32_t clock_rates[4];
	unsigned clock_count;
	uint32_t hash_mask;
	ce_esr_type esr_type;
	uint8_t trng_algorithm;
	bool cipher_length_bytes;
	bool hash_length_bits;
	bool trng_length_bytes;
	bool word_addresses;
}ce_variant;

typedef struct ce_sginfo{
	uint32_t addr;
	uint32_t len;
}__attribute__((packed))ce_sginfo;

typedef struct ce_task{
	uint32_t id;
	uint32_t common;
	uint32_t symmetric;
	uint32_t asymmetric;
	uint32_t key;
	uint32_t iv;
	uint32_t counter;
	uint32_t data_length;
	ce_sginfo source[8];
	ce_sginfo destination[8];
	uint32_t next;
	uint32_t reserved[3];
}__attribute__((packed,aligned(8)))ce_task;

typedef struct ce_dma_buffer{
	void*cpu;
	dma_addr_t dma;
	size_t size;
}ce_dma_buffer;

typedef struct sun8i_ce{
	device*dev;
	const ce_variant*variant;
	uint8_t*base;
	clk*clocks[4];
	reset_control*reset;
	unsigned irq;
	completion completions[CE_MAX_FLOWS];
	bool pending[CE_MAX_FLOWS];
	mutex hardware_lock;
	crypto_provider provider;
	hwrng_device hwrng;
	bool irq_registered;
	bool provider_registered;
	bool hwrng_registered;
	bool reset_deasserted;
	unsigned enabled_clocks;
}sun8i_ce;

extern int sun8i_ce_dma_alloc(sun8i_ce*ce,ce_dma_buffer*buffer,size_t size);
extern void sun8i_ce_dma_free(sun8i_ce*ce,ce_dma_buffer*buffer);
extern uint32_t sun8i_ce_dma_address(sun8i_ce*ce,const ce_dma_buffer*buffer);
extern bool sun8i_ce_irq(unsigned irq,void*arg);
extern int sun8i_ce_run_task(sun8i_ce*ce,unsigned flow,ce_dma_buffer*task_buffer);

extern const crypto_provider_ops sun8i_ce_crypto_ops;
extern const hwrng_ops sun8i_ce_hwrng_ops;

#endif
