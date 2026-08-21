/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Tekram DC-390/TRM-S1040 SCSI host.
 *
 * The phase and register sequence follows Linux's dc395x driver.  The
 * AuxiliaryOS SCSI host contract is synchronous, so this frontend drives the
 * controller's FIFO path while polling the same interrupt/status boundaries
 * used by the upstream state machine.  This keeps command completion in the
 * caller and avoids pretending that an asynchronous callback exists.
 */

#define TAG "dc390"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"protocol.h"

#define DC390_VENDOR 0x1de1U
#define DC390_DEVICE 0x0391U

typedef struct dc390_host dc390_host;

struct dc390_host{
	pci_dev*pdev;
	device*dma_dev;
	uint8_t*base;
	mutex command_lock;
	bool online;
};

static bool dc390_is_online(dc390_host*host){
	return host&&__atomic_load_n(&host->online,__ATOMIC_ACQUIRE);
}

static void dc390_set_online(dc390_host*host,bool online){
	__atomic_store_n(&host->online,online,__ATOMIC_RELEASE);
}

static uint8_t dc390_read8(dc390_host*host,unsigned offset){
	return mmio_read8(host->base+offset);
}

static uint16_t dc390_read16(dc390_host*host,unsigned offset){
	return mmio_read16(host->base+offset);
}

static void dc390_write8(dc390_host*host,unsigned offset,uint8_t value){
	mmio_write8(host->base+offset,value);
}

static void dc390_write16(dc390_host*host,unsigned offset,uint16_t value){
	mmio_write16(host->base+offset,value);
}

static void dc390_write32(dc390_host*host,unsigned offset,uint32_t value){
	mmio_write32(host->base+offset,value);
}

static void dc390_clear_fifo(dc390_host*host){
	dc390_write16(host,DC390_SCSI_CONTROL,DC390_DO_CLEAR_FIFO);
}

static void dc390_set_counter(dc390_host*host,size_t count){
	dc390_write32(host,DC390_SCSI_COUNTER,(uint32_t)count&0x00ffffffU);
}

