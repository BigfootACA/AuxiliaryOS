/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM GICv3/v4 Interrupt Translation Service.  This is the physical LPI and
 * PCI-MSI subset of Linux drivers/irqchip/irq-gic-v3-its.c; virtual-PE state
 * belongs to a hypervisor and is intentionally kept outside this driver.
 */

#define TAG "gic-its"
#include"gic-v3-its-internal.h"

static spinlock lpi_alloc_lock=spinlock_initiator;
static uint64_t lpi_used[(IRQ_COUNT-IRQ_LPI_BASE+63)/64];

static uint64_t field_mask(unsigned high,unsigned low){
	return (UINT64_MAX>>(63U-high))&~((1ULL<<low)-1ULL);
}

static void cmd_field(its_cmd*cmd,unsigned word,uint64_t value,unsigned high,unsigned low){
	uint64_t mask=field_mask(high,low);
	cmd->word[word]=(cmd->word[word]&~mask)|((value<<low)&mask);
}

static void cmd_opcode(its_cmd*cmd,unsigned opcode){
	cmd_field(cmd,0,opcode,7,0);
}

static void cmd_devid(its_cmd*cmd,uint32_t devid){
	cmd_field(cmd,0,devid,63,32);
}

static void cmd_event(its_cmd*cmd,uint32_t event){
	cmd_field(cmd,1,event,31,0);
}

static void cmd_physid(its_cmd*cmd,uint32_t intid){
	cmd_field(cmd,1,intid,63,32);
}

static void cmd_collection(its_cmd*cmd,unsigned col){
	cmd_field(cmd,2,col,15,0);
}

static void cmd_target(its_cmd*cmd,uint64_t target){
	cmd_field(cmd,2,target>>16,51,16);
}

static void cmd_valid(its_cmd*cmd,bool valid){
	cmd_field(cmd,2,valid,63,63);
}

static void cmd_itt(its_cmd*cmd,uint64_t address){
	cmd_field(cmd,2,address>>8,51,8);
}

static void cmd_size(its_cmd*cmd,unsigned size){
	cmd_field(cmd,1,size,4,0);
}

