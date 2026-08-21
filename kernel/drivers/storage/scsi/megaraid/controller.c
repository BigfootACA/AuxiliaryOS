/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Polled MFI host for QEMU's MegaRAID 1078 and Gen2 adapters. */

#define TAG "megaraid"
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
#include"megaraid-protocol.h"

typedef struct megaraid_host megaraid_host;

struct megaraid_host{
	pci_dev*pdev;
	device*dma_dev;
	uint8_t*mmio;
	scsi_host*scsi;
	uint8_t*frame;
	dma_addr_t frame_dma;
	uint8_t*sense;
	dma_addr_t sense_dma;
	megaraid_ld_list*ld_list;
	dma_addr_t ld_list_dma;
	uint32_t*reply_queue;
	dma_addr_t reply_dma;
	uint32_t*producer;
	dma_addr_t producer_dma;
	uint32_t*consumer;
	dma_addr_t consumer_dma;
	uint32_t reply_entries;
	uint32_t max_commands;
	mutex command_lock;
	bool gen2;
	bool online;
	bool logical_drive[256];
};

static bool megaraid_is_online(megaraid_host*h){
	return h&&__atomic_load_n(&h->online,__ATOMIC_ACQUIRE);
}

static void megaraid_set_online(megaraid_host*h,bool online){
	__atomic_store_n(&h->online,online,__ATOMIC_RELEASE);
}

static uint32_t megaraid_read(megaraid_host*h,unsigned offset){
	return mmio_read32(h->mmio+offset);
}

static void megaraid_write(megaraid_host*h,unsigned offset,uint32_t value){
	mmio_write32(h->mmio+offset,value);
}

static int megaraid_dma32(dma_addr_t address){
	return address<=UINT32_MAX?0:EOVERFLOW;
}

static int megaraid_fire(megaraid_host*h){
	dma_addr_t address=h->frame_dma;
	if(unlikely((address&31U)!=0||megaraid_dma32(address)!=0))return EOVERFLOW;
	megaraid_write(h,MEGARAID_REG_INBOUND_QUEUE,(uint32_t)address|1U);
	mem_barrier();
	return 0;
}

static int megaraid_transition_ready(megaraid_host*h){
	uint32_t absolute=megaraid_read(h,MEGARAID_REG_FW_STATUS);
	uint32_t state=absolute&MEGARAID_STATE_MASK;
	while(state!=MEGARAID_STATE_READY){
		uint32_t request=0;
		switch(state){
			case MEGARAID_STATE_WAIT_HANDSHAKE:
				request=MEGARAID_INIT_CLEAR_HANDSHAKE|MEGARAID_INIT_HOTPLUG;
				break;
			case MEGARAID_STATE_BOOT_MESSAGE:
				request=MEGARAID_INIT_HOTPLUG;
				break;
			case MEGARAID_STATE_OPERATIONAL:
				megaraid_write(h,MEGARAID_REG_OUTBOUND_INTR_MASK,UINT32_MAX);
				request=MEGARAID_RESET_FLAGS;
				break;
			case MEGARAID_STATE_UNDEFINED:
			case MEGARAID_STATE_BB_INIT:
			case MEGARAID_STATE_FW_INIT:
			case MEGARAID_STATE_FW_INIT_2:
			case MEGARAID_STATE_DEVICE_SCAN:
			case MEGARAID_STATE_FLUSH_CACHE:
				break;
			case MEGARAID_STATE_FAULT:return ENODEV;
			default:return EPROTO;
		}
		if(request)megaraid_write(h,MEGARAID_REG_INBOUND_DOORBELL,request);
		for(unsigned wait=0;wait<500U;wait++){
			uint32_t current=megaraid_read(h,MEGARAID_REG_FW_STATUS);
			if(current!=absolute){
				absolute=current;
				break;
			}
			usleep(20000);
		}
		if((absolute&MEGARAID_STATE_MASK)==state)return ETIMEDOUT;
		state=absolute&MEGARAID_STATE_MASK;
	}
	return 0;
}

