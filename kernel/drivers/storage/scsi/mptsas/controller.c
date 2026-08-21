/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Polled MPI-1 SCSI host for QEMU's LSI SAS1068 adapter. */

#define TAG "mptsas"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"mptsas-protocol.h"

typedef struct mptsas_host mptsas_host;

struct mptsas_host{
	pci_dev*pdev;
	device*dma_dev;
	uint8_t*mmio;
	scsi_host*scsi;
	mutex command_lock;
	uint8_t*request;
	dma_addr_t request_dma;
	uint8_t*replies;
	dma_addr_t replies_dma;
	uint8_t*sense;
	dma_addr_t sense_dma;
	uint32_t reply_size;
	uint32_t reply_count;
	uint32_t max_devices;
	uint32_t max_buses;
	uint32_t context;
	bool online;
	bool quiescing;
};

static bool mptsas_is_online(mptsas_host*h){
	return h&&__atomic_load_n(&h->online,__ATOMIC_ACQUIRE);
}

static void mptsas_set_online(mptsas_host*h,bool online){
	__atomic_store_n(&h->online,online,__ATOMIC_RELEASE);
}

static bool mptsas_is_quiescing(mptsas_host*h){
	return h&&__atomic_load_n(&h->quiescing,__ATOMIC_ACQUIRE);
}

static void mptsas_set_quiescing(mptsas_host*h,bool quiescing){
	__atomic_store_n(&h->quiescing,quiescing,__ATOMIC_RELEASE);
}

static uint32_t mptsas_read(mptsas_host*h,unsigned offset){
	return mmio_read32(h->mmio+offset);
}

static void mptsas_write(mptsas_host*h,unsigned offset,uint32_t value){
	mmio_write32(h->mmio+offset,value);
}

static int mptsas_dma32(dma_addr_t address){
	return address<=UINT32_MAX?0:EOVERFLOW;
}

