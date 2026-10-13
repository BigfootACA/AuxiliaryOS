/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _ROCKCHIP_RK3288_CRYPTO_H
#define _ROCKCHIP_RK3288_CRYPTO_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/hwrng.h>

#define RK_CRYPTO_MAX_CLOCKS 4U
#define RK_CRYPTO_MAX_RESETS 3U

typedef struct rk_crypto_variant{
	unsigned clocks;
	bool trng;
	bool limit_sclk;
}rk_crypto_variant;

typedef struct rk_crypto{
	device*dev;
	uint8_t*base;
	const rk_crypto_variant*variant;
	clk*clocks[RK_CRYPTO_MAX_CLOCKS];
	reset_control*resets[RK_CRYPTO_MAX_RESETS];
	unsigned clock_count;
	unsigned reset_count;
	mutex hardware_lock;
	crypto_provider provider;
	hwrng_device rng;
	char*rng_name;
	bool clocks_on;
	bool provider_registered;
	bool rng_registered;
}rk_crypto;

extern const crypto_provider_ops rk_crypto_ops;
extern const hwrng_ops rk_rng_ops;
extern void rk_crypto_clear_cipher_state(rk_crypto*rk);

#endif
