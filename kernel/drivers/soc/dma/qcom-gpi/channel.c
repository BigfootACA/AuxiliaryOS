/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include "qcom-gpi.h"

uint32_t gpi_le32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap32(value);
#endif
}

static uint32_t gpi_field(uint32_t value,uint32_t mask){
	return (value<<__builtin_ctz(mask))&mask;
}

bool gpi_offset_valid(const gpi_device*gpi,unsigned offset){
	if(offset<gpi->ee_offset)return false;
	offset-=gpi->ee_offset;
	return offset<=gpi->size&&gpi->size-offset>=sizeof(uint32_t);
}

static uint8_t*gpi_address(const gpi_device*gpi,unsigned offset){
	return gpi->base+(offset-gpi->ee_offset);
}

uint32_t gpi_read(const gpi_device*gpi,unsigned offset){
	return mmio_read32(gpi_address(gpi,offset));
}

void gpi_write(const gpi_device*gpi,unsigned offset,uint32_t value){
	mmio_write32(gpi_address(gpi,offset),value);
}

static void gpi_update(const gpi_device*gpi,unsigned offset,uint32_t mask,uint32_t value){
	uint32_t current=gpi_read(gpi,offset);
	gpi_write(gpi,offset,(current&~mask)|gpi_field(value,mask));
}

uint32_t gpi_ring_dma_low(const gpi_ring*ring,unsigned index){
	return (uint32_t)(ring->dma+(dma_addr_t)index*GPI_ELEMENT_SIZE);
}

static uint32_t gpi_ring_dma_high(const gpi_ring*ring){
	return (uint32_t)(ring->dma>>32);
}

unsigned gpi_ring_available(const gpi_ring*ring){
	return (ring->read+ring->elements-ring->write-1U)&(ring->elements-1U);
}

unsigned gpi_ring_distance(const gpi_ring*ring,unsigned from,unsigned to){
	return (to+ring->elements-from)&(ring->elements-1U);
}

int gpi_ring_index_from_low(const gpi_ring*ring,uint32_t low,unsigned*index){
	dma_addr_t address=(ring->dma&0xffffffff00000000ULL)|low;
	if(address<ring->dma)address+=BIT(32);
	if(address<ring->dma||address>=ring->dma+ring->length||((address-ring->dma)%GPI_ELEMENT_SIZE))return EINVAL;
	*index=(unsigned)((address-ring->dma)/GPI_ELEMENT_SIZE);
	return 0;
}

static int gpi_ring_alloc(gpi_device*gpi,gpi_ring*ring,unsigned elements){
	size_t length=(size_t)elements*GPI_ELEMENT_SIZE,allocation;
	dma_addr_t aligned;
	size_t displacement;
	if(!elements||(elements&(elements-1U))||length>SIZE_MAX-(length-1U))return EINVAL;
	allocation=length+(length-1U);
	ring->allocation=dma_alloc_coherent(gpi->dev,allocation,&ring->allocation_dma);
	if(!ring->allocation)return ENOMEM;
	aligned=round_up(ring->allocation_dma,length);
	displacement=(size_t)(aligned-ring->allocation_dma);
	if(displacement>allocation-length){
		dma_free_coherent(gpi->dev,allocation,ring->allocation,ring->allocation_dma);
		memzero(ring,sizeof(*ring));
		return EOVERFLOW;
	}
	ring->base=ring->allocation+displacement;
	ring->dma=aligned;
	ring->allocation_size=allocation;
	ring->length=(unsigned)length;
	ring->elements=elements;
	ring->configured=true;
	memzero(ring->base,length);
	dma_sync_single_for_device(gpi->dev,ring->dma,length,DMA_BIDIRECTIONAL);
	return 0;
}

void gpi_ring_free(gpi_device*gpi,gpi_ring*ring){
	if(ring->allocation)dma_free_coherent(gpi->dev,ring->allocation_size,ring->allocation,ring->allocation_dma);
	memzero(ring,sizeof(*ring));
}

void gpi_desc_append(gpi_desc**head,gpi_desc**tail,gpi_desc*desc){
	desc->next=NULL;
	if(*tail)(*tail)->next=desc;
	else *head=desc;
	*tail=desc;
}

