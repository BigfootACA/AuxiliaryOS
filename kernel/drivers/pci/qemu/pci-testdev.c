/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* QEMU PCI test device support. */

#define TAG "qemu-pci-testdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/pci/pci.h>

#define PCI_TESTDEV_VENDOR_ID          0x1234U
#define PCI_TESTDEV_DEVICE_ID          0x11e9U

typedef struct qemu_pci_testdev{
	pci_dev*pdev;
}qemu_pci_testdev;

static int qemu_pci_testdev_probe(
	pci_dev*pdev,const struct pci_device_id*id
){
	qemu_pci_testdev*testdev;
	int r;
	(void)id;
	if(unlikely(!pdev))RET(EINVAL);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(!(testdev=zalloc(sizeof(*testdev)))){
		pci_disable_device(pdev);
		RET(ENOMEM);
	}
	testdev->pdev=pdev;
	pci_set_drvdata(pdev,testdev);
	log_info("%s: QEMU PCI test device bound",pdev->name);
	return 0;
fail:
	free(testdev);
	pci_disable_device(pdev);
	return r;
}

static int qemu_pci_testdev_quiesce(pci_dev*pdev){
	qemu_pci_testdev*testdev=pci_get_drvdata(pdev);
	if(!testdev)return 0;
	return 0;
}

static void qemu_pci_testdev_remove(pci_dev*pdev){
	qemu_pci_testdev*testdev=pci_get_drvdata(pdev);
	if(!testdev)return;
	(void)qemu_pci_testdev_quiesce(pdev);
	pci_set_drvdata(pdev,NULL);
	free(testdev);
	pci_disable_device(pdev);
}

static const struct pci_device_id qemu_pci_testdev_ids[]={
	{.vendor=PCI_TESTDEV_VENDOR_ID,.device=PCI_TESTDEV_DEVICE_ID,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static pci_driver qemu_pci_testdev_driver={
	.name="qemu-pci-testdev",
	.id_table=qemu_pci_testdev_ids,
	.probe=qemu_pci_testdev_probe,
	.quiesce=qemu_pci_testdev_quiesce,
	.remove=qemu_pci_testdev_remove,
};

REGISTER_PCI_DRIVER(qemu_pci_testdev_driver);
