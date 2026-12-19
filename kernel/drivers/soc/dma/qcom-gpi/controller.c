/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include "qcom-gpi.h"
#include<kernel/soc/cpu.h>
#include<kernel/soc/iommu.h>
#include<kernel/mm/memory.h>

void gpi_probe_log(const char*line){
	(void)ramoops_write_atomic(line,strlen(line));
	log_print(!strncmp(line,"WARN: ",6)?LOG_WARNING:LOG_INFO,line);
}

void gpi_probe_step(gpi_channel*channel,const char*phase,int value){
	char label[112];
	if(!sched_can_block()||!__atomic_load_n(&channel->instance->probe_armed,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&channel->instance->probe_recovery,__ATOMIC_ACQUIRE))return;
	snprintf(label,sizeof(label),"ch%u %s value %d",channel->chid,phase,value);
	gpi_trace(channel->instance,label);
}

uintn_t gpi_irq_lock(gpi_instance*instance){
	uintn_t flags=spinlock_lock_irqsave(&instance->irq_lock);
	cpu*c=cpu_get_current();
	__atomic_store_n(&instance->irq_lock.cpu,c?c->index:UINTN_MAX,__ATOMIC_RELEASE);
	return flags;
}

void gpi_irq_unlock(gpi_instance*instance,uintn_t flags){
	__atomic_store_n(&instance->irq_lock.cpu,UINTN_MAX,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&instance->irq_lock,flags);
}

#define GPI_I2C_NACK BIT(6)
#define GPI_I2C_PROTOCOL BIT(8)
#define GPI_I2C_ARBITRATION BIT(9)

int gpi_i2c_status_error(uint16_t status){
	/* GENI GP_IRQ1/3/4 appear at event status bits 6/8/9. */
	if(status&~(GPI_I2C_NACK|GPI_I2C_PROTOCOL|GPI_I2C_ARBITRATION))return EIO;
	if(status&GPI_I2C_PROTOCOL)return EPROTO;
	if(status&GPI_I2C_ARBITRATION)return EAGAIN;
	if(status&GPI_I2C_NACK)return ENXIO;
	return EIO;
}

static void gpi_complete_event(gpi_channel*channel,unsigned new_read,uint32_t transferred,uint8_t code,uint16_t status){
	gpi_desc*done=NULL;
	gpi_desc*done_tail=NULL;
	gpi_desc*desc;
	unsigned consumed,outstanding;
	int result=channel->protocol==QCOM_GPI_I2C?gpi_i2c_status_error(status):EIO;
	gpi_probe_step(channel,"completion channel lock begin",code);
	uintn_t flags=spinlock_lock_irqsave(&channel->lock);
	gpi_probe_step(channel,"completion channel lock acquired",code);
	if(channel->failed){spinlock_unlock_irqrestore(&channel->lock,flags);return;}
	consumed=gpi_ring_distance(&channel->ring,channel->ring.read,new_read);
	outstanding=gpi_ring_distance(&channel->ring,channel->ring.read,channel->ring.write);
	if(consumed>outstanding){
		dev_error(
			channel->instance->gpi->dev,
			"GPI%u channel %u completion advanced %u/%u TREs",
			channel->instance->id,
			channel->chid,
			consumed,
			outstanding
		);
		code=GPI_COMPLETION_ERROR;
		result=EIO;
		new_read=channel->ring.write;
	}
	if(code==GPI_COMPLETION_ERROR){
		unsigned remaining=consumed;
		channel->result_cookie=0;
		for(desc=channel->active_head;desc&&remaining;desc=desc->next){
			unsigned count=desc->tre_count-desc->consumed_tres;
			if(remaining<=count){channel->result_cookie=desc->tx.cookie;break;}
			remaining-=count;
		}
		if(!channel->result_cookie&&channel->active_head)channel->result_cookie=channel->active_head->tx.cookie;
		channel->result=result;
		/* Later TREs may still be owned by hardware until the pair is reset. */
		channel->failed=true;
		channel->instance->recovery_needed=true;
		goto update;
	}
	while((desc=channel->active_head)&&consumed){
		unsigned needed=desc->tre_count-desc->consumed_tres;
		unsigned take=MIN(consumed,needed);
		desc->consumed_tres+=take,consumed-=take;
		if(desc->consumed_tres<desc->tre_count)break;
		(void)gpi_desc_pop(&channel->active_head,&channel->active_tail);
		channel->completed_cookie=desc->tx.cookie;
		gpi_desc_append(&done,&done_tail,desc);
	}
	update:
	channel->ring.read=new_read;
	(void)transferred;
	if(!channel->failed)gpi_issue_locked(channel);
	spinlock_unlock_irqrestore(&channel->lock,flags);
	gpi_probe_step(channel,"completion channel lock released",code);
	gpi_desc_retire(channel,done);
	gpi_probe_step(channel,"completion retire returned",code);
}

static void gpi_fail_instance(gpi_instance*instance);

