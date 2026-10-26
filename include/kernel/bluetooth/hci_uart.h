/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_HCI_UART_H
#define _KERNEL_BLUETOOTH_HCI_UART_H
#include<kernel/bluetooth/hci_core.h>
#include<kernel/tty/serdev.h>

struct h4_recv_pkt{
	uint8_t type,hlen,loff,lsize;
	unsigned maxlen;
	int(*recv)(struct hci_dev*hdev,struct sk_buff*skb);
};

struct h4_recv{
	const struct h4_recv_pkt*pkt;
	struct sk_buff*skb;
	uint8_t header[4];
	unsigned have,need;
	int(*unknown)(struct hci_dev*hdev,uint8_t type);
};

struct hci_uart{
	struct hci_dev*hdev;
	struct serdev_device*serdev;
	struct h4_recv rx;
	unsigned init_speed,oper_speed;
	void*priv;
};

extern int h4_recv_buf(struct hci_dev*hdev,struct h4_recv*state,const uint8_t*data,size_t count,
	const struct h4_recv_pkt*packets,unsigned num_packets);
extern void h4_recv_reset(struct h4_recv*state);
#endif
