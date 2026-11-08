/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include "qcom-gpi.h"

int gpi_config(dma_chan*chan,const dma_slave_config*config){
	gpi_channel*channel=chan?chan->private:NULL;
	void*copy=NULL;
	uintn_t flags;
	if(!channel||!config)return EINVAL;
	if(channel->protocol==QCOM_GPI_SPI){
		const gpi_spi_config*spi=config->peripheral_config;
		if(!spi||config->peripheral_size<sizeof(*spi)||spi->word_len>31U)return EINVAL;
		if(spi->clk_div>0xfffU||spi->clk_src>15U||spi->cs>7U||spi->cmd<SPI_TX||spi->cmd>SPI_DUPLEX||spi->rx_len>GPI_TRE_MAX_LENGTH)return EINVAL;
	}else if(channel->protocol==QCOM_GPI_I2C){
		const gpi_i2c_config*i2c=config->peripheral_config;
		if(!i2c||config->peripheral_size<sizeof(*i2c)||i2c->addr>0x7fU)return EINVAL;
		if(i2c->clk_div>0xfffU||i2c->rx_len>GPI_TRE_MAX_LENGTH||(i2c->op!=I2C_WRITE&&i2c->op!=I2C_READ))return EINVAL;
	}else if(channel->protocol!=QCOM_GPI_UART)return ENOTSUP;
	if(config->peripheral_size){
		if(!config->peripheral_config||!(copy=memdup(config->peripheral_config,config->peripheral_size)))return ENOMEM;
	}
	flags=spinlock_lock_irqsave(&channel->lock);
	free(channel->peripheral_config);
	channel->peripheral_config=copy;
	channel->peripheral_size=config->peripheral_size;
	channel->slave=*config;
	channel->slave.peripheral_config=copy;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return 0;
}

static unsigned gpi_sg_tre_count(const dma_sg*sg,unsigned count,size_t*total){
	unsigned result=0;
	*total=0;
	for(unsigned i=0;i<count;i++){
		size_t pieces=sg[i].len/GPI_TRE_MAX_LENGTH+
			(sg[i].len%GPI_TRE_MAX_LENGTH!=0);
		if(!sg[i].len||pieces>UINT_MAX-result||sg[i].len>SIZE_MAX-*total)
			return 0;
		result+=(unsigned)pieces,*total+=sg[i].len;
	}
	return result;
}

static void gpi_tre_address(gpi_tre*tre,dma_addr_t address){
	tre->word[0]=gpi_le32((uint32_t)address);
	tre->word[1]=gpi_le32((uint32_t)(address>>32));
}

static unsigned gpi_build_dma_tres(gpi_desc*desc,unsigned at,const dma_sg*sg,unsigned sg_count,bool final_ieot,unsigned flags){
	unsigned start=at;
	for(unsigned i=0;i<sg_count;i++){
		dma_addr_t address=sg[i].addr;
		size_t left=sg[i].len;
		while(left){
			uint32_t length=(uint32_t)MIN(left,(size_t)GPI_TRE_MAX_LENGTH);
			gpi_tre*tre=&desc->tres[at++];
			gpi_tre_address(tre,address);
			tre->word[2]=gpi_le32(length);
			tre->word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_DMA));
			address+=length,left-=length;
		}
	}
	for(unsigned i=start;i<at;i++){
		uint32_t control=gpi_le32(desc->tres[i].word[3]);
		if(i+1U<at)control|=GPI_TRE_CHAIN;
		else{
			if(final_ieot)control|=GPI_TRE_IEOT;
			if(!(flags&DMA_PREP_INTERRUPT))control|=GPI_TRE_BEI;
		}
		desc->tres[i].word[3]=gpi_le32(control);
	}
	return at;
}