void gpi_probe_dump_events(gpi_instance*instance){
	gpi_ring*ring=&instance->event_ring;
	unsigned hardware;
	char line[160];
	if(!instance->probe_armed||!ring->configured)return;
	gpi_probe_step(&instance->channels[0],"pending event sync begin",0);
	dma_sync_single_for_cpu(instance->gpi->dev,ring->dma,ring->length,DMA_FROM_DEVICE);
	gpi_probe_step(&instance->channels[0],"pending event RP begin",0);
	uint32_t low=gpi_read(instance->gpi,GPI_EV_CONTEXT(instance->id)+GPI_CONTEXT_RP_LSB);
	int r=gpi_ring_index_from_low(ring,low,&hardware);
	gpi_probe_step(&instance->channels[0],"pending event RP returned",r);
	if(r)return;
	for(unsigned at=ring->read,count=0;at!=hardware&&count<8U;at=(at+1U)&(ring->elements-1U),count++){
		uint32_t*raw=(uint32_t*)(ring->base+(size_t)at*GPI_ELEMENT_SIZE);
		snprintf(line,sizeof(line),"INFO: GPI%u pending event slot%u: %08x %08x %08x %08x\n",
			instance->id,at,gpi_le32(raw[0]),gpi_le32(raw[1]),gpi_le32(raw[2]),gpi_le32(raw[3]));
		gpi_probe_log(line);
	}
}

static void gpi_process_events(gpi_instance*instance){
	gpi_device*gpi=instance->gpi;
	gpi_ring*ring=&instance->event_ring;
	unsigned hardware,logged=0;
	if(!ring->configured)return;
	gpi_probe_step(&instance->channels[0],"event sync CPU begin",0);
	dma_sync_single_for_cpu(gpi->dev,ring->dma,ring->length,DMA_FROM_DEVICE);
	gpi_probe_step(&instance->channels[0],"event sync CPU returned",0);
	for(unsigned batches=0;;batches++){
		gpi_probe_step(&instance->channels[0],"event RP read begin",batches);
		uint32_t low=gpi_read(gpi,GPI_EV_CONTEXT(instance->id)+GPI_CONTEXT_RP_LSB);
		gpi_probe_step(&instance->channels[0],"event RP read returned",(int)low);
		if(gpi_ring_index_from_low(ring,low,&hardware)!=0){
			dev_error(gpi->dev,"GPI%u invalid event RP %#x",instance->id,low);
			gpi_disable_interrupts(instance);
			gpi_fail_instance(instance);
			break;
		}
		if(hardware==ring->read)break;
		if(batches==ring->elements){
			dev_error(gpi->dev,"GPI%u event ring did not drain",instance->id);
			gpi_disable_interrupts(instance);
			gpi_fail_instance(instance);
			break;
		}
		while(ring->read!=hardware){
			uint32_t*raw=(uint32_t*)(ring->base+(size_t)ring->read*GPI_ELEMENT_SIZE);
			uint32_t word2=gpi_le32(raw[2]),word3=gpi_le32(raw[3]);
			uint8_t type=(uint8_t)(word3>>16),chid=(uint8_t)(word3>>24);
			if(instance->probe_armed&&logged++<8U){
				char line[160];
				snprintf(line,sizeof(line),"INFO: GPI%u event slot%u: %08x %08x %08x %08x\n",
					instance->id,ring->read,gpi_le32(raw[0]),gpi_le32(raw[1]),word2,word3);
				gpi_probe_log(line);
			}
			if(chid<GPI_CHANNELS_PER_INSTANCE&&(type==GPI_EVENT_XFER_COMPLETE||type==GPI_EVENT_IMMEDIATE)){
				gpi_channel*channel=&instance->channels[chid];
				unsigned tre_index;
				int valid;
				if(type==GPI_EVENT_XFER_COMPLETE)
					valid=gpi_ring_index_from_low(&channel->ring,gpi_le32(raw[0]),&tre_index);
				else{
					tre_index=(word2>>8)&0xffffU;
					valid=tre_index<channel->ring.elements?0:EINVAL;
				}
				if(!valid)gpi_complete_event(
					channel,
					(tre_index+1U)&(channel->ring.elements-1U),
					type==GPI_EVENT_IMMEDIATE?word2&0xfU:word2&0xffffffU,
					(uint8_t)(word2>>24),(uint16_t)word3
				);
				else dev_error(gpi->dev,"GPI%u channel %u bad event TRE",instance->id,chid);
			}else if(type!=GPI_EVENT_STALE&&type!=GPI_EVENT_QUP_NOTIFY)
				dev_warn(gpi->dev,"GPI%u unknown event type %#x",instance->id,type);
			ring->read=(ring->read+1U)&(ring->elements-1U);
			ring->write=(ring->write+1U)&(ring->elements-1U);
		}
		mem_barrier();
		gpi_probe_step(&instance->channels[0],"event doorbell begin",ring->write);
		gpi_write(gpi,GPI_EV_DOORBELL(instance->id),gpi_ring_dma_low(ring,ring->write));
		gpi_probe_step(&instance->channels[0],"event IEOB clear begin",0);
		gpi_write(gpi,GPI_IEOB_IRQ_CLEAR(instance->id),BIT(0));
		gpi_probe_step(&instance->channels[0],"event IEOB clear returned",0);
	}
	gpi_probe_step(&instance->channels[0],"event sync device begin",0);
	dma_sync_single_for_device(gpi->dev,ring->dma,ring->length,DMA_FROM_DEVICE);
	gpi_probe_step(&instance->channels[0],"event sync device returned",0);
}

static void gpi_fail_instance(gpi_instance*instance){
	instance->recovery_needed=true;
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		gpi_channel*channel=&instance->channels[i];
		uintn_t flags=spinlock_lock_irqsave(&channel->lock);
		channel->failed=true;
		spinlock_unlock_irqrestore(&channel->lock,flags);
	}
	instance->state=GPI_SW_FAULTED;
}

