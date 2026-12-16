/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MMC_H
#define _KERNEL_MMC_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct mmc_host mmc_host;
typedef struct mmc_card mmc_card;
typedef struct mmc_request mmc_request;
typedef struct blk_crypto_key blk_crypto_key;
typedef struct blk_crypto_keyslot blk_crypto_keyslot;
typedef struct blk_crypto_profile blk_crypto_profile;
typedef struct mmc_crypto_ctx mmc_crypto_ctx;

/* One data request carries at most a 128-bit data unit number. */
#define MMC_CRYPTO_DUN_WORDS 2U

/*
 * Inline encryption state for a single MMC data request. The keyslot is
 * owned by the block layer for the whole BIO and stays referenced while
 * any split request is in flight.
 */
struct mmc_crypto_ctx{
	const blk_crypto_key*key;
	blk_crypto_keyslot*slot;
	unsigned slot_index;
	uint64_t dun[MMC_CRYPTO_DUN_WORDS];
	unsigned data_unit_size;
	unsigned dun_bytes;
	bool valid;
};
typedef struct mmc_command mmc_command;
typedef struct mmc_data mmc_data;
typedef struct mmc_host_ops mmc_host_ops;
typedef struct mmc_pwrseq mmc_pwrseq;
typedef struct mmc_pwrseq_ops mmc_pwrseq_ops;
typedef void(*mmc_sdio_irq_handler)(mmc_host*host,void*arg);

typedef enum mmc_signal_voltage{
	MMC_SIGNAL_VOLTAGE_330,
	MMC_SIGNAL_VOLTAGE_180,
	MMC_SIGNAL_VOLTAGE_120,
}mmc_signal_voltage;

typedef enum mmc_card_type{
	MMC_CARD_TYPE_UNKNOWN,
	MMC_CARD_TYPE_SD,
	MMC_CARD_TYPE_MMC,
}mmc_card_type;

typedef enum mmc_timing{
	MMC_TIMING_LEGACY,
	MMC_TIMING_MMC_HS,
	MMC_TIMING_SD_HS,
	MMC_TIMING_UHS_SDR12,
	MMC_TIMING_UHS_SDR25,
	MMC_TIMING_UHS_SDR50,
	MMC_TIMING_UHS_SDR104,
	MMC_TIMING_UHS_DDR50,
	MMC_TIMING_MMC_DDR52,
	MMC_TIMING_MMC_HS200,
	MMC_TIMING_MMC_HS400,
	MMC_TIMING_MAX,
}mmc_timing;

/* Optional host capabilities; a zero caps field only permits legacy timing. */
#define MMC_CAP_4_BIT_DATA BIT(0)
#define MMC_CAP_8_BIT_DATA BIT(1)
#define MMC_CAP_MMC_HIGHSPEED BIT(2)
#define MMC_CAP_SD_HIGHSPEED BIT(3)
#define MMC_CAP_MMC_DDR52 BIT(4)
#define MMC_CAP_MMC_HS200 BIT(5)
#define MMC_CAP_MMC_HS400 BIT(6)
#define MMC_CAP_UHS_SDR12 BIT(7)
#define MMC_CAP_UHS_SDR25 BIT(8)
#define MMC_CAP_UHS_SDR50 BIT(9)
#define MMC_CAP_UHS_SDR104 BIT(10)
#define MMC_CAP_UHS_DDR50 BIT(11)
#define MMC_CAP_MMC_HS400ES BIT(12)
#define MMC_CAP_MMC_CMDQ BIT(13)
#define MMC_CAP_MMC_CRYPTO BIT(14)
#define MMC_CAP_UHS (MMC_CAP_UHS_SDR12|MMC_CAP_UHS_SDR25| \
	MMC_CAP_UHS_SDR50|MMC_CAP_UHS_SDR104|MMC_CAP_UHS_DDR50)

/* R1 card status bits used by the command helpers. */
#define MMC_STATUS_SWITCH_ERROR BIT(7)
#define MMC_STATUS_READY_FOR_DATA BIT(8)
#define MMC_STATUS_READY_STATE 4U
#define MMC_STATUS_CURRENT_STATE(status) (((status)>>9)&0xfU)
/* CMD1 becomes ready when the card reports power-up complete. */
#define MMC_OCR_CARD_BUSY BIT(31)
#define MMC_OCR_SECTOR_MODE BIT(30)
#define MMC_OCR_VDD_MASK 0x00ff8000U
#define MMC_DEFAULT_RCA 1U
#define MMC_IDENTIFY_CLOCK 400000U
#define MMC_CSD_STRUCTURE_EXT 3U
#define MMC_EXT_CSD_SIZE 512U
#define MMC_SECTOR_MODE_SECTORS (2ULL*1024U*1024U*1024U/512U)
#define MMC_REQUEST_TIMEOUT_MS 10000U
#define MMC_CANCEL_TIMEOUT_MS 1000U
#define MMC_CANCEL_FALLBACK_SPINS 1000000U