static unsigned gpi_build_spi(
	gpi_channel*channel,
	gpi_desc*desc,
	const dma_sg*sg,
	unsigned sg_count,
	dma_transfer_direction direction,
	unsigned flags
){
	const gpi_spi_config*spi=channel->peripheral_config;
	unsigned at=0;
	if(direction==DMA_MEM_TO_DEV&&spi->set_config){
		gpi_tre*tre=&desc->tres[at++];
		tre->word[0]=gpi_le32(
			(spi->word_len&31U)|
			((uint32_t)!!spi->loopback_en<<8)|((uint32_t)!!spi->cs<<11)|
			((uint32_t)!!spi->data_pol_high<<12)|
			((uint32_t)!!spi->clock_pol_high<<13)|
			((uint32_t)!!spi->pack_en<<24)|
			((uint32_t)!!spi->pack_en<<25)
		);
		tre->word[2]=gpi_le32((spi->clk_div&0xfffU)|((spi->clk_src&0xfU)<<16));
		tre->word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_CONFIG0)|GPI_TRE_CHAIN);
	}
	if(direction==DMA_MEM_TO_DEV){
		gpi_tre*tre=&desc->tres[at++];
		uint32_t control=GPI_TRE_TYPE(GPI_TRE_GO);
		tre->word[0]=gpi_le32((spi->cmd&31U)|((spi->cs&7U)<<8)|((uint32_t)!!spi->fragmentation<<26));
		tre->word[2]=gpi_le32(spi->rx_len&0xffffffU);
		if(spi->cmd==SPI_RX)control|=GPI_TRE_IEOB|GPI_TRE_LINK;
		else if(spi->cmd==SPI_TX)control|=GPI_TRE_CHAIN;
		else control|=GPI_TRE_CHAIN|GPI_TRE_LINK;
		tre->word[3]=gpi_le32(control);
	}
	return gpi_build_dma_tres(desc,at,sg,sg_count,direction==DMA_MEM_TO_DEV,flags);
}

static void gpi_i2c_config_tre(gpi_tre*tre,const gpi_i2c_config*i2c){
	tre->word[0]=gpi_le32(
		i2c->low_count|
		((uint32_t)i2c->high_count<<8)|
		((uint32_t)i2c->cycle_count<<16)|
		((uint32_t)!!i2c->pack_enable<<24)|
		((uint32_t)!!i2c->pack_enable<<25)
	);
	tre->word[2]=gpi_le32(i2c->clk_div&0xfffU);
	tre->word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_CONFIG0)|GPI_TRE_CHAIN);
}

static void gpi_i2c_go_tre(gpi_tre*tre,const gpi_i2c_config*i2c){
	uint32_t command=i2c->multi_msg?I2C_READ:i2c->op;
	tre->word[0]=gpi_le32(
		(command&31U)|
		((uint32_t)(i2c->addr&0x7fU)<<8)|
		((uint32_t)!!i2c->stretch<<26)
	);
	tre->word[2]=gpi_le32(i2c->rx_len&0xffffffU);
	tre->word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_GO)|(i2c->multi_msg?GPI_TRE_LINK:GPI_TRE_CHAIN));
}

static unsigned gpi_build_i2c(gpi_channel*channel,gpi_desc*desc,const dma_sg*sg,unsigned sg_count,unsigned flags){
	const gpi_i2c_config*i2c=channel->peripheral_config;
	unsigned at=0;
	if(i2c->lock_bus){
		gpi_tre*tre=&desc->tres[at++];
		tre->word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_LOCK)|GPI_TRE_CHAIN);
	}
	if(i2c->set_config)gpi_i2c_config_tre(&desc->tres[at++],i2c);
	if(i2c->op==I2C_WRITE)gpi_i2c_go_tre(&desc->tres[at++],i2c);
	if(i2c->op==I2C_READ||!i2c->multi_msg){
		at=gpi_build_dma_tres(desc,at,sg,sg_count,true,flags);
		if(i2c->unlock_bus&&at)
			desc->tres[at-1U].word[3]=gpi_le32(gpi_le32(desc->tres[at-1U].word[3])|GPI_TRE_CHAIN);
	}
	/* The release completes the descriptor, after the data it follows. */
	if(i2c->unlock_bus){
		gpi_tre*tre=&desc->tres[at++];
		tre->word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_UNLOCK)|GPI_TRE_IEOB);
	}
	return at;
}