static int mptsas_wait_state(mptsas_host*h,uint32_t wanted){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+MPTSAS_COMMAND_TIMEOUT_MS:0;
	unsigned long spins=100000000UL;
	for(;;){
		uint32_t state=mptsas_read(h,MPTSAS_DOORBELL)&MPTSAS_IOC_STATE_MASK;
		if(state==wanted)return 0;
		if(state==MPTSAS_IOC_STATE_FAULT)return EIO;
		if(deadline&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		if(!deadline&&!spins--)return ETIMEDOUT;
		if(sched_is_enabled()&&timer_is_initialized())task_yield();
		else cpu_relax();
	}
}

static int mptsas_handshake(mptsas_host*h,const void*request,size_t request_size,void*reply,size_t reply_size){
	uint8_t data[256];
	const uint8_t*input=request;
	uint8_t*output=reply;
	size_t dwords,halfwords;
	uint64_t deadline;
	unsigned long spins=100000000UL;
	if(unlikely(!request||!reply||!request_size||request_size%4U||reply_size>sizeof(data)))return EINVAL;
	dwords=request_size/4U;
	if(unlikely(dwords>UINT8_MAX))return E2BIG;
	memzero(data,sizeof(data));
	mptsas_write(h,MPTSAS_DOORBELL,
		(MPTSAS_FUNCTION_HANDSHAKE<<MPTSAS_DOORBELL_FUNCTION_SHIFT)|
		((uint32_t)dwords<<MPTSAS_DOORBELL_LENGTH_SHIFT));
	for(size_t index=0;index<dwords;index++){
		uint32_t word;
		memcpy(&word,input+index*4U,sizeof(word));
		mptsas_write(h,MPTSAS_DOORBELL,word);
	}
	deadline=timer_is_initialized()?timer_read_milliseconds()+MPTSAS_COMMAND_TIMEOUT_MS:0;
	while(!(mptsas_read(h,MPTSAS_HOST_INTERRUPT_STATUS)&MPTSAS_HOST_INTERRUPT_DOORBELL)){
		if(deadline&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		if(!deadline&&!spins--)return ETIMEDOUT;
		if(sched_is_enabled()&&timer_is_initialized())task_yield();
		else cpu_relax();
	}
	/* The doorbell returns one 16-bit half-word per read. */
	for(size_t index=0;index<2;index++){
		uint32_t value=mptsas_read(h,MPTSAS_DOORBELL);
		data[index*2U]=(uint8_t)value;
		data[index*2U+1U]=(uint8_t)(value>>8);
	}
	halfwords=(size_t)data[2]*2U;
	if(unlikely(halfwords<2U||halfwords>sizeof(data)/2U)){
		mptsas_write(h,MPTSAS_HOST_INTERRUPT_STATUS,0);
		return EPROTO;
	}
	for(size_t index=2;index<halfwords;index++){
		uint32_t value=mptsas_read(h,MPTSAS_DOORBELL);
		data[index*2U]=(uint8_t)value;
		data[index*2U+1U]=(uint8_t)(value>>8);
	}
	memcpy(output,data,MIN(reply_size,(size_t)data[2]*4U));
	mptsas_write(h,MPTSAS_HOST_INTERRUPT_STATUS,0);
	return 0;
}

static int mptsas_reply_status(const void*data,size_t size,uint8_t function,size_t minimum_size){
	const mptsas_default_reply*reply=data;
	if(unlikely(!data||minimum_size<sizeof(*reply)||size<minimum_size||reply->function!=function||
		(size_t)reply->message_length*4U<minimum_size))return EPROTO;
	return (reply->ioc_status&MPTSAS_IOC_STATUS_MASK)==MPTSAS_IOC_SUCCESS?0:EIO;
}

static int mptsas_reset_controller(mptsas_host*h){
	if(unlikely(!h||!h->mmio))return EINVAL;
	mptsas_write(h,MPTSAS_DOORBELL,MPTSAS_FUNCTION_MESSAGE_UNIT_RESET<<MPTSAS_DOORBELL_FUNCTION_SHIFT);
	return mptsas_wait_state(h,MPTSAS_IOC_STATE_READY);
}

static int mptsas_setup_replies(mptsas_host*h){
	if(unlikely(!h->replies||!h->reply_count||!h->reply_size))return EINVAL;
	memzero(h->replies,h->reply_count*h->reply_size);
	for(uint32_t index=0;index<h->reply_count;index++){
		dma_addr_t address=h->replies_dma+(dma_addr_t)index*h->reply_size;
		if(unlikely(mptsas_dma32(address)!=0))return EOVERFLOW;
		mptsas_write(h,MPTSAS_REPLY_FIFO,(uint32_t)address);
	}
	return 0;
}

static int mptsas_initialize(mptsas_host*h){
	mptsas_ioc_init init;
	mptsas_ioc_facts facts;
	mptsas_port_facts port;
	mptsas_request_header enable;
	mptsas_default_reply reply;
	mptsas_ioc_facts_reply facts_reply;
	int r;
	mptsas_set_online(h,false);
	if((r=mptsas_reset_controller(h))!=0)return r;
	memzero(&init,sizeof(init));
	init.who_init=4U;
	init.function=MPTSAS_FUNCTION_IOC_INIT;
	init.max_devices=MPTSAS_MAX_TARGETS;
	init.max_buses=1;
	init.reply_frame_size=MPTSAS_REPLY_SIZE;
	init.host_mfa_high=(uint32_t)(h->request_dma>>32);
	init.sense_buffer_high=(uint32_t)(h->sense_dma>>32);
	memzero(&reply,sizeof(reply));
	if((r=mptsas_handshake(h,&init,sizeof(init),&reply,sizeof(reply)))!=0)return r;
	if((r=mptsas_reply_status(&reply,sizeof(reply),MPTSAS_FUNCTION_IOC_INIT,sizeof(reply)))!=0)return r;
	memzero(&facts,sizeof(facts));
	facts.function=MPTSAS_FUNCTION_IOC_FACTS;
	memzero(&facts_reply,sizeof(facts_reply));
	if((r=mptsas_handshake(h,&facts,sizeof(facts),&facts_reply,sizeof(facts_reply)))!=0)return r;
	r=mptsas_reply_status(
		&facts_reply,
		sizeof(facts_reply),
		MPTSAS_FUNCTION_IOC_FACTS,
		offsetof(mptsas_ioc_facts_reply,max_buses)+sizeof(facts_reply.max_buses)
	);
	if(r!=0)return r;
	h->reply_size=facts_reply.reply_frame_size?:MPTSAS_REPLY_SIZE;
	h->reply_size=MIN(h->reply_size,MPTSAS_REPLY_SIZE);
	h->max_devices=facts_reply.max_devices?:MPTSAS_MAX_TARGETS;
	h->max_devices=MIN(h->max_devices,MPTSAS_MAX_TARGETS);
	h->max_buses=facts_reply.max_buses?:1U;
	memzero(&port,sizeof(port));
	port.function=MPTSAS_FUNCTION_PORT_FACTS;
	port.port=0;
	memzero(&reply,sizeof(reply));
	if((r=mptsas_handshake(h,&port,sizeof(port),&reply,sizeof(reply)))!=0)return r;
	if((r=mptsas_reply_status(&reply,sizeof(reply),MPTSAS_FUNCTION_PORT_FACTS,sizeof(reply)))!=0)return r;
	memzero(&enable,sizeof(enable));
	enable.function=MPTSAS_FUNCTION_PORT_ENABLE;
	memzero(&reply,sizeof(reply));
	if((r=mptsas_handshake(h,&enable,sizeof(enable),&reply,sizeof(reply)))!=0)return r;
	if((r=mptsas_reply_status(&reply,sizeof(reply),MPTSAS_FUNCTION_PORT_ENABLE,sizeof(reply)))!=0)return r;
	if((r=mptsas_setup_replies(h))!=0)return r;
	if(mptsas_is_quiescing(h))return ECANCELED;
	mptsas_set_online(h,true);
	return 0;
}

static int mptsas_reply_frame(mptsas_host*h,uint32_t value,mptsas_scsi_reply**reply){
	dma_addr_t address;
	size_t offset;
	if(!(value&MPTSAS_REPLY_ADDRESS_BIT))return ENOENT;
	address=((dma_addr_t)(value&~MPTSAS_REPLY_ADDRESS_BIT))<<1;
	if(address<h->replies_dma||address-h->replies_dma>=h->reply_count*h->reply_size)return EPROTO;
	offset=(size_t)(address-h->replies_dma);
	if(offset%h->reply_size)return EPROTO;
	*reply=(mptsas_scsi_reply*)(h->replies+offset);
	return 0;
}

static void mptsas_recycle_reply(mptsas_host*h,mptsas_scsi_reply*reply){
	dma_addr_t address=h->replies_dma+(dma_addr_t)((uint8_t*)reply-h->replies);
	mptsas_write(h,MPTSAS_REPLY_FIFO,(uint32_t)address);
}

static int mptsas_wait_reply(mptsas_host*h,uint32_t context,mptsas_scsi_reply**frame){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+MPTSAS_COMMAND_TIMEOUT_MS:0;
	unsigned long spins=100000000UL;
	for(;;){
		uint32_t value=mptsas_read(h,MPTSAS_REPLY_FIFO);
		if(value!=UINT32_MAX){
			mptsas_scsi_reply*reply;
			int r;
			if(!(value&MPTSAS_REPLY_ADDRESS_BIT)){
				if(value==context)return 0;
			}else{
				if((r=mptsas_reply_frame(h,value,&reply))!=0)return r;
				if(reply->context==context){
					*frame=reply;
					return 0;
				}
				mptsas_recycle_reply(h,reply);
			}
		}
		if(deadline&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		if(!deadline&&!spins--)return ETIMEDOUT;
		if(sched_is_enabled()&&timer_is_initialized())task_yield();
		else cpu_relax();
	}
}

static int mptsas_scsi_status(scsi_command*command,mptsas_scsi_reply*reply){
	uint32_t transferred,sense_count=0;
	uint16_t ioc_status;
	if(unlikely(reply->function!=MPTSAS_FUNCTION_SCSI_IO||
		(size_t)reply->message_length*4U<sizeof(*reply)))return EPROTO;
	transferred=reply->transfer_count;
	ioc_status=reply->ioc_status&MPTSAS_IOC_STATUS_MASK;
	command->resid=transferred<=command->data_len?command->data_len-transferred:command->data_len;
	if(reply->scsi_state&MPTSAS_SCSI_STATE_AUTOSENSE_VALID)
		sense_count=MIN(reply->sense_count,sizeof(command->sense));
	if(sense_count)memcpy(command->sense,((mptsas_host*)command->device->host->hostdata)->sense,sense_count);
	command->sense_len=sense_count;
	if(ioc_status==MPTSAS_IOC_BUSY)return EBUSY;
	if(ioc_status==MPTSAS_IOC_DEVICE_NOT_THERE)return ENODEV;
	if(ioc_status!=MPTSAS_IOC_SUCCESS&&ioc_status!=MPTSAS_IOC_RECOVERED_ERROR&&ioc_status!=MPTSAS_IOC_DATA_UNDERRUN)return EIO;
	if(reply->scsi_status==MPTSAS_SCSI_GOOD)return 0;
	if(reply->scsi_status==MPTSAS_SCSI_BUSY)return EBUSY;
	if(reply->scsi_status==MPTSAS_SCSI_RESERVATION_CONFLICT)return EACCES;
	return EIO;
}

static int mptsas_queuecommand(scsi_command*command){
	mptsas_host*h;
	mptsas_scsi_request*request;
	mptsas_scsi_reply*reply=NULL;
	dma_addr_t data_dma=0;
	dma_direction direction=DMA_TO_DEVICE;
	bool data_mapped=false,release_safe=true,data_sync_safe=true;
	uint32_t context;
	int r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	command->sense_len=0,command->resid=0;
	h=command->device->host->hostdata;
	if(unlikely(!h))return EINVAL;
	if(unlikely(!mptsas_is_online(h)||mptsas_is_quiescing(h)))return ENODEV;
	if(unlikely(command->device->target>=h->max_devices||command->device->lun||
		!command->cdb_len||command->cdb_len>SCSI_MAX_CDB_SIZE||
		(command->data_len&&!command->data)||(command->direction==SCSI_DATA_NONE&&command->data_len)||
		command->direction>SCSI_DATA_FROM_DEVICE||command->crypt_key||command->crypt_keyslot))return EINVAL;
	if(unlikely(command->data_len>MPTSAS_SGE_LENGTH_MASK))return E2BIG;
	if((r=mutex_lock(&h->command_lock))!=0)return r;
	if(unlikely(!mptsas_is_online(h)||mptsas_is_quiescing(h))){
		mutex_unlock(&h->command_lock);
		return ENODEV;
	}
	request=(mptsas_scsi_request*)h->request;
	memzero(h->request,MPTSAS_REQUEST_SIZE);
	context=++h->context;
	if(!context)context=++h->context;
	request->target=(uint8_t)command->device->target;
	request->function=MPTSAS_FUNCTION_SCSI_IO;
	request->cdb_length=(uint8_t)command->cdb_len;
	request->sense_length=MPTSAS_SENSE_SIZE;
	request->context=context;
	request->control=command->direction==SCSI_DATA_FROM_DEVICE?MPTSAS_CONTROL_READ:
		command->direction==SCSI_DATA_TO_DEVICE?MPTSAS_CONTROL_WRITE:0;
	request->data_length=(uint32_t)command->data_len;
	request->sense_address=(uint32_t)h->sense_dma;
	memcpy(request->cdb,command->cdb,command->cdb_len);
	if(command->data_len){
		direction=command->direction==SCSI_DATA_FROM_DEVICE?DMA_FROM_DEVICE:DMA_TO_DEVICE;
		data_dma=dma_map_single(h->dma_dev,command->data,command->data_len,direction);
		if(unlikely(data_dma==UINT64_MAX)){r=EFAULT;goto done;}
		data_mapped=true;
		if(unlikely(mptsas_dma32(data_dma)!=0)){r=EOVERFLOW;goto unmap;}
	}
	{
		mptsas_sge*sg=(mptsas_sge*)(h->request+sizeof(*request));
		sg->flags_length=MPTSAS_SGE_LAST|MPTSAS_SGE_END_BUFFER|MPTSAS_SGE_END_LIST|
			MPTSAS_SGE_SIMPLE|(uint32_t)command->data_len;
		if(command->direction==SCSI_DATA_TO_DEVICE)sg->flags_length|=MPTSAS_SGE_HOST_TO_IOC;
		sg->address32=(uint32_t)data_dma;
	}
	memzero(h->sense,MPTSAS_SENSE_SIZE);
	if(data_mapped)dma_sync_single_for_device(h->dma_dev,data_dma,command->data_len,direction);
	mem_barrier();
	mptsas_write(h,MPTSAS_REQUEST_POST_FIFO,(uint32_t)h->request_dma);
	r=mptsas_wait_reply(h,context,&reply);
	if(r==ETIMEDOUT){
		int recover=mptsas_reset_controller(h);
		mptsas_set_online(h,false);
		if(recover){
			log_warn("%s MPT reset failed after timeout: %s",h->pdev->name,strerror(recover));
			pci_clear_master(h->pdev);
			data_sync_safe=false;
		}else if(mptsas_initialize(h)!=0){
			pci_clear_master(h->pdev);
			data_sync_safe=false;
		}
	}
	if(reply&&r==0){
		if(data_mapped&&command->direction==SCSI_DATA_FROM_DEVICE)
			dma_sync_single_for_cpu(h->dma_dev,data_dma,command->data_len,direction);
		r=mptsas_scsi_status(command,reply);
		mptsas_recycle_reply(h,reply);
	}else if(data_mapped&&data_sync_safe&&command->direction==SCSI_DATA_FROM_DEVICE)
		dma_sync_single_for_cpu(h->dma_dev,data_dma,command->data_len,direction);
	command->resid=r?command->data_len:command->resid;
unmap:
	if(data_mapped&&release_safe)dma_unmap_single(h->dma_dev,data_dma,command->data_len,direction);
done:
	command->result=r;
	mutex_unlock(&h->command_lock);
	return 0;
}

static int mptsas_host_reset(scsi_host*host){
	mptsas_host*h=host?host->hostdata:NULL;
	int r;
	if(!h)return EINVAL;
	if(mptsas_is_quiescing(h))return ENODEV;
	if((r=mutex_lock_uninterruptible(&h->command_lock))!=0)return r;
	if(mptsas_is_quiescing(h))r=ENODEV;
	else{
		pci_set_master(h->pdev);
		r=mptsas_initialize(h);
	}
	mutex_unlock(&h->command_lock);
	return r;
}

static const scsi_host_template mptsas_template={
	.name="mptsas1068",
	.queuecommand=mptsas_queuecommand,
	.host_reset=mptsas_host_reset,
};

static void mptsas_free_dma(mptsas_host*h){
	if(!h)return;
	if(h->replies)dma_free_coherent(h->dma_dev,h->reply_count*h->reply_size,h->replies,h->replies_dma);
	if(h->sense)dma_free_coherent(h->dma_dev,MPTSAS_SENSE_SIZE,h->sense,h->sense_dma);
	if(h->request)dma_free_coherent(h->dma_dev,MPTSAS_REQUEST_SIZE,h->request,h->request_dma);
	h->replies=NULL,h->sense=NULL,h->request=NULL;
}

static int mptsas_probe(pci_dev*pdev,const struct pci_device_id*id){
	mptsas_host*h;
	scsi_host*host;
	int r;
	unsigned bar=MPTSAS_BAR_MMIO;
	(void)id;
	if(unlikely(!pdev||!(pdev->resource[bar].flags&PCI_RESOURCE_MEM)||
		pci_resource_len(pdev,bar)<MPTSAS_MMIO_SIZE))return ENODEV;
	if((r=pci_enable_device(pdev))!=0)return r;
	if(unlikely(!(host=scsi_host_alloc(&mptsas_template,sizeof(*h))))){r=ENOMEM;goto disable;}
	h=host->hostdata;
	h->pdev=pdev,h->dma_dev=pci_dma_device(pdev),h->scsi=host;
	h->mmio=pci_iomap(pdev,bar);
	if(!h->mmio){r=EFAULT;goto free_host;}
	if((r=dma_set_mask_and_coherent(h->dma_dev,UINT32_MAX))!=0)goto free_host;
	mutex_init(&h->command_lock,"mptsas-command");
	if(!(h->request=dma_alloc_coherent(h->dma_dev,MPTSAS_REQUEST_SIZE,&h->request_dma))||
		!(h->sense=dma_alloc_coherent(h->dma_dev,MPTSAS_SENSE_SIZE,&h->sense_dma))){r=ENOMEM;goto free_host;}
	h->reply_size=MPTSAS_REPLY_SIZE,h->reply_count=MPTSAS_REPLY_COUNT;
	if(!(h->replies=dma_alloc_coherent(h->dma_dev,h->reply_count*h->reply_size,&h->replies_dma))){r=ENOMEM;goto free_host;}
	if(mptsas_dma32(h->request_dma)!=0||mptsas_dma32(h->sense_dma)!=0||mptsas_dma32(h->replies_dma)!=0){r=EOVERFLOW;goto free_host;}
	pci_set_master(pdev);
	if((r=mptsas_initialize(h))!=0)goto disable_master;
	host->max_id=h->max_devices,host->max_lun=1,host->max_sectors=128;
	if((r=scsi_add_host(host,pci_dma_device(pdev)))!=0)goto disable_master;
	pci_set_drvdata(pdev,host);
	if((r=scsi_scan_host(host))!=0&&r!=ENODEV)log_warn("%s MPT scan failed: %s",pdev->name,strerror(r));
	log_info("%s: MPT SAS1068 host %u",pdev->name,host->host_no);
	return 0;
disable_master:
	mptsas_set_online(h,false);
	pci_clear_master(pdev);
free_host:
	if(host){
		mptsas_free_dma(h);
		scsi_host_free(host);
	}
	pci_clear_master(pdev);
disable:
	pci_disable_device(pdev);
	return r;
}

static int mptsas_quiesce(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	mptsas_host*h=host?host->hostdata:NULL;
	int r;
	if(!h)return 0;
	mptsas_set_quiescing(h,true);
	mptsas_set_online(h,false);
	if((r=mutex_lock_uninterruptible(&h->command_lock))!=0)return r;
	mptsas_set_quiescing(h,true);
	mptsas_set_online(h,false);
	r=mptsas_reset_controller(h);
	mutex_unlock(&h->command_lock);
	return r;
}

static void mptsas_release_hardware(mptsas_host*h){
	if(!h)return;
	pci_clear_master(h->pdev);
	pci_disable_device(h->pdev);
	pci_set_drvdata(h->pdev,NULL);
}

static int mptsas_deferred_release(void*argument){
	scsi_host*host=argument;
	mptsas_host*h=host?host->hostdata:NULL;
	int r;
	if(!h)return EINVAL;
	while((r=scsi_remove_host(host))==EBUSY)task_msleep(100U);
	if(r)return r;
	mptsas_free_dma(h);
	mptsas_release_hardware(h);
	scsi_host_free(host);
	return 0;
}

static void mptsas_remove(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	mptsas_host*h;
	int r;
	if(!host)return;
	h=host->hostdata;
	(void)mptsas_quiesce(pdev);
	r=scsi_remove_host(host);
	if(r){
		task*worker=task_create_kernel("mptsas-remove",mptsas_deferred_release,host);
		if(worker&&task_start(worker)==0)return;
		if(worker)task_free(worker);
		log_warn("%s MPT host removal deferred: %s",pdev->name,strerror(r));
		return;
	}
	mptsas_free_dma(h);
	mptsas_release_hardware(h);
	scsi_host_free(host);
}

static const struct pci_device_id mptsas_ids[]={
	{.vendor=MPTSAS_VENDOR_LSI,.device=MPTSAS_DEVICE_1068,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=MPTSAS_VENDOR_LSI,.device=MPTSAS_DEVICE_1068E,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static pci_driver mptsas_driver={
	.name="mptsas1068",
	.id_table=mptsas_ids,
	.probe=mptsas_probe,
	.quiesce=mptsas_quiesce,
	.remove=mptsas_remove,
};

REGISTER_PCI_DRIVER(mptsas_driver);