void gpi_trace(gpi_instance*instance,const char*phase){
	if(!instance->probe_armed||!sched_can_block())return;
	cpu*c=cpu_get_current();
	char line[192];
	int length=snprintf(line,sizeof(line),"WARN: GPI%u %s IRQ %u state %u line %u CPU %u irqs %u depth %u\n",
		instance->id,phase,instance->irq,(unsigned)instance->state,instance->irq_line_enabled,
		c?(unsigned)c->index:UINT_MAX,irq_enabled(),c?c->atomic_depth:0);
	if(length>0)gpi_probe_log(line);
}

void gpi_event_work(work_struct*work){
	gpi_instance*instance=container_of_work(work,gpi_instance,event_work);
	gpi_device*gpi=instance->gpi;
	uint32_t error,status;
	uintn_t flags;
	gpi_probe_step(&instance->channels[0],"event worker lock begin",0);
	if(mutex_lock_uninterruptible(&instance->event_lock))return;
	gpi_probe_step(&instance->channels[0],"event worker lock acquired",0);
	flags=gpi_irq_lock(instance);
	error=instance->irq_error_type,status=instance->irq_error_status;
	uint32_t error_log=instance->irq_error_log;
	instance->irq_error_type=instance->irq_error_status=0;
	gpi_irq_unlock(instance,flags);
	if(error){
		dev_error(gpi->dev,"GPI%u deferred IRQ error: type %#x status %#x log %#x",
			instance->id,error,status,error_log);
		gpi_fail_instance(instance);
	}else if(!__atomic_load_n(&instance->quiescing,__ATOMIC_ACQUIRE)&&instance->state>=GPI_SW_PREPARE){
		gpi_probe_step(&instance->channels[0],"event processing begin",0);
		gpi_process_events(instance);
		gpi_probe_step(&instance->channels[0],"event processing returned",0);
	}
	flags=gpi_irq_lock(instance);
	if(instance->interrupts_configured&&instance->state>=GPI_SW_PREPARE){
		gpi_probe_step(&instance->channels[0],"event IEOB enable begin",0);
		gpi_write(gpi,GPI_IRQ_TYPE_MASK(instance->id),gpi_read(gpi,GPI_IRQ_TYPE_MASK(instance->id))|GPI_IRQ_IEOB);
		gpi_probe_step(&instance->channels[0],"event IEOB enable returned",0);
	}
	gpi_irq_unlock(instance,flags);
	bool recover=instance->recovery_needed;
	if(recover&&!instance->command_waiting)instance->recovery_needed=false;
	mutex_unlock(&instance->event_lock);
	gpi_probe_step(&instance->channels[0],"event worker returned",0);
	for(unsigned i=0;recover&&i<GPI_CHANNELS_PER_INSTANCE;i++){
		gpi_channel*channel=&instance->channels[i];
		if(instance->command_waiting){
			instance->recovery_needed=true;
			break;
		}
		if(channel->failed&&channel->resources){
			(void)gpi_reset(channel->chan,true);
			break;
		}
	}
}

uint32_t gpi_process_global_error(gpi_instance *instance, uint32_t *log)
{
	gpi_device *gpi = instance->gpi;
	uint32_t status = gpi_read(gpi, GPI_GLOBAL_IRQ_STATUS(instance->id));
	uint32_t error_log = gpi_read(gpi, GPI_ERROR_LOG(instance->id));
	/*
	 * Linux consumes the documented global error bit and hardware log
	 * before carrying on. A transfer failure is reported by its completion.
	 */
	gpi_write(gpi, GPI_GLOBAL_IRQ_CLEAR(instance->id), status);
	gpi_write(gpi, GPI_ERROR_LOG(instance->id), 0);
	instance->irq_error_log = error_log;
	if (log)
		*log = error_log;
	return status;
}

uint32_t gpi_process_general_error(gpi_instance *instance)
{
	gpi_device *gpi = instance->gpi;
	uint32_t status = gpi_read(gpi, GPI_GENERAL_IRQ_STATUS(instance->id));

	/* General status is informational; acknowledge it without stopping DMA. */
	gpi_write(gpi, GPI_GENERAL_IRQ_CLEAR(instance->id), status);
	return status;
}