dma_async_tx_descriptor*gpi_prep_slave_sg(
	dma_chan*chan,
	const dma_sg*sg,
	unsigned sg_count,
	dma_transfer_direction direction,
	unsigned flags
){
	gpi_channel*channel=chan?chan->private:NULL;
	gpi_desc*desc;
	size_t total,allocation;
	unsigned data_tres,prefix=0,maximum;
	if(!channel||!channel->resources||channel->failed||(direction!=DMA_MEM_TO_DEV&&direction!=DMA_DEV_TO_MEM))return NULL;
	if((channel->chid==GPI_TX_CHANNEL)!=(direction==DMA_MEM_TO_DEV))return NULL;
	data_tres=gpi_sg_tre_count(sg,sg_count,&total);
	if(!data_tres)return NULL;
	if(channel->protocol==QCOM_GPI_SPI){
		const gpi_spi_config*spi=channel->peripheral_config;
		if(!spi||channel->peripheral_size<sizeof(*spi))return NULL;
		prefix=direction==DMA_MEM_TO_DEV?(unsigned)!!spi->set_config+1U:0;
	}else if(channel->protocol==QCOM_GPI_I2C){
		const gpi_i2c_config*i2c=channel->peripheral_config;
		if(!i2c||channel->peripheral_size<sizeof(*i2c))return NULL;
		if((i2c->lock_bus||i2c->unlock_bus)&&direction!=DMA_MEM_TO_DEV)return NULL;
		prefix=(unsigned)!!i2c->set_config+(i2c->op==I2C_WRITE)+!!i2c->lock_bus+!!i2c->unlock_bus;
		if(i2c->op==I2C_WRITE&&i2c->multi_msg)data_tres=0;
	}else if(channel->protocol!=QCOM_GPI_UART)return NULL;
	maximum=prefix+data_tres;
	if(!maximum||maximum>=GPI_TRANSFER_ELEMENTS||
		(size_t)maximum>(SIZE_MAX-sizeof(*desc))/sizeof(desc->tres[0]))return NULL;
	allocation=sizeof(*desc)+(size_t)maximum*sizeof(desc->tres[0]);
	if(unlikely(!(desc=zalloc(allocation))))return NULL;
	desc->tx.chan=chan;
	desc->length=total;
	if(channel->protocol==QCOM_GPI_SPI)
		desc->tre_count=gpi_build_spi(channel,desc,sg,sg_count,direction,flags);
	else if(channel->protocol==QCOM_GPI_I2C)
		desc->tre_count=gpi_build_i2c(channel,desc,sg,sg_count,flags);
	else desc->tre_count=gpi_build_dma_tres(desc,0,sg,sg_count,true,flags);
	if(!desc->tre_count||desc->tre_count>maximum){
		free(desc);
		return NULL;
	}
	return &desc->tx;
}

static gpi_desc*gpi_probe_desc(gpi_channel*channel,unsigned count){
	gpi_desc*desc;
	uintn_t flags;
	if(!channel||!channel->instance||!channel->chan||!channel->resources||
		channel->chid!=GPI_TX_CHANNEL||
		!__atomic_load_n(&channel->instance->probe_armed,__ATOMIC_ACQUIRE)){
		errno=EINVAL;
		return NULL;
	}
	flags=spinlock_lock_irqsave(&channel->lock);
	bool busy=channel->instance->state!=GPI_SW_ACTIVE||channel->failed||
		!channel->ring.configured||channel->pending_head||channel->active_head||
		channel->ring.read!=channel->ring.write;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	if(busy){errno=EBUSY;return NULL;}
	if(!(desc=zalloc(sizeof(*desc)+count*sizeof(gpi_tre)))){errno=ENOMEM;return NULL;}
	desc->tx.chan=channel->chan;
	desc->tre_count=count;
	return desc;
}

dma_async_tx_descriptor*gpi_probe_prep_nop(gpi_channel*channel){
	gpi_desc*desc=gpi_probe_desc(channel,1);
	if(!desc)return NULL;
	/* Fetch one TRE and request an event without issuing an SE command. */
	desc->tres[0].word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_NOP)|GPI_TRE_IEOB);
	return &desc->tx;
}

dma_async_tx_descriptor*gpi_probe_prep_i2c(gpi_channel*channel,const gpi_i2c_config*config,bool go){
	gpi_desc*desc;
	if(!channel||channel->protocol!=QCOM_GPI_I2C||!config||!config->set_config||
		config->op!=I2C_WRITE||config->addr>0x7fU||config->clk_div>0xfffU||
		config->rx_len||config->stretch||config->multi_msg||config->lock_bus||config->unlock_bus){
		errno=EINVAL;
		return NULL;
	}
	if(!(desc=gpi_probe_desc(channel,go?2U:1U)))return NULL;
	gpi_i2c_config_tre(&desc->tres[0],config);
	if(go)gpi_i2c_go_tre(&desc->tres[1],config);
	desc->tres[desc->tre_count-1U].word[3]=gpi_le32(
		GPI_TRE_TYPE(go?GPI_TRE_GO:GPI_TRE_CONFIG0)|GPI_TRE_IEOB);
	return &desc->tx;
}

