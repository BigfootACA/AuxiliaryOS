/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Shared definitions for the Qualcomm SDCC v4/v5 SDHCI driver. */

#ifndef KERNEL_DRIVERS_STORAGE_MMC_SDHCI_MSM_H
#define KERNEL_DRIVERS_STORAGE_MMC_SDHCI_MSM_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/mm/mmio.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/kernel.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/task/workqueue.h>
#include <kernel/time/timer.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/storage/mmc.h>
#include <kernel/storage/block.h>
#include "../cqhci/cqhci.h"
#include <kernel/soc/dma.h>
#include <kernel/soc/dma-handoff.h>
#include <kernel/soc/cpu.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/pinctrl.h>
#include <kernel/power/regulator.h>
#include <kernel/power/opp.h>
#include <kernel/soc/interconnect.h>
#include <kernel/soc/qcom/ice.h>
#include <kernel/soc/reset.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define SDHCI_BLOCK_SIZE 0x04U
#define SDHCI_ARGUMENT 0x08U
#define SDHCI_TRANSFER_MODE 0x0cU
#define SDHCI_RESPONSE 0x10U
#define SDHCI_BUFFER 0x20U
#define SDHCI_PRESENT_STATE 0x24U
#define SDHCI_HOST_CONTROL 0x28U
#define SDHCI_POWER_CONTROL 0x29U
#define SDHCI_CLOCK_CONTROL 0x2cU
#define SDHCI_TIMEOUT_CONTROL 0x2eU
#define SDHCI_SOFTWARE_RESET 0x2fU
#define SDHCI_INT_STATUS 0x30U
#define SDHCI_INT_ENABLE 0x34U
#define SDHCI_SIGNAL_ENABLE 0x38U
#define SDHCI_HOST_CONTROL2 0x3eU
#define SDHCI_CAPABILITIES 0x40U
#define SDHCI_CAPABILITIES_1 0x44U
#define SDHCI_ADMA_ADDRESS 0x58U
#define SDHCI_ADMA_ADDRESS_HI 0x5cU
#define SDHCI_HOST_VERSION 0xfeU

#define SDHCI_CMD_INHIBIT BIT(0)
#define SDHCI_DATA_INHIBIT BIT(1)
#define SDHCI_SPACE_AVAILABLE BIT(10)
#define SDHCI_DATA_AVAILABLE BIT(11)
#define SDHCI_CARD_PRESENT BIT(16)
#define SDHCI_WRITE_PROTECT BIT(19)
#define SDHCI_DATA_0_LVL_MASK BIT(20)

#define SDHCI_CTRL_4BITBUS BIT(1)
#define SDHCI_CTRL_ADMA32 BIT(4)
#define SDHCI_CTRL_ADMA64 (BIT(3)|BIT(4))
#define SDHCI_CTRL_8BITBUS BIT(5)
#define SDHCI_POWER_ON BIT(0)
#define SDHCI_POWER_180 0x0aU
#define SDHCI_POWER_300 0x0cU
#define SDHCI_POWER_330 0x0eU

#define SDHCI_CLOCK_INT_EN BIT(0)
#define SDHCI_CLOCK_INT_STABLE BIT(1)
#define SDHCI_CLOCK_CARD_EN BIT(2)
#define SDHCI_RESET_ALL BIT(0)
#define SDHCI_RESET_CMD BIT(1)
#define SDHCI_RESET_DATA BIT(2)

#define SDHCI_TRNS_DMA BIT(0)
#define SDHCI_TRNS_BLK_CNT_EN BIT(1)
#define SDHCI_TRNS_AUTO_CMD12 BIT(2)
#define SDHCI_TRNS_READ BIT(4)
#define SDHCI_TRNS_MULTI BIT(5)

#define SDHCI_CMD_CRC BIT(3)
#define SDHCI_CMD_INDEX BIT(4)
#define SDHCI_CMD_DATA BIT(5)
#define SDHCI_CMD_RESP_NONE 0U
#define SDHCI_CMD_RESP_LONG 1U
#define SDHCI_CMD_RESP_SHORT 2U
#define SDHCI_CMD_RESP_BUSY 3U

