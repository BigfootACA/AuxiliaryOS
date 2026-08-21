/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* QEMU Educational PCI device support. */

#define TAG "qemu-edu"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>

#define EDU_VENDOR_ID                 0x1234U
#define EDU_DEVICE_ID                 0x11e8U
#define EDU_BAR                       0U
#define EDU_REGISTER_SIZE             0xa0U
#define EDU_REG_IDENT                 0x00U
#define EDU_REG_FACTORIAL             0x08U
#define EDU_REG_STATUS                0x20U
#define EDU_REG_IRQ_STATUS            0x24U
#define EDU_REG_IRQ_RAISE             0x60U
#define EDU_REG_IRQ_ACK               0x64U
#define EDU_REG_DMA_SOURCE            0x80U
#define EDU_REG_DMA_DEST              0x88U
#define EDU_REG_DMA_COUNT             0x90U
#define EDU_REG_DMA_CMD               0x98U
#define EDU_STATUS_FACTORIAL          BIT(0)
#define EDU_IRQ_FACTORIAL              BIT(0)
#define EDU_IRQ_DMA                    BIT(8)

typedef struct qemu_edu{
	pci_dev*pdev;
	uint8_t*mmio;
	uint64_t mmio_size;
	unsigned irq;
	bool vectors_allocated;
	bool irq_registered;
}qemu_edu;

static bool qemu_edu_irq(unsigned irq,void*argument){
	qemu_edu*edu=argument;
	uint32_t status;
	(void)irq;
	if(unlikely(!edu||!edu->mmio))return false;
	status=mmio_read32(edu->mmio+EDU_REG_IRQ_STATUS);
	if(!status)return false;
	/* Acknowledge the complete pending value, including bits introduced by
	 * newer EDU revisions, so an unrecognised bit cannot retrigger forever. */
	mmio_write32(edu->mmio+EDU_REG_IRQ_ACK,status);
	return true;
}

static int qemu_edu_probe(pci_dev*pdev,const struct pci_device_id*id){
	qemu_edu*edu;
	uint32_t ident;
	int count,r;
	(void)id;
	if(unlikely(!pdev||pdev->resource[EDU_BAR].size<EDU_REGISTER_SIZE))RET(ENODEV);
	if(!(pdev->resource[EDU_BAR].flags&PCI_RESOURCE_MEM))RET(ENODEV);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(!(edu=zalloc(sizeof(*edu)))){
		pci_disable_device(pdev);
		RET(ENOMEM);
	}
	edu->pdev=pdev,edu->mmio_size=pci_resource_len(pdev,EDU_BAR);
	if(!(edu->mmio=pci_iomap(pdev,EDU_BAR))){
		r=EFAULT;
		goto fail_free;
	}
	ident=mmio_read32(edu->mmio+EDU_REG_IDENT);
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count==1){
		r=pci_irq_vector(pdev,0);
		if(r<0){
			r=-r;
			pci_free_irq_vectors(pdev);
			goto fail_free;
		}
		edu->irq=(unsigned)r;
		if((r=irq_register(edu->irq,qemu_edu_irq,edu,"qemu-edu"))!=0){
			pci_free_irq_vectors(pdev);
			goto fail_free;
		}
		edu->vectors_allocated=true,edu->irq_registered=true;
		irq_enable(edu->irq);
	}else if(count<0)log_debug("%s: IRQ unavailable, using register polling",pdev->name);
	pci_set_drvdata(pdev,edu);
	log_info(
		"%s: QEMU EDU at BAR%u=%p size 0x%llx ident 0x%08x%s",
		pdev->name,EDU_BAR,edu->mmio,(unsigned long long)edu->mmio_size,
		ident,edu->irq_registered?" with IRQ":""
	);
	return 0;
fail_free:
	free(edu);
	pci_disable_device(pdev);
	return r;
}

static int qemu_edu_quiesce(pci_dev*pdev){
	qemu_edu*edu=pci_get_drvdata(pdev);
	if(!edu)return 0;
	if(edu->irq_registered){
		irq_disable(edu->irq);
		if(irq_unregister_handler(edu->irq,qemu_edu_irq,edu)!=0)return EBUSY;
		edu->irq_registered=false;
	}
	return 0;
}

static void qemu_edu_remove(pci_dev*pdev){
	qemu_edu*edu=pci_get_drvdata(pdev);
	int r;
	if(!edu)return;
	if((r=qemu_edu_quiesce(pdev))!=0){
		log_warn("%s: IRQ removal failed, retaining device: %s",pdev->name,strerror(r));
		return;
	}
	if(edu->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_set_drvdata(pdev,NULL);
	free(edu);
	pci_disable_device(pdev);
}

static const struct pci_device_id qemu_edu_ids[]={
	{.vendor=EDU_VENDOR_ID,.device=EDU_DEVICE_ID,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static pci_driver qemu_edu_driver={
	.name="qemu-edu",
	.id_table=qemu_edu_ids,
	.probe=qemu_edu_probe,
	.quiesce=qemu_edu_quiesce,
	.remove=qemu_edu_remove,
};

REGISTER_PCI_DRIVER(qemu_edu_driver);