int gpi_free_descriptor(dma_async_tx_descriptor*tx){
	gpi_channel*channel=tx&&tx->chan?tx->chan->private:NULL;
	if(!channel||channel->chan!=tx->chan)return EINVAL;
	if(tx->cookie!=DMA_COOKIE_INVALID)return EBUSY;
	free((gpi_desc*)tx);
	return 0;
}

dma_cookie_t gpi_submit(dma_async_tx_descriptor*tx){
	gpi_channel*channel=tx&&tx->chan?tx->chan->private:NULL;
	gpi_device*gpi;
	gpi_desc*desc=(gpi_desc*)tx;
	dma_cookie_t cookie;
	uintn_t flags;
	if(!channel||(gpi=channel->instance->gpi)==NULL||tx->cookie)
		return DMA_COOKIE_INVALID;
	if(__atomic_load_n(&channel->instance->quiescing,__ATOMIC_ACQUIRE))return DMA_COOKIE_INVALID;
	spinlock_lock(&gpi->engine.lock);
	cookie=gpi->engine.next_cookie++;
	if(!cookie)cookie=gpi->engine.next_cookie++;
	spinlock_unlock(&gpi->engine.lock);
	tx->cookie=cookie;
	flags=spinlock_lock_irqsave(&channel->lock);
	gpi_desc_append(&channel->pending_head,&channel->pending_tail,desc);
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return cookie;
}