int its_wait_ctlr(gic_its*its,unsigned mask,bool set){
	for(unsigned timeout=0;timeout<1000000;timeout++){
		if(((mmio_read32((uint8_t*)its->base+GITS_CTLR)&mask)!=0)==set)return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

static int its_wait_queue(gic_its*its,unsigned target){
	for(unsigned timeout=0;timeout<1000000;timeout++){
		unsigned read=(unsigned)mmio_read64((uint8_t*)its->base+GITS_CREADR);
		if((read&(GITS_CMDQ_SIZE-1))==target)return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

static int its_send(gic_its*its,const its_cmd*first,const its_cmd*second){
	unsigned needed=second?2:1,start,next,read;
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&its->lock);
	start=its->cmd_write;
	read=(unsigned)mmio_read64((uint8_t*)its->base+GITS_CREADR)&(GITS_CMDQ_SIZE-1);
	next=(start+needed*sizeof(its_cmd))&(GITS_CMDQ_SIZE-1);
	if(next==read){
		spinlock_unlock_irqrestore(&its->lock,flags);
		return EBUSY;
	}
	memcpy((uint8_t*)its->cmdq+start,first,sizeof(*first));
	dma_sync_single_for_device(
		its->dev,its->cmdq_dma+start,sizeof(*first),DMA_TO_DEVICE
	);
	start=(start+sizeof(*first))&(GITS_CMDQ_SIZE-1);
	if(second){
		memcpy((uint8_t*)its->cmdq+start,second,sizeof(*second));
		dma_sync_single_for_device(
			its->dev,its->cmdq_dma+start,sizeof(*second),DMA_TO_DEVICE
		);
	}
	mem_barrier();
	its->cmd_write=next;
	mmio_write64((uint8_t*)its->base+GITS_CWRITER,next);
	spinlock_unlock_irqrestore(&its->lock,flags);
	r=its_wait_queue(its,next);
	return r;
}

static int its_send_sync(gic_its*its,const its_cmd*cmd,unsigned collection){
	its_cmd sync={0};
	if(collection>=its->collection_count||!its->collection_mapped[collection])
		return ENODEV;
	cmd_opcode(&sync,GITS_CMD_SYNC);
	cmd_target(&sync,its->collection_target[collection]);
	return its_send(its,cmd,&sync);
}

int its_map_collection(gic_its*its,unsigned index){
	its_cmd mapc={0},sync={0};
	uint64_t target;
	uintn_t flags;
	int r;
	if(index>=its->collection_count||!cpus_virt_map[index])return ENODEV;
	flags=spinlock_lock_irqsave(&its->collection_lock);
	if(its->collection_mapped[index]){
		spinlock_unlock_irqrestore(&its->collection_lock,flags);
		return 0;
	}
	r=gic_v3_collection_target(its->gic,index,(its->typer&GITS_TYPER_PTA)!=0,&target);
	if(r)goto out;
	cmd_opcode(&mapc,GITS_CMD_MAPC);
	cmd_collection(&mapc,index),cmd_target(&mapc,target),cmd_valid(&mapc,true);
	cmd_opcode(&sync,GITS_CMD_SYNC),cmd_target(&sync,target);
	if((r=its_send(its,&mapc,&sync))!=0)goto out;
	its->collection_target[index]=target;
	__atomic_store_n(&its->collection_mapped[index],true,__ATOMIC_RELEASE);
out:
	spinlock_unlock_irqrestore(&its->collection_lock,flags);
	return r;
}

static int its_lpi_alloc(gic_its*its,uint32_t*out){
	unsigned max=MIN(IRQ_COUNT,1U<<gic_v3_lpi_id_bits(its->gic));
	uintn_t flags=spinlock_lock_irqsave(&lpi_alloc_lock);
	for(unsigned id=IRQ_LPI_BASE;id<max;id++){
		unsigned bit=id-IRQ_LPI_BASE;
		if(lpi_used[bit/64]&(1ULL<<(bit%64)))continue;
		lpi_used[bit/64]|=1ULL<<(bit%64);
		spinlock_unlock_irqrestore(&lpi_alloc_lock,flags);
		*out=id;return 0;
	}
	spinlock_unlock_irqrestore(&lpi_alloc_lock,flags);
	return ENOSPC;
}

static void its_lpi_free(uint32_t intid){
	unsigned bit;
	uintn_t flags;
	if(intid<IRQ_LPI_BASE||intid>=IRQ_COUNT)return;
	bit=intid-IRQ_LPI_BASE;
	flags=spinlock_lock_irqsave(&lpi_alloc_lock);
	lpi_used[bit/64]&=~(1ULL<<(bit%64));
	spinlock_unlock_irqrestore(&lpi_alloc_lock,flags);
}

static its_device*its_find_device_by_lpi(gic_its*its,uint32_t lpi){
	for(its_device*d=__atomic_load_n(&its->devices,__ATOMIC_ACQUIRE);
		d;d=d->next)if(d->lpi==lpi)return d;
	return NULL;
}

uint64_t its_ack(irq_chip*chip){
	(void)chip;
	return UINT64_MAX;
}

void its_eoi(irq_data*data,uint64_t token){
	gic_its*its=data->chip_data;
	irq_domain*parent=its->domain->parent;
	irq_data p=*data;
	if(!parent||!parent->chip||!parent->chip->eoi)return;
	p.chip=parent->chip,p.domain=parent,p.chip_data=parent->host_data;
	parent->chip->eoi(&p,token);
}

static int its_set_enabled(irq_data*data,bool enabled){
	gic_its*its=data->chip_data;
	its_device*dev;
	its_cmd inv={0};
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&its->device_lock);
	if(!(dev=its_find_device_by_lpi(its,(uint32_t)data->hwirq))){
		spinlock_unlock_irqrestore(&its->device_lock,flags);
		return ENOENT;
	}
	r=gic_v3_lpi_set_enabled(its->gic,(uint32_t)data->hwirq,enabled);
	if(!r){
		cmd_opcode(&inv,GITS_CMD_INV),cmd_devid(&inv,dev->devid);
		cmd_event(&inv,dev->event);
		r=its_send_sync(its,&inv,dev->collection);
	}
	spinlock_unlock_irqrestore(&its->device_lock,flags);
	return r;
}

void its_enable(irq_data*data){
	gic_its*its=data->chip_data;
	int r=its_set_enabled(data,true);
	if(r)dev_warn(its->dev,"cannot enable LPI %"FMT_U64": %s",data->hwirq,strerror(r));
}

void its_disable(irq_data*data){
	gic_its*its=data->chip_data;
	int r=its_set_enabled(data,false);
	if(r&&r!=ENOENT)dev_warn(its->dev,"cannot disable LPI %"FMT_U64": %s",data->hwirq,strerror(r));
}

int its_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_EDGE_RISING?0:ENOTSUP;
}

int its_set_affinity(irq_data*data,uint64_t cpu_mask){
	gic_its*its=data->chip_data;
	its_device*dev;
	its_cmd movi={0};
	unsigned index;
	uintn_t flags;
	int r;
	for(index=0;index<64&&index<its->collection_count;index++)
		if((cpu_mask&BIT(index))&&cpus_virt_map[index]&&cpus_virt_map[index]->status==CPU_RUNNING)break;
	if(index>=64||index>=its->collection_count)return ENODEV;
	if((r=its_map_collection(its,index))!=0)return r;
	flags=spinlock_lock_irqsave(&its->device_lock);
	if(!(dev=its_find_device_by_lpi(its,(uint32_t)data->hwirq))){
		spinlock_unlock_irqrestore(&its->device_lock,flags);
		return ENOENT;
	}
	cmd_opcode(&movi,GITS_CMD_MOVI),cmd_devid(&movi,dev->devid);
	cmd_event(&movi,dev->event),cmd_collection(&movi,index);
	r=its_send_sync(its,&movi,dev->collection);
	if(!r)dev->collection=index;
	spinlock_unlock_irqrestore(&its->device_lock,flags);
	return r;
}

static int its_domain_map(irq_domain*domain,irq_data*data){
	gic_its*its=domain->host_data;
	if(data->hwirq<IRQ_LPI_BASE||data->hwirq>=IRQ_COUNT)return ERANGE;
	data->chip=&its->chip,data->chip_data=its;
	data->flags|=IRQ_DATA_MSI;
	return 0;
}

const irq_domain_ops its_domain_ops={.map=its_domain_map};

static int its_map_device(gic_its*its,its_device*dev){
	its_cmd mapd={0},mapti={0};
	int r;
	cmd_opcode(&mapd,GITS_CMD_MAPD),cmd_devid(&mapd,dev->devid);
	cmd_size(&mapd,0),cmd_itt(&mapd,dev->itt_dma),cmd_valid(&mapd,true);
	if((r=its_send(its,&mapd,NULL))!=0)return r;
	cmd_opcode(&mapti,GITS_CMD_MAPTI),cmd_devid(&mapti,dev->devid);
	cmd_event(&mapti,dev->event),cmd_physid(&mapti,dev->lpi);
	cmd_collection(&mapti,dev->collection);
	return its_send_sync(its,&mapti,dev->collection);
}

static void its_unmap_device(gic_its*its,its_device*dev){
	its_cmd discard={0},mapd={0};
	cmd_opcode(&discard,GITS_CMD_DISCARD),cmd_devid(&discard,dev->devid);
	cmd_event(&discard,dev->event);
	(void)its_send_sync(its,&discard,dev->collection);
	cmd_opcode(&mapd,GITS_CMD_MAPD),cmd_devid(&mapd,dev->devid);
	cmd_size(&mapd,0),cmd_itt(&mapd,dev->itt_dma),cmd_valid(&mapd,false);
	(void)its_send(its,&mapd,NULL);
}

static int its_msi_alloc(void*data,uint32_t devid,unsigned*irq,uint64_t*address,uint32_t*message){
	gic_its*its=data;
	its_device*dev=NULL;
	uint32_t lpi;
	unsigned virq;
	int r;
	if(unlikely(!its||!irq||!address||!message||(its->device_bits<32&&devid>=BIT(its->device_bits))))return EINVAL;
	if((r=its_lpi_alloc(its,&lpi))!=0)return r;
	if(!(dev=zalloc(sizeof(*dev)))){
		r=ENOMEM;
		goto fail_lpi;
	}
	/* A single-vector MSI uses EventID 0, which is valid for MAPD size 0. */
	dev->devid=devid,dev->event=0,dev->lpi=lpi;
	dev->collection=cpu_get_current()?(unsigned)cpu_get_current()->index:0;
	if((r=its_map_collection(its,dev->collection))!=0)goto fail_dev;
	dev->itt_size=round_up(its->ite_size*2U,GITS_ITT_ALIGN);
	dev->itt=dma_alloc_coherent(its->dev,dev->itt_size,&dev->itt_dma);
	if(!dev->itt){
		r=ENOMEM;
		goto fail_dev;
	}
	r=irq_domain_create_mapping(its->domain,lpi,IRQ_TYPE_EDGE_RISING,&virq);
	if(r)goto fail_itt;
	dev->irq=virq;
	if((r=its_map_device(its,dev))!=0)goto fail_mapping;
	uintn_t flags=spinlock_lock_irqsave(&its->device_lock);
	dev->next=its->devices;
	__atomic_store_n(&its->devices,dev,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&its->device_lock,flags);
	*irq=virq,*address=its->phys+GITS_TRANSLATER,*message=dev->event;
	return 0;

fail_mapping:
	(void)irq_domain_dispose_mapping(virq);
fail_itt:
	dma_free_coherent(its->dev,dev->itt_size,dev->itt,dev->itt_dma);
fail_dev:
	free(dev);
fail_lpi:
	its_lpi_free(lpi);
	return r;
}

static void its_msi_free(void*data,unsigned irq){
	gic_its*its=data;
	its_device*dev,**at;
	uintn_t flags;
	if(!its)return;
	flags=spinlock_lock_irqsave(&its->device_lock);
	for(at=&its->devices;(dev=*at)!=NULL;at=&dev->next)if(dev->irq==irq){
		*at=dev->next;
		spinlock_unlock_irqrestore(&its->device_lock,flags);
		its_unmap_device(its,dev);
		(void)gic_v3_lpi_set_enabled(its->gic,dev->lpi,false);
		(void)irq_domain_dispose_mapping(irq);
		its_lpi_free(dev->lpi);
		dma_free_coherent(its->dev,dev->itt_size,dev->itt,dev->itt_dma);
		free(dev);
		return;
	}
	spinlock_unlock_irqrestore(&its->device_lock,flags);
}

const struct pci_msi_ops its_msi_ops={
	.alloc=its_msi_alloc,
	.free=its_msi_free,
};