static bool gpi_handle_irq(gpi_instance*instance,bool polling){
	gpi_device*gpi;
	bool handled=false;
	if(!instance)return false;
	if(!polling)__atomic_add_fetch(&instance->irq_calls,1,__ATOMIC_RELAXED);
	if(instance->probe_armed&&__atomic_load_n(&instance->transfer_sequence,__ATOMIC_ACQUIRE))
		__atomic_add_fetch(polling?&instance->trace_poll_count:&instance->trace_irq_count,1,__ATOMIC_RELAXED);
	gpi=instance->gpi;
	for(unsigned loops=0;loops<32U;loops++){
		uint32_t type,error=0,status=0;
		bool command_done=false,defer=false;
		uintn_t flags=gpi_irq_lock(instance);
		if(!gpi||instance->state<GPI_SW_PREPARE){
			if(!polling)__atomic_add_fetch(&instance->irq_ignored,1,__ATOMIC_RELAXED);
			gpi_irq_unlock(instance,flags);
			break;
		}
		type=gpi_read(gpi,GPI_IRQ_TYPE(instance->id));
		type&=gpi_read(gpi,GPI_IRQ_TYPE_MASK(instance->id));
		if(!type){
			if(!loops&&!polling&&__atomic_exchange_n(&instance->irq_consumed,false,__ATOMIC_ACQ_REL))handled=true;
			gpi_irq_unlock(instance,flags);
			break;
		}
		handled=true;
		__atomic_store_n(&instance->irq_consumed,polling,__ATOMIC_RELEASE);
		if (type & GPI_IRQ_GLOBAL)
			(void)gpi_process_global_error(instance, NULL);
		if (type & GPI_IRQ_GENERAL)
			gpi_process_general_error(instance);
		if(type&GPI_IRQ_EV_CTRL){
			uint32_t source=gpi_read(gpi,GPI_EV_IRQ_SOURCE(instance->id));
			gpi_write(gpi,GPI_EV_IRQ_CLEAR(instance->id),source);
			instance->event_state=gpi_event_hw_state(instance);
			if(instance->command_waiting&&instance->command_is_event&&(source&BIT(0))){
				if(instance->command_opcode==GPI_EV_CMD_DEALLOCATE)instance->event_state=GPI_STATE_NOT_ALLOCATED;
				instance->command_observed=true,command_done=true;
			}
		}
		if(type&GPI_IRQ_CH_CTRL){
			uint32_t source=gpi_read(gpi,GPI_CH_IRQ_SOURCE(instance->id));
			gpi_write(gpi,GPI_CH_IRQ_CLEAR(instance->id),source);
			for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)if(source&BIT(i)){
				instance->channel_state[i]=gpi_channel_hw_state(instance,i);
				if(instance->command_waiting&&!instance->command_is_event&&instance->command_chid==i){
					if(instance->command_opcode==GPI_CH_CMD_DEALLOCATE)instance->channel_state[i]=GPI_STATE_NOT_ALLOCATED;
					if(instance->channel_state[i]!=GPI_STATE_STOPPING)instance->command_observed=true,command_done=true;
				}
			}
		}
		if(type&GPI_IRQ_IEOB){
			gpi_write(gpi,GPI_IRQ_TYPE_MASK(instance->id),gpi_read(gpi,GPI_IRQ_TYPE_MASK(instance->id))&~(uint32_t)GPI_IRQ_IEOB);
			gpi_write(gpi,GPI_IEOB_IRQ_CLEAR(instance->id),BIT(0));
			defer=true;
		}
		error|=type&~(uint32_t)GPI_IRQ_ALL;
		if(loops==31U&&(gpi_read(gpi,GPI_IRQ_TYPE(instance->id))&gpi_read(gpi,GPI_IRQ_TYPE_MASK(instance->id))))error|=type;
		if(error){
			if(instance->command_waiting){
				__atomic_store_n(&instance->command_error,EIO,__ATOMIC_RELEASE);
				command_done=true;
			}
			instance->irq_error_type|=error,instance->irq_error_status|=status;
			instance->state=GPI_SW_FAULTED;
			gpi_disable_interrupts_locked(instance);
			defer=true;
		}
		gpi_irq_unlock(instance,flags);
		if(command_done)complete(&instance->command_completion);
		if(defer){
			(void)queue_work(system_highpri_wq,&instance->event_work);
			break;
		}
	}
	return handled;
}

bool gpi_irq(unsigned irq,void*arg){
	(void)irq;
	return gpi_handle_irq(arg,false);
}

bool gpi_poll_irq(gpi_instance*instance){
	return gpi_handle_irq(instance,true);
}

int gpi_request_parse(
	const gpi_device*gpi,const uint32_t*args,unsigned count,gpi_request*request
){
	uint32_t flags=0;
	if(!gpi||!args||!request)return EINVAL;
	memzero(request,sizeof(*request));
	if(gpi->downstream){
		/*
		 * Downstream requests add the ring size and a flags word whose low
		 * bit selects the event priority and bits 1-4 a static instance.
		 */
		if(count!=5U)return EINVAL;
		flags=args[4];
		if(flags&~GPI_REQUEST_FLAGS_VALID)return EINVAL;
		request->tres=args[3];
		if(!request->tres||(request->tres&(request->tres-1U)))return EINVAL;
		if(request->tres>GPI_TRANSFER_ELEMENTS)return E2BIG;
		if(gpi->event_factor>=32U||request->tres>(GPI_EVENT_ELEMENTS>>gpi->event_factor))
			return E2BIG;
		request->priority=!!(flags&GPI_REQUEST_FLAGS_PRIORITY);
		request->static_selector=
			(flags&GPI_REQUEST_FLAGS_STATIC)>>GPI_REQUEST_FLAGS_SHIFT;
		if(request->static_selector){
			uint32_t mask=gpi->static_instance_mask;
			if(!gpi->instances||request->static_selector>gpi->max_instances||
				!(mask&BIT(request->static_selector-1U)))return EINVAL;
		}
	}else if(count==3U)request->tres=GPI_TRANSFER_ELEMENTS;
	else return EINVAL;
	request->chid=args[0];
	request->seid=args[1];
	request->protocol=args[2];
	if((request->chid>=GPI_CHANNELS_PER_INSTANCE&&request->chid!=UINT32_MAX)||
		request->seid>7U||request->protocol<QCOM_GPI_SPI||
		request->protocol>QCOM_GPI_I2C)return EINVAL;
	return 0;
}

