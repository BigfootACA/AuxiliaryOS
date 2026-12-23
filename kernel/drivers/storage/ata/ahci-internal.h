/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_ATA_AHCI_INTERNAL_H
#define _KERNEL_DRIVERS_ATA_AHCI_INTERNAL_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/soc/dma.h>
#include<kernel/pci/pci.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/sync.h>

#define AHCI_MAX_PORTS 32
#define AHCI_MAX_SLOTS 32
#define AHCI_BOUNCE_SIZE (128U*1024U)

#define AHCI_CAP  0x00
#define AHCI_GHC  0x04
#define AHCI_IS   0x08
#define AHCI_PI   0x0c
#define AHCI_CAP2 0x24
#define AHCI_BOHC 0x28
#define AHCI_PORT_BASE 0x100
#define AHCI_PORT_SIZE 0x80

#define AHCI_GHC_HR BIT(0)
#define AHCI_GHC_IE BIT(1)
#define AHCI_GHC_AE BIT(31)
#define AHCI_CAP_SSS BIT(27)
#define AHCI_CAP_S64A BIT(31)
#define AHCI_CAP2_BOH BIT(0)
#define AHCI_BOHC_BOS BIT(0)
#define AHCI_BOHC_OOS BIT(1)
#define AHCI_BOHC_BB BIT(4)

#define AHCI_P_CLB  0x00
#define AHCI_P_CLBU 0x04
#define AHCI_P_FB   0x08
#define AHCI_P_FBU  0x0c
#define AHCI_P_IS   0x10
#define AHCI_P_IE   0x14
#define AHCI_P_CMD  0x18
#define AHCI_P_TFD  0x20
#define AHCI_P_SIG  0x24
#define AHCI_P_SSTS 0x28
#define AHCI_P_SCTL 0x2c
#define AHCI_P_SERR 0x30
#define AHCI_P_SACT 0x34
#define AHCI_P_CI   0x38

#define AHCI_P_CMD_ST BIT(0)
#define AHCI_P_CMD_SUD BIT(1)
#define AHCI_P_CMD_POD BIT(2)
#define AHCI_P_CMD_FRE BIT(4)
#define AHCI_P_CMD_FR BIT(14)
#define AHCI_P_CMD_CR BIT(15)
#define AHCI_P_CMD_ICC_MASK (0xfU<<28)
#define AHCI_P_CMD_ICC_ACTIVE (1U<<28)
#define AHCI_P_SCTL_DET_MASK 0xfU
#define AHCI_P_SCTL_DET_INIT 1U
#define AHCI_P_IS_OFS BIT(24)
#define AHCI_P_IS_DHRS BIT(0)
#define AHCI_P_IS_PSS BIT(1)
#define AHCI_P_IS_DSS BIT(2)
#define AHCI_P_IS_SDBS BIT(3)
#define AHCI_P_IS_INFS BIT(26)
#define AHCI_P_IS_IFS BIT(27)
#define AHCI_P_IS_HBDS BIT(28)
#define AHCI_P_IS_HBFS BIT(29)
#define AHCI_P_IS_TFES BIT(30)
#define AHCI_P_IS_ERROR_MASK (AHCI_P_IS_OFS|AHCI_P_IS_INFS|AHCI_P_IS_IFS|\
	AHCI_P_IS_HBDS|AHCI_P_IS_HBFS|AHCI_P_IS_TFES)
#define AHCI_P_IS_IRQ_MASK (AHCI_P_IS_DHRS|AHCI_P_IS_PSS|AHCI_P_IS_DSS|\
	AHCI_P_IS_SDBS|AHCI_P_IS_ERROR_MASK)
#define AHCI_TFD_ERR BIT(0)
#define AHCI_TFD_DRQ BIT(3)
#define AHCI_TFD_DF BIT(5)
#define AHCI_TFD_BSY BIT(7)
#define AHCI_SIG_ATA 0x00000101

