/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _QCOM_QCE_REGISTERS_H
#define _QCOM_QCE_REGISTERS_H

#include<defines.h>
#include<stdint.h>

/* Qualcomm Crypto Engine v5 register map. */
#define QCE_REG_VERSION                 0x000U
#define QCE_REG_STATUS                  0x100U
#define QCE_REG_STATUS2                 0x104U
#define QCE_REG_ENGINES_AVAIL           0x108U
#define QCE_REG_SEG_SIZE                0x110U
#define QCE_REG_GOPROC                  0x120U

#define QCE_REG_ENCR_SEG_CFG            0x200U
#define QCE_REG_ENCR_SEG_SIZE           0x204U
#define QCE_REG_ENCR_SEG_START          0x208U
#define QCE_REG_CNTR0_IV0               0x20cU
#define QCE_REG_CNTR_MASK               0x21cU
#define QCE_REG_ENCR_CCM_INT_CNTR0      0x220U
#define QCE_REG_ENCR_XTS_DU_SIZE        0x230U
#define QCE_REG_CNTR_MASK2              0x234U
#define QCE_REG_CNTR_MASK1              0x238U
#define QCE_REG_CNTR_MASK0              0x23cU

#define QCE_REG_AUTH_SEG_CFG            0x300U
#define QCE_REG_AUTH_SEG_SIZE           0x304U
#define QCE_REG_AUTH_SEG_START          0x308U
#define QCE_REG_AUTH_IV0                0x310U
#define QCE_REG_AUTH_INFO_NONCE0        0x350U
#define QCE_REG_AUTH_BYTECNT0           0x390U
#define QCE_REG_CONFIG                  0x400U

#define QCE_REG_ENCR_KEY0               0x3000U
#define QCE_REG_ENCR_XTS_KEY0           0x3020U
#define QCE_REG_AUTH_KEY0               0x3040U
#define QCE_REG_LAST                    0x307cU

#define QCE_VERSION_STEP_SHIFT          0U
#define QCE_VERSION_STEP_MASK           UINT32_C(0x0000ffff)
#define QCE_VERSION_MINOR_SHIFT         16U
#define QCE_VERSION_MINOR_MASK          UINT32_C(0x00ff0000)
#define QCE_VERSION_MAJOR_SHIFT         24U
#define QCE_VERSION_MAJOR_MASK          UINT32_C(0xff000000)

#define QCE_STATUS_SW_ERR               BIT(0)
#define QCE_STATUS_OPERATION_DONE       BIT(1)
#define QCE_STATUS_AXI_ERR              BIT(14)
#define QCE_STATUS_DIN_ERR              BIT(15)
#define QCE_STATUS_DOUT_ERR             BIT(16)
#define QCE_STATUS_CFG_CHNG_ERR         BIT(17)
#define QCE_STATUS_PIPE_ACTIVE_ERR      BIT(18)
#define QCE_STATUS_ACCESS_VIOL          BIT(19)
#define QCE_STATUS_HSD_ERR              BIT(20)
#define QCE_STATUS_MAC_FAILED           BIT(31)
#define QCE_STATUS_ERRORS (QCE_STATUS_SW_ERR|QCE_STATUS_AXI_ERR|QCE_STATUS_DIN_ERR|QCE_STATUS_DOUT_ERR|\
	QCE_STATUS_CFG_CHNG_ERR|QCE_STATUS_PIPE_ACTIVE_ERR|QCE_STATUS_ACCESS_VIOL|QCE_STATUS_HSD_ERR)
#define QCE_STATUS2_AXI_EXTRA           BIT(1)

#define QCE_CONFIG_REQ_SIZE_SHIFT       17U
#define QCE_CONFIG_REQ_SIZE_MASK        UINT32_C(0x001e0000)
#define QCE_CONFIG_LITTLE_ENDIAN        BIT(9)
#define QCE_CONFIG_PIPE_SHIFT           5U
#define QCE_CONFIG_PIPE_MASK            UINT32_C(0x000001e0)
#define QCE_CONFIG_MASK_DOUT_IRQ        BIT(3)
#define QCE_CONFIG_MASK_DIN_IRQ         BIT(2)
#define QCE_CONFIG_MASK_OP_DONE_IRQ     BIT(1)
#define QCE_CONFIG_MASK_ERR_IRQ         BIT(0)

#define QCE_AUTH_COMPARE                BIT(24)
#define QCE_AUTH_NONCE_WORDS_SHIFT      20U
#define QCE_AUTH_FIRST                  BIT(17)
#define QCE_AUTH_LAST                   BIT(16)
#define QCE_AUTH_POS_SHIFT              14U
#define QCE_AUTH_POS_BEFORE             0U
#define QCE_AUTH_POS_AFTER              1U
#define QCE_AUTH_SIZE_SHIFT             9U
#define QCE_AUTH_SIZE_SHA1              0U
#define QCE_AUTH_SIZE_SHA256            1U
#define QCE_AUTH_MODE_SHIFT             6U
#define QCE_AUTH_MODE_HASH              0U
#define QCE_AUTH_MODE_HMAC              1U
#define QCE_AUTH_MODE_CCM               0U
#define QCE_AUTH_MODE_CMAC              1U
#define QCE_AUTH_SIZE_16_BYTES          15U
#define QCE_AUTH_KEY_SIZE_SHIFT         3U
#define QCE_AUTH_KEY_AES128             0U
#define QCE_AUTH_KEY_AES256             2U
#define QCE_AUTH_ALG_SHIFT              0U
#define QCE_AUTH_ALG_NONE               0U
#define QCE_AUTH_ALG_SHA                1U
#define QCE_AUTH_ALG_AES                2U

#define QCE_ENCR_LAST_CCM               BIT(13)
#define QCE_ENCR_ENCODE                 BIT(10)
#define QCE_ENCR_MODE_SHIFT             6U
#define QCE_ENCR_MODE_ECB               0U
#define QCE_ENCR_MODE_CBC               1U
#define QCE_ENCR_MODE_CTR               2U
#define QCE_ENCR_MODE_XTS               3U
#define QCE_ENCR_MODE_CCM               4U
#define QCE_ENCR_KEY_SIZE_SHIFT         3U
#define QCE_ENCR_KEY_DES                0U
#define QCE_ENCR_KEY_3DES               1U
#define QCE_ENCR_KEY_AES128             0U
#define QCE_ENCR_KEY_AES256             2U
#define QCE_ENCR_ALG_SHIFT              0U
#define QCE_ENCR_ALG_NONE               0U
#define QCE_ENCR_ALG_DES                1U
#define QCE_ENCR_ALG_AES                2U

#define QCE_GOPROC_GO                   BIT(0)
#define QCE_GOPROC_RESULTS_DUMP         BIT(2)

#define QCE_ENGINE_AES                  BIT(0)
#define QCE_ENGINE_DES                  BIT(1)
#define QCE_ENGINE_SHA                  BIT(4)
#define QCE_ENGINE_AUTH_AES             BIT(6)
#define QCE_ENGINE_PIPE_SETS_SHIFT      9U
#define QCE_ENGINE_PIPE_SETS_MASK       UINT32_C(0x00001e00)

#endif