#define SDHCI_INT_RESPONSE BIT(0)
#define SDHCI_INT_DATA_END BIT(1)
#define SDHCI_INT_DMA_END BIT(3)
#define SDHCI_INT_SPACE_AVAIL BIT(4)
#define SDHCI_INT_DATA_AVAIL BIT(5)
#define SDHCI_INT_CARD_INT BIT(8)
#define SDHCI_INT_CQE BIT(14)
#define SDHCI_INT_TIMEOUT BIT(16)
#define SDHCI_INT_CRC BIT(17)
#define SDHCI_INT_END_BIT BIT(18)
#define SDHCI_INT_INDEX BIT(19)
#define SDHCI_INT_DATA_TIMEOUT BIT(20)
#define SDHCI_INT_DATA_CRC BIT(21)
#define SDHCI_INT_DATA_END_BIT BIT(22)
#define SDHCI_INT_BUS_POWER BIT(23)
#define SDHCI_INT_AUTO_CMD_ERR BIT(24)
#define SDHCI_INT_ADMA_ERROR BIT(25)
#define SDHCI_INT_ERROR_MASK 0xffff8000U
#define SDHCI_INT_REQUEST_MASK (SDHCI_INT_RESPONSE|SDHCI_INT_DATA_END|SDHCI_INT_DMA_END|SDHCI_INT_SPACE_AVAIL|SDHCI_INT_DATA_AVAIL|SDHCI_INT_ERROR_MASK)
#define SDHCI_CQE_INT_ERR_MASK (SDHCI_INT_ADMA_ERROR|SDHCI_INT_BUS_POWER|SDHCI_INT_DATA_END_BIT|SDHCI_INT_DATA_CRC|SDHCI_INT_DATA_TIMEOUT|SDHCI_INT_INDEX|SDHCI_INT_END_BIT|SDHCI_INT_CRC|SDHCI_INT_TIMEOUT)
#define SDHCI_INT_HANDLED_MASK (SDHCI_INT_REQUEST_MASK|SDHCI_INT_CARD_INT|SDHCI_INT_CQE)

#define SDHCI_CTRL_VDD_180 BIT(3)
#define SDHCI_CAN_DO_8BIT BIT(18)
#define SDHCI_CAN_DO_ADMA2 BIT(19)
#define SDHCI_CAN_DO_HISPD BIT(21)
#define SDHCI_CAN_VDD_300 BIT(25)
#define SDHCI_CAN_VDD_180 BIT(26)
#define SDHCI_CAN_64BIT BIT(28)

#define SDHCI_CTRL_UHS_MASK 0x0007U
#define SDHCI_CTRL_UHS_SDR12 0x0000U
#define SDHCI_CTRL_UHS_SDR25 0x0001U
#define SDHCI_CTRL_UHS_SDR50 0x0002U
#define SDHCI_CTRL_UHS_SDR104 0x0003U
#define SDHCI_CTRL_UHS_DDR50 0x0004U

#define SDHCI_SUPPORT_SDR50 BIT(0)
#define SDHCI_SUPPORT_SDR104 BIT(1)
#define SDHCI_SUPPORT_DDR50 BIT(2)
#define SDHCI_USE_SDR50_TUNING BIT(13)

