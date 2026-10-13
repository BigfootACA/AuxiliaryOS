/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_MMC_DW_MMC_ROCKCHIP_H
#define KERNEL_DRIVERS_STORAGE_MMC_DW_MMC_ROCKCHIP_H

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
#include <kernel/task/task.h>
#include <kernel/time/timer.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/storage/mmc.h>
#include <kernel/soc/dma.h>
#include <kernel/connections/gpio.h>
#include <kernel/power/regulator.h>
#include <kernel/soc/reset.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define DWMMC_CTRL             0x000U
#define DWMMC_PWREN            0x004U
#define DWMMC_CLKDIV           0x008U
#define DWMMC_CLKSRC           0x00cU
#define DWMMC_CLKENA           0x010U
#define DWMMC_TMOUT            0x014U
#define DWMMC_CTYPE            0x018U
#define DWMMC_BLKSIZ           0x01cU
#define DWMMC_BYTCNT           0x020U
#define DWMMC_INTMASK          0x024U
#define DWMMC_CMDARG           0x028U
#define DWMMC_CMD              0x02cU
#define DWMMC_RESP0            0x030U
#define DWMMC_RESP1            0x034U
#define DWMMC_RESP2            0x038U
#define DWMMC_RESP3            0x03cU
#define DWMMC_MINTSTS          0x040U
#define DWMMC_RINTSTS          0x044U
#define DWMMC_STATUS           0x048U
#define DWMMC_FIFOTH           0x04cU
#define DWMMC_CDETECT          0x050U
#define DWMMC_WRTPRT           0x054U
#define DWMMC_VERID            0x06cU
#define DWMMC_HCON             0x070U
#define DWMMC_UHS_REG          0x074U
#define DWMMC_BMOD             0x080U
#define DWMMC_PLDMND           0x084U
#define DWMMC_DBADDR           0x088U
#define DWMMC_IDSTS            0x08cU
#define DWMMC_IDINTEN          0x090U
#define DWMMC_DBADDRL          0x088U
#define DWMMC_DBADDRU          0x08cU
#define DWMMC_IDSTS64          0x090U
#define DWMMC_IDINTEN64        0x094U
#define DWMMC_DATA_OLD         0x100U
#define DWMMC_DATA_240A        0x200U

#define DWMMC_CTRL_RESET       BIT(0)
#define DWMMC_CTRL_FIFO_RESET  BIT(1)
#define DWMMC_CTRL_DMA_RESET   BIT(2)
#define DWMMC_CTRL_INT_ENABLE  BIT(4)
#define DWMMC_CTRL_DMA_ENABLE  BIT(5)
#define DWMMC_CTRL_USE_IDMAC   BIT(25)
#define DWMMC_CTRL_RESETS      (DWMMC_CTRL_RESET|DWMMC_CTRL_FIFO_RESET|DWMMC_CTRL_DMA_RESET)

#define DWMMC_CLK_ENABLE       BIT(0)
#define DWMMC_CTYPE_4BIT       BIT(0)
#define DWMMC_CTYPE_8BIT       BIT(16)

#define DWMMC_INT_CD           BIT(0)
#define DWMMC_INT_RESP_ERR     BIT(1)
#define DWMMC_INT_CMD_DONE     BIT(2)
#define DWMMC_INT_DATA_OVER    BIT(3)
#define DWMMC_INT_TXDR         BIT(4)
#define DWMMC_INT_RXDR         BIT(5)
#define DWMMC_INT_RCRC         BIT(6)
#define DWMMC_INT_DCRC         BIT(7)
#define DWMMC_INT_RTO          BIT(8)
#define DWMMC_INT_DRTO         BIT(9)
#define DWMMC_INT_HTO          BIT(10)
#define DWMMC_INT_FRUN         BIT(11)
#define DWMMC_INT_HLE          BIT(12)
#define DWMMC_INT_SBE          BIT(13)
#define DWMMC_INT_ACD          BIT(14)
#define DWMMC_INT_EBE          BIT(15)
#define DWMMC_CMD_ERRORS       (DWMMC_INT_RESP_ERR|DWMMC_INT_RCRC|DWMMC_INT_RTO|DWMMC_INT_HLE)
#define DWMMC_DATA_ERRORS      (DWMMC_INT_DCRC|DWMMC_INT_DRTO|DWMMC_INT_HTO|DWMMC_INT_FRUN|DWMMC_INT_HLE|DWMMC_INT_SBE|DWMMC_INT_EBE)
#define DWMMC_ALL_ERRORS       (DWMMC_CMD_ERRORS|DWMMC_DATA_ERRORS)

#define DWMMC_CMD_RESP_EXP     BIT(6)
#define DWMMC_CMD_RESP_LONG    BIT(7)
#define DWMMC_CMD_RESP_CRC     BIT(8)
#define DWMMC_CMD_DATA_EXP     BIT(9)
#define DWMMC_CMD_DATA_WRITE   BIT(10)
#define DWMMC_CMD_SEND_STOP    BIT(12)
#define DWMMC_CMD_PRV_WAIT     BIT(13)
#define DWMMC_CMD_STOP         BIT(14)
#define DWMMC_CMD_SEND_INIT    BIT(15)
#define DWMMC_CMD_UPDATE_CLK   BIT(21)
#define DWMMC_CMD_USE_HOLD     BIT(29)
#define DWMMC_CMD_START        BIT(31)