static gpi_instance*gpi_dynamic_instance(gpi_device*gpi,const gpi_request*request){
	unsigned i;
	for(i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		if(!instance->enabled||!(gpi->dynamic_instance_mask&BIT(i)))continue;
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++)
			if(instance->channels[chid].chan->allocated&&
				instance->channels[chid].seid==request->seid)return instance;
	}
	/*
	 * An instance already carrying the other direction must own both, so a
	 * request that cannot reuse it is reported as a mismatch, not placed on
	 * a second GPII.
	 */
	for(i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		unsigned chid=request->chid;
		if(!instance->enabled||!(gpi->dynamic_instance_mask&BIT(i)))continue;
		if(chid==UINT32_MAX)continue;
		if(instance->channels[chid^1U].chan->allocated&&
			!instance->channels[chid].chan->allocated)return instance;
	}
	for(i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		if(!instance->enabled||!(gpi->dynamic_instance_mask&BIT(i)))continue;
		if(!instance->channels[0].chan->allocated&&
			!instance->channels[1].chan->allocated)return instance;
	}
	return NULL;
}

static gpi_instance*gpi_request_instance(
	gpi_device*gpi,const gpi_request*request
){
	if(request->static_selector){
		gpi_instance*instance=&gpi->instances[request->static_selector-1U];
		return instance->enabled?instance:NULL;
	}
	return gpi_dynamic_instance(gpi,request);
}

int gpi_request_select(
	gpi_device*gpi,const gpi_request*request,gpi_channel**result
){
	gpi_instance*instance;
	gpi_channel*channel,*peer;
	uint32_t chid;
	if(!gpi||!request||!result||!gpi->instances)return EINVAL;
	if((instance=gpi_request_instance(gpi,request))==NULL)return ENODEV;
	chid=request->chid;
	if(chid==UINT32_MAX)
		chid=!instance->channels[0].chan->allocated?GPI_TX_CHANNEL:GPI_RX_CHANNEL;
	channel=&instance->channels[chid];
	peer=&instance->channels[chid^1U];
	if(channel->chan->allocated)return EBUSY;
	if(peer->chan->allocated&&
		(peer->seid!=request->seid||peer->protocol!=request->protocol))return EINVAL;
	/* Nothing is published until every field has been validated. */
	channel->seid=request->seid;
	channel->protocol=request->protocol;
	channel->requested_tres=request->tres;
	channel->priority=request->priority;
	*result=channel;
	return 0;
}

static dma_chan*gpi_xlate(dma_device*engine,const uint32_t*args,unsigned count){
	gpi_device*gpi=container_of(engine,gpi_device,engine);
	gpi_channel*channel=NULL;
	gpi_request request;
	int r;
	if((r=gpi_request_parse(gpi,args,count,&request))!=0)goto fail;
	if((r=gpi_request_select(gpi,&request,&channel))!=0)goto fail;
	return channel->chan;
	fail:
	errno=r;
	return NULL;
}

static const dma_device_ops gpi_ops={
	.alloc_chan_resources=gpi_alloc_chan,
	.free_chan_resources=gpi_free_chan,
	.config=gpi_config,
	.prep_slave_sg=gpi_prep_slave_sg,
	.free_descriptor=gpi_free_descriptor,
	.tx_submit=gpi_submit,
	.issue_pending=gpi_issue_pending,
	.terminate_all=gpi_terminate,
	.pause=gpi_pause,
	.resume=gpi_resume,
	.tx_status=gpi_tx_status,
};

static gpi_instance*gpi_probe_instance(dma_chan*chan){
	if(!chan||!chan->device||chan->device->ops!=&gpi_ops||!chan->private)return NULL;
	gpi_channel*channel=chan->private;
	return channel->chan==chan&&channel->resources?channel->instance:NULL;
}

int qcom_gpi_probe_arm(dma_chan*chan){
	gpi_instance*instance=gpi_probe_instance(chan);
	if(!instance)return EINVAL;
	__atomic_store_n(&instance->probe_doorbell,0,__ATOMIC_RELAXED);
	__atomic_store_n(&instance->probe_armed,true,__ATOMIC_RELEASE);
	return 0;
}

bool qcom_gpi_channels_paired(dma_chan*tx,dma_chan*rx){
	gpi_instance*instance=gpi_probe_instance(tx);
	if(!instance||instance!=gpi_probe_instance(rx)||tx==rx)return false;
	gpi_channel*a=tx->private,*b=rx->private;
	return a->chid==GPI_TX_CHANNEL&&b->chid==GPI_RX_CHANNEL&&
		a->protocol==b->protocol&&a->protocol!=QCOM_GPI_UART;
}

unsigned qcom_gpi_probe_doorbell(dma_chan*chan){
	gpi_instance*instance=gpi_probe_instance(chan);
	return instance?__atomic_load_n(&instance->probe_doorbell,__ATOMIC_ACQUIRE):UINT_MAX;
}

dma_async_tx_descriptor*qcom_gpi_probe_prep_nop(dma_chan*chan){
	if(!gpi_probe_instance(chan)){errno=EINVAL;return NULL;}
	return gpi_probe_prep_nop(chan->private);
}

