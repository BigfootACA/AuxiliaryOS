/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM GICv3/v4 Interrupt Translation Service.  This is the physical LPI and
 * PCI-MSI subset of Linux drivers/irqchip/irq-gic-v3-its.c; virtual-PE state
 * belongs to a hypervisor and is intentionally kept outside this driver.
 */

#define TAG "gic-its"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/task.h>
#include<kernel/driver/cpu.h>
#include<kernel/dma.h>
#include<kernel/irq.h>
#include<kernel/pci.h>
#include<kernel/spinlock.h>
#include<platform.h>
#include"gic-common.h"
#include"gic-its.h"
#include"gic-v3.h"

#define GITS_CTLR                0x0000U
#define GITS_TYPER               0x0008U
#define GITS_CBASER              0x0080U
#define GITS_CWRITER             0x0088U
#define GITS_CREADR              0x0090U
#define GITS_BASER               0x0100U
#define GITS_PIDR2               0xffe8U
#define GITS_TRANSLATER          0x10040U

#define GITS_CTLR_ENABLE         BIT(0)
#define GITS_CTLR_QUIESCENT      BIT(31)
#define GITS_TYPER_PLPIS         BIT(0)
#define GITS_TYPER_PTA           BIT(19)
#define GITS_BASER_COUNT         8U
#define GITS_BASER_VALID         (1ULL<<63)
#define GITS_BASER_TYPE_SHIFT    56U
#define GITS_BASER_ENTRY_SHIFT   48U
#define GITS_BASER_TYPE_DEVICE   1U
#define GITS_BASER_TYPE_VCPU     2U
#define GITS_BASER_TYPE_COLL     4U
#define GITS_BASER_PAGE_4K       0U
#define GITS_BASER_PAGE_16K      (1ULL<<8)
#define GITS_BASER_PAGE_64K      (2ULL<<8)
#define GITS_BASER_PAGE_MASK     (3ULL<<8)
#define GITS_BASER_PAGES_MASK    0xffULL
#define GITS_BASER_ADDR_MASK      0x000fffffffff000ULL
#define GITS_BASER_SHAREABLE     (1ULL<<10)
#define GITS_BASER_CACHEABLE     (7ULL<<59)
#define GITS_CBASER_ADDR_MASK     0x000fffffffff000ULL
#define GITS_CBASER_SHAREABLE    (1ULL<<10)
#define GITS_CBASER_CACHEABLE    (7ULL<<59)
#define GITS_CMDQ_SIZE           SIZE_64KB
#define GITS_CMDQ_ENTRIES        (GITS_CMDQ_SIZE/32U)
#define GITS_ITT_ALIGN           256U

#define GITS_CMD_MOVI            0x01U
#define GITS_CMD_MAPD            0x08U
#define GITS_CMD_MAPC            0x09U
#define GITS_CMD_MAPTI           0x0aU
#define GITS_CMD_INV             0x0cU
#define GITS_CMD_DISCARD         0x0fU
#define GITS_CMD_SYNC            0x05U

typedef struct its_cmd{
	uint64_t word[4];
}its_cmd;

typedef struct its_table{
	void*cpu;
	dma_addr_t dma;
	size_t size;
}its_table;

typedef struct its_device{
	struct its_device*next;
	uint32_t devid;
	uint32_t event;
	uint32_t lpi;
	unsigned irq;
	unsigned collection;
	void*itt;
	dma_addr_t itt_dma;
	size_t itt_size;
}its_device;

typedef struct gic_its{
	struct gic_its*next;
	device*dev;
	gic_v3*gic;
	void*base;
	uint64_t phys;
	uint64_t typer;
	unsigned device_bits;
	unsigned event_bits;
	unsigned ite_size;
	void*cmdq;
	dma_addr_t cmdq_dma;
	unsigned cmd_write;
	its_table tables[GITS_BASER_COUNT];
	bool*collection_mapped;
	uint64_t*collection_target;
	unsigned collection_count;
	its_device*devices;
	spinlock lock;
	spinlock device_lock;
	spinlock collection_lock;
	irq_chip chip;
	irq_domain*domain;
}gic_its;

static gic_its*its_nodes;
static spinlock its_nodes_lock=spinlock_initiator;
static spinlock lpi_alloc_lock=spinlock_initiator;
static uint64_t lpi_used[(IRQ_COUNT-IRQ_LPI_BASE+63)/64];

static uint64_t field_mask(unsigned high,unsigned low){
	return (UINT64_MAX>>(63U-high))&~((1ULL<<low)-1ULL);
}

static void cmd_field(its_cmd*cmd,unsigned word,uint64_t value,
	unsigned high,unsigned low){
	uint64_t mask=field_mask(high,low);
	cmd->word[word]=(cmd->word[word]&~mask)|((value<<low)&mask);
}