gpi_desc*gpi_desc_pop(gpi_desc**head,gpi_desc**tail){
	gpi_desc*desc=*head;
	if(!desc)return NULL;
	*head=desc->next;
	if(!*head)*tail=NULL;
	desc->next=NULL;
	return desc;
}

void gpi_desc_free_list(gpi_desc*head,bool callbacks){
	while(head){
		gpi_desc*next=head->next;
		if(callbacks&&head->tx.callback)
			head->tx.callback(head->tx.callback_param);
		free(head);
		head=next;
	}
}

/* As Linux's vchan: an interrupt only queues finished descriptors, a worker calls back and frees them. */
void gpi_desc_retire(gpi_channel*channel,gpi_desc*head){
	gpi_desc*tail;
	uintn_t flags;
	if(!head)return;
	for(tail=head;tail->next;tail=tail->next);
	flags=spinlock_lock_irqsave(&channel->lock);
	if(channel->retired_tail)channel->retired_tail->next=head;
	else channel->retired_head=head;
	channel->retired_tail=tail;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	(void)queue_work(system_highpri_wq,&channel->retire_work);
}

static gpi_desc*gpi_retired_take(gpi_channel*channel){
	gpi_desc*head;
	uintn_t flags=spinlock_lock_irqsave(&channel->lock);
	head=channel->retired_head;
	channel->retired_head=channel->retired_tail=NULL;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return head;
}

void gpi_retire_work(work_struct*work){
	gpi_channel*channel=container_of_work(work,gpi_channel,retire_work);
	gpi_desc_free_list(gpi_retired_take(channel),true);
}

uint8_t gpi_channel_hw_state(gpi_instance*instance,unsigned chid){
	uint32_t value=gpi_read(instance->gpi,GPI_CH_CONTEXT(instance->id,chid)+GPI_CONTEXT_CONFIG);
	return (uint8_t)((value&GPI_CH_STATE_MASK)>>20);
}

uint8_t gpi_event_hw_state(gpi_instance*instance){
	uint32_t value=gpi_read(instance->gpi,GPI_EV_CONTEXT(instance->id)+GPI_CONTEXT_CONFIG);
	return (uint8_t)((value&GPI_EV_STATE_MASK)>>20);
}

int gpi_channel_command(gpi_instance*instance,gpi_channel*channel,uint8_t opcode,uint8_t expected,bool ignore_state){
	gpi_device*gpi=instance->gpi;
	int r;
	completion_reinit(&instance->command_completion);
	instance->command_waiting=true;
	instance->command_is_event=false;
	instance->command_observed=false;
	instance->command_ignore=ignore_state;
	instance->command_chid=(uint8_t)channel->chid;
	instance->command_opcode=opcode;
	instance->command_expected=expected;
	mem_barrier();
	gpi_write(gpi,GPI_CH_IRQ_CLEAR(instance->id),BIT(channel->chid));
	gpi_write(gpi,GPI_CH_COMMAND(instance->id),((uint32_t)opcode<<24)|channel->chid);
	r=instance->irq_line_enabled?
		wait_for_completion_timeout(&instance->command_completion,250U):ENOTSUP;
	if(!r)goto completed;
	if(r==ETIMEDOUT)dev_warn(gpi->dev,"GPI%u channel %u command %#x: no completion interrupt in 250 ms",
		instance->id,channel->chid,opcode);
	for(unsigned timeout=0;timeout<GPI_COMMAND_SPINS;timeout++){
		uint32_t source=gpi_read(gpi,GPI_CH_IRQ_SOURCE(instance->id));
		uint8_t state=gpi_channel_hw_state(instance,channel->chid);
		instance->channel_state[channel->chid]=state;
		if(instance->command_observed){
			r=0;
			goto completed;
		}
		if(source&BIT(channel->chid)){
			gpi_write(gpi,GPI_CH_IRQ_CLEAR(instance->id),BIT(channel->chid));
			if(instance->interrupts_configured)__atomic_store_n(&instance->irq_consumed,true,__ATOMIC_RELEASE);
			if(opcode==GPI_CH_CMD_DEALLOCATE)
				instance->channel_state[channel->chid]=GPI_STATE_NOT_ALLOCATED;
			if(ignore_state||opcode==GPI_CH_CMD_DEALLOCATE||state==expected){
				r=0;
				goto completed;
			}
		}
		if(!ignore_state&&opcode!=GPI_CH_CMD_DEALLOCATE&&state==expected){
			r=0;
			goto completed;
		}
		if(state==GPI_STATE_ERROR){
			r=EIO;
			goto completed;
		}
		cpu_relax();
	}
	r=r==ENOTSUP||r==EINTR?ETIMEDOUT:r;
	completed:
	if(!r&&opcode==GPI_CH_CMD_DEALLOCATE)
		instance->channel_state[channel->chid]=GPI_STATE_NOT_ALLOCATED;
	if(!r&&!ignore_state&&opcode!=GPI_CH_CMD_DEALLOCATE&&instance->channel_state[channel->chid]!=expected)r=EIO;
	mem_barrier();
	instance->command_waiting=false;
	return r;
}

