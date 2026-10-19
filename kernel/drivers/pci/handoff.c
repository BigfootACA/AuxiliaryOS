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

#define PCI_RESET_HOLD_MS 2U
#define PCI_RESET_LINK_TIMEOUT_MS 1000U
/* PCIe r6.0 6.6.1: no configuration request until 100 ms after the link is up. */
#define PCI_RESET_SETTLE_MS 100U
#define PCI_RESET_READY_TIMEOUT_MS 1000U

/* Handoff stop runs with tasks frozen: no sleeping here. */
static void busy_wait(uint64_t milliseconds){
	uint64_t deadline=timer_read_milliseconds()+milliseconds;
	while(timer_read_milliseconds()<deadline)cpu_relax();
}

static int wait_link(pci_dev*bridge){
	uint32_t capabilities;
	uint16_t status;
	int error;
	if(!bridge->pcie_cap)return 0;
	if((error=pci_read_config_dword(bridge,bridge->pcie_cap+PCI_EXP_LNKCAP,&capabilities)))return error;
	if(!(capabilities&PCI_EXP_LNKCAP_DLLLARC))return 0;
	uint64_t deadline=timer_read_milliseconds()+PCI_RESET_LINK_TIMEOUT_MS;
	for(;;){
		if((error=pci_read_config_word(bridge,bridge->pcie_cap+PCI_EXP_LNKSTA,&status)))return error;
		if(status&PCI_EXP_LNKSTA_DLLLA)return 0;
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
}

/* A reset function decodes nothing: give it this host's assignment again. */
static int restart_function(pci_dev*dev){
	uint64_t deadline=timer_read_milliseconds()+PCI_RESET_READY_TIMEOUT_MS;
	uint16_t vendor,command=0;
	int error;
	for(;;){
		if((error=pci_read_config_word(dev,PCI_VENDOR_ID,&vendor)))return error;
		if(vendor==dev->vendor)break;
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
	for(unsigned bar=0;bar<PCI_NUM_BARS;bar++){
		struct pci_resource*res=&dev->resource[bar];
		unsigned where=PCI_BASE_ADDRESS_0+bar*4;
		uint32_t type;
		if(!res->assigned||!res->size)continue;
		if((error=pci_read_config_dword(dev,where,&type)))return error;
		type&=res->flags&PCI_RESOURCE_IO?3U:15U;
		if((error=pci_write_config_dword(dev,where,(uint32_t)res->bus_addr|type)))return error;
		if(res->flags&PCI_RESOURCE_MEM64){
			if((error=pci_write_config_dword(dev,where+4,(uint32_t)(res->bus_addr>>32))))return error;
			bar++;
		}
		command|=res->flags&PCI_RESOURCE_IO?PCI_COMMAND_IO:PCI_COMMAND_MEMORY;
	}
	return pci_write_config_word(dev,PCI_COMMAND,command);
}

/*
 * A driver that changed a device beyond what the next OS's driver can start
 * from resets it: a secondary bus reset returns every function below the
 * bridge to its power-on state, whatever this host or firmware left there.
 */
int pci_handoff_reset_bus(pci_dev*bridge){
	pci_bus*child=NULL;
	uint16_t control;
	int error;
	if(!bridge||(bridge->header_type&PCI_HEADER_TYPE_MASK)!=PCI_HEADER_TYPE_BRIDGE)return EINVAL;
	/* The device handoff holds enumeration off, so the topology is stable. */
	for(pci_bus*bus=bridge->bus->domain->buses;bus;bus=bus->next)if(bus->self==bridge){
		child=bus;
		break;
	}
	if(!child)return ENODEV;
	/* Bridges below would lose their bus numbers and windows as well. */
	for(pci_dev*dev=child->devices;dev;dev=dev->next)
		if((dev->header_type&PCI_HEADER_TYPE_MASK)!=PCI_HEADER_TYPE_NORMAL)return EOPNOTSUPP;
	if((error=pci_read_config_word(bridge,PCI_BRIDGE_CONTROL,&control)))return error;
	if((error=pci_write_config_word(bridge,PCI_BRIDGE_CONTROL,control|PCI_BRIDGE_CTL_BUS_RESET)))return error;
	busy_wait(PCI_RESET_HOLD_MS);
	if((error=pci_write_config_word(bridge,PCI_BRIDGE_CONTROL,control&~PCI_BRIDGE_CTL_BUS_RESET)))return error;
	if((error=wait_link(bridge)))return error;
	busy_wait(PCI_RESET_SETTLE_MS);
	for(pci_dev*dev=child->devices;dev;dev=dev->next)
		if((error=restart_function(dev)))return error;
	return 0;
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
