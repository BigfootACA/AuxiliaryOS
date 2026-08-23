/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_NET_CAN_SJA1000_CORE_H
#define _KERNEL_DRIVERS_NET_CAN_SJA1000_CORE_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>

#define SJA1000_MOD 0x00
#define SJA1000_CMR 0x01
#define SJA1000_SR 0x02
#define SJA1000_IR 0x03
#define SJA1000_IER 0x04
#define SJA1000_BTR0 0x06
#define SJA1000_BTR1 0x07
#define SJA1000_OCR 0x08
#define SJA1000_ALC 0x0b
#define SJA1000_ECC 0x0c
#define SJA1000_RXERR 0x0e
#define SJA1000_TXERR 0x0f
#define SJA1000_ACCC0 0x10
#define SJA1000_ACCC1 0x11
#define SJA1000_ACCC2 0x12
#define SJA1000_ACCC3 0x13
#define SJA1000_ACCM0 0x14
#define SJA1000_ACCM1 0x15
#define SJA1000_ACCM2 0x16
#define SJA1000_ACCM3 0x17
#define SJA1000_CDR 0x1f
#define SJA1000_FI 0x10
#define SJA1000_SFF_BUF 0x13
#define SJA1000_EFF_BUF 0x15
#define SJA1000_FI_FF 0x80
#define SJA1000_FI_RTR 0x40
#define SJA1000_MOD_RM 0x01
#define SJA1000_CMD_RRB 0x04
#define SJA1000_CMD_TR 0x01
#define SJA1000_IRQ_BEI 0x80
#define SJA1000_IRQ_ALI 0x40
#define SJA1000_IRQ_EPI 0x20
#define SJA1000_IRQ_TI 0x02
#define SJA1000_IRQ_EI 0x04
#define SJA1000_IRQ_RI 0x01
#define SJA1000_SR_BS 0x80
#define SJA1000_SR_TBS 0x04
#define SJA1000_SR_RBS 0x01
#define SJA1000_ECC_SEG 0x1f
#define SJA1000_ECC_DIR 0x20
#define SJA1000_ECC_BIT 0x00
#define SJA1000_ECC_FORM 0x40
#define SJA1000_ECC_STUFF 0x80
#define SJA1000_ECC_MASK 0xc0

typedef struct sja1000_priv sja1000_priv;
typedef void(*sja1000_irq_gate)(sja1000_priv*priv,bool enable);

struct sja1000_priv{
	spinlock lock;
	net_device*netdev;
	pci_dev*pdev;
	uint8_t*io;
	unsigned stride;
	unsigned irq;
	unsigned irq_mode;
	void*irq_gate_data;
	sja1000_irq_gate irq_gate;
	bool running;
	bool irq_registered;
	bool removing;
	bool bus_off;
};

extern const net_device_ops sja1000_netdev_ops;
extern int sja1000_attach(
	net_device*dev,pci_dev*pdev,void*io,unsigned stride,unsigned irq,
	unsigned irq_mode,sja1000_irq_gate irq_gate
);
extern bool sja1000_interrupt(unsigned irq,void*arg);

#endif
