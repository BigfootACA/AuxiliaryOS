/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_HCI_QCA_H
#define _KERNEL_BLUETOOTH_HCI_QCA_H
#include<kernel/bluetooth/hci_uart.h>
#include<kernel/bluetooth/qca.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/pwrseq.h>
#include<kernel/power/regulator.h>

#define QCA_MAX_SUPPLIES 9U

struct qca_power_resources{
	struct pwrseq_desc*power;
	regulator*supplies[QCA_MAX_SUPPLIES];
	unsigned supply_count;
	gpio_desc*enable;
	gpio_desc*swctrl;
	/* The caller owns handles while true; registration transfers them. */
	bool owned;
};

extern struct hci_dev*qca_serdev_register(struct serdev_device*serdev,struct pwrseq_desc*power,
	enum qca_btsoc_type type,unsigned speed,const char*nvm,const char*patch,
	const uint8_t*overrides,size_t overrides_size,
	struct qca_power_resources*resources);
extern int qca_serdev_unregister(struct hci_dev*hdev);
extern bool qca_serdev_has_controller(device*host);
extern int qca_type_from_compatible(const char*compatible);
extern int qca_validate_direct_resources(device*dev,enum qca_btsoc_type type);
extern int qca_get_direct_resources(device*dev,enum qca_btsoc_type type,
	struct qca_power_resources*r);
extern void qca_put_direct_resources(struct qca_power_resources*r);
extern void qca_serdev_test_fail_registration(bool fail);
#endif
