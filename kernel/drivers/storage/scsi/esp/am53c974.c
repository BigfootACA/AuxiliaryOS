/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* AMD Am53C974 PCI glue for the synchronous ESP PIO core. */

#define TAG "am53c974"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/pci/pci.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/task.h>
#include "esp-protocol.h"

extern int esp_pio_queuecommand(scsi_command*command);
extern int esp_pio_host_reset(scsi_host*host);
extern void esp_pio_stop(esp_pio_host*h);

#define AM53C974_VENDOR 0x1022U
#define AM53C974_DEVICE 0x2020U
#define AM53C974_BAR 0U
#define AM53C974_CORE_REG_SIZE 0x40U

typedef struct am53c974_host{
	esp_pio_host esp;
	pci_dev*pdev;
}am53c974_host;

static_assert(offsetof(am53c974_host,esp)==0,"Am53C974 ESP host must be first");

static const scsi_host_template am53c974_template={
	.name="am53c974",
	.queuecommand=esp_pio_queuecommand,
	.host_reset=esp_pio_host_reset,
};

static const struct pci_device_id am53c974_ids[]={
	{.vendor=AM53C974_VENDOR,.device=AM53C974_DEVICE,
		.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static int am53c974_probe(pci_dev*pdev,const struct pci_device_id*id){
	scsi_host*host;
	am53c974_host*h;
	int r;
	(void)id;
	if(unlikely(!pdev||(pdev->resource[AM53C974_BAR].flags&(
		PCI_RESOURCE_IO|PCI_RESOURCE_MEM))==0||
		pci_resource_len(pdev,AM53C974_BAR)<AM53C974_CORE_REG_SIZE))RET(ENODEV);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(!(host=scsi_host_alloc(&am53c974_template,sizeof(*h)))){
		r=ENOMEM;
		goto disable;
	}
	h=host->hostdata;
	h->pdev=pdev;
	h->esp.base=pci_iomap(pdev,AM53C974_BAR);
	if(!h->esp.base){r=EFAULT;goto free_host;}
	__atomic_store_n(&h->esp.online,true,__ATOMIC_RELEASE);
	mutex_init(&h->esp.command_lock,"am53c974-command");
	pci_set_master(pdev);
	if((r=esp_pio_host_reset(host))!=0)goto disable_master;
	host->max_id=8,host->max_lun=8,host->max_sectors=32;
	if((r=scsi_add_host(host,pci_dma_device(pdev)))!=0)goto disable_master;
	pci_set_drvdata(pdev,host);
	r=scsi_scan_host(host);
	if(r&&r!=ENODEV)log_warn("%s initial SCSI scan failed: %s",pdev->name,strerror(r));
	log_info("%s: AMD Am53C974 ESP PIO host %u",pdev->name,host->host_no);
	return 0;
disable_master:
	__atomic_store_n(&h->esp.online,false,__ATOMIC_RELEASE);
	pci_clear_master(pdev);
free_host:
	scsi_host_free(host);
disable:
	pci_disable_device(pdev);
	return r;
}

static int am53c974_quiesce(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	am53c974_host*h=host?host->hostdata:NULL;
	int r;
	if(!h)return 0;
	__atomic_store_n(&h->esp.online,false,__ATOMIC_RELEASE);
	if((r=mutex_lock_uninterruptible(&h->esp.command_lock))!=0)return r;
	esp_pio_stop(&h->esp);
	mutex_unlock(&h->esp.command_lock);
	return 0;
}

static void am53c974_release_hardware(am53c974_host*h){
	if(!h)return;
	pci_clear_master(h->pdev);
	pci_disable_device(h->pdev);
	pci_set_drvdata(h->pdev,NULL);
}

static int am53c974_deferred_release(void*argument){
	scsi_host*host=argument;
	am53c974_host*h=host?host->hostdata:NULL;
	int r;
	if(!h)return EINVAL;
	while((r=scsi_remove_host(host))==EBUSY)task_msleep(100U);
	if(r){
		log_warn("deferred Am53C974 host removal failed: %s",strerror(r));
		return r;
	}
	am53c974_release_hardware(h);
	scsi_host_free(host);
	return 0;
}

static void am53c974_remove(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	am53c974_host*h;
	int r;
	if(!host)return;
	h=host->hostdata;
	(void)am53c974_quiesce(pdev);
	r=scsi_remove_host(host);
	if(r){
		task*worker=task_create_kernel("am53c974-remove",am53c974_deferred_release,host);
		if(worker&&task_start(worker)==0)return;
		if(worker)task_free(worker);
		log_warn("%s SCSI host removal deferred but no worker is available: %s",pdev->name,strerror(r));
		return;
	}
	am53c974_release_hardware(h);
	scsi_host_free(host);
}

static pci_driver am53c974_driver={
	.name="am53c974",
	.id_table=am53c974_ids,
	.probe=am53c974_probe,
	.quiesce=am53c974_quiesce,
	.remove=am53c974_remove,
};

REGISTER_PCI_DRIVER(am53c974_driver);
