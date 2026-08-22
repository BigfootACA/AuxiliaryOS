/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_ATA_IDE_PIO_H
#define _KERNEL_DRIVERS_ATA_IDE_PIO_H
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/pci/pci.h>
#include<kernel/storage/scsi.h>

#define IDE_CHANNEL_COUNT 2U
#define IDE_DRIVE_COUNT 2U
#define IDE_PRIMARY_COMMAND_BAR 0U
#define IDE_PRIMARY_CONTROL_BAR 1U
#define IDE_SECONDARY_COMMAND_BAR 2U
#define IDE_SECONDARY_CONTROL_BAR 3U

#define IDE_REG_DATA 0U
#define IDE_REG_ERROR 1U
#define IDE_REG_FEATURES 1U
#define IDE_REG_SECTOR_COUNT 2U
#define IDE_REG_LBA_LOW 3U
#define IDE_REG_LBA_MID 4U
#define IDE_REG_LBA_HIGH 5U
#define IDE_REG_DEVICE 6U
#define IDE_REG_STATUS 7U
#define IDE_REG_COMMAND 7U
#define IDE_REG_ALT_STATUS 0U
#define IDE_REG_CONTROL 0U

#define IDE_STATUS_ERR BIT(0)
#define IDE_STATUS_DRQ BIT(3)
#define IDE_STATUS_DF BIT(5)
#define IDE_STATUS_DRDY BIT(6)
#define IDE_STATUS_BSY BIT(7)

#define IDE_CMD_IDENTIFY 0xecU
#define IDE_CMD_IDENTIFY_PACKET 0xa1U
#define IDE_CMD_PACKET 0xa0U
#define IDE_CMD_READ_PIO 0x20U
#define IDE_CMD_READ_PIO_EXT 0x24U
#define IDE_CMD_WRITE_PIO 0x30U
#define IDE_CMD_WRITE_PIO_EXT 0x34U
#define IDE_CMD_FLUSH 0xe7U
#define IDE_CMD_FLUSH_EXT 0xeaU

#define IDE_ATA_LBA48_MAX 0xffffffffffffULL

typedef struct ide_pio_channel ide_pio_channel;
typedef struct ide_pio_disk ide_pio_disk;
typedef struct ide_pio_controller ide_pio_controller;

struct ide_pio_channel{
	uint8_t*command;
	uint8_t*control;
	bool available;
};

struct ide_pio_disk{
	ide_pio_controller*controller;
	unsigned channel;
	unsigned drive;
	bool online;
	bool lba48;
	bool flush;
	bool flush_ext;
	bool removable;
	bool atapi;
	unsigned packet_size;
	uint64_t sectors;
	uint32_t sector_size;
	char model[41];
	char revision[9];
	char serial[21];
};

struct ide_pio_controller{
	pci_dev*pdev;
	scsi_host*host;
	ide_pio_channel channels[IDE_CHANNEL_COUNT];
	ide_pio_disk disks[IDE_CHANNEL_COUNT*IDE_DRIVE_COUNT];
};

#endif
