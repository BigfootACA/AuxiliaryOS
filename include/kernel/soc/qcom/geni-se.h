/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm GENI serial-engine common definitions.
 */

#ifndef INCLUDE_KERNEL_SOC_QCOM_GENI_SE_H
#define INCLUDE_KERNEL_SOC_QCOM_GENI_SE_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#ifdef __cplusplus
extern "C"{
#endif

#define GENI_MAX_WRAPPER_CLOCKS 2U
#define GENI_MAX_CLK_LEVELS     8U
#define GENI_GENMASK(high,low) \
	((UINT32_MAX<<(low))&(UINT32_MAX>>(31U-(high))))

typedef enum geni_se_xfer_mode{
	GENI_SE_INVALID,
	GENI_SE_FIFO,
	GENI_SE_DMA,
	GENI_GPI_DMA,
}geni_se_xfer_mode;

typedef enum geni_se_protocol_type{
	GENI_SE_NONE,
	GENI_SE_SPI,
	GENI_SE_UART,
	GENI_SE_I2C,
	GENI_SE_I3C,
	GENI_SE_SPI_SLAVE,
	GENI_SE_INVALID_PROTO=255,
}geni_se_protocol_type;

typedef struct geni_wrapper{
	device*dev;
	uint8_t*base;
	clk*clocks[GENI_MAX_WRAPPER_CLOCKS];
	unsigned num_clocks;
}geni_wrapper;

typedef struct geni_se{
	device*dev;
	uint8_t*base;
	geni_wrapper*wrapper;
	clk*clock;
	clk*bus_clocks[GENI_MAX_WRAPPER_CLOCKS];
	uint64_t clk_perf_tbl[GENI_MAX_CLK_LEVELS];
	unsigned num_clk_levels;
	icc_path*icc_paths[3];
	uint32_t icc_average[3],icc_peak[3];
	unsigned icc_refs;
	uint64_t icc_max_set_bw_ms;
	bool icc_legacy;
}geni_se;

extern device*geni_se_dma_device(geni_se*se);

/* Common QUPv3 wrapper registers. */
#define QUPV3_HW_VER_REG             0x004U
#define QUPV3_SE_AHB_M_CFG           0x118U
#define QUPV3_COMMON_CFG             0x120U
#define QUPV3_COMMON_CGC_CTRL        0x21cU

/* Serial-engine firmware load registers and bits, as in Linux qcom-geni-se.c. */
#define SE_GENI_INIT_CFG_REVISION    0x000U
#define SE_GENI_S_INIT_CFG_REVISION  0x004U
#define SE_GENI_CFG_REG0             0x100U
#define SE_GENI_FW_REVISION          0x1000U
#define SE_GENI_S_FW_REVISION        0x1004U
#define SE_GENI_CFG_RAMN             0x1010U
#define SE_GENI_CLK_CTRL             0x2000U
#define SE_DMA_IF_EN                 0x2004U
#define SE_FIFO_IF_DISABLE           0x2008U
#define FAST_SWITCH_TO_HIGH_DISABLE  BIT(0)
#define AHB_M_CLK_CGC_ON             BIT(0)
#define COMMON_CSR_SLV_CLK_CGC_ON    BIT(0)
#define PROG_RAM_HCLK_OFF            BIT(8)
#define PROG_RAM_SCLK_OFF            BIT(9)
#define DEFAULT_CGC_EN               GENI_GENMASK(6,0)
#define DEFAULT_IO_OUTPUT_CTRL_MSK   GENI_GENMASK(6,0)
#define DMA_RX_CLK_CGC_ON            BIT(0)
#define DMA_TX_CLK_CGC_ON            BIT(1)
#define DMA_AHB_SLV_CLK_CGC_ON       BIT(2)
#define AHB_SEC_SLV_CLK_CGC_ON       BIT(3)
#define SER_CLK_SEL                  BIT(0)
#define DMA_IF_EN                    BIT(0)
#define SE_FW_MAGIC                  0x57464553U
#define SE_FW_MAX_RAM_ITEMS          455U

/* Common serial-engine registers. */
#define GENI_FORCE_DEFAULT_REG       0x020U
#define GENI_OUTPUT_CTRL             0x024U
#define SE_GENI_CGC_CTRL             0x028U
#define SE_GENI_STATUS               0x040U
#define GENI_SER_M_CLK_CFG           0x048U
#define GENI_SER_S_CLK_CFG           0x04cU
#define GENI_IF_DISABLE_RO           0x064U
#define GENI_FW_REVISION_RO          0x068U
#define SE_GENI_CLK_SEL              0x07cU
#define SE_GENI_CFG_SEQ_START        0x084U
#define SE_GENI_BYTE_GRAN            0x254U
#define SE_GENI_DMA_MODE_EN          0x258U
#define SE_GENI_TX_PACKING_CFG0      0x260U
#define SE_GENI_TX_PACKING_CFG1      0x264U
#define SE_GENI_RX_PACKING_CFG0      0x284U
#define SE_GENI_RX_PACKING_CFG1      0x288U
#define SE_GENI_M_CMD0               0x600U
#define SE_GENI_M_CMD_CTRL_REG       0x604U
#define SE_GENI_M_IRQ_STATUS         0x610U
#define SE_GENI_M_IRQ_EN             0x614U
#define SE_GENI_M_IRQ_CLEAR          0x618U
#define SE_GENI_M_IRQ_EN_SET         0x61cU
#define SE_GENI_M_IRQ_EN_CLEAR       0x620U
#define SE_GENI_S_CMD0               0x630U
#define SE_GENI_S_CMD_CTRL_REG       0x634U
#define SE_GENI_S_IRQ_STATUS         0x640U
#define SE_GENI_S_IRQ_EN             0x644U
#define SE_GENI_S_IRQ_CLEAR          0x648U
#define SE_GENI_S_IRQ_EN_SET         0x64cU
#define SE_GENI_S_IRQ_EN_CLEAR       0x650U
#define SE_GENI_TX_FIFOn             0x700U
#define SE_GENI_RX_FIFOn             0x780U
#define SE_GENI_TX_FIFO_STATUS       0x800U
#define SE_GENI_RX_FIFO_STATUS       0x804U
#define SE_GENI_TX_WATERMARK_REG     0x80cU
#define SE_GENI_RX_WATERMARK_REG     0x810U
#define SE_GENI_RX_RFR_WATERMARK_REG 0x814U
#define SE_GENI_IOS                  0x908U
#define SE_GENI_M_GP_LENGTH          0x910U
#define SE_GENI_S_GP_LENGTH          0x914U

#define SE_DMA_TX_PTR_L              0xc30U
#define SE_DMA_TX_PTR_H              0xc34U
#define SE_DMA_TX_ATTR               0xc38U
#define SE_DMA_TX_LEN                0xc3cU
#define SE_DMA_TX_IRQ_STAT           0xc40U
#define SE_DMA_TX_IRQ_CLR            0xc44U
#define SE_DMA_TX_IRQ_EN             0xc48U
#define SE_DMA_TX_IRQ_EN_SET         0xc4cU
#define SE_DMA_TX_IRQ_EN_CLR         0xc50U
#define SE_DMA_TX_LEN_IN             0xc54U
#define SE_DMA_TX_FSM_RST            0xc58U
#define SE_DMA_TX_MAX_BURST          0xc5cU
#define SE_DMA_RX_PTR_L              0xd30U
#define SE_DMA_RX_PTR_H              0xd34U
#define SE_DMA_RX_ATTR               0xd38U
#define SE_DMA_RX_LEN                0xd3cU
#define SE_DMA_RX_IRQ_STAT           0xd40U
#define SE_DMA_RX_IRQ_CLR            0xd44U
#define SE_DMA_RX_IRQ_EN             0xd48U
#define SE_DMA_RX_IRQ_EN_SET         0xd4cU
#define SE_DMA_RX_IRQ_EN_CLR         0xd50U
#define SE_DMA_RX_LEN_IN             0xd54U
#define SE_DMA_RX_FSM_RST            0xd58U
#define SE_DMA_RX_MAX_BURST          0xd5cU
#define SE_DMA_RX_FLUSH              0xd60U
#define SE_GSI_EVENT_EN              0xe18U
#define SE_IRQ_EN                    0xe1cU
#define SE_HW_PARAM_0                0xe24U
#define SE_HW_PARAM_1                0xe28U
#define SE_DMA_GENERAL_CFG           0xe30U

#define FORCE_DEFAULT                BIT(0)
#define GENI_IO_MUX_0_EN             BIT(0)
#define M_GENI_CMD_ACTIVE            BIT(0)
#define S_GENI_CMD_ACTIVE            BIT(12)
#define SER_CLK_EN                   BIT(0)
#define CLK_DIV_MSK                  GENI_GENMASK(15,4)
#define CLK_DIV_SHFT                 4U
#define FIFO_IF_DISABLE              BIT(0)
#define FW_REV_PROTOCOL_MSK          GENI_GENMASK(15,8)
#define FW_REV_PROTOCOL_SHFT         8U
#define CLK_SEL_MSK                  GENI_GENMASK(2,0)
#define START_TRIGGER                BIT(0)
#define GENI_DMA_MODE_EN             BIT(0)

#define M_OPCODE_MSK                 GENI_GENMASK(31,27)
#define M_OPCODE_SHFT                27U
#define M_PARAMS_MSK                 GENI_GENMASK(26,0)
#define S_OPCODE_MSK                 GENI_GENMASK(31,27)
#define S_OPCODE_SHFT                27U
#define S_PARAMS_MSK                 GENI_GENMASK(26,0)
#define M_GENI_CMD_CANCEL            BIT(2)
#define M_GENI_CMD_ABORT             BIT(1)
#define M_GENI_DISABLE               BIT(0)
#define S_GENI_CMD_CANCEL            BIT(2)
#define S_GENI_CMD_ABORT             BIT(1)
#define S_GENI_DISABLE               BIT(0)

#define M_CMD_DONE_EN                BIT(0)
#define M_CMD_OVERRUN_EN             BIT(1)
#define M_ILLEGAL_CMD_EN             BIT(2)
#define M_CMD_FAILURE_EN             BIT(3)
#define M_CMD_CANCEL_EN              BIT(4)
#define M_CMD_ABORT_EN               BIT(5)
#define M_TIMESTAMP_EN               BIT(6)
#define M_RX_IRQ_EN                  BIT(7)
#define M_GP_SYNC_IRQ_0_EN           BIT(8)
#define M_GP_IRQ_0_EN                BIT(9)
#define M_GP_IRQ_1_EN                BIT(10)
#define M_GP_IRQ_2_EN                BIT(11)
#define M_GP_IRQ_3_EN                BIT(12)
#define M_GP_IRQ_4_EN                BIT(13)
#define M_GP_IRQ_5_EN                BIT(14)
#define M_TX_FIFO_NOT_EMPTY_EN       BIT(21)
#define M_IO_DATA_DEASSERT_EN        BIT(22)
#define M_IO_DATA_ASSERT_EN          BIT(23)
#define M_RX_FIFO_RD_ERR_EN          BIT(24)
#define M_RX_FIFO_WR_ERR_EN          BIT(25)
#define M_RX_FIFO_WATERMARK_EN       BIT(26)
#define M_RX_FIFO_LAST_EN            BIT(27)
#define M_TX_FIFO_RD_ERR_EN          BIT(28)
#define M_TX_FIFO_WR_ERR_EN          BIT(29)
#define M_TX_FIFO_WATERMARK_EN       BIT(30)
#define M_SEC_IRQ_EN                 BIT(31)
#define M_COMMON_GENI_M_IRQ_EN       (GENI_GENMASK(6,1)|M_IO_DATA_DEASSERT_EN|\
	M_IO_DATA_ASSERT_EN|M_RX_FIFO_RD_ERR_EN|M_RX_FIFO_WR_ERR_EN|\
	M_TX_FIFO_RD_ERR_EN|M_TX_FIFO_WR_ERR_EN)

