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
#include<kernel/time/timer.h>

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

int its_wait_queue(gic_its*its,unsigned from,unsigned target){
	from&=(GITS_CMDQ_SIZE-1)&~(sizeof(its_cmd)-1);
	unsigned remaining=(target-from)&(GITS_CMDQ_SIZE-1);
	uint64_t started=timer_read_milliseconds();
	bool timed=timer_is_initialized();
	unsigned polls=1000000;
	for(;;){
		unsigned read=(unsigned)mmio_read64((uint8_t*)its->base+GITS_CREADR);
		unsigned progress;
		read&=(GITS_CMDQ_SIZE-1)&~(sizeof(its_cmd)-1);
		progress=(read-from)&(GITS_CMDQ_SIZE-1);
		/* Another producer may already have advanced past our final command. */
		if(progress>=remaining)return 0;
		remaining-=progress;
		from=read;
		if(timed?timer_read_milliseconds()-started>=1000:!--polls)break;
		cpu_relax();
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
		((GITS_CMDQ_SIZE-1)&~(sizeof(its_cmd)-1));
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
	r=its_wait_queue(its,read,next);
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
	if (dev->releasing) {
		spinlock_unlock_irqrestore(&its->device_lock, flags);
		return EBUSY;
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
	if (dev->releasing) {
		spinlock_unlock_irqrestore(&its->device_lock, flags);
		return EBUSY;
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

static int its_msi_free_checked(void *data, unsigned int irq);
static int its_msi_alloc_checked(void *data, uint32_t devid, unsigned int *irq,
				 uint64_t *address, uint32_t *message, bool *retained);

static int its_map_device(gic_its *its, its_device *dev)
{
	its_msi_group *group = dev->group;
	its_cmd mapd = {0}, mapti = {0};
	int r;

	if (!group->ready) {
		cmd_opcode(&mapd, GITS_CMD_MAPD);
		cmd_devid(&mapd, group->devid);
		cmd_size(&mapd, group->event_order - 1U);
		cmd_itt(&mapd, group->itt_dma);
		cmd_valid(&mapd, true);
		group->mapd_started = true;
		r = its_send(its, &mapd, NULL);
		if (r)
			return r;
		group->ready = true;
	}
	cmd_opcode(&mapti, GITS_CMD_MAPTI);
	cmd_devid(&mapti, dev->devid);
	cmd_event(&mapti, dev->event);
	cmd_physid(&mapti, dev->lpi);
	cmd_collection(&mapti, dev->collection);
	dev->mapti_started = true;
	return its_send_sync(its, &mapti, dev->collection);
}

static int its_msi_alloc(void *data, uint32_t devid, unsigned int *irq,
			 uint64_t *address, uint32_t *message)
{
	bool retained = false;
	int r, cleanup;

	r = its_msi_alloc_checked(data, devid, irq, address, message, &retained);
	if (r && retained) {
		cleanup = its_msi_free_checked(data, *irq);
		if (cleanup)
			return cleanup;
	}
	return r;
}

struct its_msi_release {
	gic_its *its;
	its_device *dev;
	bool last;
};

static int its_msi_quiesce(void *context)
{
	struct its_msi_release *release = context;
	gic_its *its = release->its;
	its_device *dev = release->dev;
	its_cmd command = {0};
	int r;

	if (!dev->release_stage) {
		r = gic_v3_lpi_set_enabled(its->gic, dev->lpi, false);
		if (r)
			return r;
		if (dev->mapti_started) {
			cmd_opcode(&command, GITS_CMD_INV);
			cmd_devid(&command, dev->devid);
			cmd_event(&command, dev->event);
			r = its_send_sync(its, &command, dev->collection);
			if (r)
				return r;
		}
		dev->release_stage = 1;
	}
	if (dev->release_stage == 1) {
		if (dev->mapti_started) {
			memzero(&command, sizeof(command));
			cmd_opcode(&command, GITS_CMD_DISCARD);
			cmd_devid(&command, dev->devid);
			cmd_event(&command, dev->event);
			r = its_send_sync(its, &command, dev->collection);
			if (r)
				return r;
		}
		dev->release_stage = 2;
	}
	if (dev->release_stage == 2) {
		if (release->last && dev->group->mapd_started) {
			memzero(&command, sizeof(command));
			cmd_opcode(&command, GITS_CMD_MAPD);
			cmd_devid(&command, dev->devid);
			cmd_size(&command, 0);
			cmd_itt(&command, dev->group->itt_dma);
			cmd_valid(&command, false);
			r = its_send_sync(its, &command, dev->collection);
			if (r)
				return r;
		}
		dev->release_stage = 3;
	}
	return 0;
}

static int its_msi_free_checked(void *data, unsigned int irq)
{
	gic_its *its = data;
	its_device *dev, **at;
	its_msi_group *group, **group_at;
	struct its_msi_release release;
	uintn_t flags;
	int r;

	if (!its)
		return EINVAL;
	flags = spinlock_lock_irqsave(&its->device_lock);
	for (dev = its->devices; dev && dev->irq != irq; dev = dev->next)
		;
	if (!dev || dev->releasing || dev->group->busy) {
		spinlock_unlock_irqrestore(&its->device_lock, flags);
		return dev ? EBUSY : ENOENT;
	}
	group = dev->group;
	group->busy = true;
	if (group->refs == 1)
		group->retiring = true;
	dev->releasing = true;
	spinlock_unlock_irqrestore(&its->device_lock, flags);
	release = (struct its_msi_release) {
		.its = its, .dev = dev, .last = group->refs == 1,
	};
	r = irq_domain_dispose_mapping_checked(irq, its_msi_quiesce, &release);
	flags = spinlock_lock_irqsave(&its->device_lock);
	if (r) {
		dev->releasing = false;
		group->busy = false;
		spinlock_unlock_irqrestore(&its->device_lock, flags);
		return r;
	}
	for (at = &its->devices; *at && *at != dev; at = &(*at)->next)
		;
	assert(*at == dev);
	*at = dev->next;
	group->events_used[dev->event / 32] &= ~(uint32_t)BIT(dev->event % 32);
	group->refs--;
	group->busy = false;
	if (!group->refs) {
		for (group_at = &its->msi_groups; *group_at && *group_at != group;
		     group_at = &(*group_at)->next)
			;
		assert(*group_at == group);
		*group_at = group->next;
	}
	spinlock_unlock_irqrestore(&its->device_lock, flags);
	its_lpi_free(dev->lpi);
	if (release.last) {
		dma_free_coherent(its->dev, group->itt_size, group->itt, group->itt_dma);
		free(group);
	}
	free(dev);
	return 0;
}

static void its_msi_free(void *data, unsigned int irq)
{
	(void)its_msi_free_checked(data, irq);
}

static its_msi_group *its_group_alloc(gic_its *its, uint32_t devid)
{
	its_msi_group *group;

	group = zalloc(sizeof(*group));
	if (!group)
		return NULL;
	group->devid = devid;
	group->event_order = MIN(its->event_bits, 7U);
	group->itt_size = round_up(its->ite_size * BIT(group->event_order), GITS_ITT_ALIGN);
	group->itt = dma_alloc_coherent(its->dev, group->itt_size, &group->itt_dma);
	if (!group->itt) {
		free(group);
		return NULL;
	}
	return group;
}

static void its_group_free(gic_its *its, its_msi_group *group)
{
	if (!group)
		return;
	dma_free_coherent(its->dev, group->itt_size, group->itt, group->itt_dma);
	free(group);
}

static int its_msi_alloc_aligned_checked(
	void *data, uint32_t devid, unsigned int alignment, unsigned int *irq,
	uint64_t *address, uint32_t *message, bool *retained
)
{
	gic_its *its = data;
	its_device *dev;
	its_msi_group *group, *spare = NULL;
	uint32_t lpi;
	unsigned int virq, event;
	uintn_t flags;
	int r;

	if (!retained)
		return EINVAL;
	*retained = false;
	if (!its || !irq || !address || !message || !its->event_bits || !alignment ||
	    alignment > UINT16_MAX + 1U || (alignment & (alignment - 1U)) ||
	    (its->device_bits < 32 && devid >= BIT(its->device_bits)))
		return EINVAL;
	if ((uint64_t)devid >= its->device_limit)
		return ERANGE;
	r = its_lpi_alloc(its, &lpi);
	if (r)
		return r;
	dev = zalloc(sizeof(*dev));
	if (!dev) {
		r = ENOMEM;
		goto fail_lpi;
	}
	dev->devid = devid;
	dev->lpi = lpi;
	dev->collection = cpu_get_current() ? (unsigned int)cpu_get_current()->index : 0;
	r = its_map_collection(its, dev->collection);
	if (r)
		goto fail_dev;
	r = irq_domain_create_mapping(its->domain, lpi, IRQ_TYPE_EDGE_RISING, &virq);
	if (r)
		goto fail_dev;
	dev->irq = virq;
	for (;;) {
		flags = spinlock_lock_irqsave(&its->device_lock);
		for (group = its->msi_groups; group && group->devid != devid; group = group->next)
			;
		if (!group && !spare) {
			spinlock_unlock_irqrestore(&its->device_lock, flags);
			spare = its_group_alloc(its, devid);
			if (!spare) {
				r = ENOMEM;
				goto fail_mapping;
			}
			continue;
		}
		if (group && (group->busy || group->retiring || !group->ready)) {
			spinlock_unlock_irqrestore(&its->device_lock, flags);
			r = EBUSY;
			goto fail_mapping;
		}
		if (!group) {
			group = spare;
			spare = NULL;
			group->next = its->msi_groups;
			its->msi_groups = group;
		}
		for (event = 0; event < BIT(group->event_order); event += alignment)
			if (!(group->events_used[event / 32] & BIT(event % 32)))
				break;
		if (event >= BIT(group->event_order)) {
			spinlock_unlock_irqrestore(&its->device_lock, flags);
			r = ENOSPC;
			goto fail_mapping;
		}
		group->events_used[event / 32] |= (uint32_t)BIT(event % 32);
		group->refs++;
		group->busy = true;
		dev->group = group;
		dev->event = event;
		dev->itt = group->itt;
		dev->itt_dma = group->itt_dma;
		dev->itt_size = group->itt_size;
		dev->next = its->devices;
		__atomic_store_n(&its->devices, dev, __ATOMIC_RELEASE);
		spinlock_unlock_irqrestore(&its->device_lock, flags);
		break;
	}
	its_group_free(its, spare);
	*irq = virq;
	*address = its->phys + GITS_TRANSLATER;
	*message = dev->event;
	*retained = true;
	r = its_map_device(its, dev);
	if(r)dev_debug(its->dev,"MSI device 0x%x event %u mapping failed: %s",
		devid,dev->event,strerror(r));
	flags = spinlock_lock_irqsave(&its->device_lock);
	group->busy = false;
	spinlock_unlock_irqrestore(&its->device_lock, flags);
	return r;

fail_mapping:
	its_group_free(its, spare);
	(void)irq_domain_dispose_mapping(virq);
fail_dev:
	free(dev);
fail_lpi:
	its_lpi_free(lpi);
	return r;
}

static int its_msi_alloc_checked(void *data, uint32_t devid, unsigned int *irq,
				 uint64_t *address, uint32_t *message, bool *retained)
{
	return its_msi_alloc_aligned_checked(data, devid, 1, irq, address, message, retained);
}

const struct pci_msi_ops its_msi_ops={
	.alloc=its_msi_alloc,
	.free=its_msi_free,
	.alloc_checked = its_msi_alloc_checked,
	.alloc_aligned_checked = its_msi_alloc_aligned_checked,
	.free_checked = its_msi_free_checked,
};