#define ATA_CMD_IDENTIFY 0xec
#define ATA_CMD_READ_DMA 0xc8
#define ATA_CMD_WRITE_DMA 0xca
#define ATA_CMD_READ_DMA_EXT 0x25
#define ATA_CMD_WRITE_DMA_EXT 0x35
#define ATA_CMD_FLUSH 0xe7
#define ATA_CMD_FLUSH_EXT 0xea
#define ATA_LBA48_MAX 0xffffffffffffULL

typedef struct ahci_command_header{
	uint16_t flags;
	uint16_t prdt_length;
	uint32_t transferred;
	uint32_t table_low;
	uint32_t table_high;
	uint32_t reserved[4];
}cdecl_attr_packed ahci_command_header;

typedef struct ahci_prdt{
	uint32_t data_low;
	uint32_t data_high;
	uint32_t reserved;
	uint32_t bytes;
}cdecl_attr_packed ahci_prdt;

typedef struct ahci_command_table{
	uint8_t fis[64];
	uint8_t atapi[16];
	uint8_t reserved[48];
	ahci_prdt prdt;
}cdecl_attr_packed ahci_command_table;

typedef struct ahci_port_dma{
	ahci_command_header headers[AHCI_MAX_SLOTS];
	uint8_t received_fis[256];
	ahci_command_table table;
}cdecl_attr_packed ahci_port_dma;
static_assert(sizeof(ahci_command_header)==32,"AHCI command header size mismatch");
static_assert(offsetof(ahci_port_dma,received_fis)==1024,"AHCI FIS offset mismatch");
static_assert(offsetof(ahci_port_dma,table)==1280,"AHCI command table offset mismatch");

typedef struct ahci_hba ahci_hba;
typedef struct ahci_port ahci_port;
typedef struct ahci_port{
	ahci_hba*hba;
	unsigned number;
	uint8_t*regs;
	ahci_port_dma*dma;
	dma_addr_t dma_address;
	uint8_t*bounce;
	dma_addr_t bounce_address;
	uint64_t sectors;
	uint32_t sector_size;
	bool implemented;
	bool online;
	bool lba48;
	bool flush;
	bool flush_ext;
	bool event_initialized;
	completion command_event;
	uint32_t irq_status;
	char model[41];
	char revision[9];
	char serial[21];
#ifdef CONFIG_FULL_SELFTEST
	void(*test_before_wait)(ahci_port*port);
	unsigned test_timeout_ms;
#endif
}ahci_port;

struct ahci_hba{
	pci_dev*pdev;
	struct device*dma_dev;
	uint8_t*mmio;
	uint64_t mmio_size;
	uint32_t capabilities;
	uint32_t ports_implemented;
	unsigned slots;
	unsigned irq;
	bool supports_64bit;
	bool vectors_allocated;
	bool irq_registered;
	bool polling;
	scsi_host*host;
	ahci_port ports[AHCI_MAX_PORTS];
#ifdef CONFIG_FULL_SELFTEST
	void(*test_write)(ahci_hba*hba,ahci_port*port,unsigned reg,uint32_t value);
#endif
};

extern struct device*ahci_port_dma_device(const ahci_port*port);
extern int ahci_port_init(ahci_port*port);
extern bool ahci_hba_irq(unsigned irq,void*arg);
extern int ahci_port_quiesce(ahci_port*port);
extern int ahci_hba_quiesce(ahci_hba*hba);
extern int ahci_port_destroy(ahci_port*port);
extern int ahci_issue(
	ahci_port*port,uint8_t command,uint64_t lba,
	uint16_t count,bool write,void*data,size_t length
);
extern void ahci_build_fis(
	uint8_t*fis,uint8_t command,uint64_t lba,uint16_t count,bool lba48
);
extern int ahci_parse_identify(ahci_port*port,const uint16_t*identify);
extern uint8_t ahci_flush_command(const ahci_port*port);
extern int ahci_scsi_queue(scsi_command*command);

#endif