#define CORE_DLL_EN BIT(16)
#define CORE_CDR_EN BIT(17)
#define CORE_CK_OUT_EN BIT(18)
#define CORE_CDR_EXT_EN BIT(19)
#define CORE_DLL_PDN BIT(29)
#define CORE_DLL_RST BIT(30)
#define CORE_DLL_LOCK BIT(7)
#define CORE_DLL_CLOCK_DISABLE BIT(21)
#define CORE_CLK_PWRSAVE BIT(1)
#define CORE_FLL_CYCLE_CNT BIT(18)
#define CORE_HC_MCLK_SEL_DFLT 0U
#define CORE_HC_MCLK_SEL_HS400 (3U<<8)
#define CORE_HC_MCLK_SEL_MASK (3U<<8)
#define CORE_HC_SELECT_IN_EN BIT(18)
#define CORE_HC_SELECT_IN_HS400 (6U<<19)
#define CORE_HC_SELECT_IN_MASK (7U<<19)
#define CDR_SELEXT_SHIFT 20U
#define CDR_SELEXT_MASK (0xfU<<CDR_SELEXT_SHIFT)
#define CMUX_SHIFT_PHASE_SHIFT 24U
#define CMUX_SHIFT_PHASE_MASK (7U<<CMUX_SHIFT_PHASE_SHIFT)
#define DLL_USR_CTL_POR_VAL 0x10800U
#define ENABLE_DLL_LOCK_STATUS BIT(26)
#define FINE_TUNE_MODE_EN BIT(27)
#define BIAS_OK_SIGNAL BIT(29)
#define DLL_CONFIG_3_LOW_FREQ_VAL 0x08U
#define DLL_CONFIG_3_HIGH_FREQ_VAL 0x10U
#define CORE_CMD_DAT_TRACK_SEL BIT(0)
#define CORE_DDR_CAL_EN BIT(0)
#define CORE_DDR_DLL_LOCK BIT(11)
#define CORE_CMDIN_RCLK_EN BIT(1)
#define CORE_START_CDC_TRAFFIC BIT(6)
#define CORE_PWRSAVE_DLL BIT(3)
#define CORE_CDC_T4_DLY_SEL BIT(0)
#define DDR_CONFIG_POR_VAL 0x80040873U

#define CORE_CSR_CDC_CTLR_CFG0 0x130U
#define CORE_SW_TRIG_FULL_CALIB BIT(16)
#define CORE_HW_AUTOCAL_ENA BIT(17)
#define CORE_CSR_CDC_CTLR_CFG1 0x134U
#define CORE_CSR_CDC_CAL_TIMER_CFG0 0x138U
#define CORE_TIMER_ENA BIT(16)
#define CORE_CSR_CDC_CAL_TIMER_CFG1 0x13cU
#define CORE_CSR_CDC_REFCOUNT_CFG 0x140U
#define CORE_CSR_CDC_COARSE_CAL_CFG 0x144U
#define CORE_CDC_OFFSET_CFG 0x14cU
#define CORE_CSR_CDC_DELAY_CFG 0x150U
#define CORE_CDC_SLAVE_DDA_CFG 0x160U
#define CORE_CSR_CDC_STATUS0 0x164U
#define CORE_CALIBRATION_DONE BIT(0)
#define CORE_CDC_ERROR_CODE_MASK 0x7000000U
#define CORE_CSR_CDC_GEN_CFG 0x178U
#define CORE_CDC_SWITCH_BYPASS_OFF BIT(0)
#define CORE_CDC_SWITCH_RC_EN BIT(1)

#define QCOM_SDCC_DDR_CAL_TIMEOUT_US 1000U
#define QCOM_SDCC_CDC_CAL_TIMEOUT_US 50U

#define CORE_VERSION_MAJOR_SHIFT 28U
#define CORE_VERSION_MAJOR_MASK (0xfU<<CORE_VERSION_MAJOR_SHIFT)
#define CORE_VERSION_MINOR_MASK 0xffU
#define CORE_HC_MODE_EN BIT(0)
#define CORE_FF_CLK_SW_RST_DIS BIT(13)
#define CORE_VENDOR_SPEC_POR_VAL 0xa9cU
#define CORE_IO_PAD_PWR_SWITCH_EN BIT(15)
#define CORE_IO_PAD_PWR_SWITCH BIT(16)

#define CORE_PWRCTL_BUS_OFF BIT(0)
#define CORE_PWRCTL_BUS_ON BIT(1)
#define CORE_PWRCTL_IO_LOW BIT(2)
#define CORE_PWRCTL_IO_HIGH BIT(3)
#define CORE_PWRCTL_BUS_SUCCESS BIT(0)
#define CORE_PWRCTL_IO_SUCCESS BIT(2)
#define CORE_PWRCTL_INT_MASK 0xfU
#define REQ_BUS_OFF BIT(0)
#define REQ_BUS_ON BIT(1)
#define REQ_IO_LOW BIT(2)
#define REQ_IO_HIGH BIT(3)

