/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys DesignWare Cores Mobile Storage Host Controller. */

#include "dwcmshc.h"

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/mm/mmio.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/kernel.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/time/timer.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/storage/mmc.h>
#include <kernel/soc/dma.h>
#include <kernel/connections/gpio.h>
#include <kernel/power/regulator.h>
#include <kernel/soc/reset.h>
#include <kernel/core/regmap.h>
#include <kernel/soc/phy.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define SDHCI_BLOCK_SIZE          0x04U
#define SDHCI_ARGUMENT            0x08U
#define SDHCI_TRANSFER_MODE       0x0cU
#define SDHCI_RESPONSE            0x10U
#define SDHCI_BUFFER              0x20U
#define SDHCI_PRESENT_STATE       0x24U
#define SDHCI_HOST_CONTROL        0x28U
#define SDHCI_POWER_CONTROL       0x29U
#define SDHCI_CLOCK_CONTROL       0x2cU
#define SDHCI_TIMEOUT_CONTROL     0x2eU
#define SDHCI_SOFTWARE_RESET      0x2fU
#define SDHCI_INT_STATUS          0x30U
#define SDHCI_INT_ENABLE          0x34U
#define SDHCI_SIGNAL_ENABLE       0x38U
#define SDHCI_HOST_CONTROL2       0x3eU
#define SDHCI_CAPABILITIES        0x40U
#define SDHCI_ADMA_ERROR          0x54U
#define SDHCI_ADMA_ADDRESS        0x58U
#define SDHCI_ADMA_ADDRESS_HI     0x5cU
#define SDHCI_HOST_VERSION        0xfeU

#define SDHCI_CMD_INHIBIT         BIT(0)
#define SDHCI_DATA_INHIBIT        BIT(1)
#define SDHCI_SPACE_AVAILABLE     BIT(10)
#define SDHCI_DATA_AVAILABLE      BIT(11)
#define SDHCI_CARD_PRESENT        BIT(16)
#define SDHCI_WRITE_PROTECT       BIT(19)

#define SDHCI_CTRL_4BITBUS        BIT(1)
#define SDHCI_CTRL_ADMA32         BIT(4)
#define SDHCI_CTRL_ADMA64         (BIT(3) | BIT(4))
#define SDHCI_CTRL_8BITBUS        BIT(5)
#define SDHCI_POWER_ON            BIT(0)
#define SDHCI_POWER_180           0x0aU
#define SDHCI_POWER_330           0x0eU

#define SDHCI_CLOCK_INT_EN        BIT(0)
#define SDHCI_CLOCK_INT_STABLE    BIT(1)
#define SDHCI_CLOCK_CARD_EN       BIT(2)
#define SDHCI_PROG_CLOCK_MODE     BIT(5)
#define SDHCI_RESET_ALL           BIT(0)
#define SDHCI_RESET_CMD           BIT(1)
#define SDHCI_RESET_DATA          BIT(2)

#define SDHCI_TRNS_DMA            BIT(0)
#define SDHCI_TRNS_BLK_CNT_EN     BIT(1)
#define SDHCI_TRNS_AUTO_CMD12     BIT(2)
#define SDHCI_TRNS_READ           BIT(4)
#define SDHCI_TRNS_MULTI          BIT(5)

#define SDHCI_CMD_CRC             BIT(3)
#define SDHCI_CMD_INDEX           BIT(4)
#define SDHCI_CMD_DATA            BIT(5)
#define SDHCI_CMD_RESP_NONE       0U
#define SDHCI_CMD_RESP_LONG       1U
#define SDHCI_CMD_RESP_SHORT      2U
#define SDHCI_CMD_RESP_BUSY       3U