int gpi_event_command(gpi_instance*instance,uint8_t opcode,uint8_t expected){
	gpi_device*gpi=instance->gpi;
	int r;
	completion_reinit(&instance->command_completion);
	instance->command_waiting=true;
	instance->command_is_event=true;
	instance->command_observed=false;
	instance->command_ignore=false;
	instance->command_chid=0;
	instance->command_opcode=opcode;
	instance->command_expected=expected;
	mem_barrier();
	gpi_write(gpi,GPI_EV_IRQ_CLEAR(instance->id),BIT(0));
	gpi_write(instance->gpi,GPI_EV_COMMAND(instance->id),(uint32_t)opcode<<24);
	r=instance->irq_line_enabled?
		wait_for_completion_timeout(&instance->command_completion,250U):ENOTSUP;
	if(!r)goto completed;
	if(r==ETIMEDOUT)dev_warn(gpi->dev,"GPI%u event command %#x: no completion interrupt in 250 ms",instance->id,opcode);
	for(unsigned timeout=0;timeout<GPI_COMMAND_SPINS;timeout++){
		uint32_t source=gpi_read(gpi,GPI_EV_IRQ_SOURCE(instance->id));
		uint8_t state=gpi_event_hw_state(instance);
		instance->event_state=state;
		if(instance->command_observed){
			r=0;
			goto completed;
		}
		if(source&BIT(0)){
			gpi_write(gpi,GPI_EV_IRQ_CLEAR(instance->id),BIT(0));
			if(instance->interrupts_configured)__atomic_store_n(&instance->irq_consumed,true,__ATOMIC_RELEASE);
			if(opcode==GPI_EV_CMD_DEALLOCATE)
				instance->event_state=GPI_STATE_NOT_ALLOCATED;
			if(opcode==GPI_EV_CMD_DEALLOCATE||state==expected){
				r=0;
				goto completed;
			}
		}
		if(opcode!=GPI_EV_CMD_DEALLOCATE&&state==expected){
			r=0;
			goto completed;
		}
		if(state==GPI_STATE_ERROR){
			r=EIO;
			goto completed;
		}
		cpu_relax();
	}
	r=r==ENOTSUP||r==EINTR?ETIMEDOUT:r;
	completed:
	if(!r&&opcode==GPI_EV_CMD_DEALLOCATE)
		instance->event_state=GPI_STATE_NOT_ALLOCATED;
	if(!r&&opcode!=GPI_EV_CMD_DEALLOCATE&&instance->event_state!=expected)
		r=EIO;
	mem_barrier();
	instance->command_waiting=false;
	return r;
}

void gpi_disable_interrupts(gpi_instance*instance){
	gpi_device*gpi=instance->gpi;
	gpi_update(gpi,GPI_IRQ_TYPE_MASK(instance->id),0x7fU,0);
	gpi_update(gpi,GPI_IEOB_IRQ_MASK(instance->id),BIT(0),0);
	gpi_update(gpi,GPI_CH_IRQ_MASK(instance->id),0x3U,0);
	gpi_update(gpi,GPI_EV_IRQ_MASK(instance->id),BIT(0),0);
	gpi_update(gpi,GPI_GLOBAL_IRQ_ENABLE(instance->id),0xfU,0);
	gpi_update(gpi,GPI_GENERAL_IRQ_ENABLE(instance->id),0xfU,0);
	gpi_update(gpi,GPI_INTERRUPT_SET(instance->id),BIT(0),0);
	instance->interrupts_configured=false;
}

