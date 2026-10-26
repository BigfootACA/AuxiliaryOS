/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_CRYPTO_H
#define _KERNEL_BLUETOOTH_CRYPTO_H
#include<kernel/bluetooth/hci.h>
#include<stddef.h>
#include<stdbool.h>

struct bt_ecc;
extern int smp_e(const uint8_t key[16],uint8_t data[16]);
extern int smp_c1(const uint8_t key[16],const uint8_t random[16],const uint8_t preq[7],
	const uint8_t pres[7],uint8_t iat,const bdaddr_t*ia,uint8_t rat,const bdaddr_t*ra,uint8_t out[16]);
extern int smp_s1(const uint8_t key[16],const uint8_t r1[16],const uint8_t r2[16],uint8_t out[16]);
extern int smp_f4(const uint8_t u[32],const uint8_t v[32],const uint8_t x[16],uint8_t z,uint8_t out[16]);
extern int smp_f5(const uint8_t w[32],const uint8_t n1[16],const uint8_t n2[16],
	const uint8_t a1[7],const uint8_t a2[7],uint8_t mac[16],uint8_t ltk[16]);
extern int smp_f6(const uint8_t w[16],const uint8_t n1[16],const uint8_t n2[16],const uint8_t r[16],
	const uint8_t io[3],const uint8_t a1[7],const uint8_t a2[7],uint8_t out[16]);
extern int smp_g2(const uint8_t u[32],const uint8_t v[32],const uint8_t x[16],const uint8_t y[16],uint32_t*value);
extern struct bt_ecc*bt_ecc_create(uint8_t public_key[64]);
extern int bt_ecc_dhkey(struct bt_ecc*ecc,const uint8_t peer[64],uint8_t key[32]);
extern void bt_ecc_free(struct bt_ecc*ecc);
extern bool bt_crypto_equal(const void*a,const void*b,size_t len);
extern void bt_crypto_zero(void*data,size_t len);
#endif