#define QCOM_SDCC_MIN_CLOCK 400000U
#define QCOM_SDCC_DEFAULT_MAX_CLOCK 200000000U
#define QCOM_SDCC_TIMEOUT 1000000U
#define QCOM_SDCC_POWER_TIMEOUT_MS 5000U
#define QCOM_SDCC_HANDOFF_TIMEOUT_MS 100U
#define QCOM_SDCC_RELEASE_TIMEOUT_MS 1000U
#define QCOM_SDCC_ADMA_DESCS 256U
#define QCOM_SDCC_ADMA_MAX 65536U
#define QCOM_SDCC_ADMA_BOUNDARY (128U*1024U*1024U)
#define QCOM_SDCC_CLOCKS 5U
#define QCOM_SDCC_HSR_CELLS 5U
#define QCOM_SDCC_TUNING_PHASES 16U
#define QCOM_SDCC_TUNING_CLOCK 100000000U

typedef struct qcom_sdhci qcom_sdhci;
typedef struct qcom_sdhci_variant qcom_sdhci_variant;
typedef struct qcom_sdhci_offsets qcom_sdhci_offsets;

struct qcom_sdhci_offsets{
	uint32_t hc_mode;
	uint32_t mci_version;
	uint32_t generics;
	uint32_t pwrctl_status;
	uint32_t pwrctl_mask;
	uint32_t pwrctl_clear;
	uint32_t pwrctl_ctl;
	uint32_t dll_config;
	uint32_t dll_status;
	uint32_t vendor_spec;
	uint32_t vendor_capabilities0;
	uint32_t ddr_200_cfg;
	uint32_t vendor_spec3;
	uint32_t dll_config_2;
	uint32_t dll_config_3;
	uint32_t ddr_config_old;
	uint32_t ddr_config;
	uint32_t dll_usr_ctl;
};

struct qcom_sdhci_variant{
	const qcom_sdhci_offsets *offsets;
	bool mci_removed;
	bool restore_dll_config;
	bool broken_64bit_dma;
};

typedef struct qcom_adma_desc{
	uint16_t command;
	uint16_t length;
	uint32_t address_low;
	uint32_t address_high;
} cdecl_attr_packed qcom_adma_desc;

enum qcom_clock_id{
	QCOM_CLK_CORE,
	QCOM_CLK_IFACE,
	QCOM_CLK_CAL,
	QCOM_CLK_SLEEP,
	QCOM_CLK_BUS,
};

struct qcom_sdhci{
	device *dev;
	uint8_t *base;
	uint8_t *core_base;
	const qcom_sdhci_variant *variant;
	const qcom_sdhci_offsets *offsets;
	clk *clocks[QCOM_SDCC_CLOCKS];
	device_opp *opp;
	icc_path *icc[2];
	uint32_t icc_avg[2];
	uint32_t icc_peak[2];
	clk *xo_clk;
	reset_control *reset;
	regulator *vmmc;
	regulator *vqmmc;
	gpio_desc *cd_gpio;
	gpio_desc *wp_gpio;
	qcom_adma_desc *adma;
	uint8_t *cqe_base;
	size_t cqe_length;
	cqhci_host cqe;
	cqhci_ops cqe_ops;
	qcom_ice *ice;
	blk_crypto_profile crypto;
	dma_addr_t adma_dma;
	dma_addr_t data_dma;
	mmc_request *request;
	mmc_request *crypto_owner;
	workqueue *request_wq;
	work_struct prepare_work;
	work_struct complete_work;
	completion worker_idle;
	size_t data_length;
	size_t pio_position;
	uint64_t current_clock;
	uint16_t host_version;
	uint32_t caps;
	uint32_t status_sum;
	uint32_t done_mask;
	uint32_t curr_pwr_state;
	uint32_t curr_io_level;
	uint32_t dll_config;
	uint32_t ddr_config;
	uint32_t dll_hsr[QCOM_SDCC_HSR_CELLS];
	uint32_t saved_tuning_phase;
	unsigned clocks_enabled;
	unsigned descriptor_size;
	unsigned descriptor_count;
	unsigned hc_irq;
	unsigned pwr_irq;
	unsigned core_major;
	unsigned core_minor;
	bool hc_irq_registered;
	bool pwr_irq_registered;
	bool adma64;
	bool cqe_initialized;
	bool cqe_halted;
	bool crypto_initialized;
	bool crypto_enabled_once;
	bool using_dma;
	bool mapped;
	bool preparing;
	bool finishing;
	bool reset_pending;
	bool quiescing;
	bool failed;
	bool worker_running;
	bool cancel_request;
	bool writing;
	bool sdio_irq_enabled;
	bool powered;
	bool non_removable;
	bool broken_cd;
	bool disable_wp;
	bool cd_inverted;
	bool wp_inverted;
	bool fixed_1v8;
	bool supports_1v8;
	bool supports_3v;
	bool use_14lpp_dll_reset;
	bool updated_ddr_cfg;
	bool uses_tassadar_dll;
	bool restore_after_cx;
	bool sdr50_needs_tuning;
	bool tuning_done;
	bool calibration_done;
	bool has_dll_hsr;
	bool use_cdclp533;
	bool use_cdr;
	spinlock lock;
	spinlock pwr_lock;
	device_dma_handoff handoff;
	mmc_host host;
#ifdef CONFIG_FULL_SELFTEST
	int(*test_reset_hook)(qcom_sdhci *,uint8_t mask);
#endif
};