static void gpi_enable_interrupts(gpi_instance*instance){
	gpi_device*gpi=instance->gpi;
	gpi_update(gpi,GPI_IRQ_TYPE_MASK(instance->id),0x7fU,GPI_IRQ_ALL);
	gpi_update(gpi,GPI_IEOB_IRQ_MASK(instance->id),BIT(0),1);
	gpi_update(gpi,GPI_CH_IRQ_MASK(instance->id),0x3U,3);
	gpi_update(gpi,GPI_EV_IRQ_MASK(instance->id),BIT(0),1);
	gpi_update(gpi,GPI_GLOBAL_IRQ_ENABLE(instance->id),0xfU,0xfU);
	gpi_update(gpi,GPI_GENERAL_IRQ_ENABLE(instance->id),0xfU,0xfU);
	gpi_write(gpi,GPI_MSI_BASE_LSB(instance->id),0);
	gpi_write(gpi,GPI_MSI_BASE_MSB(instance->id),0);
	gpi_write(gpi,GPI_INSTANCE_SCRATCH0(instance->id),0);
	gpi_write(gpi,GPI_INSTANCE_SCRATCH1(instance->id),0);
	gpi_update(gpi,GPI_INTERRUPT_SET(instance->id),BIT(0),1);
	gpi_write(gpi,GPI_ERROR_LOG(instance->id),0);
	instance->interrupts_configured=true;
}

static void gpi_program_event_ring(gpi_instance*instance){
	gpi_device*gpi=instance->gpi;
	gpi_ring*ring=&instance->event_ring;
	unsigned base=GPI_EV_CONTEXT(instance->id);
	gpi_write(gpi,base+GPI_CONTEXT_CONFIG,(GPI_ELEMENT_SIZE<<24)|BIT(16)|2U);
	gpi_write(gpi,base+GPI_CONTEXT_LENGTH,ring->length);
	gpi_write(gpi,base+GPI_CONTEXT_BASE_LSB,(uint32_t)ring->dma);
	gpi_write(gpi,base+GPI_CONTEXT_BASE_MSB,gpi_ring_dma_high(ring));
	gpi_write(gpi,GPI_EV_DOORBELL(instance->id)+4U,gpi_ring_dma_high(ring));
	gpi_write(gpi,base+GPI_CONTEXT_INT_MOD,0);
	gpi_write(gpi,base+GPI_CONTEXT_MSI_LSB,0);
	gpi_write(gpi,base+GPI_CONTEXT_MSI_MSB,0);
	gpi_write(gpi,base+GPI_CONTEXT_RP_UPDATE_LSB,0);
	gpi_write(gpi,base+GPI_CONTEXT_RP_UPDATE_MSB,0);
	ring->read=0;
	ring->write=ring->elements-1U;
	mem_barrier();
	gpi_write(gpi,GPI_EV_DOORBELL(instance->id),gpi_ring_dma_low(ring,ring->write));
}

void gpi_program_channel(gpi_channel*channel){
	gpi_instance*instance=channel->instance;
	gpi_device*gpi=instance->gpi;
	gpi_ring*ring=&channel->ring;
	unsigned base=GPI_CH_CONTEXT(instance->id,channel->chid);
	uint32_t config=(GPI_ELEMENT_SIZE<<24)|
		(channel->chid==GPI_TX_CHANNEL?BIT(3):0)|2U;
	uint32_t scratch=((channel->chid^1U)<<16)|
		((channel->protocol&0xfU)<<4)|(channel->seid&7U);
	gpi_write(gpi,base+GPI_CONTEXT_CONFIG,config);
	gpi_write(gpi,base+GPI_CONTEXT_LENGTH,ring->length);
	gpi_write(gpi,base+GPI_CONTEXT_BASE_LSB,(uint32_t)ring->dma);
	gpi_write(gpi,base+GPI_CONTEXT_BASE_MSB,gpi_ring_dma_high(ring));
	gpi_write(gpi,GPI_CH_DOORBELL(instance->id,channel->chid)+4U,gpi_ring_dma_high(ring));
	gpi_write(gpi,GPI_CH_SCRATCH(instance->id,channel->chid,0),scratch);
	gpi_write(gpi,GPI_CH_SCRATCH(instance->id,channel->chid,1),0);
	gpi_write(gpi,GPI_CH_SCRATCH(instance->id,channel->chid,2),0);
	gpi_write(gpi,GPI_CH_SCRATCH(instance->id,channel->chid,3),0);
	gpi_write(gpi,GPI_CH_QOS(instance->id,channel->chid),1);
	ring->read=ring->write=0;
	mem_barrier();
}

