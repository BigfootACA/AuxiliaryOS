/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO PCI transport policy tests
 */

#define TAG "virtio-pci-test"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/pci/pci.h>
#include<kernel/virtio/virtio.h>

#define VIRTIO_PCI_TRANSITIONAL_MIN 0x1000
#define VIRTIO_PCI_TRANSITIONAL_MAX 0x103f
#define VIRTIO_PCI_DEVICE_MIN 0x1040
#define VIRTIO_PCI_DEVICE_MAX 0x107f

static int virtio_test_pci_device_type(const pci_dev*pdev,uint32_t*type){
	if(unlikely(!pdev||!type))RET(EINVAL);
	if(
		pdev->device>=VIRTIO_PCI_TRANSITIONAL_MIN&&
		pdev->device<=VIRTIO_PCI_TRANSITIONAL_MAX
	)*type=pdev->subsystem_device;
	else if(
		pdev->device>=VIRTIO_PCI_DEVICE_MIN&&
		pdev->device<=VIRTIO_PCI_DEVICE_MAX
	)*type=pdev->device-VIRTIO_PCI_DEVICE_MIN;
	else RET(ENODEV);
	if(*type==VIRTIO_ID_NONE)RET(ENODEV);
	return 0;
}

int virtio_pci_transport_selftest(void){
	pci_dev pdev={0};
	uint32_t type=UINT32_MAX;
	int failed=0;
	#define check(_condition) do{ \
		if(!(_condition)){ \
			failed++; \
			log_error("FAIL: %s",#_condition); \
		} \
	}while(0)
	pdev.device=VIRTIO_PCI_TRANSITIONAL_MIN;
	pdev.subsystem_device=1;
	check(virtio_test_pci_device_type(&pdev,&type)==0&&type==1);
	pdev.device=VIRTIO_PCI_TRANSITIONAL_MAX;
	pdev.subsystem_device=2;
	type=UINT32_MAX;
	check(virtio_test_pci_device_type(&pdev,&type)==0&&type==2);
	pdev.device=VIRTIO_PCI_DEVICE_MIN+2;
	pdev.subsystem_device=9;
	type=UINT32_MAX;
	check(virtio_test_pci_device_type(&pdev,&type)==0&&type==2);
	pdev.device=VIRTIO_PCI_TRANSITIONAL_MIN;
	pdev.subsystem_device=VIRTIO_ID_NONE;
	check(virtio_test_pci_device_type(&pdev,&type)==ENODEV);
	pdev.device=VIRTIO_PCI_TRANSITIONAL_MIN-1;
	check(virtio_test_pci_device_type(&pdev,&type)==ENODEV);
	pdev.device=VIRTIO_PCI_DEVICE_MAX+1;
	check(virtio_test_pci_device_type(&pdev,&type)==ENODEV);
	if(failed)log_error("VirtIO PCI self-test: %d failures",failed);
	else log_info("VirtIO PCI self-test: all checks passed");
	#undef check
	return failed?EIO:0;
}