void gpi_issue_locked(gpi_channel*channel){
	gpi_instance*instance=channel->instance;
	gpi_device*gpi=instance->gpi;
	gpi_ring*ring=&channel->ring;
	bool queued=false;
	if(__atomic_load_n(&instance->quiescing,__ATOMIC_ACQUIRE)||instance->state!=GPI_SW_ACTIVE||channel->failed)return;
	while(channel->pending_head&&gpi_ring_available(ring)>=channel->pending_head->tre_count){
		gpi_desc*desc=gpi_desc_pop(&channel->pending_head,&channel->pending_tail);
		desc->first_slot=ring->write;
		for(unsigned i=0;i<desc->tre_count;i++){
			memcpy(ring->base+(size_t)ring->write*GPI_ELEMENT_SIZE,&desc->tres[i],sizeof(desc->tres[i]));
			ring->write=(ring->write+1U)&(ring->elements-1U);
		}
		desc->last_slot=(ring->write+ring->elements-1U)&
			(ring->elements-1U);
		gpi_desc_append(&channel->active_head,&channel->active_tail,desc);
		queued=true;
	}
	if(queued){
		bool trace;
		dma_sync_single_for_device(gpi->dev,ring->dma,ring->length,DMA_TO_DEVICE);
		mem_barrier();
		__atomic_store_n(&instance->trace_irq_count,0,__ATOMIC_RELAXED);
		__atomic_store_n(&instance->trace_poll_count,0,__ATOMIC_RELAXED);
		__atomic_add_fetch(&instance->transfer_sequence,1,__ATOMIC_RELEASE);
		trace=instance->probe_armed&&!__atomic_exchange_n(&instance->trace_transfer,true,__ATOMIC_ACQ_REL);
		if(trace)gpi_trace(instance,"first transfer doorbell before");
		gpi_write(gpi,GPI_CH_DOORBELL(instance->id,channel->chid),gpi_ring_dma_low(ring,ring->write));
		if(__atomic_load_n(&instance->probe_armed,__ATOMIC_ACQUIRE))
			__atomic_store_n(&instance->probe_doorbell,
				__atomic_load_n(&instance->transfer_sequence,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
		if(trace)gpi_trace(instance,"first transfer doorbell returned");
	}
}

void gpi_issue_pending(dma_chan*chan){
	gpi_channel*channel=chan?chan->private:NULL;
	uintn_t flags;
	bool trace;
	if(!channel)return;
	flags=spinlock_lock_irqsave(&channel->lock);
	gpi_issue_locked(channel);
	trace=channel->instance->probe_armed&&__atomic_load_n(&channel->instance->trace_transfer,__ATOMIC_ACQUIRE)&&
		!__atomic_exchange_n(&channel->instance->trace_issue_return,true,__ATOMIC_RELAXED);
	if(trace)gpi_trace(channel->instance,"first issue locked return");
	spinlock_unlock_irqrestore(&channel->lock,flags);
	if(trace)gpi_trace(channel->instance,"first issue unlocked return");
}

dma_status gpi_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state){
	gpi_channel*channel=chan?chan->private:NULL;
	gpi_desc*desc;
	dma_status status=DMA_TX_UNKNOWN;
	uintn_t flags;
	if(!channel||!cookie)return DMA_TX_UNKNOWN;
	if(state)state->error=0;
	flags=spinlock_lock_irqsave(&channel->lock);
	if(channel->result_cookie==cookie){
		status=DMA_TX_ERROR;
		if(state)state->error=channel->result;
		goto out;
	}
	for(desc=channel->pending_head;desc;desc=desc->next)
		if(desc->tx.cookie==cookie)break;
	if(!desc)for(desc=channel->active_head;desc;desc=desc->next)
		if(desc->tx.cookie==cookie)break;
	if(desc){
		status=channel->instance->state==GPI_SW_PAUSED?
			DMA_TX_PAUSED:DMA_TX_IN_PROGRESS;
		if(state)state->residue=desc->length;
	}else if(channel->error_first&&cookie>=channel->error_first&&cookie<=channel->error_last){
		status=DMA_TX_ERROR;
		if(state)state->error=cookie==channel->result_cookie?channel->result:EIO;
	}
	else if(channel->completed_cookie&&cookie<=channel->completed_cookie)
		status=DMA_TX_COMPLETE;
	out:
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return status;
}

int gpi_mark_stale_events_locked(gpi_channel*channel){
	gpi_instance*instance=channel->instance;
	gpi_ring*ring=&instance->event_ring;
	unsigned hardware;
	int r;
	r=0;
	if(!ring->configured)goto out;
	gpi_probe_step(channel,"stale sync CPU begin",0);
	dma_sync_single_for_cpu(instance->gpi->dev,ring->dma,ring->length,DMA_FROM_DEVICE);
	gpi_probe_step(channel,"stale sync CPU returned",0);
	gpi_probe_step(channel,"stale RP read begin",0);
	r=gpi_ring_index_from_low(ring,gpi_read(instance->gpi,GPI_EV_CONTEXT(instance->id)+GPI_CONTEXT_RP_LSB),&hardware);
	gpi_probe_step(channel,"stale RP read returned",r);
	if(r)goto sync;
	for(unsigned at=ring->read;at!=hardware;at=(at+1U)&(ring->elements-1U)){
		uint32_t*event=(uint32_t*)(ring->base+(size_t)at*GPI_ELEMENT_SIZE);
		uint32_t word3=gpi_le32(event[3]);
		if((word3>>24)==channel->chid){
			word3=(word3&~(0xffU<<16))|(GPI_EVENT_STALE<<16);
			event[3]=gpi_le32(word3);
		}
	}
	sync:
	gpi_probe_step(channel,"stale sync device begin",r);
	dma_sync_single_for_device(instance->gpi->dev,ring->dma,ring->length,DMA_FROM_DEVICE);
	gpi_probe_step(channel,"stale sync device returned",r);
	out:
	return r;
}

int gpi_mark_stale_events(gpi_channel*channel){
	gpi_instance*instance=channel->instance;
	gpi_probe_step(channel,"stale event lock begin",0);
	int r=sched_can_block()?mutex_lock(&instance->event_lock):mutex_trylock(&instance->event_lock);
	if(r)return r;
	gpi_probe_step(channel,"stale event lock acquired",0);
	r=gpi_mark_stale_events_locked(channel);
	mutex_unlock(&instance->event_lock);
	gpi_probe_step(channel,"stale event lock released",r);
	return r;
}

int gpi_reset(dma_chan*chan,bool callbacks){
	gpi_channel*requested=chan?chan->private:NULL;
	gpi_instance*instance;
	unsigned first,last;
	int r=0,current;
	bool was_paused,healthy=true;
	if(!requested||(instance=requested->instance)==NULL)return EINVAL;
	task*caller=task_current();
	for(unsigned i=0;caller&&i<GPI_CHANNELS_PER_INSTANCE;i++)
		if(__atomic_load_n(&instance->channels[i].retire_task,__ATOMIC_ACQUIRE)==caller)return EBUSY;
	if(__atomic_exchange_n(&instance->quiescing,true,__ATOMIC_ACQ_REL))return EBUSY;
	/* Callbacks may enter control paths; never join them under either mutex. */
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)
		(void)cancel_work_sync(&instance->channels[i].retire_work);
	if(instance->probe_armed)gpi_trace(instance,"terminate control lock begin");
	if((r=mutex_lock(&instance->control_lock))!=0)goto release;
	__atomic_store_n(&instance->probe_recovery,true,__ATOMIC_RELEASE);
	gpi_probe_step(requested,"terminate control lock acquired",0);
	if(!requested->resources||(instance->state!=GPI_SW_ACTIVE&&instance->state!=GPI_SW_PAUSED&&instance->state!=GPI_SW_FAULTED)){
		if(!requested->resources)gpi_purge_channel(requested,callbacks);
		else r=EBUSY;
		goto out;
	}
	first=requested->protocol==QCOM_GPI_UART?requested->chid:0;
	last=requested->protocol==QCOM_GPI_UART?first+1U:2U;
	was_paused=instance->state==GPI_SW_PAUSED;
	gpi_probe_step(requested,"terminate event lock begin",0);
	if((r=mutex_lock(&instance->event_lock))!=0)goto out;
	gpi_probe_step(requested,"terminate event lock acquired",0);
	gpi_probe_dump_events(instance);
	gpi_probe_step(requested,"terminate IRQ read begin",0);
	if(gpi_read(instance->gpi,GPI_IRQ_TYPE(instance->id))){
		gpi_probe_step(requested,"terminate pending IRQ begin",0);
		gpi_command_status(instance);
		(void)gpi_poll_irq(instance);
		gpi_probe_step(requested,"terminate pending IRQ returned",0);
	}
	instance->state=GPI_SW_TERMINATING;
	for(unsigned i=first;i<last;i++){
		gpi_channel*channel=&instance->channels[i];
		if(!channel->resources)continue;
		gpi_probe_step(channel,"stop state read begin",0);
		instance->channel_state[i]=gpi_channel_hw_state(instance,i);
		gpi_probe_step(channel,"stop state read returned",instance->channel_state[i]);
		if(!was_paused){
			gpi_probe_step(channel,"stop command begin",0);
			current=gpi_channel_command(instance,channel,GPI_CH_CMD_STOP,GPI_STATE_STOPPED,false);
			gpi_probe_step(channel,"stop command returned",current);
			if(current){
				channel->failed=true;
			}
		}
	}
	for(unsigned i=first;i<last;i++){
		gpi_channel*channel=&instance->channels[i];
		if(!channel->resources)continue;
		gpi_probe_step(channel,"reset command begin",0);
		current=gpi_channel_command(instance,channel,GPI_CH_CMD_RESET,GPI_STATE_ALLOCATED,false);
		gpi_probe_step(channel,"reset command returned",current);
		if(current){
			if(!r)r=current;
			channel->failed=true;
			continue;
		}
		current=gpi_mark_stale_events_locked(channel);
		if(current){
			if(!r)r=current;
			channel->failed=true;
			continue;
		}
	}
	/* A paired transfer may share buffers: retain both lists if either reset fails. */
	for(unsigned i=first;!r&&i<last;i++){
		gpi_channel*channel=&instance->channels[i];
		if(!channel->resources)continue;
		gpi_probe_step(channel,"purge begin",0);
		gpi_purge_channel(channel,callbacks);
		gpi_probe_step(channel,"purge returned",0);
		gpi_probe_step(channel,"reprogram begin",0);
		gpi_program_channel(channel);
		gpi_probe_step(channel,"reprogram returned",0);
		channel->failed=false;
	}
	if(!r&&!was_paused){
		for(unsigned i=first;i<last;i++){
			gpi_channel*channel=&instance->channels[i];
			if(!channel->resources)continue;
			gpi_probe_step(channel,"restart begin",0);
			current=gpi_channel_command(instance,channel,GPI_CH_CMD_START,GPI_STATE_STARTED,false);
			gpi_probe_step(channel,"restart returned",current);
			if(current){
				if(!r)r=current;
				channel->failed=true;
			}
		}
	}
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		gpi_channel*channel=&instance->channels[i];
		if(!channel->resources)continue;
		if(channel->failed||(!was_paused&&
		instance->channel_state[i]!=GPI_STATE_STARTED))healthy=false;
	}
	instance->state=healthy&&!r?(was_paused?GPI_SW_PAUSED:GPI_SW_ACTIVE):
		GPI_SW_FAULTED;
	instance->recovery_needed=false;
	mutex_unlock(&instance->event_lock);
	gpi_probe_step(requested,"terminate event lock released",r);
	out:
	gpi_probe_step(requested,"terminate control unlock begin",r);
	__atomic_store_n(&instance->probe_recovery,false,__ATOMIC_RELEASE);
	mutex_unlock(&instance->control_lock);
	if(instance->probe_armed)gpi_trace(instance,"terminate control unlocked");
	release:
	__atomic_store_n(&instance->quiescing,false,__ATOMIC_RELEASE);
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		gpi_channel*channel=&instance->channels[i];
		uintn_t flags=spinlock_lock_irqsave(&channel->lock);
		bool pending=channel->retired_head!=NULL;
		spinlock_unlock_irqrestore(&channel->lock,flags);
		if(pending)(void)queue_work(system_highpri_wq,&channel->retire_work);
	}
	if(!r&&instance->event_ring.configured)(void)queue_work(system_highpri_wq,&instance->event_work);
	return r;
}

