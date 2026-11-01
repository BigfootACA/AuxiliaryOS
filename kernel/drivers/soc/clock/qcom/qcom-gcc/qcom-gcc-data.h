/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef QCOM_GCC_DATA_H
#define QCOM_GCC_DATA_H

#define QCOM_CLK_FIRMWARE 0
#define QCOM_CLK_BRANCH 1
#define QCOM_CLK_RCG2 2
#define QCOM_CLK_RCG2_GP 3
#define QCOM_CLK_RCG2_BYTE 4
#define QCOM_CLK_RCG2_PIXEL 5
#define QCOM_CLK_RCG2_DP 6
#define QCOM_CLK_DIV_RO 7
#define QCOM_CLK_DIV 8
#define QCOM_CLK_PHY_MUX 9
#define QCOM_CLK_MUX_RO 10
#define QCOM_CLK_MUX 11
#define QCOM_CLK_FIXED_DIV 12
#define QCOM_CLK_PLL 13
#define QCOM_CLK_PLL_POSTDIV 14

#define QCOM_CLK_NO_DISABLE (1 << 0)
#define QCOM_CLK_RATE_PARENT (1 << 1)
#define QCOM_CLK_DFS (1 << 2)
#define QCOM_CLK_RCG_SHARED (1 << 3)
#define QCOM_CLK_RCG_NO_INIT_PARK (1 << 4)
#define QCOM_CLK_PLL_FIXED (1 << 5)
#define QCOM_CLK_RCG_FLOOR (1 << 6)
#define QCOM_CLK_PLL_RESET (1 << 7)

#define QCOM_PLL_TYPE_TAYCAN_ELU 4
#define QCOM_GDSC_VOTABLE (1 << 0)
#define QCOM_GDSC_RETAIN_FF (1 << 2)
#define QCOM_GDSC_POLL_CFG (1 << 3)
#endif