static inline uint8_t qcom_read8(qcom_sdhci *sdhci,unsigned reg)
{
	return mmio_read8(sdhci->base+reg);
}

static inline uint16_t qcom_read16(qcom_sdhci *sdhci,unsigned reg)
{
	return mmio_read16(sdhci->base+reg);
}

static inline uint32_t qcom_read32(qcom_sdhci *sdhci,unsigned reg)
{
	return mmio_read32(sdhci->base+reg);
}

static inline void qcom_write8(qcom_sdhci *sdhci,unsigned reg,uint8_t value)
{
	mmio_write8(sdhci->base+reg,value);
}

static inline void qcom_write16(qcom_sdhci *sdhci,unsigned reg,uint16_t value)
{
	mmio_write16(sdhci->base+reg,value);
}

static inline void qcom_write32(qcom_sdhci *sdhci,unsigned reg,uint32_t value)
{
	mmio_write32(sdhci->base+reg,value);
}

static inline uint32_t qcom_core_read(qcom_sdhci *sdhci,unsigned reg)
{
	return mmio_read32(sdhci->core_base+reg);
}

static inline void qcom_core_write(qcom_sdhci *sdhci,unsigned reg,uint32_t value)
{
	mmio_write32(sdhci->core_base+reg,value);
}

extern bool qcom_sdhci_dt_bool(device *dev,const char *name);
extern device_mem *qcom_sdhci_resource_by_name(device *dev,const char *name,unsigned fallback);
extern int qcom_sdhci_map_resources(device *dev,qcom_sdhci *sdhci);
extern bool qcom_sdhci_use_adma64(const qcom_sdhci *sdhci);
extern int qcom_sdhci_optional_gpio(device *dev,const char *name,gpio_desc **out);
extern int qcom_sdhci_optional_regulator(device *dev,const char *name,regulator **out);
extern int qcom_sdhci_get_clocks(qcom_sdhci *sdhci);
extern int qcom_sdhci_parse_dll_hsr(device *dev,qcom_sdhci *sdhci);
extern int qcom_sdhci_power_init(qcom_sdhci *sdhci);
void qcom_sdhci_power_release(qcom_sdhci *sdhci);
extern int qcom_sdhci_get_icc_votes(device *dev,uint64_t rate,uint32_t *avg,uint32_t *peak,unsigned count);
extern int qcom_sdhci_get_reset(qcom_sdhci *sdhci);
extern void qcom_sdhci_detect_regulator_caps(qcom_sdhci *sdhci);
extern int qcom_sdhci_release(qcom_sdhci *sdhci);
extern int qcom_sdhci_quiesce(qcom_sdhci *sdhci);
#ifdef CONFIG_FULL_SELFTEST
extern void qcom_sdhci_test_set_reset_hook(qcom_sdhci *sdhci,
	int(*hook)(qcom_sdhci *sdhci,uint8_t mask));