static bool gpi_has_resources(const gpi_instance*instance){
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)
		if(instance->channels[i].resources)return true;
	return false;
}

static int gpi_event_ring_init(gpi_instance*instance){
	int r;
	if(instance->event_ring.configured)return 0;
	if((r=gpi_ring_alloc(instance->gpi,&instance->event_ring,GPI_EVENT_ELEMENTS))!=0)return r;
	if(!instance->irq_line_enabled){
		irq_enable(instance->irq);
		instance->irq_line_enabled=true;
	}
	instance->state=GPI_SW_PREPARE;
	gpi_enable_interrupts(instance);
	if((r=gpi_event_command(instance,GPI_EV_CMD_ALLOCATE,GPI_STATE_ALLOCATED))!=0)goto fail;
	gpi_program_event_ring(instance);
	return 0;
	fail:
	if(instance->event_state!=GPI_STATE_NOT_ALLOCATED)
		(void)gpi_event_command(instance,GPI_EV_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED);
	gpi_disable_interrupts(instance);
	gpi_ring_free(instance->gpi,&instance->event_ring);
	instance->state=gpi_has_resources(instance)?GPI_SW_CONFIGURED:
		GPI_SW_DISABLED;
	return r;
}

static void gpi_event_ring_deinit(gpi_instance*instance){
	if(!instance->event_ring.configured)return;
	if(instance->event_state!=GPI_STATE_NOT_ALLOCATED)
		(void)gpi_event_command(instance,GPI_EV_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED);
	gpi_disable_interrupts(instance);
	gpi_ring_free(instance->gpi,&instance->event_ring);
}

/*
 * As Linux gpi_ch_init(), a channel only starts once its pair is allocated:
 * the hardware never completes START for a lone TX or RX channel.
 */
static int gpi_channels_start(gpi_instance*instance,bool paused){
	int r;
	for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
		gpi_channel*channel=&instance->channels[chid];
		if(instance->channel_state[chid]!=GPI_STATE_NOT_ALLOCATED)continue;
		if((r=gpi_channel_command(instance,channel,GPI_CH_CMD_ALLOCATE,GPI_STATE_ALLOCATED,false))!=0)return r;
		gpi_program_channel(channel);
	}
	if(paused)return 0;
	for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
		gpi_channel*channel=&instance->channels[chid];
		if(instance->channel_state[chid]==GPI_STATE_STARTED)continue;
		if((r=gpi_channel_command(instance,channel,GPI_CH_CMD_START,GPI_STATE_STARTED,false))!=0)return r;
	}
	return 0;
}

void gpi_purge_channel(gpi_channel*channel,bool error){
	gpi_desc*pending,*active,*desc;
	uintn_t flags=spinlock_lock_irqsave(&channel->lock);
	pending=channel->pending_head;
	active=channel->active_head;
	channel->pending_head=channel->pending_tail=NULL;
	channel->active_head=channel->active_tail=NULL;
	channel->ring.read=0;
	channel->ring.write=0;
	if(error){
		for(desc=active;desc;desc=desc->next){
			if(!channel->error_first)channel->error_first=desc->tx.cookie;
			channel->error_last=desc->tx.cookie;
		}
		for(desc=pending;desc;desc=desc->next){
			if(!channel->error_first)channel->error_first=desc->tx.cookie;
			channel->error_last=desc->tx.cookie;
		}
		channel->failed=true;
	}
	spinlock_unlock_irqrestore(&channel->lock,flags);
	if(active){
		gpi_desc*tail=active;
		while(tail->next)tail=tail->next;
		tail->next=pending;
	}else active=pending;
	/* A failure is found in the interrupt: its callbacks go to the worker too. */
	if(error){
		gpi_desc_retire(channel,active);
		return;
	}
	/* As a Linux terminate, finished descriptors not yet called back are dropped with the rest. */
	(void)cancel_work_sync(&channel->retire_work);
	gpi_desc_free_list(gpi_retired_take(channel),false);
	gpi_desc_free_list(active,false);
}

