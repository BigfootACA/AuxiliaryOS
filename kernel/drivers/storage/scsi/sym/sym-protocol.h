/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Small NCR/Symbios 53C8xx SCRIPTS protocol subset. */

#ifndef _KERNEL_SCSI_SYM_PROTOCOL_H
#define _KERNEL_SCSI_SYM_PROTOCOL_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/sync.h>
#include<platform.h>

#define SYM_REG_SCNTL0 0x00U
#define SYM_REG_SCNTL1 0x01U
#define SYM_REG_SCNTL2 0x02U
#define SYM_REG_SCNTL3 0x03U
#define SYM_REG_SCID   0x04U
#define SYM_REG_DSTAT  0x0cU
#define SYM_REG_DSA    0x10U
#define SYM_REG_ISTAT  0x14U
#define SYM_REG_DSP    0x2cU
#define SYM_REG_DSPS   0x30U
#define SYM_REG_DMODE  0x38U
#define SYM_REG_DIEN   0x39U
#define SYM_REG_DCNTL  0x3bU
#define SYM_REG_SIEN   0x40U
#define SYM_REG_SIST   0x42U

#define SYM_SCNTL1_CRST 0x08U
#define SYM_ISTAT_SRST  0x40U
#define SYM_ISTAT_CABRT 0x80U
#define SYM_ISTAT_DIP   0x01U
#define SYM_DSTAT_BF    0x20U
#define SYM_DSTAT_ABRT  0x10U
#define SYM_DSTAT_SIR   0x04U
#define SYM_DSTAT_IID   0x01U
#define SYM_SIST_PAR    0x0001U
#define SYM_SIST_RST    0x0002U
#define SYM_SIST_STO    0x0400U
#define SYM_SIST_UDC    0x0004U
#define SYM_SIST_SGE    0x0008U
#define SYM_SIST_MA     0x0080U
#define SYM_SIST_HTH    0x0100U
#define SYM_SIST_GEN    0x0200U
#define SYM_SIST_SBMC   0x1000U
#define SYM_SIST_FATAL  (SYM_SIST_PAR|SYM_SIST_RST|SYM_SIST_SGE|SYM_SIST_MA|SYM_SIST_HTH|SYM_SIST_GEN|SYM_SIST_SBMC)
#define SYM_DCNTL_STD   0x04U

#define SYM_SCR_DATA_OUT 0x00000000U
#define SYM_SCR_DATA_IN  0x01000000U
#define SYM_SCR_COMMAND  0x02000000U
#define SYM_SCR_STATUS   0x03000000U
#define SYM_SCR_MSG_OUT  0x06000000U
#define SYM_SCR_MSG_IN   0x07000000U
#define SYM_SCR_MOVE_ABS(length) (0x08000000U|((uint32_t)(length)&0x00ffffffU))
#define SYM_SCR_SEL_ABS_ATN       0x41000000U
#define SYM_SCR_WAIT_DISC         0x48000000U
#define SYM_SCR_CLR_ACK           0x60000040U
#define SYM_SCR_JUMP              0x80080000U
#define SYM_SCR_INT               0x98080000U
#define SYM_SCR_ID(id)            ((uint32_t)(id)<<16U)

#define SYM_SCRIPT_DONE        0x01U
#define SYM_SCRIPT_SELECT_FAIL 0x02U
#define SYM_SCRIPT_WORDS       24U
// where the main path ends and the selection failure path begins
#define SYM_SCRIPT_FAIL_WORD   20U
#define SYM_SCRIPT_MOVE_MAX    0x00ffffffU
#define SYM_SCRIPT_TIMEOUT_MS  5000U
#define SYM_SCSI_ID            7U

typedef struct sym_script sym_script;
typedef struct sym_host sym_host;

struct sym_script{
	uint32_t words[SYM_SCRIPT_WORDS];
	uint8_t identify;
	uint8_t cdb[SCSI_MAX_CDB_SIZE];
	uint8_t status;
	uint8_t message;
};

struct sym_host{
	void*base;
	device*dma_dev;
	pci_dev*pdev;
	sym_script*script;
	dma_addr_t script_dma;
	mutex command_lock;
	bool online;
};

static inline uint32_t sym_cpu_to_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static inline uint16_t sym_cpu_to_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static inline uint16_t sym_le16_to_cpu(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static_assert(offsetof(sym_script,status)>offsetof(sym_script,cdb),"SCRIPTS payload layout mismatch");
static_assert(sizeof(sym_script)==SYM_SCRIPT_WORDS*4U+20U,"SCRIPTS workspace layout mismatch");

#endif
