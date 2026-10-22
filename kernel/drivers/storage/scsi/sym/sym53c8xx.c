/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Constrained NCR/Symbios 53C8xx SCRIPTS host.
 *
 * This adapter deliberately exposes one synchronous command at a time.  It
 * covers the simple PIO-free path used by QEMU lsi53c810/lsi53c895a devices;
 * disconnect/reselect, tagged queues, negotiation and scatter-gather are not
 * represented by the small SCSI host API and are rejected or left disabled.
 * QEMU's targets disconnect from any command they cannot finish at once, a
 * disk read among them, so there only the commands answered at once (those
 * of a scan) succeed; the rest end in a phase mismatch and an error.
 */

#define TAG "sym53c8xx"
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
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include "sym-protocol.h"

#define SYM_VENDOR_LSI 0x1000U
#define SYM_DEVICE_810 0x0001U
#define SYM_DEVICE_810A 0x0005U
#define SYM_DEVICE_895A 0x0012U
#define SYM_REGISTER_WINDOW_SIZE 0x44U

static bool sym_is_online(sym_host*host){
	return host&&__atomic_load_n(&host->online,__ATOMIC_ACQUIRE);
}

static void sym_set_online(sym_host*host,bool online){
	__atomic_store_n(&host->online,online,__ATOMIC_RELEASE);
}

static uint8_t sym_read8(sym_host*host,unsigned offset){
	return mmio_read8((uint8_t*)host->base+offset);
}

static void sym_write8(sym_host*host,unsigned offset,uint8_t value){
	mmio_write8((uint8_t*)host->base+offset,value);
}

static uint16_t sym_read16(sym_host*host,unsigned offset){
	return sym_le16_to_cpu(mmio_read16((uint8_t*)host->base+offset));
}

static void sym_write16(sym_host*host,unsigned offset,uint16_t value){
	mmio_write16((uint8_t*)host->base+offset,sym_cpu_to_le16(value));
}

static void sym_write32(sym_host*host,unsigned offset,uint32_t value){
	mmio_write32((uint8_t*)host->base+offset,sym_cpu_to_le32(value));
}

static void sym_script_word(sym_host*host,unsigned index,uint32_t value){
	host->script->words[index]=sym_cpu_to_le32(value);
}

static int sym_reset(sym_host*host){
	if(unlikely(!host||!host->base))RET(EINVAL);
	sym_write8(host,SYM_REG_DIEN,0);
	sym_write16(host,SYM_REG_SIEN,0);
	sym_write8(host,SYM_REG_ISTAT,SYM_ISTAT_SRST);
	usleep(10);
	sym_write8(host,SYM_REG_ISTAT,0);
	sym_write8(host,SYM_REG_SCNTL1,0);
	sym_write8(host,SYM_REG_SCNTL0,0xc0U);
	sym_write8(host,SYM_REG_SCID,SYM_SCSI_ID);
	sym_write8(host,SYM_REG_DMODE,0);
	sym_write8(host,SYM_REG_DCNTL,0);
	return 0;
}

static void sym_abort(sym_host*host){
	sym_write8(host,SYM_REG_ISTAT,SYM_ISTAT_CABRT);
	usleep(1);
	(void)sym_reset(host);
}