#define MMC_DATA_READ  BIT(0)
#define MMC_DATA_WRITE BIT(1)
#define MMC_RSP_PRESENT BIT(0)
#define MMC_RSP_136 BIT(1)
#define MMC_RSP_CRC BIT(2)
#define MMC_RSP_BUSY BIT(3)
#define MMC_RSP_OPCODE BIT(4)

struct mmc_command{
	uint32_t opcode;
	uint32_t arg;
	uint32_t resp[4];
	uint32_t flags;
	int error;
};
struct mmc_data{
	mmc_crypto_ctx*crypto;
	void*buf;
	size_t blocks;
	size_t blksz;
	uint32_t flags;
	int error;
};
struct mmc_request{
	mmc_command*cmd;
	mmc_data*data;
	mmc_command*stop;
	void(*done)(mmc_request*mrq);
	void*private;
	/* MMC core-owned state while an asynchronous request is in flight. */
	mmc_host*core_host;
	void(*core_done)(mmc_request*mrq);
	void*core_private;
	completion*core_release;
	void(*core_release_fn)(mmc_request*mrq);
	void(*core_finish)(mmc_host*host,mmc_request*mrq,bool success);
	int core_cancel_error;
	completion core_complete;
	bool core_active,core_completing,core_cancelled;
};
struct mmc_host_ops{
	int(*request)(mmc_host*host,mmc_request*mrq);
	/* Abort an accepted request and complete it through the normal callback. */
	int(*cancel_request)(mmc_host*host,mmc_request*mrq);
	int(*set_ios)(mmc_host*host,unsigned clock,unsigned bus_width,bool power);
	int(*get_cd)(mmc_host*host);
	int(*get_ro)(mmc_host*host);
	int(*card_busy)(mmc_host*host);
	int(*hw_reset)(mmc_host*host);
	int(*enable_sdio_irq)(mmc_host*host,bool enable);
	int(*set_signal_voltage)(mmc_host*host,mmc_signal_voltage voltage);
	int(*set_timing)(mmc_host*host,mmc_timing timing);
	int(*execute_tuning)(mmc_host*host,uint32_t opcode);
	int(*hs400_prepare)(mmc_host*host);
	int(*hs400_downgrade)(mmc_host*host);
	int(*hs400_complete)(mmc_host*host);
	int(*set_enhanced_strobe)(mmc_host*host,bool enable);
	int(*cmdq_enable)(mmc_host*host);
	void(*cmdq_disable)(mmc_host*host,bool recovery);
	int(*crypto_prepare)(mmc_host*host,mmc_request*mrq);
	void(*crypto_finish)(mmc_host*host,mmc_request*mrq,bool success);
	blk_crypto_profile*(*crypto_profile)(mmc_host*host);
};
struct mmc_pwrseq_ops{
	int(*pre_power_on)(mmc_pwrseq*pwrseq,mmc_host*host);
	int(*post_power_on)(mmc_pwrseq*pwrseq,mmc_host*host);
	int(*power_off)(mmc_pwrseq*pwrseq,mmc_host*host);
};
struct mmc_pwrseq{
	device*dev;
	const mmc_pwrseq_ops*ops;
	void*private;
	mmc_pwrseq*next;
	unsigned users;
	bool registered;
};
struct mmc_host{
	const char*name;
	device*dev;
	const mmc_host_ops*ops;
	unsigned f_min;
	unsigned f_max;
	unsigned max_req_size;
	unsigned max_blk_size;
	unsigned max_blk_count;
	unsigned bus_width;
	unsigned caps;
	spinlock lock;
	mmc_card*card;
	mmc_pwrseq*pwrseq;
	mmc_sdio_irq_handler sdio_irq_handler;
	void*sdio_irq_arg;
	unsigned ios_clock;
	unsigned ios_bus_width;
	mmc_signal_voltage signal_voltage;
	mmc_timing timing;
	bool enhanced_strobe;
	unsigned active_requests,completing_requests;
	unsigned sdio_irq_readers;
	bool registered;
	bool powered;
	bool non_removable;
	bool removing;
	bool unregistering;
	bool ios_busy;
	bool resetting;
	bool sdio_irq_enabled;
	bool tuning;
	mmc_request*reserved;
#ifdef CONFIG_FULL_SELFTEST
	bool test_alloc_failure;
	void(*test_before_submit)(mmc_host*host,mmc_request*mrq);
	void(*test_after_done)(mmc_host*host,mmc_request*mrq);
	void(*test_before_cancel)(mmc_host*host,mmc_request*mrq);
#endif
};
struct mmc_card{
	mmc_host*host;
	uint64_t capacity;
	unsigned block_size;
	uint32_t rca;
	uint32_t ocr;
	uint32_t raw_csd[4];
	uint32_t raw_cid[4];
	uint8_t*ext_csd;
	uint64_t csd_capacity;
	unsigned csd_structure;
	unsigned ext_csd_rev;
	unsigned card_type_bits;
	uint32_t erase_group_size;
	unsigned cmdq_depth;
	bool strobe_support;
	bool cmdq_support;
	bool cmdq_enabled;
	bool trim_support;
	bool discard_support;
	bool secure_erase_support;
	mmc_card_type type;
	bool read_only;
	bool byte_addressed;
	void*priv;
};

