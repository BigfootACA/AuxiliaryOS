/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pci-handoff"
#include<kernel/core/device-handoff.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/time/timer.h>
#include<stdlib.h>
#include<errno.h>
#include<platform.h>
#include"pci-internal.h"

#define PCI_HANDOFF_LIMIT 256U
#define PCI_HANDOFF_PENDING_TIMEOUT_MS 1000U

typedef struct pci_handoff_record{
	pci_dev*dev;
	const pci_handoff_ops*ops;
	void*prepared;
	bool prepare_started;
	bool drain_started;
}pci_handoff_record;

typedef struct pci_handoff_snapshot_data{
	size_t count;
	pci_handoff_record records[PCI_HANDOFF_LIMIT];
}pci_handoff_snapshot_data;

static bool complete_ops(const pci_handoff_ops*ops){
	return ops&&ops->prepare&&ops->drain&&ops->rollback&&ops->release&&ops->stop;
}

static bool covered_dma_owner(device_handoff_participant*participant,void*prepared,device*owner){
	(void)participant;
	pci_handoff_snapshot_data*data=prepared;
	if(data)for(size_t i=0;i<data->count;i++)if(data->records[i].dev->dev==owner)return true;
	return false;
}

static int pci_prepare_handoff(device_handoff_participant*participant,void**prepared){
	(void)participant;
	pci_handoff_snapshot_data*data=zalloc(sizeof(*data));
	if(!data)return ENOMEM;
	*prepared=data;
	pci_dev**devices=calloc(PCI_HANDOFF_LIMIT,sizeof(*devices));
	if(!devices)return ENOMEM;
	size_t count=0;
	bool*generic=calloc(PCI_HANDOFF_LIMIT,sizeof(*generic));
	int error=generic?pci_handoff_snapshot(devices,PCI_HANDOFF_LIMIT,&count):ENOMEM;
	if(!error)for(size_t i=0;i<count;i++){
		pci_dev*dev=devices[i];
		uint16_t command;
		if((error=pci_read_config_word(dev,PCI_COMMAND,&command)))break;
		const pci_handoff_ops*ops=dev->driver?dev->driver->handoff:NULL;
		if(!complete_ops(ops)){
			generic[i]=command&PCI_COMMAND_MASTER||dma_device_has_mappings(dev->dev);
			continue;
		}
		pci_handoff_record*record=data->records+data->count++;
		record->dev=dev;
		record->ops=ops;
	}
	/*
	 * Like Linux kexec, stop DMA of devices without driver handoff by clearing
	 * Bus Master. The snapshot lists newer, downstream devices first, so bridges
	 * stop forwarding only after their children.
	 */
	if(!error)for(size_t i=0;i<count;i++){
		if(!generic[i])continue;
		pci_handoff_record*record=data->records+data->count++;
		record->dev=devices[i];
		record->ops=NULL;
	}
	free(generic);
	free(devices);
	if(error)return error;
	for(size_t i=0;i<data->count;i++){
		pci_handoff_record*record=data->records+i;
		if(!record->ops)continue;
		record->prepare_started=true;
		if((error=record->ops->prepare(record->dev,&record->prepared)))return error;
	}
	return 0;
}

static int pci_drain_handoff(device_handoff_participant*participant,void*prepared){
	(void)participant;
	pci_handoff_snapshot_data*data=prepared;
	for(size_t i=0;i<data->count;i++){
		pci_handoff_record*record=data->records+i;
		if(!record->ops)continue;
		record->drain_started=true;
		int error=record->ops->drain(record->dev,record->prepared);
		if(error)return error;
	}
	return 0;
}

static void pci_rollback_handoff(device_handoff_participant*participant,void*prepared){
	(void)participant;
	pci_handoff_snapshot_data*data=prepared;
	if(!data)return;
	for(size_t i=data->count;i>0;i--){
		pci_handoff_record*record=data->records+i-1;
		if(record->drain_started)record->ops->rollback(record->dev,record->prepared);
		record->drain_started=false;
	}
}

static void pci_release_handoff(device_handoff_participant*participant,void*prepared){
	(void)participant;
	pci_handoff_snapshot_data*data=prepared;
	if(!data)return;
	for(size_t i=data->count;i>0;i--){
		pci_handoff_record*record=data->records+i-1;
		if(record->prepare_started)record->ops->release(record->dev,record->prepared);
	}
	free(data);
}

static int confirm_no_bus_master(pci_dev*dev){
	uint16_t command;
	int error=pci_read_config_word(dev,PCI_COMMAND,&command);
	if(error)return error;
	command=(command&~PCI_COMMAND_MASTER)|PCI_COMMAND_INTX_DISABLE;
	if((error=pci_write_config_word(dev,PCI_COMMAND,command)))return error;
	if((error=pci_read_config_word(dev,PCI_COMMAND,&command)))return error;
	if(command&PCI_COMMAND_MASTER)return EIO;
	if(!dev->pcie_cap)return 0;
	uint64_t deadline=timer_read_milliseconds()+PCI_HANDOFF_PENDING_TIMEOUT_MS;
	for(;;){
		uint16_t status;
		if((error=pci_read_config_word(dev,dev->pcie_cap+PCI_EXP_DEVSTA,&status)))return error;
		if(!(status&PCI_EXP_DEVSTA_TRPND))return 0;
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
}

static int pci_stop_handoff(device_handoff_participant*participant,void*prepared){
	(void)participant;
	pci_handoff_snapshot_data*data=prepared;
	for(size_t i=0;i<data->count;i++){
		pci_handoff_record*record=data->records+i;
		int error=record->ops?record->ops->stop(record->dev,record->prepared):0;
		if(error)return error;
		if((error=confirm_no_bus_master(record->dev)))return error;
		__atomic_store_n(&record->dev->dev->dma_stopped,true,__ATOMIC_RELEASE);
		if((error=dma_shutdown_unmap(record->dev->dev)))return error;
	}
	return 0;
}

static const device_handoff_ops pci_handoff_methods={
	.prepare=pci_prepare_handoff,
	.drain=pci_drain_handoff,
	.rollback=pci_rollback_handoff,
	.release=pci_release_handoff,
	.stop=pci_stop_handoff,
	.owns_dma=covered_dma_owner,
};

static device_handoff_participant pci_handoff_participant={.name="pci",.ops=&pci_handoff_methods};

static void pci_handoff_register(void){
	int error=device_handoff_register(&pci_handoff_participant);
	PANIC_IF(error,"PCI handoff registration failed: %d",error);
}

KERNEL_CONSTRUCTOR(pci_handoff_register);