dma_async_tx_descriptor*qcom_gpi_probe_prep_i2c(dma_chan*chan,const gpi_i2c_config*config,bool go){
	if(!gpi_probe_instance(chan)){errno=EINVAL;return NULL;}
	return gpi_probe_prep_i2c(chan->private,config,go);
}

static uint32_t gpi_probe_read(gpi_device*gpi,const char*phase,unsigned reg){
	char line[128];
	snprintf(line,sizeof(line),"INFO: GPI probe %s read %#x begin\n",phase,reg);
	gpi_probe_log(line);
	uint32_t value=gpi_read(gpi,reg);
	snprintf(line,sizeof(line),"INFO: GPI probe %s read %#x value %#x\n",phase,reg,value);
	gpi_probe_log(line);
	return value;
}

int gpi_probe_snapshot(gpi_instance*instance,const char*phase){
	char line[224];
	int result=0;
	if(!instance||!__atomic_load_n(&instance->probe_armed,__ATOMIC_ACQUIRE))return EINVAL;
	gpi_device*gpi=instance->gpi;
	bool translated=iommu_device_is_attached(gpi->dev)&&!iommu_device_dma_direct(gpi->dev);
	for(unsigned i=0;i<3;i++){
		gpi_ring*ring=i<2?&instance->channels[i].ring:&instance->event_ring;
		if(!ring->configured||!ring->base||!ring->length)return ENODEV;
		snprintf(line,sizeof(line),"INFO: GPI probe %s ring %u mapping begin\n",phase,i);
		gpi_probe_log(line);
		bool valid=dma_is_coherent_allocation(gpi->dev,ring->dma,ring->length);
		for(size_t at=0;at<ring->length;at+=PAGE_SIZE){
			uint64_t physical=mm_virt_to_phys((uintptr_t)ring->base+at);
			uint64_t walk=translated?iommu_iova_to_phys_device(gpi->dev,ring->dma+at):ring->dma+at;
			if(physical==UINTN_MAX||walk!=physical)valid=false;
		}
		size_t last=ring->length-1U;
		if((translated?iommu_iova_to_phys_device(gpi->dev,ring->dma+last):ring->dma+last)!=
			mm_virt_to_phys((uintptr_t)ring->base+last))valid=false;
		snprintf(line,sizeof(line),"INFO: GPI probe %s ring %u IOVA %#"FMT_H64" phys %#"FMT_HN" bytes %u elements %u translated %u verified %u window_offset %#x GPII %u\n",
			phase,i,ring->dma,mm_virt_to_phys((uintptr_t)ring->base),ring->length,ring->elements,translated,valid,gpi->ee_offset,instance->id);
		gpi_probe_log(line);
		if(!valid)result=EFAULT;
		unsigned base=i<2?GPI_CH_CONTEXT(instance->id,i):GPI_EV_CONTEXT(instance->id);
		for(unsigned reg=0;reg<=GPI_CONTEXT_WP_MSB;reg+=4U){
			uint32_t value=gpi_probe_read(gpi,phase,base+reg);
			if(reg==GPI_CONTEXT_CONFIG){
				snprintf(line,sizeof(line),"INFO: GPI probe %s ring %u owner EE %u state %u\n",
					phase,i,(value>>4)&0xfU,(value>>20)&0xfU);
				gpi_probe_log(line);
			}
			if((reg==GPI_CONTEXT_LENGTH&&value!=ring->length)||
				(reg==GPI_CONTEXT_BASE_LSB&&value!=(uint32_t)ring->dma)||
				(reg==GPI_CONTEXT_BASE_MSB&&value!=(uint32_t)(ring->dma>>32)))result=EIO;
		}
		if(i<2)(void)gpi_probe_read(gpi,phase,GPI_CH_SCRATCH(instance->id,i,0));
		else (void)gpi_probe_read(gpi,phase,base+GPI_CONTEXT_INT_MOD);
	}
	(void)gpi_probe_read(gpi,phase,GPI_IRQ_TYPE(instance->id));
	(void)gpi_probe_read(gpi,phase,GPI_IRQ_TYPE_MASK(instance->id));
	(void)gpi_probe_read(gpi,phase,GPI_CH_IRQ_MASK(instance->id));
	(void)gpi_probe_read(gpi,phase,GPI_EV_IRQ_MASK(instance->id));
	(void)gpi_probe_read(gpi,phase,GPI_IEOB_IRQ_MASK(instance->id));
	(void)gpi_probe_read(gpi,phase,GPI_INTERRUPT_SET(instance->id));
	return result;
}

int qcom_gpi_probe_snapshot(dma_chan*chan,const char*phase){
	return gpi_probe_snapshot(gpi_probe_instance(chan),phase);
}

/*
 * Return every channel and event ring to not-allocated, as Linux frees them,
 * so the engine holds no ring of ours and the next OS finds it unclaimed.
 * Interrupts may no longer arrive here, so with the line off each command
 * completes by polling the channel state.
 */