static int dc390_wait_interrupt(dc390_host*host,uint16_t*status,uint8_t*interrupt){
	uint64_t deadline=0;
	unsigned long spins=100000000UL;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+DC390_TIMEOUT_MS;
	for(;;){
		uint16_t value=dc390_read16(host,DC390_SCSI_STATUS);
		uint8_t dma=dc390_read8(host,DC390_DMA_STATUS);
		if(value&DC390_SCSI_INTERRUPT){
			*status=value;
			*interrupt=dc390_read8(host,DC390_SCSI_INTERRUPT_STATUS);
			return 0;
		}
		if(dma&(DC390_DMA_ERROR|DC390_DMA_ABORT))RET(EIO);
		if(deadline&&timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		if(!deadline&&!spins--)RET(ETIMEDOUT);
		if(sched_is_enabled()&&timer_is_initialized())task_yield();
		else cpu_relax();
	}
}

static void dc390_stop(dc390_host*host){
	dc390_write8(host,DC390_SCSI_INTERRUPT_ENABLE,0);
	dc390_write8(host,DC390_DMA_INTERRUPT_ENABLE,0);
	dc390_write16(host,DC390_SCSI_CONTROL,DC390_DO_RESET_MODULE|DC390_DO_RESET_SCSI);
	dc390_write8(host,DC390_DMA_CONTROL,DC390_DMA_RESET_MODULE|DC390_DMA_CLEAR_FIFO);
}

static int dc390_reset(dc390_host*host){
	if(unlikely(!host||!host->base))RET(EINVAL);
	dc390_stop(host);
	usleep(1000);
	dc390_clear_fifo(host);
	dc390_write8(host,DC390_SCSI_CONFIG0,
		DC390_PHASE_LATCH|DC390_INITIATOR|DC390_PARITY_CHECK);
	dc390_write8(host,DC390_SCSI_CONFIG1,DC390_ACTIVE_NEGATIVE);
	dc390_write8(host,DC390_SCSI_CONFIG2,0);
	dc390_write8(host,DC390_SCSI_TIMEOUT,0x80U);
	dc390_write8(host,DC390_SCSI_HOST_ID,DC390_HOST_ID);
	dc390_write8(host,DC390_SCSI_INTERRUPT_ENABLE,
		DC390_INT_SELECTION_TIMEOUT|DC390_INT_DISCONNECT|
		DC390_INT_SCSI_RESET|DC390_INT_BUS_SERVICE|DC390_INT_COMMAND_DONE);
	dc390_write8(host,DC390_DMA_INTERRUPT_ENABLE,0);
	dc390_write16(host,DC390_SCSI_CONTROL,DC390_DO_DATA_LATCH|DC390_DO_HW_RESELECT);
	(void)dc390_read8(host,DC390_SCSI_INTERRUPT_STATUS);
	(void)dc390_read8(host,DC390_DMA_STATUS);
	return 0;
}

static int dc390_start_selection(dc390_host*host,scsi_command*command){
	uint8_t identify;
	if(unlikely(command->device->target>=16U||command->device->lun>=8U))RET(EINVAL);
	dc390_clear_fifo(host);
	dc390_write8(host,DC390_SCSI_HOST_ID,DC390_HOST_ID);
	dc390_write8(host,DC390_SCSI_TARGET_ID,(uint8_t)command->device->target);
	dc390_write8(host,DC390_SCSI_SYNC,0);
	dc390_write8(host,DC390_SCSI_OFFSET,0);
	identify=(uint8_t)(0x80U|(command->device->lun&7U));
	dc390_write8(host,DC390_SCSI_FIFO,identify);
	for(size_t i=0;i<command->cdb_len;i++)dc390_write8(host,DC390_SCSI_FIFO,command->cdb[i]);
	dc390_write16(host,DC390_SCSI_CONTROL,DC390_DO_DATA_LATCH|DC390_DO_HW_RESELECT);
	dc390_write8(host,DC390_SCSI_COMMAND,DC390_SELECT_ATN);
	return 0;
}

static int dc390_send_command(dc390_host*host,scsi_command*command){
	dc390_clear_fifo(host);
	dc390_write16(host,DC390_SCSI_CONTROL,
		DC390_DO_CLEAR_ATN|DC390_DO_DATA_LATCH|DC390_DO_HW_RESELECT);
	for(size_t i=0;i<command->cdb_len;i++)dc390_write8(host,DC390_SCSI_FIFO,command->cdb[i]);
	dc390_set_counter(host,command->cdb_len);
	dc390_write8(host,DC390_SCSI_COMMAND,DC390_FIFO_OUT);
	return 0;
}

static int dc390_data_out(dc390_host*host,scsi_command*command,size_t*offset){
	size_t count=MIN(command->data_len-*offset,(size_t)DC390_FIFO_SIZE);
	dc390_clear_fifo(host);
	for(size_t i=0;i<count;i++)dc390_write8(host,DC390_SCSI_FIFO,
		((const uint8_t*)command->data)[*offset+i]);
	dc390_set_counter(host,count);
	dc390_write16(host,DC390_SCSI_CONTROL,DC390_DO_DATA_LATCH|DC390_DO_HW_RESELECT);
	dc390_write8(host,DC390_SCSI_COMMAND,DC390_FIFO_OUT);
	*offset+=count;
	return 0;
}

static int dc390_data_in(dc390_host*host,scsi_command*command,size_t*offset){
	size_t count=MIN(command->data_len-*offset,(size_t)DC390_FIFO_SIZE);
	dc390_clear_fifo(host);
	dc390_set_counter(host,count);
	dc390_write16(host,DC390_SCSI_CONTROL,DC390_DO_DATA_LATCH|DC390_DO_HW_RESELECT);
	dc390_write8(host,DC390_SCSI_COMMAND,DC390_FIFO_IN);
	return 0;
}

static void dc390_read_data_fifo(dc390_host*host,scsi_command*command,size_t*offset){
	size_t count=dc390_read8(host,DC390_SCSI_FIFO_COUNT)&0x1fU;
	size_t remaining=command->data_len-*offset;
	if(count>remaining)count=remaining;
	for(size_t i=0;i<count;i++)((uint8_t*)command->data)[*offset+i]=
		dc390_read8(host,DC390_SCSI_FIFO);
	*offset+=count;
}

static int dc390_finish_status(dc390_host*host,scsi_command*command){
	uint8_t status=dc390_read8(host,DC390_SCSI_FIFO);
	uint8_t message=dc390_read8(host,DC390_SCSI_FIFO);
	(void)message;
	command->sense_len=0;
	dc390_write16(host,DC390_SCSI_CONTROL,DC390_DO_DATA_LATCH|DC390_DO_HW_RESELECT);
	dc390_write8(host,DC390_SCSI_COMMAND,DC390_MESSAGE_ACCEPT);
	if(status==0)return 0;
	if(status==0x08U)return EBUSY;
	if(status==0x18U)return EACCES;
	return EIO;
}

static int dc390_queuecommand(scsi_command*command){
	dc390_host*host;
	uint16_t status=0;
	uint8_t interrupt=0;
	size_t offset=0;
	unsigned phase_last=UINT_MAX;
	bool data_in_active=false;
	bool message_in_active=false;
	int r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	host=command->device->host->hostdata;
	if(unlikely(!host))return EINVAL;
	if(unlikely(!dc390_is_online(host)))return ENODEV;
	if(unlikely(!command->cdb_len||
		command->cdb_len>SCSI_MAX_CDB_SIZE||
		(command->data_len&&!command->data)||
		(command->direction==SCSI_DATA_NONE&&command->data_len)))return EINVAL;
	if(command->data_len>UINT32_MAX)return E2BIG;
	if((r=mutex_lock(&host->command_lock))!=0)return r;
	if(unlikely(!dc390_is_online(host))){
		mutex_unlock(&host->command_lock);
		return ENODEV;
	}
	command->resid=command->data_len;
	if((r=dc390_start_selection(host,command))!=0)goto done;
	for(;;){
		if((r=dc390_wait_interrupt(host,&status,&interrupt))!=0)goto done;
		if(interrupt&(DC390_INT_SELECTION_TIMEOUT|DC390_INT_DISCONNECT)){
			r=ENODEV;
			goto done;
		}
		if(interrupt&DC390_INT_SCSI_RESET){r=EIO;goto done;}
		if(status&DC390_SCSI_PARITY_ERROR){r=EIO;goto done;}
		unsigned phase=status&DC390_PHASE_MASK;
		if(phase==DC390_PHASE_BUS_FREE){r=ENODEV;goto done;}
		if(phase==DC390_PHASE_COMMAND){
			if(phase_last!=phase&&(r=dc390_send_command(host,command))!=0)goto done;
			phase_last=phase;
			continue;
		}
		if(phase==DC390_PHASE_DATA_OUT){
			if(offset>=command->data_len){r=EIO;goto done;}
			if((r=dc390_data_out(host,command,&offset))!=0)goto done;
			phase_last=phase;
			continue;
		}
		if(phase==DC390_PHASE_DATA_IN){
			if(offset>=command->data_len){r=EIO;goto done;}
			if(!data_in_active){
				if((r=dc390_data_in(host,command,&offset))!=0)goto done;
				data_in_active=true;
				continue;
			}
			dc390_read_data_fifo(host,command,&offset);
			data_in_active=false;
			phase_last=phase;
			continue;
		}
		if(phase==DC390_PHASE_STATUS){
			r=dc390_finish_status(host,command);
			if(!r)command->resid=command->data_len-offset;
			dc390_write8(host,DC390_SCSI_COMMAND,DC390_COMMAND_COMPLETE);
			goto done;
		}
		if(phase==DC390_PHASE_MESSAGE_OUT){
			dc390_clear_fifo(host);
			dc390_write8(host,DC390_SCSI_FIFO,0x08U);
			dc390_set_counter(host,1);
			dc390_write8(host,DC390_SCSI_COMMAND,DC390_FIFO_OUT);
			phase_last=phase;
			continue;
		}
		if(phase==DC390_PHASE_MESSAGE_IN){
			if(!message_in_active){
				dc390_set_counter(host,1);
				dc390_write8(host,DC390_SCSI_COMMAND,DC390_FIFO_IN);
				message_in_active=true;
				continue;
			}
			(void)dc390_read8(host,DC390_SCSI_FIFO);
			message_in_active=false;
			dc390_write8(host,DC390_SCSI_COMMAND,DC390_MESSAGE_ACCEPT);
			phase_last=phase;
			continue;
		}
		r=EIO;
		goto done;
	}
done:
	if(r==ETIMEDOUT||r==EIO)dc390_reset(host);
	command->result=r;
	mutex_unlock(&host->command_lock);
	return 0;
}

static int dc390_host_reset(scsi_host*host){
	dc390_host*dc=host?host->hostdata:NULL;
	int r;
	if(!dc)return EINVAL;
	if(!dc390_is_online(dc))return ENODEV;
	if((r=mutex_lock(&dc->command_lock))!=0)return r;
	if(dc390_is_online(dc))r=dc390_reset(dc);
	else r=ENODEV;
	mutex_unlock(&dc->command_lock);
	return r;
}

static const scsi_host_template dc390_template={
	.name="dc390",
	.queuecommand=dc390_queuecommand,
	.host_reset=dc390_host_reset,
};

static const struct pci_device_id dc390_ids[]={
	{.vendor=DC390_VENDOR,.device=DC390_DEVICE,
		.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static int dc390_probe(pci_dev*pdev,const struct pci_device_id*id){
	dc390_host*dc;
	scsi_host*host;
	int r;
	(void)id;
	if(unlikely(!pdev||!(pdev->resource[0].flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM))||
		pci_resource_len(pdev,0)<DC390_IO_LENGTH))RET(ENODEV);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(!(host=scsi_host_alloc(&dc390_template,sizeof(*dc)))){r=ENOMEM;goto disable;}
	dc=host->hostdata;
	dc->pdev=pdev,dc->dma_dev=pci_dma_device(pdev);
	mutex_init(&dc->command_lock,"dc390-command");
	if(!(dc->base=pci_iomap(pdev,0))){r=EFAULT;goto free_host;}
	dc390_set_online(dc,true);
	if((r=dc390_reset(dc))!=0)goto stop;
	host->max_id=16,host->max_lun=8,host->max_sectors=128;
	if((r=scsi_add_host(host,pci_dma_device(pdev)))!=0)goto stop;
	pci_set_master(pdev);
	pci_set_drvdata(pdev,host);
	r=scsi_scan_host(host);
	if(r&&r!=ENODEV)log_warn("%s initial SCSI scan failed: %s",pdev->name,strerror(r));
	log_info("%s: Tekram TRM-S1040 SCSI host %u",pdev->name,host->host_no);
	return 0;
stop:
	dc390_set_online(dc,false);
	scsi_host_free(host);
	goto disable;
free_host:
	scsi_host_free(host);
disable:
	pci_disable_device(pdev);
	return r;
}

static int dc390_quiesce(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	dc390_host*dc=host?host->hostdata:NULL;
	int r;
	if(!dc)return 0;
	dc390_set_online(dc,false);
	if((r=mutex_lock_uninterruptible(&dc->command_lock))!=0)return r;
	dc390_stop(dc);
	mutex_unlock(&dc->command_lock);
	return 0;
}

static void dc390_release_hardware(dc390_host*dc){
	if(!dc)return;
	pci_clear_master(dc->pdev);
	pci_disable_device(dc->pdev);
	pci_set_drvdata(dc->pdev,NULL);
}

static int dc390_deferred_release(void*argument){
	scsi_host*host=argument;
	dc390_host*dc=host?host->hostdata:NULL;
	int r;
	if(!dc)return EINVAL;
	while((r=scsi_remove_host(host))==EBUSY)task_msleep(100U);
	if(r){
		log_warn("deferred DC390 host removal failed: %s",strerror(r));
		return r;
	}
	dc390_release_hardware(dc);
	scsi_host_free(host);
	return 0;
}

static void dc390_remove(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	dc390_host*dc;
	int r;
	if(!host)return;
	dc=host->hostdata;
	(void)dc390_quiesce(pdev);
	r=scsi_remove_host(host);
	if(r){
		task*worker=task_create_kernel("dc390-remove",dc390_deferred_release,host);
		if(worker&&task_start(worker)==0)return;
		if(worker)task_free(worker);
		log_warn("%s SCSI host removal deferred but no worker is available: %s",pdev->name,strerror(r));
		return;
	}
	dc390_release_hardware(dc);
	scsi_host_free(host);
}

static pci_driver dc390_driver={
	.name="dc390",
	.id_table=dc390_ids,
	.probe=dc390_probe,
	.quiesce=dc390_quiesce,
	.remove=dc390_remove,
};

REGISTER_PCI_DRIVER(dc390_driver);
