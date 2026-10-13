/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/pci/pci.h>
#include"vmxnet3.h"

const struct pci_device_id vmxnet3_pci_ids[]={
	{
		.vendor=VMXNET3_VENDOR_ID,
		.device=VMXNET3_DEVICE_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
	},
	{},
};

static pci_driver vmxnet3_driver={
	.name="vmxnet3",
	.id_table=vmxnet3_pci_ids,
	.probe=vmxnet3_probe,
	.quiesce=vmxnet3_pci_quiesce,
	.remove=vmxnet3_remove,
};

REGISTER_PCI_DRIVER(vmxnet3_driver);