static int gpi_handoff_stop(device*dev){
	gpi_device*gpi=dev?dev->data:NULL;
	int error=0;
	if(!gpi||!gpi->instances)return 0;
	for(unsigned i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		int r;
		if(!instance->enabled)continue;
		if(instance->irq_line_enabled){
			irq_disable(instance->irq);
			instance->irq_line_enabled=false;
		}
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
			gpi_channel*channel=&instance->channels[chid];
			if(instance->channel_state[chid]==GPI_STATE_NOT_ALLOCATED)continue;
			r=0;
			if(instance->channel_state[chid]==GPI_STATE_STARTED)
				r=gpi_channel_command(instance,channel,GPI_CH_CMD_STOP,GPI_STATE_STOPPED,false);
			if(!r)r=gpi_channel_command(instance,channel,GPI_CH_CMD_RESET,GPI_STATE_ALLOCATED,false);
			if(!r)r=gpi_channel_command(instance,channel,GPI_CH_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED,false);
			if(r&&!error)error=r;
		}
		if(instance->event_state!=GPI_STATE_NOT_ALLOCATED){
			r=gpi_event_command(instance,GPI_EV_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED);
			if(r&&!error)error=r;
		}
		/* A GPII no client set up was never touched: its clocks may be off. */
		if(instance->interrupts_configured)gpi_disable_interrupts(instance);
	}
	return error;
}

static void gpi_release(gpi_device*gpi){
	if(!gpi)return;
	if(gpi->dma_handoff_registered&&!device_dma_handoff_unregister(&gpi->handoff))
		gpi->dma_handoff_registered=false;
	if(gpi->engine.registered)(void)dma_unregister_device(&gpi->engine);
	if(gpi->instances)for(unsigned i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		if(!instance->enabled)continue;
		if(instance->interrupts_configured)gpi_disable_interrupts(instance);
		if(instance->irq_registered){
			if(instance->irq_line_enabled)irq_disable(instance->irq);
			instance->irq_line_enabled=false;
			(void)irq_unregister_handler(instance->irq,gpi_irq,instance);
			instance->irq_registered=false;
		}
		(void)cancel_work_sync(&instance->event_work);
		gpi_ring_free(gpi,&instance->event_ring);
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
			(void)cancel_work_sync(&instance->channels[chid].retire_work);
			gpi_purge_channel(&instance->channels[chid],false);
			gpi_ring_free(gpi,&instance->channels[chid].ring);
			free(instance->channels[chid].peripheral_config);
		}
	}
	free(gpi->engine.channels);
	gpi->engine.channels=NULL;
	free(gpi->instances);
	gpi->instances=NULL;
}

static int gpi_read_u32_property(of_node*node,const char*name,uint32_t*value){
	int r=of_read_u32(node,name,value);
	if(!r)return 0;
	return r==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
}

static int gpi_read_topology(gpi_device*gpi,const gpi_variant*variant){
	const char*count_name=variant->downstream?"qcom,max-num-gpii":"dma-channels";
	const char*mask_name=variant->downstream?"qcom,gpii-mask":"dma-channel-mask";
	uint32_t value;
	int r;
	if((r=gpi_read_u32_property(&gpi->dev->of,count_name,&value))!=0)return r;
	gpi->max_instances=value;
	if(!gpi->max_instances||gpi->max_instances>GPI_MAX_INSTANCES)return E2BIG;
	if((r=gpi_read_u32_property(&gpi->dev->of,mask_name,&gpi->instance_mask))!=0)return r;
	if(!gpi->instance_mask||(gpi->instance_mask&~((uint32_t)BIT(gpi->max_instances)-1U)))return EINVAL;
	gpi->dynamic_instance_mask=gpi->instance_mask;
	if(variant->downstream){
		/* The downstream binding names the per-SoC EE offset the compatible implies upstream. */
		if((r=gpi_read_u32_property(&gpi->dev->of,"qcom,gpi-ee-offset",&value))==0)gpi->ee_offset=value;
		else if(r!=ENOENT)return r;
		/*
		 * Static instances are handed out only by selector and may sit
		 * outside the dynamically allocated pool.
		 */
		if((r=gpi_read_u32_property(&gpi->dev->of,"qcom,static-gpii-mask",&value))==0){
			if(value&~((uint32_t)BIT(gpi->max_instances)-1U))return EINVAL;
			gpi->static_instance_mask=value;
			gpi->instance_mask|=value;
		}else if(r!=ENOENT)return r;
		if((r=gpi_read_u32_property(&gpi->dev->of,"qcom,ev-factor",&value))!=0)return r;
		if(value>=32U||GPI_TRANSFER_ELEMENTS>(GPI_EVENT_ELEMENTS>>value))return E2BIG;
		gpi->event_factor=value;
	}
	return 0;
}