static int megaraid_wait(megaraid_host*h){
	megaraid_header*header=(megaraid_header*)h->frame;
	uint64_t deadline=0;
	unsigned long spins=100000000UL;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+MEGARAID_COMMAND_TIMEOUT_MS;
	while(header->command_status==MEGARAID_MFI_CMD_STATUS_INVALID){
		if(deadline&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		if(!deadline&&!spins--)return ETIMEDOUT;
		if(sched_is_enabled()&&timer_is_initialized())task_yield();
		else cpu_relax();
	}
	if(header->command_status!=0)return EIO;
	if(header->scsi_status)return EIO;
	return 0;
}

static int megaraid_adapter_reset(megaraid_host*h){
	uint32_t state;
	if(unlikely(!h||!h->mmio))return EINVAL;
	if(h->gen2){
		static const uint32_t sequence[]={0U,4U,0xbU,2U,7U,0xdU};
		uint32_t diagnostic=0;
		for(unsigned index=0;index<ARRAY_SIZE(sequence);index++)
			megaraid_write(h,MEGARAID_REG_SEQUENCE,sequence[index]);
		for(unsigned wait=0;wait<100U;wait++){
			diagnostic=megaraid_read(h,MEGARAID_REG_DIAGNOSTIC);
			if(diagnostic&MEGARAID_DIAG_WRITE_ENABLE)break;
			usleep(10000);
		}
		if(!(diagnostic&MEGARAID_DIAG_WRITE_ENABLE))return ETIMEDOUT;
		megaraid_write(h,MEGARAID_REG_DIAGNOSTIC,diagnostic|MEGARAID_DIAG_RESET_ADAPTER);
		for(unsigned wait=0;wait<1000U;wait++){
			diagnostic=megaraid_read(h,MEGARAID_REG_DIAGNOSTIC);
			if(!(diagnostic&MEGARAID_DIAG_RESET_ADAPTER))break;
			usleep(10000);
		}
		if(diagnostic&MEGARAID_DIAG_RESET_ADAPTER)return ETIMEDOUT;
	}else{
		/* QEMU implements the ready transition; real 1078 firmware also
		 * consumes the adapter-reset bit before accepting RESET_FLAGS. */
		megaraid_write(h,MEGARAID_REG_INBOUND_DOORBELL,MEGARAID_INIT_ADP_RESET);
		megaraid_write(h,MEGARAID_REG_INBOUND_DOORBELL,MEGARAID_RESET_FLAGS);
	}
	for(unsigned wait=0;wait<500U;wait++){
		state=megaraid_read(h,MEGARAID_REG_FW_STATUS)&MEGARAID_STATE_MASK;
		if(state==MEGARAID_STATE_READY)return 0;
		if(state==MEGARAID_STATE_FAULT)return ENODEV;
		usleep(10000);
	}
	return ETIMEDOUT;
}

static void megaraid_sge(megaraid_host*h,uint8_t*sgl,dma_addr_t address,size_t length){
	if(h->gen2){
		megaraid_sge64*sge=(megaraid_sge64*)sgl;
		sge->address=address,sge->length=(uint32_t)length;
	}else{
		megaraid_sge32*sge=(megaraid_sge32*)sgl;
		sge->address=(uint32_t)address,sge->length=(uint32_t)length;
	}
}

static uint16_t megaraid_be16(const uint8_t*data){
	return ((uint16_t)data[0]<<8)|data[1];
}

static uint32_t megaraid_be32(const uint8_t*data){
	return ((uint32_t)data[0]<<24)|((uint32_t)data[1]<<16)|((uint32_t)data[2]<<8)|data[3];
}

static uint64_t megaraid_be64(const uint8_t*data){
	return ((uint64_t)megaraid_be32(data)<<32)|megaraid_be32(data+4);
}

static bool megaraid_read_write_cdb(
	const uint8_t*cdb,unsigned cdb_len,uint64_t*lba,uint32_t*blocks,
	scsi_data_direction*direction
){
	if(!cdb||!lba||!blocks||!direction)return false;
	switch(cdb[0]){
		case SCSI_OP_READ_10:
		case SCSI_OP_WRITE_10:
			if(cdb_len<10U)return false;
			*lba=megaraid_be32(cdb+2),*blocks=megaraid_be16(cdb+7);
			*direction=cdb[0]==SCSI_OP_READ_10?SCSI_DATA_FROM_DEVICE:SCSI_DATA_TO_DEVICE;
			return true;
		case SCSI_OP_READ_16:
		case SCSI_OP_WRITE_16:
			if(cdb_len<16U)return false;
			*lba=megaraid_be64(cdb+2),*blocks=megaraid_be32(cdb+10);
			*direction=cdb[0]==SCSI_OP_READ_16?SCSI_DATA_FROM_DEVICE:SCSI_DATA_TO_DEVICE;
			return *blocks!=0;
		default:return false;
	}
}

static int megaraid_submit_init(megaraid_host*h){
	megaraid_init_frame*frame=(megaraid_init_frame*)h->frame;
	megaraid_init_queue_info*queue=(megaraid_init_queue_info*)(h->frame+MEGARAID_FRAME_SIZE);
	memzero(h->frame,MEGARAID_FRAME_STORAGE);
	frame->command=MEGARAID_MFI_CMD_INIT;
	frame->command_status=MEGARAID_MFI_CMD_STATUS_INVALID;
	frame->flags=MEGARAID_FRAME_DONT_POST;
	frame->data_length=sizeof(*queue);
	frame->queue_info_low=(uint32_t)(h->frame_dma+MEGARAID_FRAME_SIZE);
	frame->queue_info_high=0;
	queue->reply_entries=h->reply_entries;
	queue->reply_queue_low=(uint32_t)h->reply_dma;
	queue->producer_low=(uint32_t)h->producer_dma;
	queue->consumer_low=(uint32_t)h->consumer_dma;
	mem_barrier();
	if(megaraid_fire(h)!=0)return EOVERFLOW;
	return megaraid_wait(h);
}

static int megaraid_submit_dcmd(megaraid_host*h,uint32_t opcode,size_t length){
	megaraid_dcmd_frame*frame=(megaraid_dcmd_frame*)h->frame;
	if(unlikely(!length||length>UINT32_MAX))return EINVAL;
	memzero(h->frame,MEGARAID_FRAME_STORAGE);
	frame->command=MEGARAID_MFI_CMD_DCMD;
	frame->command_status=MEGARAID_MFI_CMD_STATUS_INVALID;
	frame->sge_count=1;
	frame->flags=MEGARAID_FRAME_DONT_POST|(h->gen2?MEGARAID_FRAME_SGL64:0)|MEGARAID_FRAME_DIR_READ;
	frame->data_length=(uint32_t)length;
	frame->opcode=opcode;
	megaraid_sge(h,frame->sgl,h->ld_list_dma,length);
	mem_barrier();
	if(megaraid_fire(h)!=0)return EOVERFLOW;
	return megaraid_wait(h);
}

static int megaraid_discover(megaraid_host*h){
	uint32_t count;
	memzero(h->logical_drive,sizeof(h->logical_drive));
	if(unlikely(megaraid_submit_dcmd(h,MEGARAID_DCMD_LD_GET_LIST,sizeof(*h->ld_list))!=0))return EIO;
	count=MIN(h->ld_list->count,MEGARAID_MAX_LOGICAL_DRIVES);
	for(uint32_t i=0;i<count;i++){
		uint32_t reference=h->ld_list->entries[i].reference;
		unsigned target=reference&0xffU;
		h->logical_drive[target]=true;
	}
	return 0;
}

static int megaraid_recover(megaraid_host*h){
	int r;
	if(unlikely(!h))return EINVAL;
	megaraid_set_online(h,false);
	if((r=megaraid_adapter_reset(h))!=0)return r;
	if((r=megaraid_submit_init(h))!=0)return r;
	if((r=megaraid_discover(h))!=0)return r;
	megaraid_set_online(h,true);
	return 0;
}

static int megaraid_host_reset(scsi_host*host){
	megaraid_host*h=host?host->hostdata:NULL;
	int r;
	if(unlikely(!h))return EINVAL;
	if(unlikely(!megaraid_is_online(h)))return ENODEV;
	if((r=mutex_lock_uninterruptible(&h->command_lock))!=0)return r;
	if(megaraid_is_online(h))r=megaraid_recover(h);
	else r=ENODEV;
	mutex_unlock(&h->command_lock);
	return r;
}

static int megaraid_queuecommand(scsi_command*command){
	megaraid_host*h;
	megaraid_pthru_frame*frame;
	megaraid_io_frame*io;
	megaraid_header*header;
	dma_addr_t data_dma=0;
	dma_direction direction=DMA_TO_DEVICE;
	scsi_data_direction cdb_direction=SCSI_DATA_NONE;
	uint64_t lba=0;
	uint32_t blocks=0;
	uint8_t*sgl;
	bool use_io,data_mapped=false,release_safe=true,data_sync_safe=true;
	int r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	command->sense_len=0,command->resid=0;
	h=command->device->host->hostdata;
	if(unlikely(!h))return EINVAL;
	if(unlikely(!megaraid_is_online(h)))return ENODEV;
	if(unlikely(command->device->target>=256U||command->device->lun>UINT8_MAX||
		!h->logical_drive[command->device->target]||!command->cdb_len||command->cdb_len>SCSI_MAX_CDB_SIZE||
		(command->data_len&&!command->data)||(command->direction==SCSI_DATA_NONE&&command->data_len)||
		command->direction>SCSI_DATA_FROM_DEVICE||command->data_len>UINT32_MAX||
		command->crypt_key||command->crypt_keyslot))return EINVAL;
	use_io=megaraid_read_write_cdb(command->cdb,command->cdb_len,&lba,&blocks,&cdb_direction);
	if(use_io&&command->direction!=cdb_direction)return EINVAL;
	if((r=mutex_lock(&h->command_lock))!=0)return r;
	if(unlikely(!megaraid_is_online(h))){
		mutex_unlock(&h->command_lock);
		return ENODEV;
	}
	if(use_io&&(
		command->device->lun!=0||!blocks||!command->device->sector_size||
		blocks>SIZE_MAX/command->device->sector_size||
		command->data_len!=(size_t)blocks*command->device->sector_size
	))use_io=false;
	memzero(h->frame,MEGARAID_FRAME_STORAGE);
	if(use_io){
		io=(megaraid_io_frame*)h->frame;
		header=&io->header;
		io->header.command=command->direction==SCSI_DATA_FROM_DEVICE?MEGARAID_MFI_CMD_LD_READ:MEGARAID_MFI_CMD_LD_WRITE;
		io->header.command_status=MEGARAID_MFI_CMD_STATUS_INVALID;
		io->header.target=(uint8_t)command->device->target;
		io->header.lun=(uint8_t)command->device->lun;
		io->header.data_length=blocks;
		io->header.flags=MEGARAID_FRAME_DONT_POST|(h->gen2?MEGARAID_FRAME_SGL64:0);
		io->header.sense_length=MEGARAID_SENSE_SIZE;
		io->sense_address_low=(uint32_t)h->sense_dma;
		io->sense_address_high=(uint32_t)(h->sense_dma>>32);
		io->start_lba=lba;
		sgl=io->sgl;
	}else{
		frame=(megaraid_pthru_frame*)h->frame;
		header=&frame->header;
		frame->header.command=MEGARAID_MFI_CMD_LD_SCSI_IO;
		frame->header.command_status=MEGARAID_MFI_CMD_STATUS_INVALID;
		frame->header.target=(uint8_t)command->device->target;
		frame->header.lun=(uint8_t)command->device->lun;
		frame->header.cdb_length=(uint8_t)command->cdb_len;
		frame->header.flags=MEGARAID_FRAME_DONT_POST|(h->gen2?MEGARAID_FRAME_SGL64:0);
		frame->header.data_length=(uint32_t)command->data_len;
		frame->header.sense_length=MEGARAID_SENSE_SIZE;
		frame->sense_address_low=(uint32_t)h->sense_dma;
		frame->sense_address_high=(uint32_t)(h->sense_dma>>32);
		memcpy(frame->cdb,command->cdb,command->cdb_len);
		sgl=frame->sgl;
	}
	if(command->data_len){
		direction=command->direction==SCSI_DATA_FROM_DEVICE?DMA_FROM_DEVICE:DMA_TO_DEVICE;
		data_dma=dma_map_single(h->dma_dev,command->data,command->data_len,direction);
		if(unlikely(data_dma==UINT64_MAX)){r=EFAULT;goto done;}
		data_mapped=true;
		if(unlikely(!h->gen2&&megaraid_dma32(data_dma)!=0)){
			r=EOVERFLOW;
			goto unmap;
		}
		header->sge_count=1;
		header->flags|=command->direction==SCSI_DATA_FROM_DEVICE?MEGARAID_FRAME_DIR_READ:MEGARAID_FRAME_DIR_WRITE;
		megaraid_sge(h,sgl,data_dma,command->data_len);
	}
	memzero(h->sense,MEGARAID_SENSE_SIZE);
	if(command->data_len)dma_sync_single_for_device(h->dma_dev,data_dma,command->data_len,direction);
	mem_barrier();
	r=megaraid_fire(h);
	if(!r)r=megaraid_wait(h);
	if(r==ETIMEDOUT){
		int recover=megaraid_recover(h);
		if(recover){
			log_warn("%s recovery failed after timeout: %s",h->pdev->name,strerror(recover));
			pci_clear_master(h->pdev);
			data_sync_safe=false;
		}
	}
	if(release_safe&&data_sync_safe&&command->data_len&&command->direction==SCSI_DATA_FROM_DEVICE)
		dma_sync_single_for_cpu(h->dma_dev,data_dma,command->data_len,direction);
	command->resid=r?command->data_len:0;
	command->sense_len=release_safe&&data_sync_safe&&r!=ETIMEDOUT&&header->scsi_status==MEGARAID_SCSI_STATUS_CHECK?
		MIN((size_t)header->sense_length,sizeof(command->sense)):0;
	if(command->sense_len)memcpy(command->sense,h->sense,command->sense_len);
unmap:
	if(data_mapped&&release_safe)dma_unmap_single(h->dma_dev,data_dma,command->data_len,direction);
done:
	command->result=r;
	mutex_unlock(&h->command_lock);
	return 0;
}

static const scsi_host_template megaraid_template={
	.name="megaraid",
	.queuecommand=megaraid_queuecommand,
	.host_reset=megaraid_host_reset,
};

static int megaraid_find_bar(pci_dev*pdev,unsigned*bar){
	if(unlikely(!pdev||!bar))return EINVAL;
	for(unsigned index=0;index<PCI_NUM_BARS;index++)if(
		(pdev->resource[index].flags&PCI_RESOURCE_MEM)&&
		pci_resource_len(pdev,index)>=MEGARAID_MMIO_SIZE
	){
		*bar=index;
		return 0;
	}
	return ENODEV;
}

static void megaraid_free_dma(megaraid_host*h){
	if(!h)return;
	if(h->consumer)dma_free_coherent(h->dma_dev,sizeof(*h->consumer),h->consumer,h->consumer_dma);
	if(h->producer)dma_free_coherent(h->dma_dev,sizeof(*h->producer),h->producer,h->producer_dma);
	if(h->reply_queue)dma_free_coherent(h->dma_dev,h->reply_entries*sizeof(*h->reply_queue),h->reply_queue,h->reply_dma);
	if(h->ld_list)dma_free_coherent(h->dma_dev,sizeof(*h->ld_list),h->ld_list,h->ld_list_dma);
	if(h->sense)dma_free_coherent(h->dma_dev,MEGARAID_SENSE_SIZE,h->sense,h->sense_dma);
	if(h->frame)dma_free_coherent(h->dma_dev,MEGARAID_FRAME_STORAGE,h->frame,h->frame_dma);
	h->consumer=NULL,h->producer=NULL,h->reply_queue=NULL,h->ld_list=NULL,h->sense=NULL,h->frame=NULL;
}

static int megaraid_probe(pci_dev*pdev,const struct pci_device_id*id){
	megaraid_host*h;
	scsi_host*host;
	unsigned bar;
	unsigned scanned=0;
	int r;
	if(unlikely(!pdev||!id))RET(EINVAL);
	if((r=megaraid_find_bar(pdev,&bar))!=0)return r;
	if((r=pci_enable_device(pdev))!=0)return r;
	if(unlikely(!(host=scsi_host_alloc(&megaraid_template,sizeof(*h))))){r=ENOMEM;goto disable;}
	h=host->hostdata;
	h->pdev=pdev,h->dma_dev=pci_dma_device(pdev),h->scsi=host;
	h->gen2=pdev->device==MEGARAID_DEVICE_GEN2||pdev->device==MEGARAID_DEVICE_GEN2_0079;
	h->mmio=pci_iomap(pdev,bar);
	if(unlikely(!h->mmio)){r=EFAULT;goto free_host;}
	if(h->gen2){
		if((r=dma_set_mask(h->dma_dev,UINT64_MAX))!=0)goto free_host;
		if((r=dma_set_coherent_mask(h->dma_dev,UINT32_MAX))!=0)goto free_host;
	}else if((r=dma_set_mask_and_coherent(h->dma_dev,UINT32_MAX))!=0)goto free_host;
	pci_set_master(pdev);
	mutex_init(&h->command_lock,"megaraid-command");
	if((r=megaraid_transition_ready(h))!=0)goto free_host;
	h->max_commands=megaraid_read(h,MEGARAID_REG_FW_STATUS)&0xffffU;
	if(h->max_commands<2U)h->max_commands=MEGARAID_MAX_COMMANDS;
	h->max_commands=MIN(h->max_commands-1U,MEGARAID_MAX_COMMANDS);
	h->reply_entries=h->max_commands+1U;
	h->frame=dma_alloc_coherent(h->dma_dev,MEGARAID_FRAME_STORAGE,&h->frame_dma);
	h->sense=dma_alloc_coherent(h->dma_dev,MEGARAID_SENSE_SIZE,&h->sense_dma);
	h->ld_list=dma_alloc_coherent(h->dma_dev,sizeof(*h->ld_list),&h->ld_list_dma);
	h->reply_queue=dma_alloc_coherent(h->dma_dev,h->reply_entries*sizeof(*h->reply_queue),&h->reply_dma);
	h->producer=dma_alloc_coherent(h->dma_dev,sizeof(*h->producer),&h->producer_dma);
	h->consumer=dma_alloc_coherent(h->dma_dev,sizeof(*h->consumer),&h->consumer_dma);
	if(unlikely(!h->frame||!h->sense||!h->ld_list||!h->reply_queue||!h->producer||!h->consumer)){
		r=ENOMEM;
		goto free_host;
	}
	for(unsigned i=0;i<6;i++){
		dma_addr_t address=((dma_addr_t[]){h->frame_dma,h->sense_dma,h->ld_list_dma,h->reply_dma,h->producer_dma,h->consumer_dma})[i];
		if(megaraid_dma32(address)!=0){r=EOVERFLOW;goto free_host;}
	}
	memzero(h->reply_queue,h->reply_entries*sizeof(*h->reply_queue));
	*h->producer=0,*h->consumer=0;
	if((r=megaraid_submit_init(h))!=0)goto free_host;
	if((r=megaraid_discover(h))!=0)goto free_host;
	megaraid_set_online(h,true);
	host->max_id=256,host->max_lun=SCSI_MAX_LUNS,host->max_sectors=128;
	if((r=scsi_add_host(host,pci_dma_device(pdev)))!=0)goto disable_master;
	pci_set_drvdata(pdev,host);
	for(unsigned target=0;target<256U;target++)if(h->logical_drive[target]){
		int scan=scsi_scan_target(host,target,0,NULL);
		if(!scan)scanned++;
		else if(scan!=ENODEV)log_warn("%s logical drive %u scan failed: %s",pdev->name,target,strerror(scan));
	}
	log_info("%s: MegaRAID MFI %s, %u logical drives",pdev->name,h->gen2?"Gen2":"1078",scanned);
	return 0;
disable_master:
	megaraid_set_online(h,false);
	pci_clear_master(pdev);
free_host:
	if(host){
		megaraid_free_dma(h);
		scsi_host_free(host);
	}
	pci_clear_master(pdev);
disable:
	pci_disable_device(pdev);
	return r;
}

static int megaraid_quiesce(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	megaraid_host*h=host?host->hostdata:NULL;
	int r;
	if(!h)return 0;
	megaraid_set_online(h,false);
	if((r=mutex_lock_uninterruptible(&h->command_lock))!=0)return r;
	megaraid_set_online(h,false);
	megaraid_write(h,MEGARAID_REG_OUTBOUND_INTR_MASK,UINT32_MAX);
	r=megaraid_adapter_reset(h);
	mutex_unlock(&h->command_lock);
	return r;
}

static void megaraid_release_hardware(megaraid_host*h){
	if(!h)return;
	pci_clear_master(h->pdev);
	pci_disable_device(h->pdev);
	pci_set_drvdata(h->pdev,NULL);
}

static int megaraid_deferred_release(void*argument){
	scsi_host*host=argument;
	megaraid_host*h;
	int r;
	if(unlikely(!host||!(h=host->hostdata)))return EINVAL;
	while((r=scsi_remove_host(host))==EBUSY)task_msleep(100U);
	if(r){
		log_warn("%s deferred MegaRAID host removal failed: %s",h->pdev->name,strerror(r));
		return r;
	}
	megaraid_free_dma(h);
	megaraid_release_hardware(h);
	scsi_host_free(host);
	return 0;
}

static void megaraid_remove(pci_dev*pdev){
	scsi_host*host=pci_get_drvdata(pdev);
	megaraid_host*h;
	int r;
	if(!host)return;
	h=host->hostdata;
	(void)megaraid_quiesce(pdev);
	r=scsi_remove_host(host);
	if(r){
		task*worker=task_create_kernel("megaraid-remove",megaraid_deferred_release,host);
		if(worker&&task_start(worker)==0)return;
		if(worker)task_free(worker);
		log_warn("%s MegaRAID host removal deferred but no worker is available: %s",pdev->name,strerror(r));
		return;
	}
	megaraid_free_dma(h);
	megaraid_release_hardware(h);
	scsi_host_free(host);
}

static const struct pci_device_id megaraid_ids[]={
	{.vendor=MEGARAID_VENDOR_LSI,.device=MEGARAID_DEVICE_1078,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=MEGARAID_VENDOR_LSI,.device=MEGARAID_DEVICE_GEN2,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=MEGARAID_VENDOR_LSI,.device=MEGARAID_DEVICE_GEN2_0079,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static pci_driver megaraid_driver={
	.name="megaraid-mfi",
	.id_table=megaraid_ids,
	.probe=megaraid_probe,
	.quiesce=megaraid_quiesce,
	.remove=megaraid_remove,
};

REGISTER_PCI_DRIVER(megaraid_driver);