int gpi_alloc_chan(dma_chan*chan){
	gpi_channel*channel=chan?chan->private:NULL;
	gpi_instance*instance;
	gpi_sw_state previous;
	bool event_created=false,paused,mismatch=false;
	int r=0;
	if(!channel||(instance=channel->instance)==NULL)return EINVAL;
	if((r=mutex_lock(&instance->control_lock))!=0)return r;
	if(channel->resources)goto out;
	previous=instance->state;
	if((r=gpi_ring_alloc(instance->gpi,&channel->ring,GPI_TRANSFER_ELEMENTS))!=0)goto out;
	channel->resources=true;
	channel->failed=false;
	if(instance->channels[0].resources&&instance->channels[1].resources)
		mismatch=instance->channels[0].seid!=instance->channels[1].seid||instance->channels[0].protocol!=instance->channels[1].protocol;
	if(mismatch){
		r=EINVAL;
		goto fail_ring;
	}
	/* The pair is set up together once both channels have their rings. */
	if(!instance->channels[0].resources||!instance->channels[1].resources)goto out;
	paused=previous==GPI_SW_PAUSED;
	event_created=!instance->event_ring.configured;
	if(event_created&&(r=gpi_event_ring_init(instance))!=0)goto fail_ring;
	if((r=gpi_channels_start(instance,paused))!=0)goto fail_hardware;
	instance->state=paused?GPI_SW_PAUSED:GPI_SW_ACTIVE;
	goto out;
	fail_hardware:
	for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
		gpi_channel*pair=&instance->channels[chid];
		if(instance->channel_state[chid]==GPI_STATE_NOT_ALLOCATED)continue;
		(void)gpi_channel_command(instance,pair,GPI_CH_CMD_RESET,GPI_STATE_ALLOCATED,false);
		(void)gpi_channel_command(instance,pair,GPI_CH_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED,false);
	}
	if(event_created)gpi_event_ring_deinit(instance);
	instance->state=gpi_has_resources(instance)?previous:GPI_SW_DISABLED;
	fail_ring:
	gpi_ring_free(instance->gpi,&channel->ring);
	channel->resources=false;
	if(!gpi_has_resources(instance))instance->state=GPI_SW_DISABLED;
	out:
	mutex_unlock(&instance->control_lock);
	return r;
}

void gpi_free_chan(dma_chan*chan){
	gpi_channel*channel=chan?chan->private:NULL;
	gpi_instance*instance;
	gpi_sw_state previous;
	if(!channel||(instance=channel->instance)==NULL)return;
	if(mutex_lock(&instance->control_lock)!=0)return;
	previous=instance->state;
	if(channel->resources&&instance->event_ring.configured){
		instance->state=GPI_SW_TERMINATING;
		if(instance->channel_state[channel->chid]==GPI_STATE_STARTED)
			(void)gpi_channel_command(instance,channel,GPI_CH_CMD_STOP,GPI_STATE_STOPPED,false);
		gpi_mark_stale_events(channel);
		gpi_purge_channel(channel,false);
		if(instance->channel_state[channel->chid]!=GPI_STATE_NOT_ALLOCATED){
			(void)gpi_channel_command(instance,channel,GPI_CH_CMD_RESET,GPI_STATE_ALLOCATED,false);
			(void)gpi_channel_command(instance,channel,GPI_CH_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED,false);
		}
	}else gpi_purge_channel(channel,false);
	gpi_ring_free(instance->gpi,&channel->ring);
	free(channel->peripheral_config);
	channel->peripheral_config=NULL;
	channel->peripheral_size=0;
	channel->resources=false;
	channel->failed=false;
	if(!gpi_has_resources(instance)){
		gpi_event_ring_deinit(instance);
		instance->channels[0].seid=0;
		instance->channels[1].seid=0;
		instance->channels[0].protocol=0;
		instance->channels[1].protocol=0;
		instance->state=GPI_SW_DISABLED;
	}else{
		instance->state=previous==GPI_SW_PAUSED?GPI_SW_PAUSED:GPI_SW_ACTIVE;
		if(instance->state==GPI_SW_ACTIVE)
			for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)
				if(instance->channels[i].resources)gpi_issue_pending(instance->channels[i].chan);
	}
	mutex_unlock(&instance->control_lock);
}
