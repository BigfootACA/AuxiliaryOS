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
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>

#define PCI_TESTDEV_VENDOR_ID          0x1b36U
#define PCI_TESTDEV_DEVICE_ID          0x0005U
#define PCI_TESTDEV_BAR_MMIO           0U
#define PCI_TESTDEV_BAR_PORTIO         1U
#define PCI_TESTDEV_MMIO_SIZE          4096U
#define PCI_TESTDEV_PORTIO_SIZE        256U
#define PCI_TESTDEV_MMIO_OFFSET        2048U
#define PCI_TESTDEV_PORTIO_OFFSET      128U
#define PCI_TESTDEV_TESTS_PER_BAR      3U
#define PCI_TESTDEV_HEADER_SIZE        16U
#define PCI_TESTDEV_NAME_MAX           32U
#define PCI_TESTDEV_TEST_INVALID       0xffU
#define PCI_TESTDEV_TEST_NO_EVENTFD    0U
#define PCI_TESTDEV_TEST_WILDCARD      1U
#define PCI_TESTDEV_TEST_DATAMATCH     2U
#define PCI_TESTDEV_DATA_MATCH         0xfaU
#define PCI_TESTDEV_DATA_NOMATCH       0xceU

#define PCI_TESTDEV_HDR_TEST           0U
#define PCI_TESTDEV_HDR_WIDTH          1U
#define PCI_TESTDEV_HDR_OFFSET         4U
#define PCI_TESTDEV_HDR_DATA           8U
#define PCI_TESTDEV_HDR_COUNT          12U
#define PCI_TESTDEV_HDR_NAME           16U

typedef struct qemu_pci_testdev{
	pci_dev*pdev;
	uint8_t*bar[2];
	unsigned tests;
	unsigned accelerated;
}qemu_pci_testdev;

static const char*const qemu_pci_testdev_names[2][PCI_TESTDEV_TESTS_PER_BAR]={
	{"mmio-no-eventfd","mmio-wildcard-eventfd","mmio-datamatch-eventfd"},
	{"portio-no-eventfd","portio-wildcard-eventfd","portio-datamatch-eventfd"},
};

static uint32_t qemu_pci_testdev_read32(uint8_t*bar,size_t offset){
	return (uint32_t)mmio_read8(bar+offset)|
		((uint32_t)mmio_read8(bar+offset+1U)<<8)|
		((uint32_t)mmio_read8(bar+offset+2U)<<16)|
		((uint32_t)mmio_read8(bar+offset+3U)<<24);
}

static int qemu_pci_testdev_read_name(uint8_t*bar,char*name,size_t length){
	size_t index;
	if(unlikely(!bar||!name||length<2U))RET(EINVAL);
	for(index=0;index+1U<length;index++){
		name[index]=(char)mmio_read8(bar+PCI_TESTDEV_HDR_NAME+index);
		if(!name[index])return 0;
	}
	name[index]=0;
	RET(ENAMETOOLONG);
}