#define SDHCI_INT_RESPONSE        BIT(0)
#define SDHCI_INT_DATA_END        BIT(1)
#define SDHCI_INT_DMA_END         BIT(3)
#define SDHCI_INT_SPACE_AVAIL     BIT(4)
#define SDHCI_INT_DATA_AVAIL      BIT(5)
#define SDHCI_INT_ERROR           BIT(15)
#define SDHCI_INT_TIMEOUT         BIT(16)
#define SDHCI_INT_CRC             BIT(17)
#define SDHCI_INT_END_BIT         BIT(18)
#define SDHCI_INT_INDEX           BIT(19)
#define SDHCI_INT_DATA_TIMEOUT    BIT(20)
#define SDHCI_INT_DATA_CRC        BIT(21)
#define SDHCI_INT_DATA_END_BIT    BIT(22)
#define SDHCI_INT_BUS_POWER       BIT(23)
#define SDHCI_INT_AUTO_CMD_ERR    BIT(24)
#define SDHCI_INT_ADMA_ERROR      BIT(25)
#define SDHCI_INT_TUNING_ERROR    BIT(26)
#define SDHCI_INT_ERROR_MASK      0xffff8000U
#define SDHCI_INT_REQUEST_MASK    (SDHCI_INT_RESPONSE | SDHCI_INT_DATA_END | \
	SDHCI_INT_DMA_END | SDHCI_INT_SPACE_AVAIL | SDHCI_INT_DATA_AVAIL | \
	SDHCI_INT_ERROR_MASK)

#define SDHCI_CTRL_VDD_180        BIT(3)
#define SDHCI_CTRL_V4_MODE        BIT(12)
#define SDHCI_CTRL_64BIT_ADDR     BIT(13)
#define SDHCI_CAN_DO_8BIT         BIT(18)
#define SDHCI_CAN_DO_ADMA2        BIT(19)
#define SDHCI_CAN_64BIT_V4        BIT(27)
#define SDHCI_CAN_64BIT           BIT(28)

#define DWCMSHC_VENDOR_AREA1      0xe8U
#define DWCMSHC_VENDOR_AREA2      0xeaU
#define DWCMSHC_AREA_MASK         0xfffU
#define DWCMSHC_HOST_CTRL3        0x08U
#define DWCMSHC_EMMC_CONTROL      0x2cU
#define DWCMSHC_EMMC_ATCTRL       0x40U
#define DWCMSHC_AT_STAT           0x44U
#define DWCMSHC_CARD_IS_EMMC      BIT(0)
#define DWCMSHC_ENHANCED_STROBE   BIT(8)

#define DWCMSHC_DLL_CTRL          0x800U
#define DWCMSHC_DLL_RXCLK         0x804U
#define DWCMSHC_DLL_TXCLK         0x808U
#define DWCMSHC_DLL_STRBIN        0x80cU
#define DWCMSHC_DLL_CMDOUT        0x810U
#define DWCMSHC_MISC_CON          0x81cU
#define DWCMSHC_DLL_STATUS0       0x840U
#define DWCMSHC_DLL_START         BIT(0)
#define DWCMSHC_DLL_LOCKED        BIT(8)
#define DWCMSHC_DLL_TIMEOUT       BIT(9)
#define DWCMSHC_DLL_BYPASS        BIT(24)
#define DWCMSHC_DLL_DLYENA        BIT(27)
#define DWCMSHC_DLL_RXCLK_SHIFT   29U
#define DWCMSHC_DLL_START_SHIFT   16U
#define DWCMSHC_DLL_INC_SHIFT     8U
#define DWCMSHC_RXCLK_ORI_GATE    BIT(31)
#define DWCMSHC_TAP_FROM_SW       BIT(24)
#define DWCMSHC_STRBIN_DELAY_SEL  BIT(26)
#define DWCMSHC_STRBIN_DELAY      (0x16U << 16)
#define DWCMSHC_CMDOUT_NEG        (BIT(28) | BIT(29))
#define DWCMSHC_MISC_INTCLK       BIT(1)