#define S_CMD_DONE_EN                BIT(0)
#define S_CMD_OVERRUN_EN             BIT(1)
#define S_ILLEGAL_CMD_EN             BIT(2)
#define S_CMD_FAILURE_EN             BIT(3)
#define S_CMD_CANCEL_EN              BIT(4)
#define S_CMD_ABORT_EN               BIT(5)
#define S_GP_SYNC_IRQ_0_EN           BIT(8)
#define S_GP_IRQ_0_EN                BIT(9)
#define S_GP_IRQ_1_EN                BIT(10)
#define S_GP_IRQ_2_EN                BIT(11)
#define S_GP_IRQ_3_EN                BIT(12)
#define S_GP_IRQ_4_EN                BIT(13)
#define S_GP_IRQ_5_EN                BIT(14)
#define S_IO_DATA_DEASSERT_EN        BIT(22)
#define S_IO_DATA_ASSERT_EN          BIT(23)
#define S_RX_FIFO_RD_ERR_EN          BIT(24)
#define S_RX_FIFO_WR_ERR_EN          BIT(25)
#define S_RX_FIFO_WATERMARK_EN       BIT(26)
#define S_RX_FIFO_LAST_EN            BIT(27)
#define S_COMMON_GENI_S_IRQ_EN       (GENI_GENMASK(5,1)|GENI_GENMASK(13,9)|\
	S_RX_FIFO_RD_ERR_EN|S_RX_FIFO_WR_ERR_EN)