#endif
extern int qcom_sdhci_remove(device *dev);
extern int qcom_sdhci_handoff_stop(device *dev);
extern bool qcom_sdhci_handle_power_irq(qcom_sdhci *sdhci);
extern void qcom_sdhci_update_pad_voltage(qcom_sdhci *sdhci,uint32_t io_level);
extern void qcom_sdhci_timing_init(qcom_sdhci *sdhci);
extern int qcom_sdhci_set_timing(mmc_host *host,mmc_timing timing);
extern int qcom_sdhci_execute_tuning(mmc_host *host,uint32_t opcode);
extern bool qcom_sdhci_tuning_needed(qcom_sdhci *sdhci);
extern unsigned int qcom_sdhci_clock_multiplier(const qcom_sdhci *sdhci,
						unsigned int clock);
extern int qcom_sdhci_dll_init(qcom_sdhci *sdhci);
extern int qcom_sdhci_set_dll_phase(qcom_sdhci *sdhci,unsigned phase);
extern int qcom_sdhci_hs400_calibrate(qcom_sdhci *sdhci);
extern void qcom_sdhci_select_hc_mode(qcom_sdhci *sdhci);
extern void qcom_sdhci_invalidate_tuning(qcom_sdhci *sdhci);
extern int qcom_sdhci_find_phase(const uint8_t *phase_table,unsigned total,unsigned *selected);
extern bool qcom_sdhci_pwr_irq(unsigned irq,void *arg);
extern int qcom_sdhci_reset_controller(qcom_sdhci *sdhci,uint8_t mask);
extern void qcom_sdhci_wait_pause(void);
extern int qcom_sdhci_set_ios(mmc_host *host,unsigned clock,unsigned width,bool power);
extern int qcom_sdhci_set_signal_voltage(mmc_host *host,mmc_signal_voltage voltage);
extern int qcom_sdhci_get_cd(mmc_host *host);
extern int qcom_sdhci_get_ro(mmc_host *host);
extern int qcom_sdhci_card_busy(mmc_host *host);
extern int qcom_sdhci_enable_sdio_irq(mmc_host *host,bool enable);
extern bool qcom_sdhci_hc_irq(unsigned irq,void *arg);
extern int qcom_sdhci_request(mmc_host *host,mmc_request *request);
extern int qcom_sdhci_init_work(qcom_sdhci *sdhci);
extern int qcom_sdhci_setup_adma(qcom_sdhci *sdhci);
extern int qcom_sdhci_cqe_probe(device *dev,qcom_sdhci *sdhci);
extern int qcom_sdhci_cqe_init(qcom_sdhci *sdhci);
extern int qcom_sdhci_cqe_enable(qcom_sdhci *sdhci);
extern int qcom_sdhci_cqe_irq(qcom_sdhci *sdhci,uint32_t status);
extern void qcom_sdhci_cqe_halt(qcom_sdhci *sdhci);
extern int qcom_sdhci_cqe_recover(qcom_sdhci *sdhci);
extern int qcom_sdhci_cqe_quiesce(qcom_sdhci *sdhci);
extern int qcom_sdhci_cqe_release(qcom_sdhci *sdhci);
extern int qcom_sdhci_crypto_init(device *dev,qcom_sdhci *sdhci);
extern int qcom_sdhci_crypto_quiesce(qcom_sdhci *sdhci);
extern int qcom_sdhci_crypto_release(qcom_sdhci *sdhci);
extern int qcom_sdhci_crypto_check_dun(const mmc_crypto_ctx *crypto);
extern void qcom_sdhci_crypto_write_config(qcom_sdhci *sdhci,const mmc_crypto_ctx *crypto);
extern int qcom_sdhci_crypto_prepare(mmc_host *host,mmc_request *mrq);
extern void qcom_sdhci_crypto_finish(mmc_host *host,mmc_request *mrq,bool success);
extern blk_crypto_profile *qcom_sdhci_crypto_profile(mmc_host *host);
extern void qcom_cqe_write32(qcom_sdhci *sdhci,unsigned offset,uint32_t value);
extern uint32_t qcom_cqe_read32(qcom_sdhci *sdhci,unsigned offset);
extern void qcom_sdhci_cqe_free(qcom_sdhci *sdhci);
extern const mmc_host_ops qcom_sdhci_mmc_ops;
extern uint32_t qcom_sdhci_card_clock_divisor(const qcom_sdhci *sdhci,uint64_t base,unsigned clock);
extern uint16_t qcom_sdhci_card_clock_field(const qcom_sdhci *sdhci,uint32_t divisor);

#endif
