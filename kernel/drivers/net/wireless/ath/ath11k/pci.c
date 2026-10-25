/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include"core.h"

typedef struct ath11k_pci{
	pci_dev*pdev;
	const ath11k_hw_params*hw;
	mhi_controller mhi;
	void*bar;
	int irq;
	bool msi;
}ath11k_pci;

static int ath11k_read(mhi_controller*c,uint32_t off,uint32_t*value){
	ath11k_pci*ar=c->priv;
	if(!ar->bar||off>c->reg_len-4)return ERANGE;
	*value=mmio_read32((uint8_t*)ar->bar+off);
	return 0;
}

static int ath11k_write(mhi_controller*c,uint32_t off,uint32_t value){
	ath11k_pci*ar=c->priv;
	if(!ar->bar||off>c->reg_len-4)return ERANGE;
	mmio_write32((uint8_t*)ar->bar+off,value);
	return 0;
}

static int ath11k_reset(mhi_controller*c){
	ath11k_pci*ar=c->priv;
	if(!ar->bar)return ENODEV;
	mmio_write32((uint8_t*)ar->bar+0x38,2);
	return 0;
}

static const struct pci_device_id ath11k_ids[]={
	{.vendor=0x17cb,.device=0x1101,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=0x17cb,.device=0x1103,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static int ath11k_probe(pci_dev*pdev,const struct pci_device_id*id){
	ath11k_pci*ar;
	int count,r;
	(void)id;
	if(!pdev||!(ar=zalloc(sizeof(*ar))))return ENOMEM;
	ar->pdev=pdev;
	ar->hw=ath11k_hw_lookup(pdev->vendor,pdev->device);
	if(!ar->hw){r=ENODEV;goto fail_free;}
	if((r=pci_enable_device(pdev)))goto fail_free;
	pci_set_master(pdev);
	if(pci_resource_len(pdev,0)<0xb0||(ar->bar=pci_iomap(pdev,0))==NULL){r=ENODEV;goto fail_disable;}
	count=pci_alloc_irq_vectors(pdev,1,3,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count<1){r=count<0?-count:ENOSPC;goto fail_disable;}
	ar->msi=count>0&&pdev->irq_mode!=PCI_IRQ_LEGACY;
	ar->irq=pci_irq_vector(pdev,0);
	ar->mhi=(mhi_controller){
		.cntrl_dev=pci_dma_device(pdev),.reg_len=pci_resource_len(pdev,0),
		.iova_start=0,.iova_stop=UINT64_MAX,.fw_image="amss.bin",
		.firmware_directory=ar->hw->firmware_directory,.timeout_ms=10000,
		.sbl_size=512*1024,.seg_len=512*1024,.read_reg=ath11k_read,
		.write_reg=ath11k_write,.reset=ath11k_reset,.priv=ar,
	};
	if((r=mhi_register_controller(&ar->mhi,ar->hw->mhi_config)))goto fail_vectors;
	pci_set_drvdata(pdev,ar);
	log_info("%s: %s MHI controller ready on vector %d",pdev->name,ar->hw->name,ar->irq);
	return 0;
fail_vectors:
	pci_free_irq_vectors(pdev);
fail_disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail_free:
	free(ar);
	return r;
}

static int ath11k_quiesce(pci_dev*pdev){
	ath11k_pci*ar=pci_get_drvdata(pdev);
	return ar?mhi_power_down(&ar->mhi):0;
}

static void ath11k_remove(pci_dev*pdev){
	ath11k_pci*ar=pci_get_drvdata(pdev);
	if(!ar)return;
	if(mhi_unregister_controller(&ar->mhi))return;
	pci_free_irq_vectors(pdev);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	free(ar);
}

static pci_driver ath11k_driver={
	.name="ath11k-pci",.id_table=ath11k_ids,.probe=ath11k_probe,
	.quiesce=ath11k_quiesce,.remove=ath11k_remove,
};

static void ath11k_register(void){
	int r=pci_register_driver(&ath11k_driver);
	if(r&&r!=EEXIST)log_warn("ath11k PCI registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(ath11k_register);