#define RX_LAST                      BIT(31)
#define RX_LAST_BYTE_VALID_MSK       GENI_GENMASK(30,28)
#define RX_LAST_BYTE_VALID_SHFT      28U
#define RX_FIFO_WC_MSK               GENI_GENMASK(24,0)
#define TX_FIFO_WC                   GENI_GENMASK(27,0)

#define TX_DMA_DONE                  BIT(0)
#define TX_EOT                       BIT(1)
#define TX_SBE                       BIT(2)
#define TX_RESET_DONE                BIT(3)
#define RX_DMA_DONE                  BIT(0)
#define RX_EOT                       BIT(1)
#define RX_SBE                       BIT(2)
#define RX_RESET_DONE                BIT(3)
#define RX_FLUSH_DONE                BIT(4)
#define RX_DMA_PARITY_ERR            BIT(5)
#define RX_DMA_BREAK                 GENI_GENMASK(8,7)

#define TX_FIFO_WIDTH_MSK            GENI_GENMASK(29,24)
#define TX_FIFO_WIDTH_SHFT           24U
#define TX_FIFO_DEPTH_MSK_256_BYTES  GENI_GENMASK(23,16)
#define TX_FIFO_DEPTH_MSK            GENI_GENMASK(21,16)
#define TX_FIFO_DEPTH_SHFT           16U
#define RX_FIFO_WIDTH_MSK            GENI_GENMASK(29,24)
#define RX_FIFO_WIDTH_SHFT           24U
#define RX_FIFO_DEPTH_MSK_256_BYTES  GENI_GENMASK(23,16)
#define RX_FIFO_DEPTH_MSK            GENI_GENMASK(21,16)
#define RX_FIFO_DEPTH_SHFT           16U