#define DWMMC_STATUS_BUSY      BIT(9)
#define DWMMC_STATUS_FIFO(v)   (((v)>>17)&0x1fffU)
#define DWMMC_HCON_WIDTH(v)    (((v)>>7)&7U)
#define DWMMC_HCON_DMA(v)      (((v)>>16)&3U)
#define DWMMC_HCON_ADDR64(v)   (((v)>>27)&1U)

#define DWMMC_IDMAC_TI         BIT(0)
#define DWMMC_IDMAC_RI         BIT(1)
#define DWMMC_IDMAC_FBE        BIT(2)
#define DWMMC_IDMAC_DU         BIT(4)
#define DWMMC_IDMAC_CES        BIT(5)
#define DWMMC_IDMAC_NI         BIT(8)
#define DWMMC_IDMAC_AI         BIT(9)
#define DWMMC_IDMAC_ERRORS     (DWMMC_IDMAC_FBE|DWMMC_IDMAC_DU|DWMMC_IDMAC_CES|DWMMC_IDMAC_AI)
#define DWMMC_IDMAC_CLEAR      (DWMMC_IDMAC_TI|DWMMC_IDMAC_RI|DWMMC_IDMAC_ERRORS|DWMMC_IDMAC_NI)
#define DWMMC_BMOD_RESET       BIT(0)
#define DWMMC_BMOD_FIXED       BIT(1)
#define DWMMC_BMOD_ENABLE      BIT(7)

#define DWMMC_DESC_DIC         BIT(1)
#define DWMMC_DESC_LAST        BIT(2)
#define DWMMC_DESC_FIRST       BIT(3)
#define DWMMC_DESC_CHAIN       BIT(4)
#define DWMMC_DESC_OWN         BIT(31)
#define DWMMC_DESC_BYTES       0x1000U
#define DWMMC_DESC_COUNT       1024U
#define DWMMC_TIMEOUT          1000000U
#define DWMMC_CLOCK_TIMEOUT_MS 750U

#define RK3576_TIMING_CON0     0x130U
#define RK3576_TIMING_CON1     0x134U
#define RK3576_MISC_CON        0x138U
#define RK3576_AUTOGATE        BIT(5)
#define RK_PHASE_DELAY_SEL     BIT(10)
#define RK_PHASE_DELAY_SHIFT   2U

typedef struct rk_dwmmc rk_dwmmc;
typedef struct rk_dwmmc_cfg rk_dwmmc_cfg;

typedef enum rk_dwmmc_type{
	RK_DWMMC_RK2928,
	RK_DWMMC_RK3288,
	RK_DWMMC_RK3576,
}rk_dwmmc_type;

struct rk_dwmmc_cfg{
	rk_dwmmc_type type;
	unsigned clockgen_div;
	bool cmd23;
	bool internal_phase;
};

typedef struct rk_idmac32{
	uint32_t control;
	uint32_t size;
	uint32_t buffer;
	uint32_t next;
}rk_idmac32;

typedef struct rk_idmac64{
	uint32_t control;
	uint32_t reserved0;
	uint32_t size;
	uint32_t reserved1;
	uint32_t buffer_low;
	uint32_t buffer_high;
	uint32_t next_low;
	uint32_t next_high;
}rk_idmac64;

struct rk_dwmmc{
	uint8_t *base;
	uint8_t *fifo;
	const rk_dwmmc_cfg *cfg;
	clk *biu;
	clk *ciu;
	clk *drive;
	clk *sample;
	reset_control *reset;
	regulator *vmmc;
	regulator *vqmmc;
	gpio_desc *cd_gpio;
	gpio_desc *wp_gpio;
	void *descriptors;
	dma_addr_t descriptors_dma;
	dma_addr_t data_dma;
	mmc_request *request;
	size_t data_length;
	size_t pio_position;
	uint64_t source_hz;
	uint32_t interrupt_sum;
	uint32_t idmac_sum;
	uint32_t sdio_imask;
	unsigned irq;
	unsigned fifo_depth;
	unsigned fifo_width;
	unsigned descriptor_count;
	uint32_t done_mask;
	bool using_dma;
	bool dma64;
	bool mapped;
	bool writing;
	bool dma_done;
	bool non_removable;
	bool broken_cd;
	bool disable_wp;
	bool powered;
	spinlock lock;
	mmc_host host;
};

static inline uint32_t rk_dw_read(rk_dwmmc *d,unsigned reg)
{
	return mmio_read32(d->base+reg);
}

static inline void rk_dw_write(rk_dwmmc *d,unsigned reg,uint32_t value)
{
	mmio_write32(d->base+reg,value);
}

extern int rk_dw_reset_bits(rk_dwmmc *d,uint32_t bits);
extern int rk_dw_wait_idle(rk_dwmmc *d);
extern int rk_dw_set_ios(mmc_host *host,unsigned clock,unsigned width,bool power);
extern int rk_dw_get_cd(mmc_host *host);
extern int rk_dw_get_ro(mmc_host *host);
extern int rk_dw_card_busy(mmc_host *host);
extern int rk_dw_hw_reset(mmc_host *host);
extern int rk_dw_enable_sdio_irq(mmc_host *host,bool enable);
extern int rk_dw_set_signal_voltage(mmc_host *host,mmc_signal_voltage voltage);
extern void rk_dw_read_response(rk_dwmmc *d,mmc_command *cmd);
extern int rk_dw_error(uint32_t status,uint32_t idstatus);
extern void rk_dw_set_request_error(rk_dwmmc *d,int error);
extern bool rk_dw_irq(unsigned irq,void *arg);
extern const mmc_host_ops rk_dw_ops;

#endif