int gpi_terminate(dma_chan*chan){
	return gpi_reset(chan,false);
}

int gpi_pause(dma_chan*chan){
	gpi_channel*channel=chan?chan->private:NULL;
	gpi_instance*instance;
	int r=0,current;
	uint32_t stopped=0;
	bool rollback_failed=false;
	if(!channel||(instance=channel->instance)==NULL)return EINVAL;
	if(__atomic_load_n(&instance->quiescing,__ATOMIC_ACQUIRE))return EBUSY;
	if((r=mutex_lock(&instance->control_lock))!=0)return r;
	if(instance->state==GPI_SW_PAUSED)goto out;
	if(instance->state!=GPI_SW_ACTIVE){
		r=EINVAL;
		goto out;
	}
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		if(!instance->channels[i].resources||instance->channel_state[i]!=GPI_STATE_STARTED)continue;
		current=gpi_channel_command(instance,&instance->channels[i],GPI_CH_CMD_STOP,GPI_STATE_STOPPED,false);
		if(current){
			r=current;
			break;
		}
		stopped|=BIT(i);
	}
	if(r)for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)if(stopped&BIT(i))
		if(gpi_channel_command(instance,&instance->channels[i],GPI_CH_CMD_START,GPI_STATE_STARTED,false)!=0){
			instance->channels[i].failed=true;
			rollback_failed=true;
		}
	if(!r){
		irq_disable(instance->irq);
		instance->irq_line_enabled=false;
		instance->state=GPI_SW_PAUSED;
	}else if(rollback_failed)instance->state=GPI_SW_FAULTED;
	out:
	mutex_unlock(&instance->control_lock);
	return r;
}