static int qemu_pci_testdev_run_one(qemu_pci_testdev*device,unsigned type,unsigned selector){
	uint8_t*bar=device->bar[type];
	uint8_t expected_data=selector==PCI_TESTDEV_TEST_WILDCARD?PCI_TESTDEV_DATA_NOMATCH:PCI_TESTDEV_DATA_MATCH;
	uint8_t expected_test=(uint8_t)(type*PCI_TESTDEV_TESTS_PER_BAR+selector);
	uint32_t expected_offset=(type==PCI_TESTDEV_BAR_MMIO?PCI_TESTDEV_MMIO_OFFSET:PCI_TESTDEV_PORTIO_OFFSET)+expected_test;
	uint32_t count,offset;
	char name[PCI_TESTDEV_NAME_MAX];
	int r;
	mmio_write8(bar+PCI_TESTDEV_HDR_TEST,(uint8_t)selector);
	offset=qemu_pci_testdev_read32(bar,PCI_TESTDEV_HDR_OFFSET);
	count=qemu_pci_testdev_read32(bar,PCI_TESTDEV_HDR_COUNT);
	if(
		mmio_read8(bar+PCI_TESTDEV_HDR_TEST)!=expected_test||
		mmio_read8(bar+PCI_TESTDEV_HDR_WIDTH)!=1U||
		mmio_read8(bar+PCI_TESTDEV_HDR_DATA)!=expected_data||
		offset!=expected_offset||count!=0
	)RET(EPROTO);
	if((r=qemu_pci_testdev_read_name(bar,name,sizeof(name)))!=0)return r;
	if(strcmp(name,qemu_pci_testdev_names[type][selector])!=0)RET(EPROTO);
	if(selector==PCI_TESTDEV_TEST_DATAMATCH){
		mmio_write8(bar+offset,(uint8_t)~expected_data);
		if(qemu_pci_testdev_read32(bar,PCI_TESTDEV_HDR_COUNT)!=0)RET(EPROTO);
	}
	mmio_write8(bar+offset,expected_data);
	count=qemu_pci_testdev_read32(bar,PCI_TESTDEV_HDR_COUNT);
	if(selector==PCI_TESTDEV_TEST_NO_EVENTFD){
		if(count!=1U)RET(EIO);
	}else{
		if(count>1U)RET(EIO);
		if(count==0)device->accelerated++;
	}
	device->tests++;
	return 0;
}

static int qemu_pci_testdev_run(qemu_pci_testdev*device){
	int r=0;
	for(unsigned type=0;type<ARRAY_SIZE(device->bar);type++){
		for(unsigned selector=0;selector<PCI_TESTDEV_TESTS_PER_BAR;selector++)
			if((r=qemu_pci_testdev_run_one(device,type,selector))!=0)goto done;
	}
	done:
	for(unsigned type=0;type<ARRAY_SIZE(device->bar);type++)
		mmio_write8(device->bar[type]+PCI_TESTDEV_HDR_TEST,PCI_TESTDEV_TEST_INVALID);
	return r;
}

static int qemu_pci_testdev_probe(
	pci_dev*pdev,const struct pci_device_id*id
){
	qemu_pci_testdev*testdev;
	int r;
	(void)id;
	if(unlikely(!pdev))RET(EINVAL);
	if(
		!(pdev->resource[PCI_TESTDEV_BAR_MMIO].flags&PCI_RESOURCE_MEM)||
		pci_resource_len(pdev,PCI_TESTDEV_BAR_MMIO)<PCI_TESTDEV_MMIO_SIZE||
		!(pdev->resource[PCI_TESTDEV_BAR_PORTIO].flags&PCI_RESOURCE_IO)||
		pci_resource_len(pdev,PCI_TESTDEV_BAR_PORTIO)<PCI_TESTDEV_PORTIO_SIZE
	)RET(ENODEV);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(!(testdev=zalloc(sizeof(*testdev)))){
		pci_disable_device(pdev);
		RET(ENOMEM);
	}
	testdev->pdev=pdev;
	testdev->bar[PCI_TESTDEV_BAR_MMIO]=pci_iomap(pdev,PCI_TESTDEV_BAR_MMIO);
	testdev->bar[PCI_TESTDEV_BAR_PORTIO]=pci_iomap(pdev,PCI_TESTDEV_BAR_PORTIO);
	if(!testdev->bar[PCI_TESTDEV_BAR_MMIO]||!testdev->bar[PCI_TESTDEV_BAR_PORTIO]){
		r=EFAULT;
		goto fail;
	}
	if((r=qemu_pci_testdev_run(testdev))!=0)goto fail;
	pci_set_drvdata(pdev,testdev);
	log_info(
		"%s: QEMU PCI test device passed %u tests (%u eventfd accelerated)",
		pdev->name,testdev->tests,testdev->accelerated
	);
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