static int gpi_probe(device*dev){
	gpi_device*gpi;
	const gpi_variant*variant;
	unsigned public_at=0;
	int r;
	if(unlikely(!dev||(gpi=dev->data)==NULL||!dev->of.match||!dev->res||dev->res->length>SIZE_MAX))return EINVAL;
	variant=dev->of.match->data;
	if(unlikely(!variant))return EINVAL;
	memzero(gpi,sizeof(*gpi));
	gpi->dev=dev;
	gpi->base=(uint8_t*)(uintptr_t)dev->res->base;
	gpi->size=(size_t)dev->res->length;
	gpi->ee_offset=variant->ee_offset;
	gpi->downstream=variant->downstream;
	if((r=dma_set_mask_and_coherent(dev,UINT64_MAX))!=0)return r;
	if((r=gpi_read_topology(gpi,variant))!=0)return r;
	for(unsigned i=0;i<gpi->max_instances;i++)
		if(gpi->instance_mask&BIT(i))gpi->public_channel_count+=2U;
	gpi->instances=zalloc((size_t)gpi->max_instances*sizeof(*gpi->instances));
	if(unlikely(!gpi->instances))return ENOMEM;
	gpi->engine.channels=zalloc((size_t)gpi->public_channel_count*sizeof(*gpi->engine.channels));
	if(unlikely(!gpi->engine.channels)){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		irq_type type;
		if(!(gpi->instance_mask&BIT(i)))continue;
		if(!gpi_offset_valid(gpi,GPI_CH_SCRATCH(i,1,3))||!gpi_offset_valid(gpi,GPI_INSTANCE_SCRATCH1(i))){
			r=ERANGE;
			goto fail;
		}
		if(!gpi_offset_valid(gpi,GPI_ERROR_LOG(i))||!gpi_offset_valid(gpi,GPI_EV_DOORBELL(i)+4U)){
			r=ERANGE;
			goto fail;
		}
		instance->gpi=gpi;
		instance->id=i;
		instance->enabled=true;
		spinlock_init(&instance->irq_lock);
		mutex_init(&instance->event_lock,"qcom-gpi-events");
		INIT_WORK(&instance->event_work,gpi_event_work);
		mutex_init(&instance->control_lock,"qcom-gpi-control");
		completion_init(&instance->command_completion,"qcom-gpi-command");
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
			gpi_channel*channel=&instance->channels[chid];
			dma_chan*core=&gpi->engine.channels[public_at++];
			channel->instance=instance;
			channel->chan=core;
			channel->chid=chid;
			spinlock_init(&channel->lock);
			INIT_WORK(&channel->retire_work,gpi_retire_work);
			core->dev=dev;
			core->name=chid?"gpi-rx":"gpi-tx";
			core->private=channel;
		}
		/*
		 * As Linux, probe touches no GPI register: they need the QUP
		 * wrapper's clocks, which only a client engine turns on. The line
		 * is enabled when a client sets up its first channel.
		 */
		if((r=of_irq_get(&dev->of,(int)i,&instance->irq,&type))!=0)goto fail;
		if(type==IRQ_TYPE_NONE)type=IRQ_TYPE_LEVEL_HIGH;
		if((r=irq_register(instance->irq,gpi_irq,instance,"qcom-gpi-dma"))!=0)
			goto fail;
		instance->irq_registered=true;
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(instance->irq,type))!=0&&r!=ENOTSUP)goto fail;
	}
	gpi->engine=(dma_device){
		.name=dev->id,
		.dev=dev,
		.channels=gpi->engine.channels,
		.channel_count=gpi->public_channel_count,
		.ops=&gpi_ops,
		.of_xlate=gpi_xlate,
	};
	if((r=dma_register_device(&gpi->engine))!=0)goto fail;
	if((r=device_dma_handoff_register(&gpi->handoff,dev,gpi_handoff_stop))!=0)goto fail;
	gpi->dma_handoff_registered=true;
	dev_info(dev,"GPI DMA: %u GPII, mask %#x, EE offset %#x",gpi->max_instances,gpi->instance_mask,gpi->ee_offset);
	return 0;
	fail:
	gpi_release(gpi);
	return r;
}

static int gpi_remove(device*dev){
	gpi_device*gpi=dev?dev->data:NULL;
	int r;
	if(unlikely(!gpi))return EINVAL;
	if(gpi->dma_handoff_registered){
		if((r=device_dma_handoff_unregister(&gpi->handoff))!=0)return r;
		gpi->dma_handoff_registered=false;
	}
	if(gpi->engine.registered&&(r=dma_unregister_device(&gpi->engine))!=0)return r;
	if((r=gpi_handoff_stop(dev))!=0)return r;
	gpi_release(gpi);
	return 0;
}

static const gpi_variant gpi_ee0={.ee_offset=0,.downstream=false};
static const gpi_variant gpi_ee10000={.ee_offset=0x10000U,.downstream=false};
static const gpi_variant gpi_downstream_ee0={.ee_offset=0,.downstream=true};

#endif
static const of_match gpi_of_match[]={
	OF_MATCH("qcom,gpi-dma",&gpi_downstream_ee0),
	OF_MATCH("qcom,sdm845-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm6350-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,glymur-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,kaanapali-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,milos-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qcm2290-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qcs8300-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qdu1000-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sa8775p-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sar2130p-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sc7280-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sc8280xp-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sdx75-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm6115-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm6375-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8350-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8450-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8150-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm8250-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm8550-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8650-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8750-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,x1e80100-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qcs615-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sdm670-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm6125-gpi-dma",&gpi_ee0),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_gpi_acpi,gpi_of_match,false);
#else
#ifdef CONFIG_FULL_SELFTEST
/* Probe dev as the given compatible, so a test can watch what probe touches. */
int gpi_test_probe(device*dev,const char*compatible){
	for(const of_match*match=gpi_of_match;match->compatible;match++){
		if(strcmp(match->compatible,compatible))continue;
		dev->of.match=(of_match*)match;
		return gpi_probe(dev);
	}
	return ENOENT;
}

int gpi_test_remove(device*dev){
	return gpi_remove(dev);
}
#endif

extern const struct driver_acpi_ops qcom_gpi_acpi;

static driver gpi_driver={
	.acpi=&qcom_gpi_acpi,
	.id="qcom-gpi-dma",
	.name="Qualcomm GPI DMA Controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(gpi_device),
	.of=(of_match*)gpi_of_match,
	.probe=gpi_probe,
	.remove=gpi_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(gpi_driver);
#endif