extern int mmc_add_host(mmc_host*host);
extern int mmc_remove_host(mmc_host*host);
extern int mmc_close_host(mmc_host*host);
extern int mmc_host_check_idle(mmc_host*host);
extern int mmc_reserve_host(mmc_host*host,mmc_request*mrq);
extern void mmc_release_host(mmc_host*host,mmc_request*mrq);
extern int mmc_submit_request(mmc_host*host,mmc_request*mrq);
extern int mmc_cancel_request(mmc_host*host,mmc_request*mrq,int error);
extern int mmc_set_ios(mmc_host*host,unsigned clock,unsigned bus_width,bool power);
extern int mmc_get_cd(mmc_host*host);
extern int mmc_get_ro(mmc_host*host);
extern int mmc_card_busy(mmc_host*host);
extern int mmc_hw_reset(mmc_host*host);
extern int mmc_set_signal_voltage(mmc_host*host,mmc_signal_voltage voltage);
extern bool mmc_host_supports_timing(mmc_host*host,mmc_timing timing);
extern int mmc_set_timing(mmc_host*host,mmc_timing timing);
extern int mmc_execute_tuning(mmc_host*host,uint32_t opcode);
extern int mmc_claim_sdio_irq(mmc_host*host,mmc_sdio_irq_handler handler,void*arg);
extern int mmc_release_sdio_irq(mmc_host*host,mmc_sdio_irq_handler handler,void*arg);
extern void mmc_signal_sdio_irq(mmc_host*host);
extern mmc_card*mmc_alloc_card(mmc_host*host);
extern void mmc_free_card(mmc_card*card);
extern int mmc_wait_for_req(mmc_host*host,mmc_request*mrq);
#ifdef CONFIG_FULL_SELFTEST
extern void mmc_test_set_alloc_failure(mmc_host*host,bool fail);
#endif
extern int mmc_send_cmd(mmc_host*host,mmc_command*cmd,mmc_data*data);
extern int mmc_go_idle(mmc_host*host);
extern int mmc_send_op_cond(mmc_host*host,uint32_t ocr,uint32_t*rocr);
extern int mmc_all_send_cid(mmc_host*host,uint32_t*cid);
extern int mmc_set_relative_addr(mmc_card*card);
extern int mmc_send_csd(mmc_card*card,uint32_t*csd);
extern int mmc_select_card(mmc_card*card);
extern int mmc_deselect_cards(mmc_host*host);
extern int mmc_send_status(mmc_card*card,uint32_t*status);
extern int mmc_send_ext_csd(mmc_card*card,uint8_t*ext_csd);
extern int mmc_switch(mmc_card*card,uint8_t index,uint8_t value,uint32_t timeout_ms,bool r1b);
extern int mmc_send_tuning(mmc_host*host,uint32_t opcode);
extern int mmc_app_send_scr(mmc_card*card,uint8_t*scr);
extern int mmc_sd_switch(mmc_card*card,bool set,unsigned group,uint8_t value,uint8_t*status);
extern int mmc_poll_for_busy(mmc_card*card,uint32_t timeout_ms);
extern int mmc_mmc_identify(mmc_card*card);
extern int mmc_mmc_init(mmc_host*host);
extern int mmc_sd_identify(mmc_card*card);
extern int mmc_card_block_attach(mmc_card*card);
extern int mmc_card_block_detach(mmc_card*card);
extern int mmc_attach(mmc_host*host);
extern int mmc_detach(mmc_host*host);
extern int mmc_read_blocks(mmc_card*card,uint64_t start,unsigned blocks,void*buf);
extern int mmc_read_blocks_crypto(mmc_card*card,uint64_t start,unsigned blocks,
				  void*buf,mmc_crypto_ctx*crypto);
extern void mmc_crypto_ctx_advance(mmc_crypto_ctx*ctx,size_t bytes);
extern int mmc_write_blocks(mmc_card*card,uint64_t start,unsigned blocks,const void*buf);
extern int mmc_erase_blocks(mmc_card*card,uint64_t start,unsigned blocks,bool secure);
extern int mmc_sd_attach(mmc_host*host);
extern int mmc_sd_detach(mmc_host*host);
extern int mmc_pwrseq_register(mmc_pwrseq*pwrseq);
extern int mmc_pwrseq_unregister(mmc_pwrseq*pwrseq);

#endif