static void cmd_opcode(its_cmd*cmd,unsigned opcode){cmd_field(cmd,0,opcode,7,0);}
static void cmd_devid(its_cmd*cmd,uint32_t devid){cmd_field(cmd,0,devid,63,32);}
static void cmd_event(its_cmd*cmd,uint32_t event){cmd_field(cmd,1,event,31,0);}
static void cmd_physid(its_cmd*cmd,uint32_t intid){cmd_field(cmd,1,intid,63,32);}
static void cmd_collection(its_cmd*cmd,unsigned col){cmd_field(cmd,2,col,15,0);}
static void cmd_target(its_cmd*cmd,uint64_t target){cmd_field(cmd,2,target>>16,51,16);}
static void cmd_valid(its_cmd*cmd,bool valid){cmd_field(cmd,2,valid,63,63);}
static void cmd_itt(its_cmd*cmd,uint64_t address){cmd_field(cmd,2,address>>8,51,8);}
static void cmd_size(its_cmd*cmd,unsigned size){cmd_field(cmd,1,size,4,0);}

static int its_wait_ctlr(gic_its*its,unsigned mask,bool set){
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
	read=(unsigned)mmio_read64((uint8_t*)its->base+GITS_CREADR)&
		(GITS_CMDQ_SIZE-1);
	next=(start+needed*sizeof(its_cmd))&(GITS_CMDQ_SIZE-1);
	if(next==read){spinlock_unlock_irqrestore(&its->lock,flags);return EBUSY;}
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

static int its_map_collection(gic_its*its,unsigned index){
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
	if((r=gic_v3_collection_target(
		its->gic,index,(its->typer&GITS_TYPER_PTA)!=0,&target))!=0)goto out;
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

void gic_its_cpu_init(gic_v3*gic,unsigned cpu_index){
	gic_its*its;
	/* Nodes are published once after a successful probe and never removed. */
	for(its=__atomic_load_n(&its_nodes,__ATOMIC_ACQUIRE);its;its=its->next)
		if(its->gic==gic)
		(void)its_map_collection(its,cpu_index);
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

static uint64_t its_ack(irq_chip*chip){(void)chip;return UINT64_MAX;}

static void its_eoi(irq_data*data,uint64_t token){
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
	if((r=gic_v3_lpi_set_enabled(
		its->gic,(uint32_t)data->hwirq,enabled))==0){
		cmd_opcode(&inv,GITS_CMD_INV),cmd_devid(&inv,dev->devid);
		cmd_event(&inv,dev->event);
		r=its_send_sync(its,&inv,dev->collection);
	}
	spinlock_unlock_irqrestore(&its->device_lock,flags);
	return r;
}

static void its_enable(irq_data*data){
	gic_its*its=data->chip_data;
	int r=its_set_enabled(data,true);
	if(r)dev_warn(its->dev,"cannot enable LPI %"FMT_U64": %s",
		data->hwirq,strerror(r));
}

static void its_disable(irq_data*data){
	gic_its*its=data->chip_data;
	int r=its_set_enabled(data,false);
	if(r&&r!=ENOENT)dev_warn(its->dev,"cannot disable LPI %"FMT_U64": %s",
		data->hwirq,strerror(r));
}

static int its_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_EDGE_RISING?0:ENOTSUP;
}

static int its_set_affinity(irq_data*data,uint64_t cpu_mask){
	gic_its*its=data->chip_data;
	its_device*dev;
	its_cmd movi={0};
	unsigned index;
	uintn_t flags;
	int r;
	for(index=0;index<64&&index<its->collection_count;index++)
		if((cpu_mask&BIT(index))&&cpus_virt_map[index]&&
		   cpus_virt_map[index]->status==CPU_RUNNING)break;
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

static const irq_domain_ops its_domain_ops={.map=its_domain_map};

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

static int its_msi_alloc(void*data,uint32_t devid,unsigned*irq,
	uint64_t*address,uint32_t*message){
	gic_its*its=data;
	its_device*dev=NULL;
	uint32_t lpi;
	unsigned virq;
	int r;
	if(unlikely(!its||!irq||!address||!message||
	   (its->device_bits<32&&devid>=BIT(its->device_bits))))return EINVAL;
	if((r=its_lpi_alloc(its,&lpi))!=0)return r;
	if(!(dev=zalloc(sizeof(*dev)))){r=ENOMEM;goto fail_lpi;}
	/* A single-vector MSI uses EventID 0, which is valid for MAPD size 0. */
	dev->devid=devid,dev->event=0,dev->lpi=lpi;
	dev->collection=cpu_get_current()?(unsigned)cpu_get_current()->index:0;
	if((r=its_map_collection(its,dev->collection))!=0)goto fail_dev;
	dev->itt_size=round_up(its->ite_size*2U,GITS_ITT_ALIGN);
	if(!(dev->itt=dma_alloc_coherent(
		its->dev,dev->itt_size,&dev->itt_dma))){r=ENOMEM;goto fail_dev;}
	if((r=irq_domain_create_mapping(
		its->domain,lpi,IRQ_TYPE_EDGE_RISING,&virq))!=0)goto fail_itt;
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

static const struct pci_msi_ops its_msi_ops={
	.alloc=its_msi_alloc,.free=its_msi_free,
};

static int its_setup_table(gic_its*its,unsigned index){
	uint64_t original,value,readback;
	unsigned type,entry,count=1;
	size_t size,page_size=SIZE_64KB;
	its_table*table=&its->tables[index];
	original=mmio_read64((uint8_t*)its->base+GITS_BASER+index*8);
	type=(unsigned)(original>>GITS_BASER_TYPE_SHIFT)&7U;
	entry=((unsigned)(original>>GITS_BASER_ENTRY_SHIFT)&0x1fU)+1U;
	if(type!=GITS_BASER_TYPE_DEVICE&&type!=GITS_BASER_TYPE_COLL)return 0;
	/* Retire inherited mappings and negotiate the hardware's table page size.
	 * At 64 KiB, BASER[15:12] encodes PA[51:48], not a page offset. */
	value=original&((7ULL<<GITS_BASER_TYPE_SHIFT)|(0x1fULL<<GITS_BASER_ENTRY_SHIFT));
	value|=GITS_BASER_SHAREABLE|GITS_BASER_CACHEABLE;
	for(;;){
		uint64_t page_bits=GITS_BASER_PAGE_4K;
		if(page_size==SIZE_64KB)page_bits=GITS_BASER_PAGE_64K;
		else if(page_size==SIZE_16KB)page_bits=GITS_BASER_PAGE_16K;
		mmio_write64((uint8_t*)its->base+GITS_BASER+index*8,value|page_bits);
		readback=mmio_read64((uint8_t*)its->base+GITS_BASER+index*8);
		if((readback&GITS_BASER_PAGE_MASK)==page_bits)break;
		if(page_size==PAGE_SIZE)return ENOTSUP;
		page_size/=4;
	}
	value=readback;
	if(type==GITS_BASER_TYPE_DEVICE)count=1U<<MIN(its->device_bits,16U);
	else count=its->collection_count;
	size=round_up((size_t)entry*count,page_size);
	if(size/page_size>256)return E2BIG;
	if(!(table->cpu=dma_alloc_coherent(its->dev,size,&table->dma)))return ENOMEM;
	table->size=size;
	if((table->dma&~GITS_BASER_ADDR_MASK)||(table->dma&(page_size-1)))return ERANGE;
	value=(table->dma&GITS_BASER_ADDR_MASK)|
		(value&~(GITS_BASER_ADDR_MASK|GITS_BASER_PAGES_MASK))|
		((size/page_size)-1)|GITS_BASER_VALID;
	mmio_write64((uint8_t*)its->base+GITS_BASER+index*8,value);
	readback=mmio_read64((uint8_t*)its->base+GITS_BASER+index*8);
	uint64_t required=GITS_BASER_VALID|GITS_BASER_ADDR_MASK|GITS_BASER_PAGE_MASK|GITS_BASER_PAGES_MASK;
	if((value&required)!=(readback&required))return EIO;
	return 0;
}

static int its_setup_hardware(gic_its*its){
	uint64_t cbaser,readback;
	int r;
	mmio_write32((uint8_t*)its->base+GITS_CTLR,0);
	if((r=its_wait_ctlr(its,GITS_CTLR_QUIESCENT,true))!=0)return r;
	for(unsigned i=0;i<GITS_BASER_COUNT;i++)
		if((r=its_setup_table(its,i))!=0)return r;
	if(!(its->cmdq=dma_alloc_coherent(
		its->dev,GITS_CMDQ_SIZE,&its->cmdq_dma)))return ENOMEM;
	if(its->cmdq_dma&~GITS_CBASER_ADDR_MASK)return ERANGE;
	cbaser=(its->cmdq_dma&GITS_CBASER_ADDR_MASK)|
		GITS_CBASER_SHAREABLE|GITS_CBASER_CACHEABLE|
		(GITS_CMDQ_SIZE/PAGE_SIZE-1)|GITS_BASER_VALID;
	mmio_write64((uint8_t*)its->base+GITS_CBASER,cbaser);
	readback=mmio_read64((uint8_t*)its->base+GITS_CBASER);
	if(!(readback&GITS_BASER_VALID))return EIO;
	mmio_write64((uint8_t*)its->base+GITS_CWRITER,0);
	its->cmd_write=0;
	mmio_write32((uint8_t*)its->base+GITS_CTLR,GITS_CTLR_ENABLE);
	return its_wait_ctlr(its,GITS_CTLR_ENABLE,true);
}

static void its_release_probe(gic_its*its){
	if(!its)return;
	if(its->base){
		mmio_write32((uint8_t*)its->base+GITS_CTLR,0);
		(void)its_wait_ctlr(its,GITS_CTLR_QUIESCENT,true);
	}
	if(its->cmdq)dma_free_coherent(
		its->dev,GITS_CMDQ_SIZE,its->cmdq,its->cmdq_dma
	);
	its->cmdq=NULL;
	for(unsigned i=0;i<GITS_BASER_COUNT;i++)if(its->tables[i].cpu){
		dma_free_coherent(
			its->dev,its->tables[i].size,its->tables[i].cpu,
			its->tables[i].dma
		);
		its->tables[i].cpu=NULL;
	}
	if(its->domain)(void)irq_domain_remove(its->domain);
	its->domain=NULL;
	free(its->collection_target),free(its->collection_mapped);
	its->collection_target=NULL,its->collection_mapped=NULL;
}

static int gic_its_probe(device*dev){
	gic_its*its;
	irq_domain*parent;
	fdt tree;
	int parent_node,r;
	uint32_t pidr2;
	uintn_t flags;
	if(unlikely(!dev||!(its=dev->data)||!dev->res||
	   dev->res->length<=GITS_TRANSLATER))return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	parent_node=fdt_parent_offset(tree,dev->of.node);
	if(parent_node<0||(parent=irq_domain_find(tree,parent_node))==NULL)
		return EPROBE_DEFER;
	its->dev=dev,its->gic=parent->host_data;
	if(!its->gic)return ENODEV;
	its->base=(void*)(uintn_t)dev->res->base,its->phys=dev->res->real;
	pidr2=mmio_read32((uint8_t*)its->base+GITS_PIDR2)&0xf0U;
	if(pidr2!=0x30U&&pidr2!=0x40U)return ENODEV;
	its->typer=mmio_read64((uint8_t*)its->base+GITS_TYPER);
	if(!(its->typer&GITS_TYPER_PLPIS))return ENOTSUP;
	its->ite_size=(unsigned)((its->typer>>4)&0xfU)+1U;
	its->event_bits=(unsigned)((its->typer>>8)&0x1fU)+1U;
	its->device_bits=(unsigned)((its->typer>>13)&0x1fU)+1U;
	spinlock_init(&its->lock),spinlock_init(&its->device_lock);
	spinlock_init(&its->collection_lock);
	its->collection_count=ARRAYLEN(cpus_virt_map);
	if(!(its->collection_mapped=zalloc(
		its->collection_count*sizeof(*its->collection_mapped)))||
	   !(its->collection_target=zalloc(
		its->collection_count*sizeof(*its->collection_target)))){
		r=ENOMEM;goto fail;
	}
	if((r=gic_v3_lpi_prepare(its->gic))!=0)goto fail;
	its->chip=(irq_chip){
		.name="gic-its",.data=its,.ack=its_ack,.eoi=its_eoi,
		.enable=its_enable,.disable=its_disable,.set_type=its_set_type,
		.set_affinity=its_set_affinity,
	};
	its->domain=irq_domain_create(
		"gic-its",tree,dev->of.node,IRQ_COUNT,&its->chip,&its_domain_ops,
		its,parent,IRQ_DOMAIN_MSI
	);
	if(!its->domain){r=errno?:ENOMEM;goto fail;}
	if((r=its_setup_hardware(its))!=0)goto fail;
	for(unsigned i=0;i<its->collection_count;i++)if(cpus_virt_map[i]&&
		cpus_virt_map[i]->status==CPU_RUNNING)(void)its_map_collection(its,i);
	if((r=pci_msi_controller_register(tree,dev->of.node,&its_msi_ops,its))!=0)
		goto fail;
	flags=spinlock_lock_irqsave(&its_nodes_lock);
	its->next=its_nodes;
	__atomic_store_n(&its_nodes,its,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&its_nodes_lock,flags);
	dev_info(dev,"GIC ITS: %u DeviceID bits, %u EventID bits",its->device_bits,
		its->event_bits);
	return 0;

fail:
	its_release_probe(its);
	return r;
}

static const char gic_its_name[]="ARM GIC Interrupt Translation Service";
static const of_match gic_its_of_match[]={
	{"arm,gic-v3-its",gic_its_name},
	{NULL,NULL},
};

static driver gic_its_driver={
	.id="gic-v3-its",.name="ARM GICv3/v4 ITS",
	.type=DRIVER_INTC,.data_size=sizeof(gic_its),.probe=gic_its_probe,
	.of=(of_match*)gic_its_of_match,
	.features={.mmio=true,.early=true,.translatable=true},
};

REGISTER_DRIVER(gic_its_driver);
