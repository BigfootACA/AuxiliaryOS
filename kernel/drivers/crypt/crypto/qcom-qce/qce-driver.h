/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _QCOM_QCE_DRIVER_H
#define _QCOM_QCE_DRIVER_H

#ifndef TAG
#define TAG "qcom-qce"
#endif

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#include<kernel/soc/dma.h>
#include<kernel/crypt/crypto.h>
#include<platform.h>

#include"qce-registers.h"

#define QCE_BAM_BURST_SIZE          64U
#define QCE_RESULT_SIZE             128U
#define QCE_CCM_RESULT_SIZE         QCE_BAM_BURST_SIZE
#define QCE_DEFAULT_MEM_BANDWIDTH   393600U
#define QCE_MINIMUM_MMIO_SIZE       (QCE_REG_LAST+sizeof(uint32_t))
#define QCE_XTS_DATA_UNIT_MAX       UINT32_C(0x000fffff)
#define QCE_MAX_SEGMENT_SIZE        UINT32_MAX
#define QCE_MAX_ASSOC_OFFSET        UINT16_MAX
#define QCE_TIMEOUT_MIN_MS          1000U
#define QCE_TIMEOUT_MAX_MS          30000U
#define QCE_SHA_BLOCK_SIZE          64U
#define QCE_CCM_AAD_HEADER_MAX      6U
#define QCE_CCM_RFC4309_SALT_SIZE   3U

enum qce_flags{
	QCE_F_DES=BIT(0),
	QCE_F_3DES=BIT(1),
	QCE_F_AES=BIT(2),
	QCE_F_SHA1=BIT(3),
	QCE_F_SHA256=BIT(4),
	QCE_F_HMAC=BIT(5),
	QCE_F_CBC=BIT(8),
	QCE_F_ECB=BIT(9),
	QCE_F_CTR=BIT(10),
	QCE_F_XTS=BIT(11),
	QCE_F_CCM=BIT(12),
	QCE_F_RFC4309=BIT(13),
	QCE_F_CMAC=BIT(14),
};

typedef struct qce_result_dump{
	uint32_t auth_iv[16];
	uint32_t auth_byte_count[4];
	uint32_t encr_cntr_iv[4];
	uint32_t status;
	uint32_t status2;
}qce_result_dump;

static_assert(sizeof(qce_result_dump)<=QCE_RESULT_SIZE,"QCE result buffer is too small");

typedef struct qce_device{
	device*dev;
	uint8_t*base;
	size_t size;
	clk*clocks[3];
	icc_path*memory_path;
	dma_chan*rx_channel;
	dma_chan*tx_channel;
	crypto_provider provider;
	uint32_t engines;
	unsigned pipe_pair;
	unsigned major;
	unsigned minor;
	unsigned step;
	bool provider_registered;
}qce_device;

typedef struct qce_stage{
	void*cpu;
	dma_addr_t dma;
	size_t size;
	uint8_t*input;
	uint8_t*output;
	uint8_t*aux;
	dma_addr_t input_dma;
	dma_addr_t output_dma;
	dma_addr_t aux_dma;
}qce_stage;

typedef struct qce_dma_wait{
	completion done;
	dma_cookie_t rx_cookie;
	dma_cookie_t tx_cookie;
}qce_dma_wait;

extern const uint32_t qce_sha1_initial[5];
extern const uint32_t qce_sha256_initial[8];
extern const crypto_provider_ops qce_crypto_ops;

extern uint32_t qce_load_be32(const uint8_t*data);
extern void qce_store_be32(uint8_t*data,uint32_t value);
extern void qce_software_hash(bool sha256,const void*data,size_t length,uint8_t*out);
extern void qce_software_hmac(bool sha256,const uint8_t*key,size_t key_length,const void*data,size_t length,uint8_t*out);
extern uint32_t qce_read(const qce_device*qce,unsigned offset);
extern void qce_write(qce_device*qce,unsigned offset,uint32_t value);
extern void qce_write_words(qce_device*qce,unsigned offset,const uint32_t*words,unsigned count);
extern void qce_clear_words(qce_device*qce,unsigned offset,unsigned count);
extern unsigned qce_write_be_bytes(qce_device*qce,unsigned offset,const uint8_t*bytes,size_t length);
extern void qce_clear_keys(qce_device*qce);
extern uint32_t qce_config(const qce_device*qce,bool little_endian);
extern void qce_setup_common(qce_device*qce);
extern void qce_go(qce_device*qce,bool result_dump);
extern int qce_stage_allocate(qce_device*qce,qce_stage*stage,size_t input_size,size_t output_size,size_t aux_size);
extern void qce_stage_free(qce_device*qce,qce_stage*stage);
extern int qce_dma_start(qce_device*qce,qce_dma_wait*wait,const dma_sg*input,unsigned input_count,const dma_sg*output,unsigned output_count);
extern int qce_dma_finish(qce_device*qce,qce_dma_wait*wait,size_t length);
extern unsigned qce_algorithm_flags(crypto_algorithm algorithm);
extern bool qce_supports(crypto_provider*provider,crypto_algorithm algorithm);
extern uint32_t qce_encryption_config(unsigned flags,size_t key_length,bool encrypt);
extern uint32_t qce_auth_config(unsigned flags,size_t key_length,size_t tag_length,bool encrypt);
extern int qce_validate_cipher_hardware(unsigned flags,const crypto_request*r);
extern int qce_submit_cipher(qce_device*qce,crypto_request*r,unsigned flags);
extern void qce_normalize_hmac_key(bool sha256,const uint8_t*key,size_t key_length,uint8_t normalized[QCE_SHA_BLOCK_SIZE]);
extern int qce_submit_hash(qce_device*qce,crypto_request*r,unsigned flags);
extern int qce_submit_authenc(qce_device*qce,crypto_request*r,unsigned flags);
extern int qce_submit_ccm(qce_device*qce,crypto_request*r,unsigned flags);

#endif