int gpi_resume(dma_chan*chan){
	gpi_channel*channel=chan?chan->private:NULL;
	gpi_instance*instance;
	int r=0,current;
	uint32_t started=0;
	bool rollback_failed=false;
	if(!channel||(instance=channel->instance)==NULL)return EINVAL;
	if(__atomic_load_n(&instance->quiescing,__ATOMIC_ACQUIRE))return EBUSY;
	if((r=mutex_lock(&instance->control_lock))!=0)return r;
	if(instance->state==GPI_SW_ACTIVE)goto out;
	if(instance->state!=GPI_SW_PAUSED){
		r=EINVAL;
		goto out;
	}
	if(!instance->irq_line_enabled){
		irq_enable(instance->irq);
		instance->irq_line_enabled=true;
	}
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		if(!instance->channels[i].resources||instance->channel_state[i]==GPI_STATE_STARTED)continue;
		current=gpi_channel_command(instance,&instance->channels[i],GPI_CH_CMD_START,GPI_STATE_STARTED,false);
		if(current){
			r=current;
			break;
		}
		started|=BIT(i);
	}
	if(r){
		for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)if(started&BIT(i))
			if(gpi_channel_command(instance,&instance->channels[i],GPI_CH_CMD_STOP,GPI_STATE_STOPPED,false)!=0){
				instance->channels[i].failed=true;
				rollback_failed=true;
			}
		if(!rollback_failed){
			irq_disable(instance->irq);
			instance->irq_line_enabled=false;
		}
	}
	instance->state=r?(rollback_failed?GPI_SW_FAULTED:GPI_SW_PAUSED):
		GPI_SW_ACTIVE;
	if(!r)for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)
		if(instance->channels[i].resources)
			gpi_issue_pending(instance->channels[i].chan);
	out:
	mutex_unlock(&instance->control_lock);
	return r;
}
