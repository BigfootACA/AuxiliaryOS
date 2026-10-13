/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_HARDWARE_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_HARDWARE_H

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include"combphy.h"

#define HZ_PER_MHZ 1000000UL
#define GENMASK(_high,_low) ((uint32_t)BITMASK_SHIFT((_high)-(_low)+1,(_low)))
#define FIELD_PREP(_mask,_value) ((((uint32_t)(_value))<<__builtin_ctz((uint32_t)(_mask)))&(uint32_t)(_mask))

#define PHY_NONE        0U
#define PHY_TYPE_SATA   1U
#define PHY_TYPE_PCIE   2U
#define PHY_TYPE_USB3   4U
#define PHY_TYPE_SGMII  8U
#define PHY_TYPE_QSGMII 9U

#define BIT_WRITEABLE_SHIFT 16
#define REF_CLOCK_24MHz      (24*HZ_PER_MHZ)
#define REF_CLOCK_25MHz      (25*HZ_PER_MHZ)
#define REF_CLOCK_100MHz     (100*HZ_PER_MHZ)

#define RK3528_PHYREG5                               0x14
#define RK3528_PHYREG5_GATE_TX_PCK_SEL               BIT(3)
#define RK3528_PHYREG5_GATE_TX_PCK_DLY_PLL_OFF       BIT(3)
#define RK3528_PHYREG6                               0x18
#define RK3528_PHYREG6_PLL_KVCO                      GENMASK(12,10)
#define RK3528_PHYREG6_PLL_KVCO_VALUE                0x2
#define RK3528_PHYREG6_SSC_DIR                       GENMASK(5,4)
#define RK3528_PHYREG6_SSC_UPWARD                    0
#define RK3528_PHYREG6_SSC_DOWNWARD                  1
#define RK3528_PHYREG40                              0x100
#define RK3528_PHYREG40_SSC_EN                       BIT(20)
#define RK3528_PHYREG40_SSC_CNT                      GENMASK(10,0)
#define RK3528_PHYREG40_SSC_CNT_VALUE                0x17d
#define RK3528_PHYREG42                              0x108
#define RK3528_PHYREG42_CKDRV_CLK_SEL                BIT(29)
#define RK3528_PHYREG42_CKDRV_CLK_PLL                0
#define RK3528_PHYREG42_CKDRV_CLK_CKRCV              1
#define RK3528_PHYREG42_PLL_LPF_R1_ADJ               GENMASK(10,7)
#define RK3528_PHYREG42_PLL_LPF_R1_ADJ_VALUE         0x9
#define RK3528_PHYREG42_PLL_CHGPUMP_CUR_ADJ          GENMASK(6,4)
#define RK3528_PHYREG42_PLL_CHGPUMP_CUR_ADJ_VALUE    0x7
#define RK3528_PHYREG42_PLL_KVCO_ADJ                 GENMASK(2,0)
#define RK3528_PHYREG42_PLL_KVCO_ADJ_VALUE           0x0
#define RK3528_PHYREG80                              0x200
#define RK3528_PHYREG80_CTLE_EN                      BIT(17)
#define RK3528_PHYREG81                              0x204
#define RK3528_PHYREG81_CDR_PHASE_PATH_GAIN_2X      BIT(5)
#define RK3528_PHYREG81_SLEW_RATE_CTRL               GENMASK(2,0)
#define RK3528_PHYREG81_SLEW_RATE_CTRL_SLOW          0x7
#define RK3528_PHYREG83                              0x20c
#define RK3528_PHYREG83_RX_SQUELCH                   GENMASK(2,0)
#define RK3528_PHYREG83_RX_SQUELCH_VALUE             0x6
#define RK3528_PHYREG86                              0x218
#define RK3528_PHYREG86_RTERM_DET_CLK_EN             BIT(14)