#define DWCMSHC_PHY_BASE          0x300U
#define PHY_CNFG                  (DWCMSHC_PHY_BASE + 0x00U)
#define PHY_CMDPAD                (DWCMSHC_PHY_BASE + 0x04U)
#define PHY_DATAPAD               (DWCMSHC_PHY_BASE + 0x06U)
#define PHY_CLKPAD                (DWCMSHC_PHY_BASE + 0x08U)
#define PHY_STBPAD                (DWCMSHC_PHY_BASE + 0x0aU)
#define PHY_RSTNPAD               (DWCMSHC_PHY_BASE + 0x0cU)
#define PHY_COMMDL                (DWCMSHC_PHY_BASE + 0x1cU)
#define PHY_SDCLKDL_CNFG          (DWCMSHC_PHY_BASE + 0x1dU)
#define PHY_SDCLKDL_DC            (DWCMSHC_PHY_BASE + 0x1eU)
#define PHY_SMPLDL                (DWCMSHC_PHY_BASE + 0x20U)
#define PHY_ATDL                  (DWCMSHC_PHY_BASE + 0x21U)
#define PHY_DLL_CTRL              (DWCMSHC_PHY_BASE + 0x24U)
#define PHY_DLL_CNFG1             (DWCMSHC_PHY_BASE + 0x25U)
#define PHY_DLL_CNFG2             (DWCMSHC_PHY_BASE + 0x26U)
#define PHY_DLLDL                 (DWCMSHC_PHY_BASE + 0x28U)
#define PHY_CNFG_RSTN             BIT(0)
#define PHY_CNFG_PWRGOOD          BIT(1)
#define PHY_PAD_RXSEL_1V8         1U
#define PHY_PAD_RXSEL_3V3         2U
#define PHY_PAD_PULLUP            (1U << 3)
#define PHY_PAD_PULLDOWN          (2U << 3)
#define PHY_PAD_SLEW_P(v)         ((uint32_t)(v) << 5)
#define PHY_PAD_SLEW_N(v)         ((uint32_t)(v) << 9)
#define PHY_CNFG_PAD_SP(v)        ((uint32_t)(v) << 16)
#define PHY_CNFG_PAD_SN(v)        ((uint32_t)(v) << 20)
#define PHY_SDCLKDL_UPDATE        BIT(4)
#define PHY_SDCLKDL_EXTDLY        BIT(0)
#define PHY_SMPLDL_EXTDLY         BIT(0)
#define PHY_SMPLDL_BYPASS         BIT(1)
#define PHY_DLL_ENABLE            BIT(0)

#define CV18XX_MSHC_CTRL          0x00U
#define CV18XX_EMMC_FUNC          BIT(0)
#define CV18XX_LATENCY_1T         BIT(1)
#define CV18XX_PHY_TX_RX_DLY      0x40U
#define CV18XX_PHY_CONFIG         0x4cU
#define CV18XX_PHY_TX_BPS         BIT(0)

#define HPE_SCGSYNCDIS            BIT(18)
#define EIC7700_CLOCK_STABLE      (BIT(28) | BIT(16) | BIT(8) | BIT(0))
#define EIC7700_VOLTAGE_STABLE    BIT(0)
#define K230_SD0_CTRL             0x00U
#define K230_SD0_VOLT_STABLE      BIT(4)
#define K230_SD0_WRITE_PROT       BIT(6)
#define K230_SD1_CTRL             0x08U
#define K230_SD1_VOLT_STABLE      BIT(0)
#define K230_SD1_WRITE_PROT       BIT(2)

#define DWCMSHC_ADMA_VALID        BIT(0)
#define DWCMSHC_ADMA_END          BIT(1)
#define DWCMSHC_ADMA_TRAN         BIT(5)
#define DWCMSHC_ADMA_DESCS        256U
#define DWCMSHC_ADMA_MAX          65536U
#define DWCMSHC_BOUNDARY          (128U * 1024U * 1024U)
#define DWCMSHC_TIMEOUT           1000000U
#define DWCMSHC_CLOCK_TIMEOUT_MS  750U
#define DWCMSHC_MAX_CLOCKS        5U
#define DWCMSHC_MAX_RESETS        5U

