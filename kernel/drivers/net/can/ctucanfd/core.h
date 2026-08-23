/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_NET_CAN_CTUCANFD_CORE_H
#define _KERNEL_DRIVERS_NET_CAN_CTUCANFD_CORE_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>

#define CTU_DEVICE_ID 0x00
#define CTU_MODE 0x04
#define CTU_STATUS 0x08
#define CTU_COMMAND 0x0c
#define CTU_INT_STAT 0x10
#define CTU_INT_ENA_SET 0x14
#define CTU_INT_ENA_CLR 0x18
#define CTU_INT_MASK_CLR 0x20
#define CTU_BTR 0x24
#define CTU_BTR_FD 0x28
#define CTU_EWL 0x2c
#define CTU_REC 0x30
#define CTU_RX_STATUS 0x68
#define CTU_RX_DATA 0x6c
#define CTU_TX_STATUS 0x70
#define CTU_TX_COMMAND 0x74
#define CTU_TX_PRIORITY 0x78
#define CTU_ERR_CAPT 0x7c

#define CTU_MODE_RST BIT(0)
#define CTU_MODE_FDE BIT(4)
#define CTU_MODE_ENA BIT(22)
#define CTU_STATUS_RXNE BIT(0)
#define CTU_STATUS_TXNF BIT(2)
#define CTU_INT_RXI BIT(0)
#define CTU_INT_EWLI BIT(2)
#define CTU_INT_DOI BIT(3)
#define CTU_INT_FCSI BIT(4)
#define CTU_INT_ALI BIT(5)
#define CTU_INT_BEI BIT(6)
#define CTU_INT_RBNEI BIT(10)
#define CTU_INT_TXBHCI BIT(11)
#define CTU_COMMAND_RRB BIT(2)
#define CTU_COMMAND_CDO BIT(3)
#define CTU_EWL_LIMIT_MASK 0xffU
#define CTU_EWL_ACTIVE BIT(16)
#define CTU_EWL_PASSIVE BIT(17)
#define CTU_EWL_BUS_OFF BIT(18)
#define CTU_REC_RX_MASK 0x1ffU
#define CTU_REC_TX_MASK 0x1ffU
#define CTU_REC_TX_SHIFT 16U
#define CTU_ERR_CAPT_ALC_SHIFT 16U
#define CTU_ERR_CAPT_ALC_MASK 0x1fU
#define CTU_TX_CMD_EMPTY 0x01U
#define CTU_TX_CMD_READY 0x02U
#define CTU_TX_BUFFER_COUNT 4U
#define CTU_TX_STATUS_OK 0x04U
#define CTU_TX_STATUS_ERROR 0x06U
#define CTU_TX_STATUS_ABORTED 0x07U
#define CTU_TX_STATUS_EMPTY 0x08U

typedef struct ctucan_priv ctucan_priv;
struct ctucan_priv{
	spinlock lock;
	net_device*netdev;
	pci_dev*pdev;
	uint8_t*io;
	unsigned irq;
	unsigned irq_mode;
	unsigned tx_head;
	unsigned tx_pending;
	bool running;
	bool irq_registered;
	bool removing;
	bool bus_off;
};

extern const net_device_ops ctucan_netdev_ops;
extern int ctucan_attach(
	net_device*dev,pci_dev*pdev,void*io,unsigned irq,unsigned irq_mode
);
extern bool ctucan_interrupt(unsigned irq,void*arg);

#endif
