/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_HCI_VHCI_H
#define _KERNEL_BLUETOOTH_HCI_VHCI_H
#include<kernel/bluetooth/hci_core.h>

struct hci_vhci_ops{
	int(*setup)(struct hci_dev*hdev,void*data);
	/* ENOSYS delegates a command to the default scripted controller. */
	int(*send)(struct hci_dev*hdev,const struct sk_buff*skb,void*data);
	int(*close)(struct hci_dev*hdev,void*data);
};

extern struct hci_dev*hci_vhci_create(const struct hci_vhci_ops*ops,void*data);
extern int hci_vhci_destroy(struct hci_dev*hdev);
extern int hci_vhci_recv(struct hci_dev*hdev,uint8_t type,const void*data,unsigned len);
extern int hci_vhci_event(struct hci_dev*hdev,uint8_t event,const void*data,unsigned len);
extern int hci_vhci_cmd_complete(struct hci_dev*hdev,uint16_t opcode,unsigned ncmd,const void*data,unsigned len);
#endif