bool dwc_dt_bool(device *dev,const char *name)
{
	fdt tree=of_node_get_fdt(&dev->of);

	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

int dwc_optional_gpio(device *dev,const char *name,gpio_desc **out)
{
	gpio_desc *gpio;

	errno=0;
	gpio=gpiod_get_optional(dev,name,0);
	if(!gpio){
		if(!errno||errno==ENODEV||errno==ENOENT){
			errno=0;
			*out=NULL;
			return 0;
		}
		return errno;
	}
	if(gpiod_request(gpio,name)||gpiod_direction_input(gpio)){
		int r=errno?:EIO;

		gpiod_put(gpio);
		return r;
	}
	*out=gpio;
	return 0;
}

int dwc_optional_regulator(device *dev,const char *name,regulator **out)
{
	regulator *reg;

	errno=0;
	reg=regulator_get_optional(dev,name);
	if(!reg){
		if(!errno||errno==ENODEV||errno==ENOENT){
			errno=0;
			*out=NULL;
			return 0;
		}
		return errno;
	}
	*out=reg;
	return 0;
}

int dwc_reset_controller(dwcmshc *d,uint8_t mask)
{
	unsigned tries=DWCMSHC_TIMEOUT;

	dwc_write8(d,SDHCI_SOFTWARE_RESET,mask);
	while(tries&&(dwc_read8(d,SDHCI_SOFTWARE_RESET)&mask)){
		tries--;
		cpu_relax();
	}
	if(dwc_read8(d,SDHCI_SOFTWARE_RESET)&mask)return ETIMEDOUT;
	if(mask&SDHCI_RESET_CMD)dwc_write32(d,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
	return 0;
}

int dwc_toggle_resets(dwcmshc *d)
{
	int r;

	for(unsigned i=0;i<DWCMSHC_MAX_RESETS;i++)if(d->resets[i]&&(r=reset_control_assert(d->resets[i])))return r;
	usleep(2);
	for(unsigned i=0;i<DWCMSHC_MAX_RESETS;i++)if(d->resets[i]&&(r=reset_control_deassert(d->resets[i])))return r;
	return 0;
}

int dwc_set_power(dwcmshc *d,bool on)
{
	int r;

	if(on==d->powered)return 0;
	if(on){
		if(d->vmmc&&(r=regulator_enable(d->vmmc)))return r;
		if(d->vqmmc){
			if(d->fixed_1v8)(void)regulator_set_voltage(d->vqmmc,1800000,1800000);
			if((r=regulator_enable(d->vqmmc))){
				if(d->vmmc)(void)regulator_disable(d->vmmc);
				return r;
			}
		}
		dwc_write8(d,SDHCI_POWER_CONTROL,SDHCI_POWER_ON|(d->fixed_1v8?SDHCI_POWER_180:SDHCI_POWER_330));
	}else{
		dwc_write8(d,SDHCI_POWER_CONTROL,0);
		if(d->vqmmc)(void)regulator_disable(d->vqmmc);
		if(d->vmmc)(void)regulator_disable(d->vmmc);
	}
	d->powered=on;
	return 0;
}

int dwc_enable_clock_control(dwcmshc *d,uint16_t value)
{
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+DWCMSHC_CLOCK_TIMEOUT_MS:0;
	unsigned spins=DWCMSHC_TIMEOUT;

	value|=SDHCI_CLOCK_INT_EN;
	dwc_write16(d,SDHCI_CLOCK_CONTROL,value);
	while(!(dwc_read16(d,SDHCI_CLOCK_CONTROL)&SDHCI_CLOCK_INT_STABLE)){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		cpu_relax();
	}
	dwc_write16(d,SDHCI_CLOCK_CONTROL,value|SDHCI_CLOCK_CARD_EN);
	return 0;
}

int dwc_generic_set_clock(dwcmshc *d,unsigned clock)
{
	uint64_t base;
	uint32_t divider;
	uint16_t control=0;

	dwc_write16(d,SDHCI_CLOCK_CONTROL,0);
	if(!clock)return 0;
	base=clk_get_rate(d->clocks[0]);
	if(!base)base=d->core_hz;
	if(!base)return ERANGE;
	if(base<=clock)divider=0;
	else{
		uint64_t denominator=(uint64_t)clock*2U;

		divider=(uint32_t)((base+denominator-1U)/denominator);
		if(divider>0x3ffU)return ERANGE;
	}
	control|=(uint16_t)((divider&0xffU)<<8);
	control|=(uint16_t)((divider&0x300U)>>2);
	if(d->cfg->type==DWCMSHC_K230_EMMC||d->cfg->type==DWCMSHC_K230_SDIO)control|=SDHCI_PROG_CLOCK_MODE;
	return dwc_enable_clock_control(d,control);
}