static int sym_wait_script(sym_host*host){
	uint64_t deadline=0;
	unsigned long spins=100000000UL;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+SYM_SCRIPT_TIMEOUT_MS;
	for(;;){
		uint8_t dstat=sym_read8(host,SYM_REG_DSTAT);
		uint16_t sist=sym_read16(host,SYM_REG_SIST);
		if(dstat&(SYM_DSTAT_SIR|SYM_DSTAT_BF|SYM_DSTAT_ABRT|SYM_DSTAT_IID)){
			/*
			 * The selection's alternate path: the chip was selected or
			 * reselected before it won the bus, and is connected to that,
			 * which only a reset undoes. No target answering is a selection
			 * timeout, below.
			 */
			if(dstat&SYM_DSTAT_SIR)return sym_read8(host,SYM_REG_DSPS)==SYM_SCRIPT_SELECT_FAIL?ENODEV:0;
			return EIO;
		}
		if(sist&(SYM_SIST_STO|SYM_SIST_UDC))return ENODEV;
		if(sist&SYM_SIST_FATAL)return EIO;
		if(deadline&&timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		if(!deadline&&!spins--)RET(ETIMEDOUT);
		if(sched_is_enabled()&&timer_is_initialized())task_yield();
		else cpu_relax();
	}
}

static int sym_status_error(uint8_t status){
	switch(status){
		case 0x00:return 0;
		case 0x08:return EBUSY;
		case 0x18:return EACCES;
		default:return EIO;
	}
}

static int sym_build_script(sym_host*host,scsi_command*command,dma_addr_t data_dma){
	dma_addr_t base=host->script_dma;
	dma_addr_t identify=base+offsetof(sym_script,identify);
	dma_addr_t cdb=base+offsetof(sym_script,cdb);
	dma_addr_t status=base+offsetof(sym_script,status);
	dma_addr_t message=base+offsetof(sym_script,message);
	unsigned word=0;
	if(unlikely(base>UINT32_MAX||identify>UINT32_MAX||cdb>UINT32_MAX||status>UINT32_MAX||message>UINT32_MAX))return EOVERFLOW;
	host->script->identify=(uint8_t)(0x80U|(command->device->lun&0x1fU));
	memzero(host->script->cdb,sizeof(host->script->cdb));
	memcpy(host->script->cdb,command->cdb,command->cdb_len);
	host->script->status=0xffU,host->script->message=0xffU;
	/* Selection timeout lands at the failure interrupt below the main path. */
	sym_script_word(host,word++,SYM_SCR_SEL_ABS_ATN|SYM_SCR_ID(command->device->target));
	sym_script_word(host,word++,(uint32_t)(base+SYM_SCRIPT_FAIL_WORD*4U));
	sym_script_word(host,word++,SYM_SCR_MOVE_ABS(1)|SYM_SCR_MSG_OUT);
	sym_script_word(host,word++,(uint32_t)identify);
	sym_script_word(host,word++,SYM_SCR_MOVE_ABS(command->cdb_len)|SYM_SCR_COMMAND);
	sym_script_word(host,word++,(uint32_t)cdb);
	if(command->data_len){
		sym_script_word(host,word++,SYM_SCR_MOVE_ABS(command->data_len)|(
			command->direction==SCSI_DATA_FROM_DEVICE?SYM_SCR_DATA_IN:SYM_SCR_DATA_OUT));
		sym_script_word(host,word++,(uint32_t)data_dma);
	}
	sym_script_word(host,word++,SYM_SCR_MOVE_ABS(1)|SYM_SCR_STATUS);
	sym_script_word(host,word++,(uint32_t)status);
	sym_script_word(host,word++,SYM_SCR_MOVE_ABS(1)|SYM_SCR_MSG_IN);
	sym_script_word(host,word++,(uint32_t)message);
	/* The target leaves the bus once the message is acknowledged: the chip
	 * is idle again with the target's state kept, so no reset follows. */
	sym_script_word(host,word++,SYM_SCR_CLR_ACK);
	sym_script_word(host,word++,0);
	sym_script_word(host,word++,SYM_SCR_WAIT_DISC);
	sym_script_word(host,word++,0);
	sym_script_word(host,word++,SYM_SCR_INT);
	sym_script_word(host,word++,SYM_SCRIPT_DONE);
	while(word<SYM_SCRIPT_FAIL_WORD){
		unsigned loop=word;
		sym_script_word(host,loop,SYM_SCR_JUMP);
		sym_script_word(host,loop+1U,(uint32_t)(base+loop*4U));
		word=loop+2U;
	}
	sym_script_word(host,SYM_SCRIPT_FAIL_WORD,SYM_SCR_INT);
	sym_script_word(host,SYM_SCRIPT_FAIL_WORD+1U,SYM_SCRIPT_SELECT_FAIL);
	sym_script_word(host,SYM_SCRIPT_FAIL_WORD+2U,SYM_SCR_JUMP);
	sym_script_word(host,SYM_SCRIPT_FAIL_WORD+3U,(uint32_t)(base+(SYM_SCRIPT_FAIL_WORD+2U)*4U));
	return 0;
}

static int sym_queuecommand(scsi_command*command){
	sym_host*host;
	dma_addr_t data_dma=0;
	dma_direction direction=DMA_TO_DEVICE;
	int result,r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	host=command->device->host->hostdata;
	if(unlikely(!host))return EINVAL;
	if(unlikely(!sym_is_online(host)))return ENODEV;
	if(unlikely(command->device->target>=command->device->host->max_id||command->device->lun>=SCSI_MAX_LUNS||
		!command->cdb_len||command->cdb_len>SCSI_MAX_CDB_SIZE||
		(command->data_len&&!command->data)||(command->direction==SCSI_DATA_NONE&&command->data_len)||
		command->direction>SCSI_DATA_FROM_DEVICE))return EINVAL;
	if(unlikely(command->data_len>SYM_SCRIPT_MOVE_MAX||command->data_len>UINT32_MAX))return E2BIG;
	if(unlikely(command->crypt_key||command->crypt_keyslot))return ENOTSUP;
	if((r=mutex_lock(&host->command_lock))!=0)return r;
	if(unlikely(!sym_is_online(host))){
		mutex_unlock(&host->command_lock);
		return ENODEV;
	}
	if(command->data_len){
		direction=command->direction==SCSI_DATA_FROM_DEVICE?DMA_FROM_DEVICE:DMA_TO_DEVICE;
		data_dma=dma_map_single(host->dma_dev,command->data,command->data_len,direction);
		if(unlikely(data_dma==UINT64_MAX)){r=EFAULT;goto done;}
		if(data_dma>UINT32_MAX||command->data_len-1U>UINT32_MAX-data_dma){
			dma_unmap_single(host->dma_dev,data_dma,command->data_len,direction);
			r=EOVERFLOW;
			goto done;
		}
		dma_sync_single_for_device(host->dma_dev,data_dma,command->data_len,direction);
	}
	if((r=sym_build_script(host,command,data_dma))!=0)goto unmap;
	mem_barrier();
	sym_write32(host,SYM_REG_DSP,(uint32_t)host->script_dma);
	sym_write8(host,SYM_REG_DCNTL,SYM_DCNTL_STD);
	r=sym_wait_script(host);
	if(!r){
		if(command->data_len&&command->direction==SCSI_DATA_FROM_DEVICE)
			dma_sync_single_for_cpu(host->dma_dev,data_dma,command->data_len,direction);
		command->resid=0;
		command->status=host->script->status;
		result=sym_status_error(host->script->status);
		if(!result&&host->script->message!=0x00U)result=EPROTO;
		r=result;
	}else{
		command->resid=command->data_len;
		/* A reset of the chip resets the targets too, each of which then
		 * fails its next command with a unit attention; only a script that
		 * did not finish needs one, as here. */
		sym_abort(host);
	}
unmap:
	if(command->data_len)dma_unmap_single(host->dma_dev,data_dma,command->data_len,direction);
done:
	command->result=r;
	mutex_unlock(&host->command_lock);
	return 0;
}

static int sym_host_reset(scsi_host*host){
	sym_host*sym=host?host->hostdata:NULL;
	int r;
	if(!sym)return EINVAL;
	if(!sym_is_online(sym))return ENODEV;
	if((r=mutex_lock(&sym->command_lock))!=0)return r;
	if(sym_is_online(sym))r=sym_reset(sym);
	else r=ENODEV;
	mutex_unlock(&sym->command_lock);
	return r;
}

static const scsi_host_template sym_template={
	.name="sym53c8xx",
	.queuecommand=sym_queuecommand,
	.host_reset=sym_host_reset,
};

static const struct pci_device_id sym_ids[]={
	{.vendor=SYM_VENDOR_LSI,.device=SYM_DEVICE_810,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=SYM_VENDOR_LSI,.device=SYM_DEVICE_810A,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=SYM_VENDOR_LSI,.device=SYM_DEVICE_895A,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static int sym_probe(pci_dev*pdev,const struct pci_device_id*id){
	sym_host*sym;
	scsi_host*host;
	int r;
	(void)id;
	if(unlikely(!pdev||!(pdev->resource[0].flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM))||
		pci_resource_len(pdev,0)<SYM_REGISTER_WINDOW_SIZE))RET(ENODEV);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(unlikely(!(sym=zalloc(sizeof(*sym)))))goto disable_nomem;
	sym->pdev=pdev,sym->dma_dev=pci_dma_device(pdev);
	if(!(sym->base=pci_iomap(pdev,0))){r=EFAULT;goto fail_sym;}
	if((r=dma_set_mask_and_coherent(sym->dma_dev,UINT32_MAX))!=0)goto fail_sym;
	if(!(sym->script=dma_alloc_coherent(sym->dma_dev,sizeof(*sym->script),&sym->script_dma))){r=ENOMEM;goto fail_sym;}
	if(sym->script_dma>UINT32_MAX){r=EOVERFLOW;goto fail_script;}
	memzero(sym->script,sizeof(*sym->script));
	mutex_init(&sym->command_lock,"sym53c8xx-command");
	if((r=sym_reset(sym))!=0)goto fail_script;
	if(unlikely(!(host=scsi_host_alloc(&sym_template,0)))){r=ENOMEM;goto fail_script;}
	// the IDENTIFY message carries three bits of LUN
	host->hostdata=sym,host->max_id=8,host->max_lun=8,host->max_sectors=32;
	sym_set_online(sym,true);
	if((r=scsi_add_host(host,pci_dma_device(pdev)))!=0)goto fail_host;
	pci_set_master(pdev),pci_set_drvdata(pdev,host);
	r=scsi_scan_host(host);
	if(r&&r!=ENODEV)log_warn("%s SCSI scan completed with error: %s",pdev->name,strerror(r));
	log_info("%s: 53C8xx synchronous SCRIPTS host %u",pdev->name,host->host_no);
	return 0;
fail_host:
	sym_set_online(sym,false);
	scsi_host_free(host);
fail_script:
	if(sym->script)dma_free_coherent(sym->dma_dev,sizeof(*sym->script),sym->script,sym->script_dma);
fail_sym:
	free(sym);
disable_nomem:
	pci_disable_device(pdev);
	return r?:ENOMEM;
}

static int sym_quiesce(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	sym_host*sym=host?host->hostdata:NULL;
	int r;
	if(!sym)return 0;
	sym_set_online(sym,false);
	if((r=mutex_lock_uninterruptible(&sym->command_lock))!=0)return r;
	sym_abort(sym);
	mutex_unlock(&sym->command_lock);
	if((r=scsi_remove_host(host))!=0)return r;
	pci_clear_master(pdev);
	if(sym->script){
		dma_free_coherent(sym->dma_dev,sizeof(*sym->script),sym->script,sym->script_dma);
		sym->script=NULL;
	}
	return 0;
}

static void sym_release_hardware(sym_host*sym){
	if(!sym)return;
	pci_clear_master(sym->pdev);
	if(sym->script){
		dma_free_coherent(sym->dma_dev,sizeof(*sym->script),sym->script,sym->script_dma);
		sym->script=NULL;
	}
	pci_disable_device(sym->pdev);
	pci_set_drvdata(sym->pdev,NULL);
	free(sym);
}

static void sym_remove(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	sym_host*sym;
	if(!host)return;
	sym=host->hostdata;
	(void)sym_quiesce(pdev);
	sym_release_hardware(sym);
	scsi_host_free(host);
}

static pci_driver sym_driver={
	.name="sym53c8xx",
	.id_table=sym_ids,
	.probe=sym_probe,
	.quiesce=sym_quiesce,
	.remove=sym_remove,
};

REGISTER_PCI_DRIVER(sym_driver);
