/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * QEMU Universal Flash Storage PCI glue.  The controller implements the
 * standard legacy UFSHCI transfer path; the shared protocol code supplies the
 * UIC, UPIU, SCSI and block lifecycle.
 */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/pci/pci.h>
#include"ufs-qcom/ufs-qcom.h"

#define UFS_QEMU_VENDOR 0x1b36U
#define UFS_QEMU_DEVICE 0x0013U

static const qcom_ufs_cfg ufs_pci_cfg={
	.firmware_managed=true,
	.generic=true,
};

int ufs_pci_probe_cleanup(pci_dev*pdev,qcom_ufs*q,int probe_error){
	int release_error=qcom_ufs_release(q);
	if(release_error){
		dev_error(q->dev,"UFS probe cleanup deferred: %s",
			strerror(release_error));
		return release_error;
	}
	pci_set_drvdata(pdev,NULL);
	free(q);
	return probe_error;
}

static int ufs_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	qcom_ufs*q;
	int r;
	(void)id;
	if(unlikely(!pdev||!qcom_ufs_hci_window_valid(pci_resource_len(pdev,0))))
		return ENODEV;
	if((r=pci_enable_device(pdev))!=0)return r;
	pci_set_master(pdev);
	if(!(q=zalloc(sizeof(*q)))){
		r=ENOMEM;
		goto disable;
	}
	/* Keep the controller reachable if probe cleanup must be retried. */
	pci_set_drvdata(pdev,q);
	q->dev=pci_dma_device(pdev);
	q->cfg=&ufs_pci_cfg;
	q->base=pci_iomap(pdev,0);
	q->length=pci_resource_len(pdev,0);
	q->mmio_active=!!q->base;
	if(!q->base){
		r=EFAULT;
		goto fail;
	}
	if((r=qcom_ufs_alloc_dma(q))!=0)goto fail;
	if((r=qcom_ufs_start(q))!=0)goto fail;
	pci_set_drvdata(pdev,q);
	dev_info(
		q->dev,"QEMU UFSHCI ready with %u logical unit%s",
		q->host->device_count,q->host->device_count==1?"":"s"
	);
	return 0;
fail:
	r=ufs_pci_probe_cleanup(pdev,q,r);
	if(pci_get_drvdata(pdev)){
		/* A failed cleanup is a bound, retryable probe state. */
		dev_warn(q->dev,"UFS probe retained for cleanup retry: %s",strerror(r));
		return 0;
	}
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	return r;
}

static int ufs_pci_quiesce(pci_dev*pdev){
	qcom_ufs*q=pci_get_drvdata(pdev);
	int r;
	if(!q)return 0;
	q->online=false;
	if((r=qcom_ufs_release(q))!=0)return r;
	pci_clear_master(pdev);
	return 0;
}

static void ufs_pci_remove(pci_dev*pdev){
	qcom_ufs*q=pci_get_drvdata(pdev);
	int r;
	if(!q)return;
	if((r=ufs_pci_quiesce(pdev))!=0){
		dev_error(q->dev,"UFS remove could not quiesce controller: %s",strerror(r));
		return;
	}
	pci_set_drvdata(pdev,NULL);
	pci_disable_device(pdev);
	free(q);
}

static const struct pci_device_id ufs_pci_ids[]={
	{
		.vendor=UFS_QEMU_VENDOR,
		.device=UFS_QEMU_DEVICE,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
	},
	{},
};

static pci_driver ufs_pci_driver={
	.name="ufs-pci",
	.id_table=ufs_pci_ids,
	.probe=ufs_pci_probe,
	.quiesce=ufs_pci_quiesce,
	.remove=ufs_pci_remove,
};

REGISTER_PCI_DRIVER(ufs_pci_driver);
