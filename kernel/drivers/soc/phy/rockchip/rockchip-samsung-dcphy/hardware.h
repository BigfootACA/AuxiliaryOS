/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_SAMSUNG_DCPHY_HARDWARE_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_SAMSUNG_DCPHY_HARDWARE_H

#define DCPHY_MASK(high,low) \
	((uint32_t)BITMASK_SHIFT((high)-(low)+1U,(low)))
#define DCPHY_FIELD(mask,value) \
	((((uint32_t)(value))<<(unsigned)__builtin_ctz((uint32_t)(mask)))& \
	(uint32_t)(mask))

#define PHY_TYPE_DPHY                 10U
#define DCPHY_MIN_RATE                80000000ULL
#define DCPHY_PLL_MIN_VCO             2600000000ULL
#define DCPHY_PLL_MAX_VCO             6600000000ULL

#define BIAS_CON0                     0x0000U
#define BIAS_I_RES_MASK               DCPHY_MASK(6,4)
#define BIAS_I_DEV_MASK               DCPHY_MASK(1,0)
#define BIAS_CON1                     0x0004U
#define BIAS_I_VBG_MASK               DCPHY_MASK(9,8)
#define BIAS_I_BGR_MASK               DCPHY_MASK(5,4)
#define BIAS_I_LADDER_MASK            DCPHY_MASK(2,0)
#define BIAS_CON2                     0x0008U
#define BIAS_REG_325_MASK             DCPHY_MASK(14,12)
#define BIAS_REG_LP_400_MASK          DCPHY_MASK(10,8)
#define BIAS_REG_400_MASK             DCPHY_MASK(6,4)
#define BIAS_REG_645_MASK             DCPHY_MASK(2,0)
#define BIAS_CON4                     0x0010U
#define BIAS_I_MUX_MASK               DCPHY_MASK(6,5)

#define PLL_CON0                      0x0100U
#define PLL_ENABLE                    BIT(12)
#define PLL_SCALER_MASK               DCPHY_MASK(10,8)
#define PLL_PREDIV_MASK               DCPHY_MASK(5,0)
#define PLL_CON1                      0x0104U
#define PLL_CON2                      0x0108U
#define PLL_FBDIV_MASK                DCPHY_MASK(9,0)
#define PLL_CON3                      0x010cU
#define PLL_MRR_MASK                  DCPHY_MASK(13,8)
#define PLL_MFR_MASK                  DCPHY_MASK(7,0)
#define PLL_CON4                      0x0110U
#define PLL_SSC_ENABLE                BIT(11)
#define PLL_CON5                      0x0114U
#define PLL_RESET_N_SELECT            BIT(10)
#define PLL_ENABLE_SELECT             BIT(8)
#define PLL_CON7                      0x011cU
#define PLL_CON8                      0x0120U
#define PLL_STAT0                     0x0140U
#define PLL_LOCK                      BIT(0)

#define DPHY_CLOCK_BASE               0x0300U
#define DPHY_DATA0_BASE               0x0400U
#define DPHY_DATA1_BASE               0x0500U
#define DPHY_DATA2_BASE               0x0600U
#define DPHY_DATA3_BASE               0x0700U
#define DPHY_GNR_CON0                 0x0000U
#define DPHY_GNR_CON1                 0x0004U
#define DPHY_ANA_CON0                 0x0008U
#define DPHY_ANA_CON1                 0x000cU
#define DPHY_TIME_CON0                0x0030U
#define DPHY_TIME_CON1                0x0034U
#define DPHY_TIME_CON2                0x0038U
#define DPHY_TIME_CON3                0x003cU
#define DPHY_TIME_CON4                0x0040U
#define DPHY_DESKEW_CON0              0x0050U
#define DPHY_READY_TIME(value)        DCPHY_FIELD(DCPHY_MASK(15,0),(value))
#define DPHY_ENABLE                   BIT(0)
#define DPHY_EDGE(value)              DCPHY_FIELD(DCPHY_MASK(14,12),(value))
#define DPHY_EDGE_DIR(value)          DCPHY_FIELD(BIT(9),(value))
#define DPHY_EDGE_ENABLE              BIT(8)
#define DPHY_RES_UP(value)            DCPHY_FIELD(DCPHY_MASK(7,4),(value))
#define DPHY_RES_DOWN(value)          DCPHY_FIELD(DCPHY_MASK(3,0),(value))
#define DPHY_HSTX_CLK_DIV2            BIT(12)
#define DPHY_T_LPX(value)             DCPHY_FIELD(DCPHY_MASK(11,4),(value))
#define DPHY_T_ZERO(value)            DCPHY_FIELD(DCPHY_MASK(15,8),(value))
#define DPHY_T_PREPARE(value)         DCPHY_FIELD(DCPHY_MASK(7,0),(value))
#define DPHY_T_EXIT(value)            DCPHY_FIELD(DCPHY_MASK(15,8),(value))
#define DPHY_T_TRAIL(value)           DCPHY_FIELD(DCPHY_MASK(7,0),(value))
#define DPHY_T_POST(value)            DCPHY_FIELD(DCPHY_MASK(7,0),(value))
#define DPHY_T_TA_GET(value)          DCPHY_FIELD(DCPHY_MASK(7,4),(value))
#define DPHY_T_TA_GO(value)           DCPHY_FIELD(DCPHY_MASK(3,0),(value))

#define MIPI_DCPHY_GRF_CON0           0x0000U
#define MIPI_DCPHY_GRF_MODE_MASK      (BIT(3)|BIT(0))

#endif