#define HW_VER_MAJOR_MASK            GENI_GENMASK(31,28)
#define HW_VER_MAJOR_SHFT            28U
#define HW_VER_MINOR_MASK            GENI_GENMASK(27,16)
#define HW_VER_MINOR_SHFT            16U
#define HW_VER_STEP_MASK             GENI_GENMASK(15,0)
#define GENI_SE_VERSION_MAJOR(v) (((v)&HW_VER_MAJOR_MASK)>>HW_VER_MAJOR_SHFT)
#define GENI_SE_VERSION_MINOR(v) (((v)&HW_VER_MINOR_MASK)>>HW_VER_MINOR_SHFT)
#define GENI_SE_VERSION_STEP(v)  ((v)&HW_VER_STEP_MASK)

extern uint32_t geni_se_get_qup_hw_version(geni_se*se);
extern uint32_t geni_se_read_proto(geni_se*se);
extern int geni_se_load_firmware(geni_se*se,uint32_t protocol,geni_se_xfer_mode mode);
extern unsigned geni_se_get_tx_fifo_depth(geni_se*se);
extern unsigned geni_se_get_tx_fifo_width(geni_se*se);
extern unsigned geni_se_get_rx_fifo_depth(geni_se*se);
extern unsigned geni_se_get_rx_fifo_width(geni_se*se);
extern void geni_se_setup_m_cmd(geni_se*se,uint32_t command,uint32_t params);
extern void geni_se_setup_s_cmd(geni_se*se,uint32_t command,uint32_t params);
extern void geni_se_cancel_m_cmd(geni_se*se);
extern void geni_se_abort_m_cmd(geni_se*se);
extern void geni_se_cancel_s_cmd(geni_se*se);
extern void geni_se_abort_s_cmd(geni_se*se);
extern int geni_se_find_wrapper(device*dev,geni_wrapper**wrapper);
extern clk*geni_se_get_clock(device*dev);
extern int geni_se_resources_get(geni_se*se);
extern int geni_se_icc_get(geni_se*se);
extern int geni_se_icc_set_bw(geni_se*se,unsigned index,uint32_t average,uint32_t peak);
extern int geni_se_icc_set_rate(geni_se*se,uint64_t rate);
extern int geni_se_icc_enable(geni_se*se);
extern int geni_se_icc_disable(geni_se*se);
extern void geni_se_resources_put(geni_se*se);
extern int geni_se_init(geni_se*se,unsigned rx_watermark,unsigned rx_rfr);
extern int geni_se_select_mode(geni_se*se,geni_se_xfer_mode mode);
extern int geni_se_config_packing(geni_se*se,unsigned bits_per_word,unsigned packed_words,bool msb_to_lsb,bool tx,bool rx);
extern int geni_se_resources_on(geni_se*se);
extern int geni_se_resources_off(geni_se*se);
extern int geni_se_clk_tbl_get(geni_se*se,const uint64_t**table);
extern int geni_se_clk_freq_match(geni_se*se,uint64_t requested,unsigned*index,uint64_t*source,bool exact);
extern void geni_se_tx_init_dma(geni_se*se,dma_addr_t address,size_t length);
extern void geni_se_rx_init_dma(geni_se*se,dma_addr_t address,size_t length);
extern int geni_se_tx_dma_prep(geni_se*se,void*buffer,size_t length,dma_addr_t*address);
extern int geni_se_rx_dma_prep(geni_se*se,void*buffer,size_t length,dma_addr_t*address);
extern void geni_se_tx_dma_unprep(geni_se*se,dma_addr_t address,size_t length);
extern void geni_se_rx_dma_unprep(geni_se*se,dma_addr_t address,size_t length);

#ifdef __cplusplus
}
#endif
#endif