#define RK3568_PHYREG6                               0x14
#define RK3568_PHYREG6_PLL_DIV_MASK                  GENMASK(7,6)
#define RK3568_PHYREG6_PLL_DIV_SHIFT                 6
#define RK3568_PHYREG6_PLL_DIV_2                     1
#define RK3568_PHYREG7                               0x18
#define RK3568_PHYREG7_TX_RTERM_MASK                 GENMASK(7,4)
#define RK3568_PHYREG7_TX_RTERM_SHIFT                4
#define RK3568_PHYREG7_TX_RTERM_50OHM                8
#define RK3568_PHYREG7_RX_RTERM_MASK                 GENMASK(3,0)
#define RK3568_PHYREG7_RX_RTERM_SHIFT                0
#define RK3568_PHYREG7_RX_RTERM_44OHM                15
#define RK3568_PHYREG8                               0x1c
#define RK3568_PHYREG8_SSC_EN                        BIT(4)
#define RK3568_PHYREG11                              0x28
#define RK3568_PHYREG11_SU_TRIM_0_7                  0xf0
#define RK3568_PHYREG12                              0x2c
#define RK3568_PHYREG12_PLL_LPF_ADJ_VALUE            4
#define RK3568_PHYREG13                              0x30
#define RK3568_PHYREG13_RESISTER_MASK                GENMASK(5,4)
#define RK3568_PHYREG13_RESISTER_SHIFT               0x4
#define RK3568_PHYREG13_RESISTER_HIGH_Z              3
#define RK3568_PHYREG13_CKRCV_AMP0                   BIT(7)
#define RK3568_PHYREG14                              0x34
#define RK3568_PHYREG14_CKRCV_AMP1                   BIT(0)
#define RK3568_PHYREG15                              0x38
#define RK3568_PHYREG15_CTLE_EN                      BIT(0)
#define RK3568_PHYREG15_SSC_CNT_MASK                 GENMASK(7,6)
#define RK3568_PHYREG15_SSC_CNT_SHIFT                6
#define RK3568_PHYREG15_SSC_CNT_VALUE                1
#define RK3568_PHYREG16                              0x3c
#define RK3568_PHYREG16_SSC_CNT_VALUE                0x5f
#define RK3568_PHYREG18                              0x44
#define RK3568_PHYREG18_PLL_LOOP                     0x32
#define RK3568_PHYREG30                              0x74
#define RK3568_PHYREG30_GATE_TX_PCK_SEL              BIT(7)
#define RK3568_PHYREG30_GATE_TX_PCK_DLY_PLL_OFF      BIT(7)
#define RK3568_PHYREG32                              0x7c
#define RK3568_PHYREG32_SSC_MASK                     GENMASK(7,4)
#define RK3568_PHYREG32_SSC_DIR_MASK                 GENMASK(5,4)
#define RK3568_PHYREG32_SSC_DIR_SHIFT                4
#define RK3568_PHYREG32_SSC_UPWARD                   0
#define RK3568_PHYREG32_SSC_DOWNWARD                 1
#define RK3568_PHYREG32_SSC_OFFSET_MASK              GENMASK(7,6)
#define RK3568_PHYREG32_SSC_OFFSET_SHIFT             6
#define RK3568_PHYREG32_SSC_OFFSET_500PPM            1
#define RK3568_PHYREG33                              0x80
#define RK3568_PHYREG33_PLL_KVCO_MASK                GENMASK(4,2)
#define RK3568_PHYREG33_PLL_KVCO_SHIFT               2
#define RK3568_PHYREG33_PLL_KVCO_VALUE               2
#define RK3576_PHYREG33_PLL_KVCO_VALUE               4

#define RK3576_PHYREG10                              0x24
#define RK3576_PHYREG10_SSC_PCM_MASK                 GENMASK(3,0)
#define RK3576_PHYREG10_SSC_PCM_3500PPM              7
#define RK3576_PHYREG17                              0x40
#define RK3576_PHYREG21                              0x50
#define RK3576_PHYREG21_RX_SQUELCH_VAL               0x0d
#define RK3576_PHYREG30                              0x74
#define RK3588_PHYREG27                              0x6c
#define RK3588_PHYREG27_RX_TRIM                      0x4c

static inline void rockchip_combphy_updatel(struct rockchip_combphy_priv*priv,uint32_t mask,uint32_t value,unsigned reg){
	uint32_t old;

	if(unlikely(!priv||reg>priv->mmio_length||sizeof(uint32_t)>priv->mmio_length-reg)){
		if(priv)dev_err(priv->dev,"MMIO register 0x%x is outside PHY resource",reg);
		return;
	}
	old=mmio_read32(priv->mmio+reg);
	mmio_write32(priv->mmio+reg,(old&~mask)|(value&mask));
}

static inline int rockchip_combphy_param_write(regmap*base,const struct combphy_reg*reg,bool enable){
	uint32_t mask,value;

	if(unlikely(!base||!reg||reg->bitstart>reg->bitend||reg->bitend>=BIT_WRITEABLE_SHIFT))return EINVAL;
	mask=GENMASK(reg->bitend,reg->bitstart);
	value=(enable?reg->enable:reg->disable)<<reg->bitstart;
	return regmap_write(base,reg->offset,(mask<<BIT_WRITEABLE_SHIFT)|(value&mask));
}

#define readl(_address) mmio_read32((void*)(_address))
#define writel(_value,_address) mmio_write32((void*)(_address),(uint32_t)(_value))

#endif
