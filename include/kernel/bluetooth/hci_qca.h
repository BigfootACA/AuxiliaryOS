/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_HCI_QCA_H
#define _KERNEL_BLUETOOTH_HCI_QCA_H
#include<kernel/bluetooth/hci_uart.h>
#include<kernel/bluetooth/qca.h>
#include<kernel/power/pwrseq.h>

extern struct hci_dev*qca_serdev_register(struct serdev_device*serdev,struct pwrseq_desc*power,
	enum qca_btsoc_type type,unsigned speed,const char*nvm,const char*patch,
	const uint8_t*overrides,size_t overrides_size);
extern int qca_serdev_unregister(struct hci_dev*hdev);
extern bool qca_serdev_has_controller(device*host);
#endif
